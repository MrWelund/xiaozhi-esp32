#include "nav_ble.h"

#include <atomic>
#include <cstdint>

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

#include <host/ble_hs.h>
#include <host/util/util.h>
#include <nimble/nimble_port.h>
#include <nimble/nimble_port_freertos.h>
#include <services/gap/ble_svc_gap.h>
#include <services/gatt/ble_svc_gatt.h>

namespace nostromo::nav {
namespace {

constexpr char TAG[] = "NavBle";
constexpr char DEVICE_NAME[] = "NOSTROMO";
constexpr uint16_t MAX_PAYLOAD = 180;  // предел из протокола v1
constexpr UBaseType_t QUEUE_LENGTH = 8;
constexpr TickType_t RAM_LOG_PERIOD = pdMS_TO_TICKS(30000);
constexpr TickType_t SYNC_TIMEOUT = pdMS_TO_TICKS(10000);
constexpr uint16_t FULL_PAYLOAD_MTU = MAX_PAYLOAD + 3;  // 3 байта заголовка ATT

struct Message {
    uint16_t length;
    uint8_t data[MAX_PAYLOAD];
};

// 7A3E00xx-6B2D-4A91-9C44-4E4F5354524F, байты в порядке little-endian.
#define NAV_UUID(n)                                                                     \
    BLE_UUID128_INIT(0x4F, 0x52, 0x54, 0x53, 0x4F, 0x4E, 0x44, 0x9C, 0x91, 0x4A, 0x2D, \
                     0x6B, (n), 0x00, 0x3E, 0x7A)

const ble_uuid128_t SERVICE_UUID = NAV_UUID(0x00);
const ble_uuid128_t RX_UUID = NAV_UUID(0x01);
const ble_uuid128_t TX_UUID = NAV_UUID(0x02);

QueueHandle_t s_queue = nullptr;
TaskHandle_t s_task = nullptr;
uint8_t s_addr_type = 0;
std::atomic<bool> s_synced{false};  // замер RAM после sync делает ConsumerTask
ble_gatt_chr_def s_characteristics[3] = {};
ble_gatt_svc_def s_services[2] = {};

void LogRam(const char* stage) {
    constexpr uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    ESP_LOGI(TAG, "RAM %s: free=%u min=%u largest=%u", stage,
             static_cast<unsigned>(heap_caps_get_free_size(caps)),
             static_cast<unsigned>(heap_caps_get_minimum_free_size(caps)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(caps)));
}

// Этап 1: потребитель только считает байты. Разбор JSON появится на этапе 2.
// Содержимое не пишется в лог.
void ConsumerTask(void*) {
    Message message;
    const TickType_t started = xTaskGetTickCount();
    TickType_t last_log = started;
    bool synced = false;
    bool sync_reported = false;
    for (;;) {
        if (xQueueReceive(s_queue, &message, pdMS_TO_TICKS(1000)) == pdTRUE) {
            ESP_LOGI(TAG, "RX %u bytes", static_cast<unsigned>(message.length));
        }
        // Созданная задача host ещё не значит, что стек заработал: ждём sync.
        if (!synced && s_synced.load()) {
            synced = true;
            LogRam("after sync");
        } else if (!synced && !sync_reported && xTaskGetTickCount() - started >= SYNC_TIMEOUT) {
            sync_reported = true;
            ESP_LOGE(TAG, "NimBLE host did not sync");
        }
        if (xTaskGetTickCount() - last_log >= RAM_LOG_PERIOD) {
            last_log = xTaskGetTickCount();
            LogRam("periodic");
        }
    }
}

// Выполняется в задаче NimBLE: проверить длину, скопировать, поставить в очередь.
int OnAccess(uint16_t, uint16_t, ble_gatt_access_ctxt* ctxt, void*) {
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_UNLIKELY;

    const uint16_t length = OS_MBUF_PKTLEN(ctxt->om);
    if (length == 0 || length > MAX_PAYLOAD) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;

    Message message = {};
    if (ble_hs_mbuf_to_flat(ctxt->om, message.data, sizeof(message.data), &message.length) != 0) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    if (xQueueSend(s_queue, &message, 0) != pdTRUE) return BLE_ATT_ERR_INSUFFICIENT_RES;
    return 0;
}

int OnGapEvent(ble_gap_event* event, void*);

void Advertise() {
    ble_hs_adv_fields fields = {};
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.uuids128 = &SERVICE_UUID;
    fields.num_uuids128 = 1;
    fields.uuids128_is_complete = 1;
    int rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
        ESP_LOGE(TAG, "adv data failed: %d", rc);
        return;
    }

    // Имя не помещается рядом со 128-битным UUID, поэтому идёт в scan response.
    ble_hs_adv_fields response = {};
    response.name = reinterpret_cast<const uint8_t*>(DEVICE_NAME);
    response.name_len = sizeof(DEVICE_NAME) - 1;
    response.name_is_complete = 1;
    rc = ble_gap_adv_rsp_set_fields(&response);
    if (rc != 0) {
        ESP_LOGE(TAG, "scan response failed: %d", rc);
        return;
    }

