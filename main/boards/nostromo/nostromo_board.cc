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
    static constexpr uint32_t WAVE_POINT_COUNT = 37;
    lv_obj_t* wave_lines_[3] = {nullptr, nullptr, nullptr};
    lv_point_precise_t wave_points_[3][WAVE_POINT_COUNT] = {};
    float last_tick_seconds_ = 0.0f;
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

        // A user message marks the processing interval. Listening is red,
        // processing remains emerald, and the assistant response is blue.
        if (state == kDeviceStateListening) {
            target_r_ = 245; target_g_ = 42; target_b_ = 58;
        } else if (state == kDeviceStateSpeaking || state == kDeviceStateNotifying) {
            target_r_ = 42; target_g_ = 155; target_b_ = 255;
        } else if (state == kDeviceStateFatalError) {
            target_r_ = 255; target_g_ = 165; target_b_ = 35;
        } else if (state == kDeviceStateWifiConfiguring || state == kDeviceStateAudioTesting) {
            target_r_ = 75; target_g_ = 175; target_b_ = 190;
        } else {
            // Idle and the post-listening processing interval use the same emerald palette.
            target_r_ = 20; target_g_ = 225; target_b_ = 105;
        }
    }

    static void AnimationTick(lv_timer_t* timer) {
        auto* self = static_cast<NostromoAuraDisplay*>(lv_timer_get_user_data(timer));
        self->RenderAura();
    }

    void RenderAura() {
        SetTargetColor();

        const float t = static_cast<float>(esp_timer_get_time()) / 1000000.0f;
        const float dt = last_tick_seconds_ > 0.0f ? std::clamp(t - last_tick_seconds_, 0.0f, 0.1f) : 0.02f;
        last_tick_seconds_ = t;

        // Time-based exponential easing: transitions are independent of timer jitter.
        constexpr float transition_seconds = 0.72f;
        const float blend = 1.0f - std::exp(-dt / transition_seconds);
        color_r_ += (target_r_ - color_r_) * blend;
        color_g_ += (target_g_ - color_g_) * blend;
        color_b_ += (target_b_ - color_b_) * blend;

        const auto state = Application::GetInstance().GetDeviceState();
        const bool listening = state == kDeviceStateListening;
        const bool speaking = state == kDeviceStateSpeaking || state == kDeviceStateNotifying;
        const bool voice = listening && Application::GetInstance().IsVoiceDetected();
        const bool processing = waiting_for_reply_.load() && !listening && !speaking;

        if (speaking || state == kDeviceStateFatalError) {
            waiting_for_reply_.store(false);
        }

        const lv_color_t ring_color = lv_color_make(
            static_cast<uint8_t>(color_r_),
            static_cast<uint8_t>(color_g_),
            static_cast<uint8_t>(color_b_));

        // Calm, continuous motion: a slow orbiting shimmer, not a fast pulse.
        const float ring_phase = t * 0.34f;
        const int base_opacity[7] = {92, 72, 54, 40, 30, 22, 15};
        for (int i = 0; i < 7; ++i) {
            if (aura_[i] == nullptr) continue;
            const float phase = ring_phase - static_cast<float>(i) * 0.72f;
            const float shimmer = 0.5f + 0.5f * std::sin(phase);
            const float breathing = 0.5f + 0.5f * std::sin(t * 0.72f + i * 0.41f);
            const int opacity = base_opacity[i] + static_cast<int>(shimmer * 17.0f + breathing * 5.0f);
            lv_obj_set_style_border_color(aura_[i], ring_color, 0);
            lv_obj_set_style_border_opa(aura_[i], static_cast<lv_opa_t>(std::clamp(opacity, 0, 150)), 0);
        }

        // One continuous waveform in every mode. Its amplitude changes gently
        // with the state; the curve itself is redrawn at a steady 50 Hz cadence.
        float amplitude = 3.8f;
        float frequency = 0.095f;
        float phase_speed = 1.35f;
        if (listening) {
            amplitude = voice ? 13.0f : 7.0f;
            phase_speed = voice ? 2.15f : 1.45f;
        } else if (processing) {
            amplitude = 9.0f;
            phase_speed = 1.05f;
        } else if (speaking) {
            amplitude = 14.0f;
            phase_speed = 2.0f;
        }

        for (uint32_t i = 0; i < WAVE_POINT_COUNT; ++i) {
            const float x = 43.0f + static_cast<float>(i) * 4.25f;
            const float normalized = (static_cast<float>(i) - (WAVE_POINT_COUNT - 1) * 0.5f) /
                                     ((WAVE_POINT_COUNT - 1) * 0.5f);
            const float envelope = 0.16f + 0.84f * std::exp(-normalized * normalized * 3.0f);
            const float carrier = std::sin((x - 43.0f) * frequency - t * phase_speed);
            const float fine = 0.22f * std::sin((x - 43.0f) * 0.22f - t * phase_speed * 1.7f);
            const float y = 174.0f + (carrier + fine) * amplitude * envelope;
            wave_points_[0][i].x = static_cast<int32_t>(x);
            wave_points_[0][i].y = static_cast<int32_t>(y);
            wave_points_[1][i].x = static_cast<int32_t>(x);
            wave_points_[1][i].y = static_cast<int32_t>(y + 1.0f);
            wave_points_[2][i].x = static_cast<int32_t>(x);
            wave_points_[2][i].y = static_cast<int32_t>(y - 1.0f);
        }

        const lv_color_t glow_color = ring_color;
        for (int i = 0; i < 3; ++i) {
            if (wave_lines_[i] == nullptr) continue;
            lv_line_set_points(wave_lines_[i], wave_points_[i], WAVE_POINT_COUNT);
            lv_obj_set_style_line_color(wave_lines_[i], i == 1 ? lv_color_white() : glow_color, 0);
            lv_obj_set_style_line_opa(wave_lines_[i], i == 1 ? 185 : (i == 0 ? 105 : 55), 0);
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

        // Three overlaid LVGL lines create a continuous luminous waveform.
        // Points are updated in place; no per-frame object allocation occurs.
        for (int i = 0; i < 3; ++i) {
            wave_lines_[i] = lv_line_create(screen);
            lv_obj_set_style_line_width(wave_lines_[i], i == 1 ? 2 : 3, 0);
            lv_obj_set_style_line_rounded(wave_lines_[i], true, 0);
            lv_obj_set_style_line_color(wave_lines_[i], lv_color_make(20, 225, 105), 0);
            lv_obj_set_style_line_opa(wave_lines_[i], i == 1 ? 185 : (i == 0 ? 105 : 55), 0);
            lv_obj_clear_flag(wave_lines_[i], LV_OBJ_FLAG_CLICKABLE);
            lv_obj_clear_flag(wave_lines_[i], LV_OBJ_FLAG_SCROLLABLE);
        }

        clock_label_ = lv_label_create(screen);
        lv_obj_set_style_text_color(clock_label_, lv_color_white(), 0);
        lv_obj_set_style_text_font(clock_label_, LV_FONT_DEFAULT, 0);
        lv_obj_set_style_transform_zoom(clock_label_, 560, 0);
        lv_obj_align(clock_label_, LV_ALIGN_CENTER, 0, -4);
        lv_label_set_text(clock_label_, "--:--");

        date_label_ = lv_label_create(screen);
        lv_obj_set_style_text_color(date_label_, lv_color_make(125, 155, 145), 0);
        lv_obj_set_style_text_font(date_label_, LV_FONT_DEFAULT, 0);
        lv_obj_set_style_transform_zoom(date_label_, 350, 0);
        lv_obj_align(date_label_, LV_ALIGN_CENTER, 0, -52);
        lv_label_set_text(date_label_, "");

        UpdateClock();
        RenderAura();
        animation_timer_ = lv_timer_create(AnimationTick, 20, this);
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
