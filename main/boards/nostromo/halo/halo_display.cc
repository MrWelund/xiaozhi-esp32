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

// Clean 5x7 bitmap type. Rows use the low five bits.
const uint8_t* Glyph(char c) {
    static const uint8_t digits[10][7] = {
        {14,17,19,21,25,17,14}, {4,12,4,4,4,4,14}, {14,17,1,2,4,8,31},
        {30,1,1,14,1,1,30}, {2,6,10,18,31,2,2}, {31,16,16,30,1,1,30},
        {6,8,16,30,17,17,14}, {31,1,2,4,8,8,8}, {14,17,17,14,17,17,14},
        {14,17,17,15,1,2,12}
    };
    static const uint8_t letters[26][7] = {
        {14,17,17,31,17,17,17}, {30,17,17,30,17,17,30}, {14,17,16,16,16,17,14},
        {30,17,17,17,17,17,30}, {31,16,16,30,16,16,31}, {31,16,16,30,16,16,16},
        {14,17,16,23,17,17,15}, {17,17,17,31,17,17,17}, {14,4,4,4,4,4,14},
        {7,2,2,2,2,18,12}, {17,18,20,24,20,18,17}, {16,16,16,16,16,16,31},
        {17,27,21,21,17,17,17}, {17,25,21,19,17,17,17}, {14,17,17,17,17,17,14},
        {30,17,17,30,16,16,16}, {14,17,17,17,21,18,13}, {30,17,17,30,20,18,17},
        {15,16,16,14,1,1,30}, {31,4,4,4,4,4,4}, {17,17,17,17,17,17,14},
        {17,17,17,17,17,10,4}, {17,17,17,21,21,21,10}, {17,17,10,4,10,17,17},
        {17,17,10,4,4,4,4}, {31,1,2,4,8,16,31}
    };
    static const uint8_t colon[7] = {0,4,4,0,4,4,0};
    static const uint8_t dot[7] = {0,0,0,0,0,4,4};
    if (c >= '0' && c <= '9') return digits[c - '0'];
    if (c >= 'A' && c <= 'Z') return letters[c - 'A'];
    if (c == ':') return colon;
    if (c == '.') return dot;
    return nullptr;
}

uint16_t Dim(uint16_t color, float amount) {
    const uint8_t r = static_cast<uint8_t>(((color >> 11) & 31) * 255 / 31 * amount);
    const uint8_t g = static_cast<uint8_t>(((color >> 5) & 63) * 255 / 63 * amount);
    const uint8_t b = static_cast<uint8_t>((color & 31) * 255 / 31 * amount);
    return RGB565(r, g, b);
}

void DrawArc(Canvas& canvas, int cx, int cy, int radius, float start_deg,
             float end_deg, uint16_t color, int thickness) {
    const int steps = std::max(2, static_cast<int>((end_deg - start_deg) * 0.55f));
    int px = cx + static_cast<int>(std::lround(std::cos(start_deg * 0.0174532925f) * radius));
    int py = cy + static_cast<int>(std::lround(std::sin(start_deg * 0.0174532925f) * radius));
    for (int i = 1; i <= steps; ++i) {
        const float a = (start_deg + (end_deg - start_deg) * i / steps) * 0.0174532925f;
        const int x = cx + static_cast<int>(std::lround(std::cos(a) * radius));
        const int y = cy + static_cast<int>(std::lround(std::sin(a) * radius));
        canvas.DrawLine(px, py, x, y, color);
        if (thickness > 1) canvas.DrawCircle(x, y, thickness / 2, color, 1);
        px = x; py = y;
    }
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
    for (const char* p = text; *p; ++p, x += 6 * scale) {
        const uint8_t* glyph = Glyph(*p);
        if (glyph == nullptr) continue;
        for (int row = 0; row < 7; ++row) {
            for (int col = 0; col < 5; ++col) {
                if ((glyph[row] & (1u << (4 - col))) == 0) continue;
                const int px = x + col * scale;
                const int py = y + row * scale;
                if (px >= 0 && py >= 0 && px + scale <= width_ && py + scale <= height_)
                    for (int sy = 0; sy < scale; ++sy)
                        for (int sx = 0; sx < scale; ++sx)
                            framebuffer_[(py + sy) * width_ + px + sx] = color;
            }
        }
    }
}

