# Nostromo Halo / GC9A01 port

## Goal

Replace the custom LVGL-only visual layer on the NOSTROMO board with a small, deterministic renderer inspired by PopkaStudio's Halo engine, while retaining the existing Xiaozhi application, audio, networking, and device-state logic.

## Hardware that must remain unchanged

- Board: NOSTROMO ESP32-S3 N16R8 (16 MB Flash, 8 MB PSRAM)
- Display: GC9A01, 240x240, SPI
- Display pins: SCK GPIO12, MOSI GPIO11, CS GPIO10, DC GPIO9, RESET GPIO17
- Microphone: INMP441, I2S RX GPIO4/5/6
- Amplifier: MAX98357A, I2S TX GPIO15/16/7
- BOOT: GPIO0
- Existing display orientation: mirror_x=true, mirror_y=false, swap_xy=false

## Architecture

1. Keep Xiaozhi's Application and device-state machine as the source of truth.
2. Keep the existing audio, microphone, codec, Wi-Fi, wake-word, and cloud conversation paths untouched.
3. Introduce a board-local renderer and GC9A01 transport behind a narrow interface.
4. Start with a conservative single-core renderer and verified SPI transactions; add DMA, double buffering, and/or second-core work only after measuring correctness and frame time.
5. Keep the legacy LVGL implementation available as a fallback until the new renderer passes hardware tests.

## Porting notes from PopkaStudio

PopkaStudio's Halo is not a drop-in library for this board. Its primary AMOLED port targets CO5300 over QSPI and has different panel initialization, bus protocol, memory layout, and touch/power hardware. Its LCD ST7789 port is also not a GC9A01 driver.

Reusable ideas:
- dirty-region tracking with damage rectangles
- frame/update separation
- DMA-backed transfers and bounded buffer queues
- explicit frame pacing and measurement
- drawing primitives independent of the panel transport

Do not copy CO5300/QSPI register sequences or board-specific audio/power code into Nostromo.

## Visual target

- black background
- large layered emerald/cyan energy ring
- large centered digital clock and date above it
- smooth continuous waveform
- state colors: idle emerald, listening red, processing emerald with waveform, speaking blue
- no stock Xiaozhi bars, subtitles, or status rows on the custom screen

## Milestones

1. Audit the existing NOSTROMO board initialization, display lifecycle, build registration, and GC9A01 component API.
2. Define a minimal renderer interface and a GC9A01 SPI backend without changing audio or application behavior.
3. Add a static test screen and verify orientation, colors, full-screen refresh, and stability.
4. Add dirty rectangles and timed animation; measure FPS and SPI utilization.
5. Connect visual states to Xiaozhi device states.
6. Only then consider DMA optimizations or dual-core rendering.

## Acceptance checks

- The board builds from this branch.
- The display initializes with the current orientation.
- Audio input/output, Wi-Fi, and cloud assistant behavior remain unchanged.
- No display corruption or stuck frames during Wi-Fi and voice activity.
- Frame timing and heap usage are logged and measured on hardware.
