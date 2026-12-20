#include "wifi_board.h"
#include "codecs/no_audio_codec.h"
#include "display/lcd_display.h"
#include "application.h"
#include "button.h"
#include "config.h"

#include <esp_log.h>
#include <driver/spi_common.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_panel_vendor.h>
#include <esp_lcd_gc9a01.h>
#include <cmath>
#include <vector>

#define TAG "NOSTROMO_AUDIO_TEST"

class NostromoDiagnosticCodec : public NoAudioCodecSimplex {
public:
    NostromoDiagnosticCodec() :
        NoAudioCodecSimplex(AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_SPK_GPIO_BCLK, AUDIO_I2S_SPK_GPIO_LRCK,
            AUDIO_I2S_SPK_GPIO_DOUT,
            AUDIO_I2S_MIC_GPIO_SCK, AUDIO_I2S_MIC_GPIO_WS,
            AUDIO_I2S_MIC_GPIO_DIN) {}

    void Start() override {
        AudioCodec::Start();
        output_volume_ = 70;
        EnableOutput(true);

        // Bypass AudioCodec::OutputData/NoAudioCodec::Write completely.
        // Send signed 16-bit PCM left-aligned in 32-bit I2S words directly.
        constexpr int kRate = AUDIO_OUTPUT_SAMPLE_RATE;
        constexpr int kBlock = 240;
        constexpr int kTotalSamples = kRate;
        constexpr float kFrequency = 440.0f;
        constexpr float kAmplitude = 3000.0f;
        std::vector<int32_t> raw_i2s(kBlock);
        float phase = 0.0f;
        const float phase_step = 2.0f * 3.14159265358979323846f * kFrequency / kRate;
        size_t bytes_written = 0;

        ESP_LOGI(TAG, "Playing raw I2S 440 Hz tone (bypassing PCM volume scaling)");
        for (int offset = 0; offset < kTotalSamples; offset += kBlock) {
            for (int i = 0; i < kBlock; ++i) {
                const int16_t pcm = static_cast<int16_t>(kAmplitude * sinf(phase));
                raw_i2s[i] = static_cast<int32_t>(pcm) * 65536;
                phase += phase_step;
                if (phase >= 2.0f * 3.14159265358979323846f) {
                    phase -= 2.0f * 3.14159265358979323846f;
                }
            }
            bytes_written = 0;
            ESP_ERROR_CHECK(i2s_channel_write(tx_handle_, raw_i2s.data(),
                raw_i2s.size() * sizeof(int32_t), &bytes_written, portMAX_DELAY));
            if (bytes_written != raw_i2s.size() * sizeof(int32_t)) {
                ESP_LOGE(TAG, "Raw I2S short write: %u bytes", (unsigned)bytes_written);
            }
        }
        ESP_LOGI(TAG, "Raw I2S diagnostic tone finished");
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
        ESP_ERROR_CHECK(esp_lcd_panel_mirror(panel_, false, false));
        ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(panel_, false));
        ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_, true));

        display_ = new SpiLcdDisplay(panel_io_, panel_,
            DISPLAY_WIDTH, DISPLAY_HEIGHT,
            DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y,
            false, false, false);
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
        ESP_LOGI(TAG, "Initializing NOSTROMO AUDIO DIAGNOSTIC");
        InitializeSpi();
        InitializeDisplay();
        InitializeButtons();
    }

    virtual AudioCodec* GetAudioCodec() override {
        static NostromoDiagnosticCodec audio_codec;
        return &audio_codec;
    }

    virtual Display* GetDisplay() override { return display_; }
};

DECLARE_BOARD(NostromoBoard);