void SpiDisplay::DrawFrame(uint32_t frame) {
    Canvas canvas(framebuffer_, width_, height_);
    canvas.Clear(BLACK);

    const auto state = Application::GetInstance().GetDeviceState();
    uint16_t accent = CYAN;
    const char* mode = "STANDBY";
    if (state == kDeviceStateListening) { accent = RED; mode = "LISTENING"; }
    else if (state == kDeviceStateSpeaking || state == kDeviceStateNotifying) { accent = BLUE; mode = "SPEAKING"; }
    else if (processing_) { accent = GREEN; mode = "THINKING"; }
    else if (state == kDeviceStateFatalError) { accent = RGB565(255, 150, 25); mode = "FAULT"; }

    const float t = static_cast<float>(esp_timer_get_time()) / 1000000.0f;
    const float breathe = 0.5f + 0.5f * std::sin(t * 0.85f);
    const float orbit = std::fmod(t * 34.0f, 360.0f);
    const int cx = width_ / 2;
    const int cy = height_ / 2;

    // One dominant reactor ring: three interrupted arcs, with a restrained soft halo.
    DrawArc(canvas, cx, cy, 105, -218.0f, 42.0f, Dim(accent, 0.13f + breathe * 0.08f), 5);
    DrawArc(canvas, cx, cy, 105, 55.0f, 142.0f, Dim(accent, 0.30f + breathe * 0.12f), 5);
    DrawArc(canvas, cx, cy, 105, 158.0f, 318.0f, Dim(accent, 0.20f + breathe * 0.10f), 5);
    DrawArc(canvas, cx, cy, 105, orbit, orbit + 42.0f, accent, 4);

    // Sparse calibration marks, only around the upper and lower shoulders.
    for (int i = 0; i < 9; ++i) {
        const float a = (-155.0f + i * 18.0f) * 0.0174532925f;
        const int x1 = cx + static_cast<int>(std::cos(a) * 113);
        const int y1 = cy + static_cast<int>(std::sin(a) * 113);
        const int x2 = cx + static_cast<int>(std::cos(a) * 117);
        const int y2 = cy + static_cast<int>(std::sin(a) * 117);
        canvas.DrawLine(x1, y1, x2, y2, Dim(accent, 0.32f));
    }

    // Moving energy node on the ring.
    const float node_a = (orbit - 90.0f) * 0.0174532925f;
    const int nx = cx + static_cast<int>(std::cos(node_a) * 105);
    const int ny = cy + static_cast<int>(std::sin(node_a) * 105);
    canvas.DrawCircle(nx, ny, 5, Dim(accent, 0.24f), 2);
    canvas.DrawCircle(nx, ny, 2, WHITE, 1);

    // Time and date: clean 5x7 bitmap numerals, with ample negative space.
    std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_r(&now, &local);
    char clock[6];
    char date[40];
    std::snprintf(clock, sizeof(clock), "%02d:%02d", local.tm_hour, local.tm_min);
    std::snprintf(date, sizeof(date), "%02d.%02d.%04d", local.tm_mday, local.tm_mon + 1, local.tm_year + 1900);
    DrawText(date, 90, 83, 1, Dim(WHITE, 0.62f));
    DrawText(clock, 75, 105, 3, WHITE);
    DrawText(mode, mode[0] == 'L' ? 77 : (mode[0] == 'S' ? 87 : 90), 137, 1, Dim(accent, 0.92f));

    // A restrained signal trace, with a slow travelling energy envelope.
    int previous_x = 38;
    int previous_y = 190;
    for (int i = 1; i < 42; ++i) {
        const float u = (i - 21.0f) / 21.0f;
        const float envelope = 0.10f + 0.90f * std::exp(-u * u * 3.8f);
        const float carrier = std::sin(i * 0.34f - t * 2.1f);
        const float harmonic = 0.28f * std::sin(i * 0.83f + t * 1.4f);
        float gain = 3.5f + breathe * 1.5f;
        if (state == kDeviceStateListening || state == kDeviceStateSpeaking) gain = 9.0f;
        else if (processing_) gain = 6.0f;
        const int x = 38 + i * 4;
        const int y = 190 + static_cast<int>((carrier + harmonic) * gain * envelope);
        canvas.DrawLine(previous_x, previous_y, x, y, Dim(accent, 0.72f));
        previous_x = x;
        previous_y = y;
    }

    // Tiny anchor points make the lower signal feel intentional, not like an EQ.
    canvas.FillRect({35, 189, 39, 191}, Dim(accent, 0.45f));
    canvas.FillRect({201, 189, 205, 191}, Dim(accent, 0.45f));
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
