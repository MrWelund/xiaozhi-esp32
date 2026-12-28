#include "orb_renderer.h"

#include "application.h"
#include "device_state.h"
#include "orb_level.h"
#include "orb_ui.h"

#include <esp_attr.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <wifi_manager.h>

#include <fcntl.h>
#include <unistd.h>

#include <atomic>
#include <cinttypes>
#include <cmath>
#include <ctime>
#include <new>

#define TAG "NOSTROMO_ORB"

struct orb_renderer_t {
    esp_lcd_panel_handle_t panel = nullptr;
    esp_lcd_panel_io_handle_t io = nullptr;
    OrbUI* ui = nullptr;
    uint16_t* dma[2] = {nullptr, nullptr};  // пока одна полоса передаётся, готовится другая
    std::atomic<int> forced{-1};            // -1: режим берётся из устройства
    float level = 0.0f;                     // только задача рендера
    int64_t last_draw_us = 0;
    SemaphoreHandle_t frame_done = nullptr;
    SemaphoreHandle_t stopped = nullptr;
    SemaphoreHandle_t render_mutex = nullptr;
    TaskHandle_t task = nullptr;
    bool exit_seen = false;  // только под control mutex
    std::atomic<bool> running{false};
    std::atomic<bool> processing{false};
    std::atomic<bool> fault{false};
    std::atomic<bool> barrier_ok{false};
    std::atomic<float> fps{0.0f};
    std::atomic<uint32_t> stack_free{0};
};

