#include "nostromo_ble.h"

#ifdef CONFIG_NOSTROMO_BLE_GATT

#include <cstring>

#include "application.h"
#include "boards/common/board.h"
#include "display/display.h"

#include <esp_bt.h>
#include <esp_bt_main.h>
#include <esp_gap_ble_api.h>
#include <esp_gatt_common_api.h>
#include <esp_gatts_api.h>
#include <esp_log.h>

namespace {

constexpr char TAG[] = "NOSTROMO_BLE";
constexpr uint16_t kAppId = 0x55;
constexpr uint16_t kServiceUuid = 0xFFF0;
constexpr uint16_t kRxUuid = 0xFFF1;
constexpr uint16_t kTxUuid = 0xFFF2;
constexpr uint16_t kCccdUuid = ESP_GATT_UUID_CHAR_CLIENT_CONFIG;
constexpr uint16_t kMaxMessageLength = 180;

esp_gatt_if_t s_gatts_if = ESP_GATT_IF_NONE;
uint16_t s_service_handle = 0;
uint16_t s_rx_handle = 0;
uint16_t s_tx_handle = 0;
uint16_t s_cccd_handle = 0;
uint16_t s_connection_id = 0;
bool s_connected = false;
bool s_notify_enabled = false;
bool s_started = false;

esp_ble_adv_params_t s_adv_params = {
    .adv_int_min = 0x20,
    .adv_int_max = 0x40,
    .adv_type = ADV_TYPE_IND,
    .own_addr_type = BLE_ADDR_TYPE_PUBLIC,
    .peer_addr = {},
    .peer_addr_type = BLE_ADDR_TYPE_PUBLIC,
    .channel_map = ADV_CHNL_ALL,
    .adv_filter_policy = ADV_FILTER_ALLOW_SCAN_ANY_CON_ANY,
};

void StartAdvertising() {
    esp_err_t err = esp_ble_gap_start_advertising(&s_adv_params);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Advertising start failed: %s", esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "Advertising as NOSTROMO");
    }
}

void NotifyAck(const char* message) {
    if (!s_connected || !s_notify_enabled || s_tx_handle == 0) {
        ESP_LOGI(TAG, "BLE message received; notification is not subscribed");
        return;
    }

    const uint16_t length = static_cast<uint16_t>(strlen(message));
    const esp_err_t err = esp_ble_gatts_send_indicate(
        s_gatts_if, s_connection_id, s_tx_handle, length,
        reinterpret_cast<uint8_t*>(const_cast<char*>(message)), false);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "BLE acknowledgement failed: %s", esp_err_to_name(err));
    }
}

