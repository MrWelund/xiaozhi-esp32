#include "orb_display.h"

#include <esp_log.h>
#include <cstring>

#define TAG "NOSTROMO_ORB"

namespace nostromo::orb {

OrbDisplay::OrbDisplay(esp_lcd_panel_io_handle_t io, esp_lcd_panel_handle_t panel)
    : io_(io), panel_(panel) {
    width_ = 240;
    height_ = 240;
}

OrbDisplay::~OrbDisplay() {
    const esp_err_t err = orb_renderer_stop(&handle_);
    if (err != ESP_OK) {
        // Контекст остаётся в модуле: orb_renderer_current().
        ESP_LOGE(TAG, "Renderer not released: %s", esp_err_to_name(err));
    }
}

void OrbDisplay::SetupUI() {
    Display::SetupUI();
    if (handle_ != nullptr) return;
    const esp_err_t err = orb_renderer_start(panel_, io_, &handle_);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Renderer start failed: %s", esp_err_to_name(err));
        return;
    }
    ESP_LOGI(TAG, "Orb renderer started");
}

void OrbDisplay::SetChatMessage(const char* role, const char* content) {
    (void)content;
    if (role == nullptr) return;
    if (std::strcmp(role, "user") == 0) {
        orb_renderer_set_processing(handle_, true);
    } else if (std::strcmp(role, "assistant") == 0 || std::strcmp(role, "system") == 0) {
        orb_renderer_set_processing(handle_, false);
    }
}

void OrbDisplay::SetStatus(const char* status) { (void)status; }

void OrbDisplay::ShowNotification(const char* notification, int duration_ms) {
    (void)notification;
    (void)duration_ms;
}

void OrbDisplay::ShowNotification(const std::string& notification, int duration_ms) {
    (void)notification;
    (void)duration_ms;
}

// Без запущенного рендерера защищать нечего.
bool OrbDisplay::Lock(int timeout_ms) {
    return handle_ == nullptr || orb_renderer_lock(handle_, timeout_ms);
}

void OrbDisplay::Unlock() { orb_renderer_unlock(handle_); }

}  // namespace nostromo::orb