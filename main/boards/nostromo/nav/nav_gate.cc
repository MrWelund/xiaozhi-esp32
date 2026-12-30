#include "nav_gate.h"

#include <esp_log.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <wifi_manager.h>

#include "application.h"
#include "device_state.h"
#include "nav_ble.h"

namespace nostromo::nav {
namespace {

constexpr char TAG[] = "NavGate";

// Только чтение состояния: Wi-Fi здесь не настраивается.
// В NOSTROMO режим настройки вызывается лишь при загрузке (кнопка в состоянии
// starting, нет сохранённой сети, таймаут подключения), то есть до idle.
bool SafeToStart() {
    auto& wifi = WifiManager::GetInstance();
    if (Application::GetInstance().GetDeviceState() != kDeviceStateIdle) return false;
    if (wifi.IsConfigMode() || !wifi.IsConnected()) return false;
    wifi_ps_type_t ps = WIFI_PS_NONE;
    return esp_wifi_get_ps(&ps) == ESP_OK && ps != WIFI_PS_NONE;
}

void GateTask(void*) {
    while (!SafeToStart()) vTaskDelay(pdMS_TO_TICKS(1000));
    const esp_err_t err = StartBle();
    if (err != ESP_OK) ESP_LOGE(TAG, "Navigation BLE not started: %s", esp_err_to_name(err));
    vTaskDelete(nullptr);
}

}  // namespace

esp_err_t StartBleWhenSafe() {
    return xTaskCreate(GateTask, "nav_gate", 4096, nullptr, 1, nullptr) == pdPASS
               ? ESP_OK : ESP_ERR_NO_MEM;
}

}  // namespace nostromo::nav