void OnGattEvent(esp_gatts_cb_event_t event, esp_gatt_if_t gatts_if,
                 esp_ble_gatts_cb_param_t* param) {
    switch (event) {
        case ESP_GATTS_REG_EVT: {
            if (param->reg.status != ESP_GATT_OK) {
                ESP_LOGE(TAG, "GATT app registration failed: %d", param->reg.status);
                return;
            }
            s_gatts_if = gatts_if;
            esp_ble_gap_set_device_name("NOSTROMO");

            esp_gatt_srvc_id_t service_id = {};
            service_id.is_primary = true;
            service_id.id.inst_id = 0;
            service_id.id.uuid.len = ESP_UUID_LEN_16;
            service_id.id.uuid.uuid.uuid16 = kServiceUuid;
            esp_err_t err = esp_ble_gatts_create_service(gatts_if, &service_id, 8);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "Create GATT service failed: %s", esp_err_to_name(err));
            }
            break;
        }

        case ESP_GATTS_CREATE_EVT: {
            if (param->create.status != ESP_GATT_OK) {
                ESP_LOGE(TAG, "GATT service creation failed: %d", param->create.status);
                return;
            }
            s_service_handle = param->create.service_handle;
            esp_ble_gatts_start_service(s_service_handle);

            esp_bt_uuid_t uuid = {};
            uuid.len = ESP_UUID_LEN_16;
            uuid.uuid.uuid16 = kRxUuid;
            esp_attr_value_t value = {};
            value.attr_max_len = kMaxMessageLength;
            value.attr_len = 0;
            static uint8_t rx_storage[kMaxMessageLength] = {};
            value.attr_value = rx_storage;
            esp_err_t err = esp_ble_gatts_add_char(
                s_service_handle, &uuid,
                ESP_GATT_PERM_WRITE,
                ESP_GATT_CHAR_PROP_BIT_WRITE | ESP_GATT_CHAR_PROP_BIT_WRITE_NR,
                &value, nullptr);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "Add RX characteristic failed: %s", esp_err_to_name(err));
            }
            break;
        }

        case ESP_GATTS_ADD_CHAR_EVT: {
            if (param->add_char.status != ESP_GATT_OK) {
                ESP_LOGE(TAG, "Add characteristic failed: %d", param->add_char.status);
                return;
            }
            const uint16_t uuid = param->add_char.char_uuid.uuid.uuid16;
            if (uuid == kRxUuid) {
                s_rx_handle = param->add_char.attr_handle;

                esp_bt_uuid_t tx_uuid = {};
                tx_uuid.len = ESP_UUID_LEN_16;
                tx_uuid.uuid.uuid16 = kTxUuid;
                esp_attr_value_t tx_value = {};
                static uint8_t ready[] = "NOSTROMO READY";
                tx_value.attr_max_len = sizeof(ready);
                tx_value.attr_len = sizeof(ready) - 1;
                tx_value.attr_value = ready;
                esp_err_t err = esp_ble_gatts_add_char(
                    s_service_handle, &tx_uuid,
                    ESP_GATT_PERM_READ,
                    ESP_GATT_CHAR_PROP_BIT_READ | ESP_GATT_CHAR_PROP_BIT_NOTIFY,
                    &tx_value, nullptr);
                if (err != ESP_OK) {
                    ESP_LOGE(TAG, "Add TX characteristic failed: %s", esp_err_to_name(err));
                }
            } else if (uuid == kTxUuid) {
                s_tx_handle = param->add_char.attr_handle;
                esp_bt_uuid_t cccd = {};
                cccd.len = ESP_UUID_LEN_16;
                cccd.uuid.uuid16 = kCccdUuid;
                static uint8_t cccd_value[2] = {0, 0};
                esp_attr_value_t descriptor_value = {};
                descriptor_value.attr_max_len = sizeof(cccd_value);
                descriptor_value.attr_len = sizeof(cccd_value);
                descriptor_value.attr_value = cccd_value;
                esp_err_t err = esp_ble_gatts_add_char_descr(
                    s_service_handle, &cccd,
                    ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE,
                    &descriptor_value, nullptr);
                if (err != ESP_OK) {
                    ESP_LOGE(TAG, "Add CCCD failed: %s", esp_err_to_name(err));
                }
            }
            break;
        }

        case ESP_GATTS_ADD_CHAR_DESCR_EVT:
            if (param->add_char_descr.status == ESP_GATT_OK) {
                s_cccd_handle = param->add_char_descr.attr_handle;
                ESP_LOGI(TAG, "GATT service ready (RX=%u, TX=%u)", s_rx_handle, s_tx_handle);

                esp_ble_adv_data_t adv_data = {};
                adv_data.set_scan_rsp = false;
                adv_data.include_name = true;
                adv_data.include_txpower = true;
                adv_data.flag = ESP_BLE_ADV_FLAG_GEN_DISC | ESP_BLE_ADV_FLAG_BREDR_NOT_SPT;
                esp_ble_gap_config_adv_data(&adv_data);
            } else {
                ESP_LOGE(TAG, "Add CCCD failed: %d", param->add_char_descr.status);
            }
            break;

        case ESP_GATTS_CONNECT_EVT:
            s_connected = true;
            s_connection_id = param->connect.conn_id;
            s_notify_enabled = false;
            ESP_LOGI(TAG, "iPhone/central connected");
            break;

        case ESP_GATTS_DISCONNECT_EVT:
            ESP_LOGI(TAG, "BLE central disconnected");
            s_connected = false;
            s_notify_enabled = false;
            StartAdvertising();
            break;

        case ESP_GATTS_WRITE_EVT:
            if (param->write.handle == s_cccd_handle && param->write.len >= 2) {
                const uint16_t cccd = param->write.value[0] | (param->write.value[1] << 8);
                s_notify_enabled = (cccd & 0x0001) != 0;
            } else if (param->write.handle == s_rx_handle) {
                const size_t length = param->write.len;
                char message[kMaxMessageLength + 1] = {};
                const size_t copied = length > kMaxMessageLength ? kMaxMessageLength : length;
                memcpy(message, param->write.value, copied);
                ESP_LOGI(TAG, "BLE RX (%u bytes): %s", static_cast<unsigned>(copied), message);
                Application::GetInstance().Schedule([]() {
                    Display* display = Board::GetInstance().GetDisplay();
                    if (display != nullptr) {
                        display->ShowNotification("BLE: сообщение получено");
                    }
                });
                NotifyAck("NOSTROMO: received");
            }

            if (param->write.need_rsp) {
                esp_ble_gatts_send_response(gatts_if, param->write.conn_id,
                                            param->write.trans_id, ESP_GATT_OK, nullptr);
            }
            break;

        case ESP_GATTS_READ_EVT:
            if (param->read.need_rsp) {
                esp_gatt_rsp_t response = {};
                response.attr_value.handle = param->read.handle;
                if (param->read.handle == s_cccd_handle) {
                    response.attr_value.len = 2;
                    response.attr_value.value[0] = s_notify_enabled ? 1 : 0;
                    response.attr_value.value[1] = 0;
                } else {
                    static const uint8_t ready[] = "NOSTROMO READY";
                    response.attr_value.len = sizeof(ready) - 1;
                    memcpy(response.attr_value.value, ready, sizeof(ready) - 1);
                }
                esp_ble_gatts_send_response(gatts_if, param->read.conn_id,
                                            param->read.trans_id, ESP_GATT_OK, &response);
            }
            break;

        default:
            break;
    }
}

