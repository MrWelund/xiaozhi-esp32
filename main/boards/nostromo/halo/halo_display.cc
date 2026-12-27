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
    const int inner_offset = -(std::max(1, thickness) - 1) / 2;
    const int outer_offset = std::max(1, thickness) / 2;
    for (int offset = inner_offset; offset <= outer_offset; ++offset) {
        const int r = radius + offset;
        int px = cx + static_cast<int>(std::lround(std::cos(start_deg * 0.0174532925f) * r));
        int py = cy + static_cast<int>(std::lround(std::sin(start_deg * 0.0174532925f) * r));
        for (int i = 1; i <= steps; ++i) {
            const float a = (start_deg + (end_deg - start_deg) * i / steps) * 0.0174532925f;
            const int x = cx + static_cast<int>(std::lround(std::cos(a) * r));
            const int y = cy + static_cast<int>(std::lround(std::sin(a) * r));
            canvas.DrawLine(px, py, x, y, color);
            px = x; py = y;
        }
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
    render_stopped_ = xSemaphoreCreateBinary();

    if (framebuffer_ == nullptr || dma_strip_ == nullptr || frame_done_ == nullptr ||
        render_mutex_ == nullptr || render_stopped_ == nullptr) {
        ESP_LOGE(TAG, "Failed to allocate renderer resources; renderer disabled");
        if (framebuffer_ != nullptr) heap_caps_free(framebuffer_);
        if (dma_strip_ != nullptr) heap_caps_free(dma_strip_);
        if (frame_done_ != nullptr) vSemaphoreDelete(frame_done_);
        if (render_mutex_ != nullptr) vSemaphoreDelete(render_mutex_);
        if (render_stopped_ != nullptr) vSemaphoreDelete(render_stopped_);
        framebuffer_ = nullptr;
        dma_strip_ = nullptr;
        frame_done_ = nullptr;
        render_mutex_ = nullptr;
        render_stopped_ = nullptr;
    }
}

SpiDisplay::~SpiDisplay() {
    running_.store(false);
    if (render_task_ != nullptr && render_stopped_ != nullptr) {
        // The task exits only after any queued SPI DMA transfer has completed.
        xSemaphoreTake(render_stopped_, portMAX_DELAY);
        render_task_ = nullptr;
    }

    // The SPI IO driver permits replacing a registered callback, including
    // clearing it. Do this only after the renderer has stopped using the IO.
    if (callback_registered_ && io_ != nullptr) {
        esp_lcd_panel_io_callbacks_t callbacks = {};
        esp_lcd_panel_io_register_event_callbacks(io_, &callbacks, nullptr);
        callback_registered_ = false;
    }

    if (framebuffer_ != nullptr) heap_caps_free(framebuffer_);
    if (dma_strip_ != nullptr) heap_caps_free(dma_strip_);
    if (frame_done_ != nullptr) vSemaphoreDelete(frame_done_);
    if (render_mutex_ != nullptr) vSemaphoreDelete(render_mutex_);
    if (render_stopped_ != nullptr) vSemaphoreDelete(render_stopped_);
}

bool SpiDisplay::OnColorTransferDone(esp_lcd_panel_io_handle_t,
                                     esp_lcd_panel_io_event_data_t*, void* user_ctx) {
    auto* self = static_cast<SpiDisplay*>(user_ctx);
    if (self == nullptr || self->frame_done_ == nullptr) return false;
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
    if (framebuffer_ == nullptr || dma_strip_ == nullptr || frame_done_ == nullptr ||
        render_mutex_ == nullptr || render_stopped_ == nullptr || running_.load() ||
        render_task_ != nullptr || io_ == nullptr || panel_ == nullptr) {
        return;
    }

    esp_lcd_panel_io_callbacks_t callbacks = {};
    callbacks.on_color_trans_done = OnColorTransferDone;
    const esp_err_t callback_err = esp_lcd_panel_io_register_event_callbacks(io_, &callbacks, this);
    if (callback_err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to register SPI completion callback: %s", esp_err_to_name(callback_err));
        return;
    }
    callback_registered_ = true;

    running_.store(true);
    const BaseType_t created = xTaskCreatePinnedToCore(
        RenderTask, "nostromo_halo", 4096, this, 3, &render_task_, 1);
    if (created != pdPASS) {
        running_.store(false);
        esp_lcd_panel_io_callbacks_t empty_callbacks = {};
        esp_lcd_panel_io_register_event_callbacks(io_, &empty_callbacks, nullptr);
        callback_registered_ = false;
        render_task_ = nullptr;
        ESP_LOGE(TAG, "Failed to create renderer task");
        return;
    }
    ESP_LOGI(TAG, "Direct GC9A01 renderer started (RGB565 + SPI DMA)");
}

