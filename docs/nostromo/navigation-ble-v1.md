# NOSTROMO Navigation BLE Protocol v1

Status: design baseline; not yet enabled in firmware.

## Scope

The iPhone remains responsible for GPS, route calculation, map matching, and spoken turn text. NOSTROMO receives compact navigation state over BLE and renders it locally. This keeps routing and map-provider SDKs off the ESP32-S3.

The implementation must be an optional NOSTROMO-only feature. It must not change the existing Orb Renderer, audio pipeline, Xiaozhi Wi-Fi/cloud session, or stable firmware branch.

## GATT profile

Proposed 128-bit service UUID base: `7A3E0000-6B2D-4A91-9C44-4E4F5354524F`.

| Characteristic | UUID | Properties | Direction |
|---|---|---|---|
| Navigation Service | `7A3E0000-6B2D-4A91-9C44-4E4F5354524F` | — | — |
| Command RX | `7A3E0001-6B2D-4A91-9C44-4E4F5354524F` | Write, Write Without Response | iPhone → NOSTROMO |
| Event TX | `7A3E0002-6B2D-4A91-9C44-4E4F5354524F` | Notify | NOSTROMO → iPhone |
| CCCD | standard `0x2902` | Read, Write | iPhone subscribes |

The short FFF0/FFF1/FFF2 UUIDs seen in the initial nRF Connect capture are not adopted as the product protocol. That capture showed an FFF1 characteristic without descriptors and an FFF2 value update; it did not establish a stable custom GATT profile. Use the 128-bit UUIDs above to avoid collisions and ambiguity.

## Wire format

All messages use UTF-8 JSON, one complete JSON object per GATT write/notification. Keep each payload at or below 180 bytes for the first implementation. If a message exceeds the negotiated ATT payload, add explicit chunking in a later protocol version rather than silently truncating it.

Every message contains:
- `v`: protocol version (integer, currently 1)
- `type`: message name
- `seq`: monotonically increasing 16-bit sequence number

### iPhone → device

```json
{"v":1,"type":"hello","seq":1,"client":"nostromo-ios"}
{"v":1,"type":"nav_start","seq":2,"mode":"car"}
{"v":1,"type":"turn","seq":3,"maneuver":"right","distance_m":180,"street":"Main St"}
{"v":1,"type":"speed","seq":4,"speed_kmh":42}
{"v":1,"type":"nav_pause","seq":5}
{"v":1,"type":"nav_resume","seq":6}
{"v":1,"type":"nav_stop","seq":7}
```

Supported maneuver values for v1: `straight`, `slight_left`, `left`, `sharp_left`, `uturn`, `sharp_right`, `right`, `slight_right`, `roundabout`, `arrive`.

### Device → iPhone

```json
{"v":1,"type":"hello_ack","seq":1,"device":"NOSTROMO","proto":1}
{"v":1,"type":"nav_state","seq":2,"state":"ready"}
{"v":1,"type":"nav_state","seq":3,"state":"active"}
{"v":1,"type":"nav_state","seq":4,"state":"paused"}
{"v":1,"type":"nav_state","seq":5,"state":"stopped"}
{"v":1,"type":"error","seq":6,"code":"bad_message"}
```

## Device behavior

- No navigation message means the existing idle Orb screen remains unchanged.
- `nav_start` switches to a dedicated navigation overlay/page; it must not replace or mutate Orb Renderer source.
- Turn updates replace the current maneuver atomically.
- `nav_pause` and `nav_stop` clear transient turn data; `nav_stop` returns to the normal idle screen.
- On BLE disconnect, retain the last turn briefly, show a disconnected indicator, then return to idle after a bounded timeout. Do not speak stale instructions.
- BLE callbacks must not draw to the LCD or call audio APIs directly. They enqueue validated events for the UI/application task.
- Reject malformed JSON, unknown message types, invalid enum values, out-of-range distances/speeds, and unsupported protocol versions.
- Do not persist route data, GPS history, or personal location data to NVS.

## Implementation constraints / unresolved engineering gate

The current NOSTROMO board source initializes the GC9A01, buttons, and audio codec; it does not initialize a custom navigation GATT service. The repository has an optional ESP-IDF BLUFI Wi-Fi provisioning implementation, but BLUFI is a separate profile and must not be reused as the navigation protocol.

Before enabling a GATT server, inspect the actual generated sdkconfig and select exactly one BLE host/controller configuration. Avoid starting a second BLE host if BLUFI or another subsystem already owns the controller. The first implementation should be feature-gated and should fail gracefully when BLE is unavailable.

## Test plan

1. Build the NOSTROMO target with the feature disabled; binary behavior should remain unchanged.
2. Build with the BLE feature enabled and verify advertising name, service UUID, and characteristics in nRF Connect.
3. Connect from iPhone; subscribe to Event TX; verify `hello` / `hello_ack`.
4. Send each valid navigation message and verify state transitions.
5. Send malformed, oversized, unsupported-version, and out-of-range payloads; confirm safe rejection.
6. Disconnect/reconnect repeatedly; confirm no task leaks, watchdog resets, or audio/Wi-Fi regressions.
7. Only after these checks, integrate the navigation page with the existing display renderer.

## Current status

This document records the protocol contract only. Firmware GATT server, iOS bridge, navigation UI, and end-to-end route tests are not implemented yet.
