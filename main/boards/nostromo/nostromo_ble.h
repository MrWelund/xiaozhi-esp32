#pragma once

#include <esp_err.h>

class NostromoBle {
public:
    static NostromoBle& GetInstance();

    // Starts the NOSTROMO UART-like BLE GATT service and advertising.
    esp_err_t Start();

    NostromoBle(const NostromoBle&) = delete;
    NostromoBle& operator=(const NostromoBle&) = delete;

private:
    NostromoBle() = default;
};