void SpiDisplay::SetChatMessage(const char* role, const char* content) {
    (void)content;
    if (role == nullptr) return;
    if (std::strcmp(role, "user") == 0) processing_.store(true);
    else if (std::strcmp(role, "assistant") == 0 || std::strcmp(role, "system") == 0) processing_.store(false);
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
    const char* mode = "READY";
    float activity = 0.18f;
    float spin_rate = 22.0f;
    if (state == kDeviceStateListening) {
        accent = RED; mode = "LISTENING"; activity = 0.88f; spin_rate = 68.0f;
    } else if (state == kDeviceStateSpeaking || state == kDeviceStateNotifying) {
        accent = BLUE; mode = "TRANSMITTING"; activity = 0.95f; spin_rate = 46.0f;
    } else if (processing_.load()) {
        accent = GREEN; mode = "PROCESSING"; activity = 0.72f; spin_rate = 34.0f;
    } else if (state == kDeviceStateFatalError) {
        accent = RGB565(255, 150, 25); mode = "FAULT"; activity = 1.0f; spin_rate = 82.0f;
    }

    const float t = static_cast<float>(esp_timer_get_time()) / 1000000.0f;
    const float breathe = 0.5f + 0.5f * std::sin(t * 0.82f);
    const float phase = std::fmod(t * spin_rate, 360.0f);
    const int cx = width_ / 2;
    const int cy = height_ / 2;

    // Deep reactor shell: restrained concentric traces keep the black screen clean.
    canvas.DrawCircle(cx, cy, 117, Dim(accent, 0.045f + breathe * 0.018f), 1);
    canvas.DrawCircle(cx, cy, 113, Dim(accent, 0.085f + breathe * 0.025f), 1);
    canvas.DrawCircle(cx, cy, 107, Dim(accent, 0.035f), 1);

    // Sixty precision marks form a calibrated outer instrument bezel.
    for (int i = 0; i < 60; ++i) {
        const float a = (-90.0f + i * 6.0f) * 0.0174532925f;
        const bool major = (i % 5) == 0;
        const int r1 = major ? 109 : 112;
        const int r2 = major ? 117 : 115;
        const int x1 = cx + static_cast<int>(std::cos(a) * r1);
        const int y1 = cy + static_cast<int>(std::sin(a) * r1);
        const int x2 = cx + static_cast<int>(std::cos(a) * r2);
        const int y2 = cy + static_cast<int>(std::sin(a) * r2);
        const float shimmer = 0.10f + 0.12f * (0.5f + 0.5f * std::sin(t * 1.6f + i * 0.7f));
        canvas.DrawLine(x1, y1, x2, y2, Dim(accent, major ? shimmer + 0.12f : shimmer));
    }

    // Three independently moving reactor blades. Their soft underlayers create
    // a glow impression without a framebuffer blur or extra memory.
    const float blade[][2] = {{-214.0f, -126.0f}, {-34.0f, 42.0f}, {104.0f, 184.0f}};
    for (const auto& arc : blade) {
        const float a0 = arc[0] + phase;
        const float a1 = arc[1] + phase;
        DrawArc(canvas, cx, cy, 97, a0, a1, Dim(accent, 0.035f + breathe * 0.018f), 13);
        DrawArc(canvas, cx, cy, 97, a0, a1, Dim(accent, 0.11f + breathe * 0.035f), 8);
        DrawArc(canvas, cx, cy, 97, a0, a1, Dim(accent, 0.34f + breathe * 0.10f), 4);
        DrawArc(canvas, cx, cy, 97, a0, a1, Dim(accent, 0.78f + breathe * 0.12f), 1);
    }

    // Counter-rotating inner tracks add depth and make the ring feel mechanical.
    const float inner_phase = -phase * 0.42f;
    DrawArc(canvas, cx, cy, 87, -205.0f + inner_phase, -116.0f + inner_phase,
            Dim(accent, 0.22f + breathe * 0.06f), 1);
    DrawArc(canvas, cx, cy, 87, -22.0f + inner_phase, 54.0f + inner_phase,
            Dim(accent, 0.18f + breathe * 0.05f), 1);
    DrawArc(canvas, cx, cy, 87, 112.0f + inner_phase, 166.0f + inner_phase,
            Dim(accent, 0.20f + breathe * 0.05f), 1);

    // Three energy packets travel around the reactor with short tapered tails.
    for (int packet_index = 0; packet_index < 3; ++packet_index) {
        const float packet_angle = (phase + packet_index * 120.0f) * 0.0174532925f;
        const float direction = packet_index == 1 ? -1.0f : 1.0f;
        for (int k = 4; k >= 0; --k) {
            const float a = packet_angle - direction * k * 2.8f * 0.0174532925f;
            const int x = cx + static_cast<int>(std::cos(a) * 97);
            const int y = cy + static_cast<int>(std::sin(a) * 97);
            canvas.DrawCircle(x, y, 1 + (4 - k), Dim(accent, 0.08f + (4 - k) * 0.13f), 1);
        }
        const int px = cx + static_cast<int>(std::cos(packet_angle) * 97);
        const int py = cy + static_cast<int>(std::sin(packet_angle) * 97);
        canvas.DrawCircle(px, py, 5, Dim(accent, 0.38f), 1);
        canvas.DrawCircle(px, py, 2, WHITE, 1);
    }

    // Radial energy fins pulse at the perimeter of the inner chamber.
    for (int i = 0; i < 12; ++i) {
        const float a = (phase * 0.18f + i * 30.0f) * 0.0174532925f;
        const float pulse = 0.5f + 0.5f * std::sin(t * 2.2f - i * 0.9f);
        const int r1 = 77;
        const int r2 = 81 + static_cast<int>(pulse * 5.0f);
        const int x1 = cx + static_cast<int>(std::cos(a) * r1);
        const int y1 = cy + static_cast<int>(std::sin(a) * r1);
        const int x2 = cx + static_cast<int>(std::cos(a) * r2);
        const int y2 = cy + static_cast<int>(std::sin(a) * r2);
        canvas.DrawLine(x1, y1, x2, y2, Dim(accent, 0.18f + pulse * 0.34f));
    }

    // Central instrument chamber.
    canvas.DrawCircle(cx, cy, 73, Dim(accent, 0.12f + breathe * 0.025f), 1);
    canvas.DrawCircle(cx, cy, 69, Dim(accent, 0.065f), 1);

    std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_r(&now, &local);
    char clock[6];
    char date[40];
    std::snprintf(clock, sizeof(clock), "%02d:%02d", local.tm_hour, local.tm_min);
    std::snprintf(date, sizeof(date), "%02d.%02d.%04d",
                  local.tm_mday, local.tm_mon + 1, local.tm_year + 1900);

    DrawText(date, (width_ - static_cast<int>(std::strlen(date)) * 6) / 2, 83, 1, Dim(WHITE, 0.50f));
    DrawText(clock, (width_ - static_cast<int>(std::strlen(clock)) * 24) / 2, 101, 4, WHITE);
    const int mode_width = static_cast<int>(std::strlen(mode)) * 6;
    DrawText(mode, (width_ - mode_width) / 2, 139, 1, Dim(accent, 0.98f));
    canvas.FillRect({static_cast<int16_t>(cx - 20), 153, static_cast<int16_t>(cx + 20), 153},
                    Dim(accent, 0.48f + breathe * 0.12f));

    // Audio signature remains a lightweight state-reactive placeholder for now.
    // The real microphone/speaker PCM feed is a separate next-stage integration.
    const int baseline = 190;
    const int points = 45;
    const float signal_gain = 2.0f + activity * (state == kDeviceStateListening ? 11.0f : 7.0f);
    int last_x = 28;
    int last_y = baseline;
    for (int i = 1; i < points; ++i) {
        const float u = (i - (points - 1) * 0.5f) / ((points - 1) * 0.5f);
        const float envelope = 0.12f + 0.88f * std::exp(-u * u * 4.2f);
        const float carrier = std::sin(i * 0.39f - t * (1.1f + activity * 2.8f));
        const float detail = 0.24f * std::sin(i * 0.91f + t * 1.7f);
        const int x = 28 + i * 4;
        const int y = baseline + static_cast<int>((carrier + detail) * signal_gain * envelope);
        canvas.DrawLine(last_x, last_y, x, y, Dim(accent, 0.76f));
        last_x = x;
        last_y = y;
    }
    canvas.FillRect({28, baseline, 34, baseline}, Dim(accent, 0.72f));
    canvas.FillRect({206, baseline, 212, baseline}, Dim(accent, 0.72f));
    (void)frame;
}
void SpiDisplay::FlushFrame() {
    if (framebuffer_ == nullptr || dma_strip_ == nullptr || frame_done_ == nullptr) return;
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

        const esp_err_t draw_err = esp_lcd_panel_draw_bitmap(panel_, 0, y, width_, y + rows, dma_strip_);
        if (draw_err != ESP_OK) {
            ESP_LOGE(TAG, "GC9A01 DMA submit failed at row %d: %s", y, esp_err_to_name(draw_err));
            break;
        }

        // The DMA buffer cannot be reused or freed until the driver callback
        // confirms completion. Keep waiting after a diagnostic timeout.
        if (xSemaphoreTake(frame_done_, pdMS_TO_TICKS(100)) != pdTRUE) {
            ESP_LOGW(TAG, "GC9A01 DMA callback delayed at row %d; waiting for safe completion", y);
            while (xSemaphoreTake(frame_done_, pdMS_TO_TICKS(1000)) != pdTRUE) {
                ESP_LOGW(TAG, "Still waiting for GC9A01 DMA completion at row %d", y);
            }
        }
        if (!running_.load()) break;
    }
}

void SpiDisplay::RenderTask(void* arg) {
    auto* self = static_cast<SpiDisplay*>(arg);
    uint32_t frame = 0;
    while (self->running_.load()) {
        if (self->Lock(20)) {
            self->DrawFrame(frame++);
            self->FlushFrame();
            self->Unlock();
        }
        if (self->running_.load()) vTaskDelay(pdMS_TO_TICKS(50));
    }
    xSemaphoreGive(self->render_stopped_);
    vTaskDelete(nullptr);
}

} // namespace nostromo::halo
