#include "halo_display.h"

#include "application.h"
#include "device_state.h"

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>

#define TAG "NOSTROMO_HALO"

namespace nostromo::halo {
namespace {
constexpr uint16_t RGB565(uint8_t r, uint8_t g, uint8_t b) {
    return static_cast<uint16_t>(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}
constexpr uint16_t BLACK = 0x0000;
constexpr uint16_t WHITE = 0xFFFF;
constexpr uint16_t CYAN = RGB565(45, 190, 255);
constexpr uint16_t BLUE = RGB565(25, 115, 255);
constexpr uint16_t RED = RGB565(255, 45, 65);
constexpr uint16_t GREEN = RGB565(35, 220, 180);

// Compact 3x5 digits and punctuation. Each row uses the low three bits.
const uint8_t* Glyph(char c) {
    static const uint8_t digits[10][5] = {
        {7,5,5,5,7}, {2,6,2,2,7}, {7,1,7,4,7}, {7,1,7,1,7}, {5,5,7,1,1},
        {7,4,7,1,7}, {7,4,7,5,7}, {7,1,1,1,1}, {7,5,7,5,7}, {7,5,7,1,7}
    };
    static const uint8_t dot[5] = {0,0,0,0,2};
    static const uint8_t colon[5] = {0,2,0,2,0};
    if (c >= '0' && c <= '9') return digits[c - '0'];
    if (c == '.') return dot;
    if (c == ':') return colon;
    return nullptr;
}
}

SpiDisplay::SpiDisplay(esp_lcd_panel_io_handle_t io, esp_lcd_panel_handle_t panel,
                       int width, int height, bool mirror_x, bool mirror_y, bool swap_xy)
    : io_(io), panel_(panel), mirror_x_(mirror_x), mirror_y_(mirror_y), swap_xy_(swap_xy) {
    width_ = width;
    height_ = height;
    framebuffer_ = static_cast<uint16_t*>(heap_caps_malloc(
        static_cast<size_t>(width) * height * sizeof(uint16_t),
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    dma_strip_ = static_cast<uint16_t*>(heap_caps_malloc(
        static_cast<size_t>(width) * DMA_STRIP_ROWS * sizeof(uint16_t),
        MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT));
    frame_done_ = xSemaphoreCreateBinary();
    render_mutex_ = xSemaphoreCreateMutex();

    if (framebuffer_ == nullptr || dma_strip_ == nullptr || frame_done_ == nullptr || render_mutex_ == nullptr) {
        ESP_LOGE(TAG, "Failed to allocate DMA framebuffer or synchronization objects");
    }
}

SpiDisplay::~SpiDisplay() {
    running_ = false;
    if (render_task_ != nullptr) {
        vTaskDelete(render_task_);
        render_task_ = nullptr;
    }
    if (framebuffer_ != nullptr) heap_caps_free(framebuffer_);
    if (dma_strip_ != nullptr) heap_caps_free(dma_strip_);
    if (frame_done_ != nullptr) vSemaphoreDelete(frame_done_);
    if (render_mutex_ != nullptr) vSemaphoreDelete(render_mutex_);
}

bool SpiDisplay::OnColorTransferDone(esp_lcd_panel_io_handle_t,
                                     esp_lcd_panel_io_event_data_t*, void* user_ctx) {
    auto* self = static_cast<SpiDisplay*>(user_ctx);
    BaseType_t high_task_woken = pdFALSE;
    xSemaphoreGiveFromISR(self->frame_done_, &high_task_woken);
    return high_task_woken == pdTRUE;
}

bool SpiDisplay::Lock(int timeout_ms) {
    if (render_mutex_ == nullptr) return false;
    const TickType_t wait = timeout_ms <= 0 ? 0 : pdMS_TO_TICKS(timeout_ms);
    return xSemaphoreTake(render_mutex_, wait) == pdTRUE;
}

void SpiDisplay::Unlock() {
    if (render_mutex_ != nullptr) xSemaphoreGive(render_mutex_);
}

void SpiDisplay::SetupUI() {
    Display::SetupUI();
    if (framebuffer_ == nullptr || dma_strip_ == nullptr || frame_done_ == nullptr || running_) return;

    esp_lcd_panel_io_callbacks_t callbacks = {};
    callbacks.on_color_trans_done = OnColorTransferDone;
    ESP_ERROR_CHECK(esp_lcd_panel_io_register_event_callbacks(io_, &callbacks, this));

    running_ = true;
    const BaseType_t created = xTaskCreatePinnedToCore(
        RenderTask, "nostromo_halo", 4096, this, 3, &render_task_, 1);
    if (created != pdPASS) {
        running_ = false;
        ESP_LOGE(TAG, "Failed to create renderer task");
        return;
    }
    ESP_LOGI(TAG, "Direct GC9A01 renderer started (RGB565 + SPI DMA)");
}

void SpiDisplay::SetChatMessage(const char* role, const char* content) {
    (void)content;
    if (role == nullptr) return;
    if (std::strcmp(role, "user") == 0) processing_ = true;
    else if (std::strcmp(role, "assistant") == 0 || std::strcmp(role, "system") == 0) processing_ = false;
}

void SpiDisplay::SetStatus(const char* status) { (void)status; }
void SpiDisplay::ShowNotification(const char* notification, int duration_ms) {
    (void)notification; (void)duration_ms;
}
void SpiDisplay::ShowNotification(const std::string& notification, int duration_ms) {
    (void)notification; (void)duration_ms;
}

void SpiDisplay::DrawText(const char* text, int x, int y, int scale, uint16_t color) {
    if (text == nullptr || scale < 1) return;
    for (const char* p = text; *p; ++p, x += 4 * scale) {
        const uint8_t* glyph = Glyph(*p);
        if (glyph == nullptr) continue;
        for (int row = 0; row < 5; ++row) {
            for (int col = 0; col < 3; ++col) {
                if ((glyph[row] & (1u << (2 - col))) == 0) continue;
                for (int sy = 0; sy < scale; ++sy) {
                    const int py = y + row * scale + sy;
                    for (int sx = 0; sx < scale; ++sx) {
                        const int px = x + col * scale + sx;
                        if (px >= 0 && py >= 0 && px < width_ && py < height_)
                            framebuffer_[py * width_ + px] = color;
                    }
                }
            }
        }
    }
}

void SpiDisplay::DrawFrame(uint32_t frame) {
    Canvas canvas(framebuffer_, width_, height_);
    canvas.Clear(BLACK);

    const auto state = Application::GetInstance().GetDeviceState();
    uint16_t accent = CYAN;
    if (state == kDeviceStateListening) accent = RED;
    else if (state == kDeviceStateSpeaking || state == kDeviceStateNotifying) accent = BLUE;
    else if (processing_) accent = GREEN;
    else if (state == kDeviceStateFatalError) accent = RGB565(255, 150, 25);

    // Layered energy halo: restrained, continuous breathing rather than a face/eyes.
    const float t = static_cast<float>(esp_timer_get_time()) / 1000000.0f;
    const float pulse = 0.5f + 0.5f * std::sin(t * 1.15f);
    const int cx = width_ / 2;
    const int cy = height_ / 2;
    for (int i = 0; i < 5; ++i) {
        const int radius = 108 - i * 7;
        const uint8_t intensity = static_cast<uint8_t>(std::clamp(35.0f + pulse * 55.0f - i * 7.0f, 8.0f, 95.0f));
        const uint16_t ring = RGB565(
            static_cast<uint8_t>(((accent >> 11) & 0x1F) * 255 / 31 * intensity / 255),
            static_cast<uint8_t>(((accent >> 5) & 0x3F) * 255 / 63 * intensity / 255),
            static_cast<uint8_t>((accent & 0x1F) * 255 / 31 * intensity / 255));
        canvas.DrawCircle(cx, cy, radius, ring, i == 0 ? 3 : 2);
    }

    // Center clock and date.
    std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_r(&now, &local);
    char clock[6];
    char date[40];
    std::snprintf(clock, sizeof(clock), "%02d:%02d", local.tm_hour, local.tm_min);
    std::snprintf(date, sizeof(date), "%02d.%02d.%04d", local.tm_mday, local.tm_mon + 1, local.tm_year + 1900);
    DrawText(date, 78, 78, 2, RGB565(145, 190, 220));
    DrawText(clock, 60, 105, 5, WHITE);

    // Minimal top indicators: Wi-Fi arcs, microphone stem, and battery outline.
    canvas.DrawCircle(31, 19, 7, CYAN, 1);
    canvas.DrawLine(24, 19, 38, 19, CYAN);
    canvas.DrawLine(31, 12, 31, 26, CYAN);
    canvas.DrawLine(110, 12, 110, 23, WHITE);
    canvas.DrawCircle(110, 12, 4, WHITE, 1);
    canvas.DrawLine(105, 25, 115, 25, WHITE);
    canvas.DrawLine(193, 13, 218, 13, WHITE);
    canvas.DrawLine(193, 25, 218, 25, WHITE);
    canvas.DrawLine(193, 13, 193, 25, WHITE);
    canvas.DrawLine(218, 13, 218, 25, WHITE);
    canvas.FillRect({219, 17, 222, 21}, WHITE);
    canvas.FillRect({196, 16, 211, 22}, GREEN);

    // Animated waveform near the bottom.
    int previous_x = 18;
    int previous_y = 190;
    for (int i = 1; i < 49; ++i) {
        const float normalized = (i - 24.0f) / 24.0f;
        const float envelope = 0.12f + 0.88f * std::exp(-normalized * normalized * 3.2f);
        const float carrier = std::sin(i * 0.31f - t * 2.0f);
        const float detail = 0.25f * std::sin(i * 0.77f + t * 2.8f);
        const float gain = (state == kDeviceStateListening || state == kDeviceStateSpeaking) ? 18.0f : 10.0f;
        const int x = 18 + i * 4;
        const int y = 190 + static_cast<int>((carrier + detail) * gain * envelope);
        canvas.DrawLine(previous_x, previous_y, x, y, accent);
        previous_x = x;
        previous_y = y;
    }
    (void)frame;
}

void SpiDisplay::FlushFrame() {
    if (framebuffer_ == nullptr) return;
    // Keep the large canvas in PSRAM and use a small internal DMA strip.
    // This leaves internal SRAM available to the audio and networking tasks.
    for (int y = 0; y < height_; y += DMA_STRIP_ROWS) {
        const int rows = std::min(DMA_STRIP_ROWS, height_ - y);
        const size_t count = static_cast<size_t>(width_) * rows;
        const size_t offset = static_cast<size_t>(y) * width_;
        for (size_t i = 0; i < count; ++i) {
            const uint16_t pixel = framebuffer_[offset + i];
            dma_strip_[i] = static_cast<uint16_t>((pixel << 8) | (pixel >> 8));
        }
        while (xSemaphoreTake(frame_done_, 0) == pdTRUE) {}
        ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(panel_, 0, y, width_, y + rows, dma_strip_));
        if (xSemaphoreTake(frame_done_, pdMS_TO_TICKS(100)) != pdTRUE) {
            ESP_LOGW(TAG, "GC9A01 DMA strip timeout at row %d", y);
            break;
        }
    }
}

void SpiDisplay::RenderTask(void* arg) {
    auto* self = static_cast<SpiDisplay*>(arg);
    uint32_t frame = 0;
    while (self->running_) {
        if (self->Lock(20)) {
            self->DrawFrame(frame++);
            self->FlushFrame();
            self->Unlock();
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    self->render_task_ = nullptr;
    vTaskDelete(nullptr);
}

} // namespace nostromo::halo
