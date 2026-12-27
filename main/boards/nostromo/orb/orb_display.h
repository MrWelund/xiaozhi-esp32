#pragma once

#include "display.h"
#include "orb_renderer.h"

#include <string>

namespace nostromo::orb {

class OrbDisplay final : public Display {
public:
    OrbDisplay(esp_lcd_panel_io_handle_t io, esp_lcd_panel_handle_t panel);
    ~OrbDisplay() override;

    void SetupUI() override;
    // Принудительный режим; setStateAuto() возвращает режим устройства.
    void setState(OrbState state) { orb_renderer_set_state(handle_, state); }
    void setStateAuto() { orb_renderer_set_auto(handle_); }
    void SetChatMessage(const char* role, const char* content) override;
    void SetStatus(const char* status) override;
    void ShowNotification(const char* notification, int duration_ms = 3000) override;
    void ShowNotification(const std::string& notification, int duration_ms = 3000) override;

private:
    esp_lcd_panel_io_handle_t io_;
    esp_lcd_panel_handle_t panel_;
    orb_renderer_handle_t handle_ = nullptr;

    bool Lock(int timeout_ms = 0) override;
    void Unlock() override;
};

}  // namespace nostromo::orb
