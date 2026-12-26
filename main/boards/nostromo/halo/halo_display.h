#pragma once

#include "display.h"
#include "halo_canvas.h"

#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <atomic>

namespace nostromo::halo {

class SpiDisplay final : public Display {
public:
    SpiDisplay(esp_lcd_panel_io_handle_t io, esp_lcd_panel_handle_t panel,
               int width, int height, bool mirror_x, bool mirror_y, bool swap_xy);
    ~SpiDisplay() override;

    void SetupUI() override;
    void SetChatMessage(const char* role, const char* content) override;
    void SetStatus(const char* status) override;
    void ShowNotification(const char* notification, int duration_ms = 3000) override;
    void ShowNotification(const std::string& notification, int duration_ms = 3000) override;

private:
    esp_lcd_panel_io_handle_t io_;
    esp_lcd_panel_handle_t panel_;
    uint16_t* framebuffer_ = nullptr;
    uint16_t* dma_strip_ = nullptr;
    static constexpr int DMA_STRIP_ROWS = 10;
    SemaphoreHandle_t frame_done_ = nullptr;
    SemaphoreHandle_t render_mutex_ = nullptr;
    SemaphoreHandle_t render_stopped_ = nullptr;
    TaskHandle_t render_task_ = nullptr;
    bool mirror_x_;
    bool mirror_y_;
    bool swap_xy_;
    std::atomic<bool> running_{false};
    bool callback_registered_ = false;
    std::atomic<bool> processing_{false};

    static bool OnColorTransferDone(esp_lcd_panel_io_handle_t,
                                    esp_lcd_panel_io_event_data_t*, void* user_ctx);
    static void RenderTask(void* arg);
    void DrawFrame(uint32_t frame);
    void DrawText(const char* text, int x, int y, int scale, uint16_t color);
    void FlushFrame();
    bool Lock(int timeout_ms = 0) override;
    void Unlock() override;
};

} // namespace nostromo::halo
