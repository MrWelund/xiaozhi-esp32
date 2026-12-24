#include "wifi_board.h"
#include "codecs/no_audio_codec.h"
#include "display/lcd_display.h"
#include "application.h"
#include "button.h"
#include "config.h"
#include "device_state.h"

#include <esp_log.h>
#include <driver/spi_common.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_panel_vendor.h>
#include <esp_lcd_gc9a01.h>
#include <lvgl.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <ctime>
#include <cstdio>

#define TAG "NOSTROMO"

// The UI is deliberately isolated from the audio path. It uses the existing
// SpiLcdDisplay/LVGL port and only reads the application state.
class NostromoAuraDisplay : public SpiLcdDisplay {
private:
    lv_obj_t* aura_[7] = {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
    lv_obj_t* clock_label_ = nullptr;
    lv_obj_t* date_label_ = nullptr;
    lv_obj_t* processing_glow_[13] = {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
    lv_obj_t* processing_wave_[13] = {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
    lv_timer_t* animation_timer_ = nullptr;
    lv_timer_t* clock_timer_ = nullptr;

    float color_r_ = 20.0f;
    float color_g_ = 210.0f;
    float color_b_ = 175.0f;
    float target_r_ = 20.0f;
    float target_g_ = 210.0f;
    float target_b_ = 175.0f;
    uint32_t clock_minute_ = UINT32_MAX;
    std::atomic<bool> waiting_for_reply_{false};

    void SetTargetColor() {
        const auto state = Application::GetInstance().GetDeviceState();

        // Listening is intentionally the highest-priority visual state.
        if (state == kDeviceStateListening) {
            target_r_ = 245; target_g_ = 45; target_b_ = 65;        // red listening
        } else if (waiting_for_reply_.load() && state == kDeviceStateListening) {
            target_r_ = 65; target_g_ = 125; target_b_ = 255;       // electric blue: waiting for reply
        } else if (state == kDeviceStateSpeaking || state == kDeviceStateNotifying) {
            target_r_ = 45; target_g_ = 165; target_b_ = 255;       // blue
        } else if (state == kDeviceStateConnecting ||
                   state == kDeviceStateActivating ||
                   state == kDeviceStateStarting) {
            target_r_ = 245; target_g_ = 55; target_b_ = 45;        // thinking / connecting
        } else if (state == kDeviceStateFatalError) {
            target_r_ = 255; target_g_ = 185; target_b_ = 35;       // warning
        } else if (state == kDeviceStateWifiConfiguring ||
                   state == kDeviceStateAudioTesting) {
            target_r_ = 190; target_g_ = 115; target_b_ = 255;      // setup
        } else {
            target_r_ = 20; target_g_ = 210; target_b_ = 175;        // cyan idle
        }
    }

    static void AnimationTick(lv_timer_t* timer) {
        auto* self = static_cast<NostromoAuraDisplay*>(lv_timer_get_user_data(timer));
        self->RenderAura();
    }

    void RenderAura() {
        SetTargetColor();

        // Smooth exponential easing keeps transitions continuous without blocking
        // the audio or application tasks. At 30 FPS this is roughly a 1.1 s fade.
        constexpr float blend = 0.030f;
        color_r_ += (target_r_ - color_r_) * blend;
        color_g_ += (target_g_ - color_g_) * blend;
        color_b_ += (target_b_ - color_b_) * blend;

        const auto state = Application::GetInstance().GetDeviceState();
        const bool listening = state == kDeviceStateListening;
        const bool voice = listening && Application::GetInstance().IsVoiceDetected();
        // This firmware has no separate "thinking" state. Connecting is the
        // explicit wait while the audio channel is being opened, so the central
        // waveform is shown only for that real, observable state.
        if (state == kDeviceStateIdle || state == kDeviceStateFatalError || state == kDeviceStateSpeaking) {
            waiting_for_reply_.store(false);
        }
        const bool connecting = state == kDeviceStateConnecting;
        const bool thinking = waiting_for_reply_.load() && state == kDeviceStateListening;
        const float t = static_cast<float>(esp_timer_get_time()) / 1000000.0f;
        const float speed = voice ? 2.35f : 0.72f;
        const float amplitude = voice ? 1.0f : 0.48f;
        const lv_color_t ring_color = lv_color_make(
            static_cast<uint8_t>(color_r_),
            static_cast<uint8_t>(color_g_),
            static_cast<uint8_t>(color_b_));

        if (clock_label_ != nullptr) {
            if (connecting) lv_obj_add_flag(clock_label_, LV_OBJ_FLAG_HIDDEN);
            else lv_obj_clear_flag(clock_label_, LV_OBJ_FLAG_HIDDEN);
        }
        for (int i = 0; i < 13; ++i) {
            if (processing_wave_[i] == nullptr || processing_glow_[i] == nullptr) continue;
            if (!thinking && !connecting) {
                lv_obj_add_flag(processing_wave_[i], LV_OBJ_FLAG_HIDDEN);
                lv_obj_add_flag(processing_glow_[i], LV_OBJ_FLAG_HIDDEN);
                continue;
            }
            lv_obj_clear_flag(processing_glow_[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_clear_flag(processing_wave_[i], LV_OBJ_FLAG_HIDDEN);
            const float position = static_cast<float>(i) - 6.0f;
            const float envelope = 0.35f + 0.65f *
                (1.0f - std::fabs(position) / 5.0f);
            const float wave = 0.5f + 0.5f *
                std::sin(t * (thinking ? 4.1f : 5.0f) - position * 0.62f);
            const float shimmer = 0.5f + 0.5f * std::sin(t * 2.2f + position * 0.9f);
            const int height = 5 + static_cast<int>(wave * (thinking ? 29.0f : 23.0f) * envelope);
            const int x = (DISPLAY_WIDTH - 13 * 8) / 2 + i * 8;
            const lv_color_t wave_color = thinking ? lv_color_make(75, 165, 255) : ring_color;
            lv_obj_set_size(processing_glow_[i], 12, height + 8);
            lv_obj_set_pos(processing_glow_[i], x - 4, (DISPLAY_HEIGHT - height) / 2 - 14);
            lv_obj_set_style_bg_color(processing_glow_[i], wave_color, 0);
            lv_obj_set_style_bg_opa(processing_glow_[i], static_cast<lv_opa_t>((thinking ? 42.0f : 28.0f) + shimmer * 18.0f), 0);
            lv_obj_set_size(processing_wave_[i], 3, height);
            lv_obj_set_pos(processing_wave_[i], x + 1, (DISPLAY_HEIGHT - height) / 2 - 10);
            lv_obj_set_style_bg_color(processing_wave_[i], lv_color_make(190, 225, 255), 0);
            lv_obj_set_style_bg_opa(processing_wave_[i], LV_OPA_COVER, 0);
        }

        // Keep ring geometry fixed: changing object positions/sizes in whole pixels
        // caused visible stepping. Animate only LVGL zoom and opacity instead.
        for (int i = 0; i < 7; ++i) {
            if (aura_[i] == nullptr) continue;

            const float phase = t * speed - static_cast<float>(i) * 0.62f;
            const float wave = 0.5f + 0.5f * std::sin(phase);
            const float slow_wave = 0.5f + 0.5f * std::sin(phase * 0.53f + 0.8f);

            const int base_opacity[7] = {92, 76, 60, 46, 34, 24, 16};
            const float opacity_wave = (voice ? 64.0f : 30.0f) * amplitude;
            const int opacity = static_cast<int>(
                base_opacity[i] + wave * opacity_wave + slow_wave * 9.0f);
            const int zoom = 256 + static_cast<int>(
                (wave - 0.5f) * (voice ? 10.0f : 5.0f));

            lv_obj_set_style_transform_zoom(aura_[i], zoom, 0);
            lv_obj_set_style_border_color(aura_[i], ring_color, 0);
            lv_obj_set_style_border_opa(
                aura_[i], static_cast<lv_opa_t>(std::clamp(opacity, 0, 190)), 0);
        }
    }

    static void ClockTick(lv_timer_t* timer) {
        auto* self = static_cast<NostromoAuraDisplay*>(lv_timer_get_user_data(timer));
        self->UpdateClock();
    }

    void UpdateClock() {
        std::time_t now = std::time(nullptr);
        std::tm local{};
        localtime_r(&now, &local);

        char time_text[8];
        char date_text[40];
        std::snprintf(time_text, sizeof(time_text), "%02d:%02d", local.tm_hour, local.tm_min);
        std::snprintf(date_text, sizeof(date_text), "%02u.%02u.%04u",
                      static_cast<unsigned>(local.tm_mday),
                      static_cast<unsigned>(local.tm_mon + 1),
                      static_cast<unsigned>(local.tm_year + 1900));

        const uint32_t minute_key = static_cast<uint32_t>(local.tm_yday * 24 + local.tm_hour) * 60u
                                  + static_cast<uint32_t>(local.tm_min);
        if (minute_key != clock_minute_) {
            if (clock_label_ != nullptr) lv_label_set_text(clock_label_, time_text);
            if (date_label_ != nullptr) lv_label_set_text(date_label_, date_text);
            clock_minute_ = minute_key;
        }
    }

public:
    NostromoAuraDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel,
                        int width, int height, int offset_x, int offset_y,
                        bool mirror_x, bool mirror_y, bool swap_xy)
        : SpiLcdDisplay(panel_io, panel, width, height, offset_x, offset_y,
                        mirror_x, mirror_y, swap_xy) {}

    ~NostromoAuraDisplay() override {
        if (animation_timer_ != nullptr) lv_timer_del(animation_timer_);
        if (clock_timer_ != nullptr) lv_timer_del(clock_timer_);
    }

    // Nostromo uses a dedicated clock/ring face; do not render Xiaozhi chat subtitles.
    void SetChatMessage(const char* role, const char* content) override {
        (void)content;
        if (role == nullptr) return;
        if (std::strcmp(role, "user") == 0) waiting_for_reply_.store(true);
        else if (std::strcmp(role, "assistant") == 0 || std::strcmp(role, "system") == 0) waiting_for_reply_.store(false);
    }

    // The custom Nostromo face has no text UI. Keep status and notification
    // callbacks from the stock application from drawing over the ring/clock.
    // This affects display output only; voice, networking and state handling
    // continue to run normally.
    void SetStatus(const char* status) override {
        (void)status;
    }

    void ShowNotification(const char* notification, int duration_ms = 3000) override {
        (void)notification;
        (void)duration_ms;
    }

    void ShowNotification(const std::string& notification, int duration_ms = 3000) override {
        (void)notification;
        (void)duration_ms;
    }

    void SetupUI() override {
        SpiLcdDisplay::SetupUI();
        DisplayLockGuard lock(this);
        if (!lock) return;

        auto* screen = lv_screen_active();
        lv_obj_set_style_bg_color(screen, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);

        // Replace the stock chat layout with a dedicated, minimal round-screen face.
        SetHideSubtitle(true);  // Keep Xiaozhi voice/chat text off the custom clock face.
        if (container_) lv_obj_add_flag(container_, LV_OBJ_FLAG_HIDDEN);
        if (top_bar_) lv_obj_add_flag(top_bar_, LV_OBJ_FLAG_HIDDEN);
        if (status_bar_) lv_obj_add_flag(status_bar_, LV_OBJ_FLAG_HIDDEN);
        if (bottom_bar_) lv_obj_add_flag(bottom_bar_, LV_OBJ_FLAG_HIDDEN);
        if (emoji_image_) lv_obj_add_flag(emoji_image_, LV_OBJ_FLAG_HIDDEN);
        if (emoji_label_) lv_obj_add_flag(emoji_label_, LV_OBJ_FLAG_HIDDEN);
        if (low_battery_popup_) lv_obj_add_flag(low_battery_popup_, LV_OBJ_FLAG_HIDDEN);

        for (int i = 0; i < 7; ++i) {
            aura_[i] = lv_obj_create(screen);
            const int size = 230 - i * 13;
            lv_obj_set_size(aura_[i], size, size);
            lv_obj_center(aura_[i]);
            lv_obj_set_style_radius(aura_[i], LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_opa(aura_[i], LV_OPA_TRANSP, 0);
            lv_obj_set_style_border_width(aura_[i], i == 0 ? 3 : (i == 1 ? 2 : 1), 0);
            lv_obj_set_style_border_color(aura_[i], lv_color_make(20, 210, 175), 0);
            lv_obj_set_style_border_opa(aura_[i], i == 0 ? 105 : (i == 1 ? 82 : 50), 0);
            lv_obj_set_style_pad_all(aura_[i], 0, 0);
            lv_obj_clear_flag(aura_[i], LV_OBJ_FLAG_SCROLLABLE);
        }

        // Nine slim bars form a broken, breathing waveform while the
        // audio channel is connecting. They are hidden in every other state.
        for (int i = 0; i < 13; ++i) {
            processing_glow_[i] = lv_obj_create(screen);
            lv_obj_set_size(processing_glow_[i], 12, 16);
            lv_obj_set_style_radius(processing_glow_[i], LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_color(processing_glow_[i], lv_color_make(65, 145, 255), 0);
            lv_obj_set_style_bg_opa(processing_glow_[i], 34, 0);
            lv_obj_set_style_border_width(processing_glow_[i], 0, 0);
            lv_obj_clear_flag(processing_glow_[i], LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_add_flag(processing_glow_[i], LV_OBJ_FLAG_HIDDEN);

            processing_wave_[i] = lv_obj_create(screen);
            lv_obj_set_size(processing_wave_[i], 4, 8);
            lv_obj_set_style_radius(processing_wave_[i], LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_color(processing_wave_[i], lv_color_make(245, 55, 45), 0);
            lv_obj_set_style_bg_opa(processing_wave_[i], LV_OPA_COVER, 0);
            lv_obj_set_style_border_width(processing_wave_[i], 0, 0);
            lv_obj_clear_flag(processing_wave_[i], LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_add_flag(processing_wave_[i], LV_OBJ_FLAG_HIDDEN);
        }

        clock_label_ = lv_label_create(screen);
        lv_obj_set_style_text_color(clock_label_, lv_color_white(), 0);
        lv_obj_set_style_text_font(clock_label_, LV_FONT_DEFAULT, 0);
        lv_obj_set_style_transform_zoom(clock_label_, 512, 0);
        lv_obj_align(clock_label_, LV_ALIGN_CENTER, 0, -10);
        lv_label_set_text(clock_label_, "--:--");

        date_label_ = lv_label_create(screen);
        lv_obj_set_style_text_color(date_label_, lv_color_make(115, 145, 135), 0);
        lv_obj_set_style_text_font(date_label_, LV_FONT_DEFAULT, 0);
        lv_obj_set_style_transform_zoom(date_label_, 384, 0);
        lv_obj_align(date_label_, LV_ALIGN_CENTER, 0, 30);
        lv_label_set_text(date_label_, "");

        UpdateClock();
        RenderAura();
        animation_timer_ = lv_timer_create(AnimationTick, 33, this);
        clock_timer_ = lv_timer_create(ClockTick, 1000, this);
        ESP_LOGI(TAG, "Liquid Aura UI initialized");
    }
};

class NostromoBoard : public WifiBoard {
private:
    Button boot_button_;
    esp_lcd_panel_io_handle_t panel_io_ = nullptr;
    esp_lcd_panel_handle_t panel_ = nullptr;
    Display* display_ = nullptr;

    void InitializeSpi() {
        spi_bus_config_t bus_config = {};
        bus_config.mosi_io_num = DISPLAY_SPI_MOSI_PIN;
        bus_config.miso_io_num = GPIO_NUM_NC;
        bus_config.sclk_io_num = DISPLAY_SPI_SCK_PIN;
        bus_config.quadwp_io_num = GPIO_NUM_NC;
        bus_config.quadhd_io_num = GPIO_NUM_NC;
        bus_config.max_transfer_sz = DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t);
        ESP_ERROR_CHECK(spi_bus_initialize(SPI3_HOST, &bus_config, SPI_DMA_CH_AUTO));
    }

    void InitializeDisplay() {
        esp_lcd_panel_io_spi_config_t io_config = {};
        io_config.cs_gpio_num = DISPLAY_SPI_CS_PIN;
        io_config.dc_gpio_num = DISPLAY_DC_PIN;
        io_config.spi_mode = 0;
        io_config.pclk_hz = 40 * 1000 * 1000;
        io_config.trans_queue_depth = 10;
        io_config.lcd_cmd_bits = 8;
        io_config.lcd_param_bits = 8;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI3_HOST, &io_config, &panel_io_));

        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = DISPLAY_RST_PIN;
        panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
        panel_config.bits_per_pixel = 16;
        ESP_ERROR_CHECK(esp_lcd_new_panel_gc9a01(panel_io_, &panel_config, &panel_));

        ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_));
        ESP_ERROR_CHECK(esp_lcd_panel_init(panel_));
        ESP_ERROR_CHECK(esp_lcd_panel_invert_color(panel_, true));
        ESP_ERROR_CHECK(esp_lcd_panel_mirror(panel_, true, false));
        ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(panel_, false));
        ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_, true));

        display_ = new NostromoAuraDisplay(panel_io_, panel_,
            DISPLAY_WIDTH, DISPLAY_HEIGHT,
            DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y,
            true, false, false);

        ESP_LOGI(TAG, "GC9A01 display initialized");
    }

    void InitializeButtons() {
        boot_button_.OnClick([this]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting) {
                EnterWifiConfigMode();
                return;
            }
            app.ToggleChatState();
        });
    }

public:
    NostromoBoard() : boot_button_(BOOT_BUTTON_GPIO) {
        ESP_LOGI(TAG, "Initializing NOSTROMO");
        InitializeSpi();
        InitializeDisplay();
        InitializeButtons();
    }

    virtual AudioCodec* GetAudioCodec() override {
        static NoAudioCodecSimplex audio_codec(
            AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_SPK_GPIO_BCLK, AUDIO_I2S_SPK_GPIO_LRCK,
            AUDIO_I2S_SPK_GPIO_DOUT,
            AUDIO_I2S_MIC_GPIO_SCK, AUDIO_I2S_MIC_GPIO_WS,
            AUDIO_I2S_MIC_GPIO_DIN);
        return &audio_codec;
    }

    virtual Display* GetDisplay() override {
        return display_;
    }
};

DECLARE_BOARD(NostromoBoard);
