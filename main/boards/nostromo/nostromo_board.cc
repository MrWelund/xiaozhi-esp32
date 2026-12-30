#include "wifi_board.h"
#include "codecs/no_audio_codec.h"
#include "application.h"
#include "device_state.h"
#include "button.h"
#include "config.h"
#include "orb/orb_display.h"
#include "orb/orb_level.h"
#ifdef CONFIG_NOSTROMO_NAV_BLE
#include "nav/nav_gate.h"
#endif

#include <esp_log.h>
#include <esp_timer.h>
#include <driver/spi_common.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_panel_vendor.h>
#include <esp_lcd_gc9a01.h>


#define TAG "NOSTROMO"

// Тот же кодек и те же пины; дополнительно измеряет громкость проходящего PCM.
class NostromoAudioCodec : public NoAudioCodecSimplex {
public:
    using NoAudioCodecSimplex::NoAudioCodecSimplex;

protected:
    int Read(int16_t* dest, int samples) override {
        const int got = NoAudioCodecSimplex::Read(dest, samples);
        nostromo::orb::MicMeter().Feed(dest, got, Now());
        return got;
    }

    int Write(const int16_t* data, int samples) override {
        // PCM до регулятора громкости и до I2S.
        nostromo::orb::SpeakerMeter().Feed(data, samples, Now());
        return NoAudioCodecSimplex::Write(data, samples);
    }

private:
    static uint32_t Now() { return static_cast<uint32_t>(esp_timer_get_time() / 1000); }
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

        static_assert(DISPLAY_WIDTH == 240 && DISPLAY_HEIGHT == 240,
                      "Orb Renderer requires a 240x240 GC9A01 panel");
        display_ = new nostromo::orb::OrbDisplay(panel_io_, panel_);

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
#ifdef CONFIG_NOSTROMO_NAV_BLE
        const esp_err_t nav_err = nostromo::nav::StartBleWhenSafe();
        if (nav_err != ESP_OK) {
            ESP_LOGE(TAG, "Navigation BLE gate not started: %s", esp_err_to_name(nav_err));
        }
#endif
    }

    virtual AudioCodec* GetAudioCodec() override {
        static NostromoAudioCodec audio_codec(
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