namespace {

constexpr int STRIP_ROWS = 20;
constexpr size_t DMA_BYTES = OrbUI::W * STRIP_ROWS * sizeof(uint16_t);
constexpr uint32_t TASK_STACK = 6144;
constexpr UBaseType_t TASK_PRIORITY = 1;
constexpr uint32_t DMA_TIMEOUT_MS = 500;
constexpr int LCD_CMD_NOP = 0x00;
constexpr uint32_t FRAME_PERIOD_MS = 30;

// Отладка: 1 IDLE, 2 LISTENING, 3 THINKING, 4 SPEAKING, 0 — снова автоматически.
// Перед релизом поставить 0.
#define ORB_SERIAL_DEBUG 1

std::atomic<orb_renderer_t*> g_renderer{nullptr};

SemaphoreHandle_t ControlMutex() {
    static StaticSemaphore_t storage;
    static SemaphoreHandle_t mutex = xSemaphoreCreateMutexStatic(&storage);
    return mutex;
}

bool IsCurrent(orb_renderer_handle_t handle) {
    return handle != nullptr && handle == g_renderer.load();
}

bool IRAM_ATTR OnColorDone(esp_lcd_panel_io_handle_t, esp_lcd_panel_io_event_data_t*,
                           void* user_ctx) {
    auto* self = static_cast<orb_renderer_t*>(user_ctx);
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(self->frame_done, &woken);
    return woken == pdTRUE;
}

OrbState PickState(bool processing) {
    const auto state = Application::GetInstance().GetDeviceState();
    if (state == kDeviceStateFatalError) return ORB_FAULT;
    if (state == kDeviceStateListening) return processing ? ORB_THINK : ORB_LISTEN;
    if (state == kDeviceStateSpeaking || state == kDeviceStateNotifying) return ORB_SPEAK;
    if (processing || state == kDeviceStateStarting || state == kDeviceStateWifiConfiguring ||
        state == kDeviceStateConnecting || state == kDeviceStateActivating ||
        state == kDeviceStateUpgrading) {
        return ORB_THINK;
    }
    return ORB_IDLE;
}

void Draw(orb_renderer_t* self) {
    const int64_t now_us = esp_timer_get_time();  // та же шкала, что и millis()
    const uint32_t now_ms = static_cast<uint32_t>(now_us / 1000);
    const float t = static_cast<float>(now_us % 3600000000LL) / 1000000.0f;
    float dt = (now_us - self->last_draw_us) / 1000000.0f;
    self->last_draw_us = now_us;
    if (dt > 0.2f) dt = 0.2f;

    // Ответ начался или диалог закончен: "обработка" больше не нужна.
    const auto device = Application::GetInstance().GetDeviceState();
    if (device == kDeviceStateSpeaking || device == kDeviceStateIdle) {
        self->processing.store(false);
    }
    const int forced = self->forced.load();
    const OrbState state = forced >= 0 ? static_cast<OrbState>(forced)
                                       : PickState(self->processing.load());

    float input = 0.0f;
    if (state == ORB_LISTEN) input = nostromo::orb::MicMeter().Get(now_ms);
    if (state == ORB_SPEAK) input = nostromo::orb::SpeakerMeter().Get(now_ms);
    // Быстрый подъём, медленный спад.
    const float tau = input > self->level ? 0.04f : 0.3f;
    self->level += (input - self->level) * (1.0f - expf(-dt / tau));

    self->ui->render(state, t, self->level);
    self->ui->drawStatusIcons(WifiManager::GetInstance().IsConnected());

    // Системное время уже включает часовой пояс сервера (см. ota.cc).
    const time_t now = time(nullptr);
    struct tm local = {};
    localtime_r(&now, &local);
    if (local.tm_year > 100) {
        self->ui->drawClock(local.tm_hour, local.tm_min, local.tm_wday, local.tm_mday,
                            local.tm_mon + 1, fmodf(t, 1.0f) < 0.5f);
    }
}

#if ORB_SERIAL_DEBUG
void PollSerial(orb_renderer_t* self) {
    char c = 0;
    while (read(fileno(stdin), &c, 1) == 1) {
        if (c >= '1' && c <= '4') {
            self->forced.store(c - '1');  // порядок совпадает с OrbState
            ESP_LOGI(TAG, "debug state %c", c);
        } else if (c == '0') {
            self->forced.store(-1);
            ESP_LOGI(TAG, "debug state: auto");
        }
    }
}
#endif

// После каждой отправленной полосы всегда дожидается callback или ставит FAULT.
bool WaitStrip(orb_renderer_t* self) {
    if (xSemaphoreTake(self->frame_done, pdMS_TO_TICKS(DMA_TIMEOUT_MS)) == pdTRUE) return true;
    ESP_LOGE(TAG, "DMA completion timeout");
    self->fault.store(true);
    return false;
}

void Flush(orb_renderer_t* self) {
    bool in_flight = false;
    int n = 0;
    xSemaphoreTake(self->frame_done, 0);
    for (int y = 0; y < OrbUI::H && self->running.load(); y += STRIP_ROWS, n ^= 1) {
        const uint16_t* src = self->ui->frame + y * OrbUI::W;
        uint16_t* dst = self->dma[n];
        for (int i = 0; i < OrbUI::W * STRIP_ROWS; ++i) {
            // Панель показывает каналы в порядке BGR: меняем R и B местами.
            const uint16_t c = src[i];
            const uint16_t bgr = static_cast<uint16_t>((c >> 11) | (c & 0x07E0) | (c << 11));
            dst[i] = __builtin_bswap16(bgr);
        }
        if (in_flight && !WaitStrip(self)) return;
        const esp_err_t err = esp_lcd_panel_draw_bitmap(self->panel, 0, y, OrbUI::W,
                                                        y + STRIP_ROWS, dst);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "draw_bitmap failed at row %d: %s", y, esp_err_to_name(err));
            self->fault.store(true);
            return;
        }
        in_flight = true;
    }
    if (in_flight) WaitStrip(self);
}

