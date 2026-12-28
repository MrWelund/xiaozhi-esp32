# NOSTROMO Companion — experimental AEC firmware

This branch is a **separate test firmware** built from the approved stable commit
`aa0a020738891ec88fae56699ec0ccdcf9a9c184`.

It only:
- enables `CONFIG_USE_SERVER_AEC` and the ESP-SR AFE audio processor;
- selects the existing realtime listening mode while audio is playing;
- understands the additional server JSON event `tts.state = interrupt` and clears queued speaker audio on that event;
- leaves the Orb Renderer and display rendering code untouched.

The companion server must be configured with `WEBSOCKET_PROTOCOL_VERSION=2`.
Protocol v2 timestamps each downlink speaker frame; the firmware associates uplink microphone frames with the last played timestamp. NOSTROMO CLOUD then matches the microphone frame to the saved PCM reference frame.

## Important
- This is not the stable production firmware.
- It has not been installed on the physical NOSTROMO board.
- Do not use it with the production xiaozhi.me server; protocol-v2 server AEC requires the matching timestamp-aware server.
- Acoustic echo reduction, latency, microphone stability and interruption quality still require a real speaker+microphone hardware test.
- The server-side echo suppressor in the companion branch is a conservative prototype, not a certified AEC3 implementation.
