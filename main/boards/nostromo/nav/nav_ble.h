#pragma once

#include <esp_err.h>

namespace nostromo::nav {

// Экспериментальный GATT-сервис навигации (NimBLE).
// Принятые данные только ставятся в очередь: дисплей и аудио не трогаются.
// Вызывать один раз, после инициализации NVS.
esp_err_t StartBle();

}  // namespace nostromo::nav