    ble_gap_adv_params params = {};
    params.conn_mode = BLE_GAP_CONN_MODE_UND;
    params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    params.itvl_min = BLE_GAP_ADV_ITVL_MS(152);
    params.itvl_max = BLE_GAP_ADV_ITVL_MS(211);
    rc = ble_gap_adv_start(s_addr_type, nullptr, BLE_HS_FOREVER, &params, OnGapEvent, nullptr);
    if (rc != 0) ESP_LOGE(TAG, "adv start failed: %d", rc);
}

int OnGapEvent(ble_gap_event* event, void*) {
    switch (event->type) {
        case BLE_GAP_EVENT_CONNECT:
            ESP_LOGI(TAG, "connect status=%d", event->connect.status);
            if (event->connect.status != 0) {
                Advertise();
            } else {
                // До обмена MTU здесь обычно 23; итог приходит в BLE_GAP_EVENT_MTU.
                ESP_LOGI(TAG, "mtu at connect=%u",
                         static_cast<unsigned>(ble_att_mtu(event->connect.conn_handle)));
            }
            break;
        case BLE_GAP_EVENT_DISCONNECT:
            ESP_LOGI(TAG, "disconnect reason=%d", event->disconnect.reason);
            Advertise();
            break;
        case BLE_GAP_EVENT_ADV_COMPLETE:
            Advertise();
            break;
        case BLE_GAP_EVENT_MTU:
            ESP_LOGI(TAG, "negotiated mtu=%u", static_cast<unsigned>(event->mtu.value));
            if (event->mtu.value < FULL_PAYLOAD_MTU) {
                ESP_LOGW(TAG, "mtu below %u: long messages need write with response",
                         static_cast<unsigned>(FULL_PAYLOAD_MTU));
            }
            break;
        default:
            break;
    }
    return 0;
}

void OnSync() {
    int rc = ble_hs_util_ensure_addr(0);
    if (rc == 0) rc = ble_hs_id_infer_auto(0, &s_addr_type);
    if (rc != 0) {
        ESP_LOGE(TAG, "address setup failed: %d", rc);
        return;
    }
    Advertise();
    s_synced.store(true);
}

void OnReset(int reason) { ESP_LOGW(TAG, "host reset, reason=%d", reason); }

void HostTask(void*) {
    nimble_port_run();
    nimble_port_freertos_deinit();
}

int RegisterService() {
    s_characteristics[0].uuid = &RX_UUID.u;
    s_characteristics[0].access_cb = OnAccess;
    s_characteristics[0].flags = BLE_GATT_CHR_F_WRITE;  // только с ответом, см. протокол
    // Event TX: CCCD стек добавляет сам. Уведомления начнутся на этапе 2.
    s_characteristics[1].uuid = &TX_UUID.u;
    s_characteristics[1].access_cb = OnAccess;
    s_characteristics[1].flags = BLE_GATT_CHR_F_NOTIFY;

    s_services[0].type = BLE_GATT_SVC_TYPE_PRIMARY;
    s_services[0].uuid = &SERVICE_UUID.u;
    s_services[0].characteristics = s_characteristics;

    ble_svc_gap_init();
    ble_svc_gatt_init();
    int rc = ble_gatts_count_cfg(s_services);
    if (rc == 0) rc = ble_gatts_add_svcs(s_services);
    if (rc == 0) rc = ble_svc_gap_device_name_set(DEVICE_NAME);
    return rc;
}

void ReleaseQueue() {
    if (s_task != nullptr) vTaskDelete(s_task);
    if (s_queue != nullptr) vQueueDelete(s_queue);
    s_task = nullptr;
    s_queue = nullptr;
}

}  // namespace

esp_err_t StartBle() {
    if (s_queue != nullptr) return ESP_ERR_INVALID_STATE;
    LogRam("before NimBLE");

    s_queue = xQueueCreate(QUEUE_LENGTH, sizeof(Message));
    if (s_queue == nullptr ||
        xTaskCreate(ConsumerTask, "nav_rx", 3072, nullptr, 2, &s_task) != pdPASS) {
        ReleaseQueue();
        return ESP_ERR_NO_MEM;
    }

    const esp_err_t err = nimble_port_init();
    if (err != ESP_OK) {
        ReleaseQueue();
        return err;
    }

    ble_hs_cfg.sync_cb = OnSync;
    ble_hs_cfg.reset_cb = OnReset;
    const int rc = RegisterService();
    if (rc != 0) {
        ESP_LOGE(TAG, "GATT registration failed: %d", rc);
        nimble_port_deinit();
        ReleaseQueue();
        return ESP_FAIL;
    }
    const int mtu_rc = ble_att_set_preferred_mtu(247);
    if (mtu_rc != 0) ESP_LOGW(TAG, "preferred MTU not set: %d", mtu_rc);

    // Не nimble_port_freertos_init(): в IDF 6.1.1 она при ошибке вызывает abort().
    const esp_err_t task_err = esp_nimble_enable(reinterpret_cast<void*>(HostTask));
    if (task_err != ESP_OK) {
        nimble_port_deinit();
        ReleaseQueue();
        return task_err;
    }
    LogRam("after init");
    return ESP_OK;
}

}  // namespace nostromo::nav