void OnGapEvent(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t* param) {
    if (event == ESP_GAP_BLE_ADV_DATA_SET_COMPLETE_EVT) {
        if (param->adv_data_cmpl.status == ESP_BT_STATUS_SUCCESS) {
            StartAdvertising();
        } else {
            ESP_LOGE(TAG, "Advertising data setup failed: %d", param->adv_data_cmpl.status);
        }
    } else if (event == ESP_GAP_BLE_ADV_START_COMPLETE_EVT) {
        if (param->adv_start_cmpl.status != ESP_BT_STATUS_SUCCESS) {
            ESP_LOGE(TAG, "Advertising start event failed: %d", param->adv_start_cmpl.status);
        }
    }
}

}  // namespace

NostromoBle& NostromoBle::GetInstance() {
    static NostromoBle instance;
    return instance;
}

esp_err_t NostromoBle::Start() {
    if (s_started) {
        return ESP_OK;
    }

    esp_err_t err = ESP_OK;
    esp_bt_controller_config_t controller_config = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    err = esp_bt_controller_init(&controller_config);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "BT controller init failed: %s", esp_err_to_name(err));
        return err;
    }

    if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_INITED) {
        err = esp_bt_controller_enable(ESP_BT_MODE_BLE);
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            ESP_LOGE(TAG, "BT controller enable failed: %s", esp_err_to_name(err));
            return err;
        }
    }

    if (esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_UNINITIALIZED) {
        err = esp_bluedroid_init();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Bluedroid init failed: %s", esp_err_to_name(err));
            return err;
        }
    }
    if (esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_INITIALIZED) {
        err = esp_bluedroid_enable();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Bluedroid enable failed: %s", esp_err_to_name(err));
            return err;
        }
    }

    err = esp_ble_gatts_register_callback(OnGattEvent);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Register GATTS callback failed: %s", esp_err_to_name(err));
        return err;
    }
    err = esp_ble_gap_register_callback(OnGapEvent);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Register GAP callback failed: %s", esp_err_to_name(err));
        return err;
    }
    err = esp_ble_gatts_app_register(kAppId);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Register GATT app failed: %s", esp_err_to_name(err));
        return err;
    }

    s_started = true;
    ESP_LOGI(TAG, "BLE GATT startup requested");
    return ESP_OK;
}

#else

esp_err_t NostromoBle::Start() {
    return ESP_OK;
}

NostromoBle& NostromoBle::GetInstance() {
    static NostromoBle instance;
    return instance;
}

#endif  // CONFIG_NOSTROMO_BLE_GATT
