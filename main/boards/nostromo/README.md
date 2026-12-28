# NOSTROMO

Custom XiaoZhi board for ESP32-S3 N16R8 (16 MB flash, 8 MB PSRAM).

## Hardware

- Display: GC9A01, 240x240, SPI
- Microphone: INMP441, I2S
- Speaker amplifier: MAX98357A, I2S
- Network: onboard ESP32-S3 Wi-Fi

## Pin mapping

| Function | GPIO |
|---|---:|
| GC9A01 SCLK | 12 |
| GC9A01 MOSI | 11 |
| GC9A01 CS | 10 |
| GC9A01 DC | 9 |
| GC9A01 RESET | 17 |
| INMP441 SCK | 4 |
| INMP441 WS | 5 |
| INMP441 SD | 6 |
| MAX98357A DIN | 7 |
| MAX98357A BCLK | 15 |
| MAX98357A LRC | 16 |
| BOOT button | 0 |

The display module has no separately assigned backlight GPIO in this wiring.

## Build

Use the repository build script:

```bash
python scripts/build.py nostromo --language ru-RU
```

The board uses the ESP-IDF GC9A01 component already declared in the project's component manifest.


## Experimental BLE GATT text channel

The isolated `ble-gatt-prototype` branch adds a BLE GATT service named
`NOSTROMO`. It uses a small UART-like characteristic pair:

| Attribute | UUID | Properties |
|---|---|---|
| Service | `0xFFF0` | Primary service |
| Phone → NOSTROMO | `0xFFF1` | Write / Write Without Response |
| NOSTROMO → phone | `0xFFF2` | Read / Notify |

For a smoke test, scan for `NOSTROMO` in nRF Connect, connect, enable
notifications on `0xFFF2`, then write UTF-8 text such as `Привет` to
`0xFFF1`. The device logs the received text, shows a brief display
notification, and sends `NOSTROMO: received` on the notify characteristic.

This is an unauthenticated development channel intended only for local testing.
It is independent of Wi-Fi provisioning. Do not use it for sensitive data.