void RenderTask(void* arg) {
    auto* self = static_cast<orb_renderer_t*>(arg);
    int frames = 0;
    int64_t window = esp_timer_get_time();
#if ORB_SERIAL_DEBUG
    fcntl(fileno(stdin), F_SETFL, fcntl(fileno(stdin), F_GETFL) | O_NONBLOCK);
#endif

    while (self->running.load() && !self->fault.load()) {
        const int64_t frame_start = esp_timer_get_time();
#if ORB_SERIAL_DEBUG
        PollSerial(self);
#endif
        if (xSemaphoreTake(self->render_mutex, pdMS_TO_TICKS(20)) == pdTRUE) {
            Draw(self);
            Flush(self);
            xSemaphoreGive(self->render_mutex);
            ++frames;
        }
        const int64_t now = esp_timer_get_time();
        if (now - window >= 5000000) {
            const float fps = frames * 1000000.0f / static_cast<float>(now - window);
            const uint32_t stack = uxTaskGetStackHighWaterMark(nullptr);
            self->fps.store(fps);
            self->stack_free.store(stack);
            ESP_LOGI(TAG, "fps=%.1f stack_free=%" PRIu32 " psram_free=%u", fps, stack,
                     static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
            frames = 0;
            window = now;
        }
        // Держим ~33 кадра/с и всегда отдаём хотя бы один тик другим задачам.
        const uint32_t spent = static_cast<uint32_t>((esp_timer_get_time() - frame_start) / 1000);
        const TickType_t rest = spent < FRAME_PERIOD_MS ? pdMS_TO_TICKS(FRAME_PERIOD_MS - spent) : 0;
        vTaskDelay(rest > 0 ? rest : 1);
    }

    if (!self->fault.load()) {
        // NOP-барьер: драйвер забирает все транзакции, значит callback завершены.
        const esp_err_t err = esp_lcd_panel_io_tx_param(self->io, LCD_CMD_NOP, nullptr, 0);
        if (err == ESP_OK) {
            self->barrier_ok.store(true);
        } else {
            ESP_LOGE(TAG, "NOP barrier failed: %s", esp_err_to_name(err));
            self->fault.store(true);
        }
    }
    if (self->fault.load()) {
        ESP_LOGE(TAG, "FAULT: rendering stopped, reboot to recover");
    }
    xSemaphoreGive(self->stopped);  // после этой строки self не трогать
    vTaskDelete(nullptr);
}

// Вызывать только когда передач нет и не будет.
void Destroy(orb_renderer_t* self) {
    if (self->ui != nullptr) {
        self->ui->~OrbUI();
        heap_caps_free(self->ui);
    }
    heap_caps_free(self->dma[0]);
    heap_caps_free(self->dma[1]);
    if (self->frame_done != nullptr) vSemaphoreDelete(self->frame_done);
    if (self->stopped != nullptr) vSemaphoreDelete(self->stopped);
    if (self->render_mutex != nullptr) vSemaphoreDelete(self->render_mutex);
    self->~orb_renderer_t();
    heap_caps_free(self);
}

esp_err_t StartLocked(esp_lcd_panel_handle_t panel, esp_lcd_panel_io_handle_t io,
                      orb_renderer_handle_t* out) {
    if (g_renderer.load() != nullptr) return ESP_ERR_INVALID_STATE;

    void* memory = heap_caps_malloc(sizeof(orb_renderer_t),
                                    MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (memory == nullptr) return ESP_ERR_NO_MEM;
    auto* self = new (memory) orb_renderer_t();
    self->panel = panel;
    self->io = io;

    void* ui_memory = heap_caps_malloc(sizeof(OrbUI), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ui_memory != nullptr) self->ui = new (ui_memory) OrbUI();
    for (auto& buffer : self->dma) {
        buffer = static_cast<uint16_t*>(heap_caps_malloc(
            DMA_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT));
    }
    self->frame_done = xSemaphoreCreateBinary();
    self->stopped = xSemaphoreCreateBinary();
    self->render_mutex = xSemaphoreCreateMutex();
    if (self->ui == nullptr || !self->ui->begin() || self->dma[0] == nullptr || self->dma[1] == nullptr ||
        self->frame_done == nullptr || self->stopped == nullptr ||
        self->render_mutex == nullptr) {
        Destroy(self);
        return ESP_ERR_NO_MEM;
    }

    esp_lcd_panel_io_callbacks_t callbacks = {};
    callbacks.on_color_trans_done = OnColorDone;
    esp_err_t err = esp_lcd_panel_io_register_event_callbacks(io, &callbacks, self);
    if (err != ESP_OK) {
        Destroy(self);
        return err;
    }

    self->running.store(true);
    g_renderer.store(self);
    if (xTaskCreate(RenderTask, "nostromo_orb", TASK_STACK, self, TASK_PRIORITY,
                    &self->task) != pdPASS) {
        self->running.store(false);
        const esp_lcd_panel_io_callbacks_t empty = {};
        err = esp_lcd_panel_io_register_event_callbacks(io, &empty, nullptr);
        if (err == ESP_OK) {
            g_renderer.store(nullptr);
            Destroy(self);
        } else {
            // Callback может всё ещё ссылаться на self: сохранить контекст.
            self->fault.store(true);
            ESP_LOGE(TAG, "Failed to unregister LCD callback after task creation failure");
        }
        return ESP_ERR_NO_MEM;
    }
    *out = self;
    return ESP_OK;
}

esp_err_t StopLocked(orb_renderer_t* self, TickType_t start, TickType_t budget) {
    auto remaining = [start, budget]() -> TickType_t {
        const TickType_t used = xTaskGetTickCount() - start;
        return used >= budget ? 0 : budget - used;
    };

    self->running.store(false);
    if (self->task == nullptr) {
        const esp_lcd_panel_io_callbacks_t empty = {};
        const esp_err_t callback_err =
            esp_lcd_panel_io_register_event_callbacks(self->io, &empty, nullptr);
        if (callback_err != ESP_OK) return ESP_FAIL;
        g_renderer.store(nullptr);
        Destroy(self);
        return ESP_OK;
    }
    if (!self->exit_seen) {
        if (xSemaphoreTake(self->stopped, remaining()) != pdTRUE) return ESP_ERR_TIMEOUT;
        self->exit_seen = true;
    }
    if (self->fault.load() || !self->barrier_ok.load()) return ESP_FAIL;
    if (xSemaphoreTake(self->render_mutex, remaining()) != pdTRUE) return ESP_ERR_TIMEOUT;

    const esp_lcd_panel_io_callbacks_t empty = {};
    const esp_err_t err = esp_lcd_panel_io_register_event_callbacks(self->io, &empty, nullptr);
    xSemaphoreGive(self->render_mutex);
    if (err != ESP_OK) return ESP_FAIL;

    g_renderer.store(nullptr);
    Destroy(self);
    return ESP_OK;
}

}  // namespace

esp_err_t orb_renderer_start(esp_lcd_panel_handle_t panel, esp_lcd_panel_io_handle_t io,
                             orb_renderer_handle_t* out) {
    if (panel == nullptr || io == nullptr || out == nullptr) return ESP_ERR_INVALID_ARG;
    if (xSemaphoreTake(ControlMutex(), pdMS_TO_TICKS(1000)) != pdTRUE) return ESP_ERR_TIMEOUT;
    const esp_err_t err = StartLocked(panel, io, out);
    xSemaphoreGive(ControlMutex());
    return err;
}

esp_err_t orb_renderer_stop(orb_renderer_handle_t* handle, uint32_t timeout_ms) {
    if (handle == nullptr) return ESP_ERR_INVALID_ARG;
    if (*handle == nullptr) return ESP_OK;
    const TickType_t start = xTaskGetTickCount();
    const TickType_t budget = pdMS_TO_TICKS(timeout_ms);
    if (xSemaphoreTake(ControlMutex(), budget) != pdTRUE) return ESP_ERR_TIMEOUT;

    esp_err_t err = ESP_OK;
    orb_renderer_t* self = g_renderer.load();
    if (*handle == self) {
        if (!self->exit_seen && xTaskGetCurrentTaskHandle() == self->task) {
            err = ESP_ERR_INVALID_STATE;
        } else {
            err = StopLocked(self, start, budget);
        }
    }
    if (err == ESP_OK) *handle = nullptr;
    xSemaphoreGive(ControlMutex());
    return err;
}

orb_renderer_handle_t orb_renderer_current() { return g_renderer.load(); }

void orb_renderer_set_processing(orb_renderer_handle_t handle, bool on) {
    if (IsCurrent(handle)) handle->processing.store(on);
}

void orb_renderer_set_state(orb_renderer_handle_t handle, OrbState state) {
    if (IsCurrent(handle) && state >= ORB_IDLE && state <= ORB_SPEAK) handle->forced.store(state);
}

void orb_renderer_set_auto(orb_renderer_handle_t handle) {
    if (IsCurrent(handle)) handle->forced.store(-1);
}

bool orb_renderer_lock(orb_renderer_handle_t handle, int timeout_ms) {
    if (!IsCurrent(handle)) return false;
    const TickType_t wait = timeout_ms <= 0 ? 0 : pdMS_TO_TICKS(timeout_ms);
    return xSemaphoreTake(handle->render_mutex, wait) == pdTRUE;
}

void orb_renderer_unlock(orb_renderer_handle_t handle) {
    if (IsCurrent(handle)) xSemaphoreGive(handle->render_mutex);
}

esp_err_t orb_renderer_get_stats(orb_renderer_handle_t handle, orb_renderer_stats_t* out) {
    if (out == nullptr) return ESP_ERR_INVALID_ARG;
    if (!IsCurrent(handle)) return ESP_ERR_INVALID_STATE;
    out->fps = handle->fps.load();
    out->stack_free_min = handle->stack_free.load();
    out->psram_used = OrbUI::PSRAM_BYTES + sizeof(OrbUI);
    out->fault = handle->fault.load();
    return ESP_OK;
}