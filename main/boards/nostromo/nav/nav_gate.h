#pragma once

#include <esp_err.h>

namespace nostromo::nav {

// Откладывает StartBle() до конца загрузки: Wi-Fi подключён, устройство в idle,
// modem sleep включён. До этого момента BLE не работает, поэтому с режимом
// настройки Wi-Fi (SoftAP) он не пересекается.
esp_err_t StartBleWhenSafe();

}  // namespace nostromo::nav
