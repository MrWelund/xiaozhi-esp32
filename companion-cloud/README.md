# NOSTROMO CLOUD — Companion gateway (prototype)

This folder is an isolated server-side prototype. It does not alter the NOSTROMO ESP32 firmware or Orb Renderer.

## Current scope

- Device-compatible OTA configuration at `POST /xiaozhi/ota/`.
- Device-allowlisted, Bearer-authenticated Xiaozhi-compatible WebSocket endpoint at `/xiaozhi/v1/`.
- Protocol v1 raw-Opus packet transport (the OTA response deliberately pins version 1).
- Opus 16 kHz mono ↔ PCM16 24 kHz mono conversion.
- OpenAI Realtime speech-to-speech session with semantic VAD.
- Input and output speech transcripts stored as per-device cloud memory.
- SQLite persistence with device isolation, idempotent event writes, context replay, and authenticated per-device memory deletion.
- Docker packaging and automated protocol, audio, memory and enrollment tests.

## Cloud memory

The gateway stores **text transcripts only**; raw microphone and speaker audio are not written to disk. The first memory layer is episodic: recent user and assistant utterances are restored as context when the device reconnects. Assistant utterances are saved only after a response completes; cancelled/partial responses are discarded. Realtime input transcription is provided by a separate transcription model and has its own usage/billing.

Memory settings:
- `MEMORY_ENABLED=true` enables transcript persistence (default).
- `MEMORY_DB_PATH=/data/nostromo_memory.sqlite3` selects the SQLite database.
- `MEMORY_ADMIN_TOKEN` is a separate secret (minimum 32 characters) for the owner-only deletion endpoint.

The Docker image exposes `/data` as a volume. Use a persistent named volume, for example:

```bash
docker volume create nostromo-memory
docker run --env-file .env -v nostromo-memory:/data -p 8000:8000 nostromo-cloud
```

The database is plaintext SQLite. Keep its volume private and use encrypted storage at the hosting-provider level before storing real conversations. Disable memory with `MEMORY_ENABLED=false`.

Delete one device's records using the separate admin token:

```bash
curl -X DELETE 'https://<your-host>/admin/memory' \
  -H "Authorization: Bearer $MEMORY_ADMIN_TOKEN" \
  -H "Device-Id: AA:BB:CC:DD:EE:FF"
```

Semantic fact extraction, memory search beyond the recent transcript window, and an owner-facing memory browser are not included yet.

## Requirements

- Python 3.12+
- A server with public HTTPS/WSS ingress (not a home PC)
- OpenAI API key with Realtime API access
- A long random device token
- A different long random memory admin token
- The NOSTROMO board's MAC address for the prototype device allowlist

## Configure

Copy `.env.example` to `.env` and set:

- `OPENAI_API_KEY`
- `DEVICE_TOKEN` — use a random secret of at least 32 characters
- `MEMORY_ADMIN_TOKEN` — use a different random secret of at least 32 characters
- `ALLOWED_DEVICE_IDS` — comma-separated MAC allowlist; for this single-device prototype, enter the NOSTROMO MAC address from its boot log
- `WEBSOCKET_PUBLIC_URL` — public WSS URL ending in `/xiaozhi/v1/`

The OTA endpoint will not return a WebSocket token to a device whose MAC is not allowlisted. The ESP32 uses the returned token as `Authorization: Bearer <DEVICE_TOKEN>`. Do not put the OpenAI key or memory admin token in firmware.

The MAC allowlist is only a first enrollment guard, not cryptographic device identity. Before public production use, move to per-device credentials and a persistent device registry.

## Run locally

Install system Opus runtime, then:

```bash
python -m venv .venv
. .venv/bin/activate
pip install -r requirements.txt
cp .env.example .env
# Edit .env before starting
uvicorn companion_cloud.server:app --host 0.0.0.0 --port 8000
```

For Docker:

```bash
docker build -t nostromo-cloud .
docker run --env-file .env -v nostromo-memory:/data -p 8000:8000 nostromo-cloud
```

The app listens on HTTP port 8000. Put it behind a TLS reverse proxy or a managed host that provides HTTPS/WSS.

## Device migration procedure (not performed by this prototype)

1. Deploy and verify the service first.
2. Set the firmware OTA URL to `https://<your-host>/xiaozhi/ota/`.
3. Only then let the device fetch its WebSocket URL from this service.
4. Keep the existing stable firmware image available for rollback.

No OTA URL has been changed on the physical device by this repository change.

## Architecture

```text
NOSTROMO ESP32 (existing firmware, Opus 16 kHz)
       |
       | HTTPS OTA configuration + WSS /xiaozhi/v1/
       v
NOSTROMO CLOUD gateway
       | Opus decode / resample / PCM16 24 kHz
       v
OpenAI Realtime API (speech-to-speech, semantic VAD)
       |
       | audio + transcript events
       v
NOSTROMO CLOUD gateway
       | SQLite per-device memory (text only)
       | resample / Opus encode / binary protocol v1
       v
NOSTROMO ESP32 speaker + unchanged Orb Renderer
```

## Important limitations of this first cut

**Voice interruption is not yet hardware-verified.** Realtime semantic VAD can interrupt a reply only while microphone audio is reaching the gateway. In the current application, voice processing is disabled while speaking unless the firmware is using its realtime listening mode (which depends on AEC configuration). The NOSTROMO board is configured for simplex I2S audio. The firmware can still send an explicit `abort` when its local wake-word detector or user control interrupts playback, but natural speech-over-speech interruption must be verified against the actual build configuration and may require a separately reviewed full-duplex/AEC firmware change. The stable firmware is intentionally untouched.

The ESP32 protocol currently sends microphone packets without a playback-position acknowledgement. The gateway can stop future audio on an interruption event, but cannot yet tell OpenAI exactly how many milliseconds of the previous reply were physically heard. Correct conversation truncation requires playback progress reporting and a corresponding `conversation.item.truncate` event.

The prototype uses one shared WebSocket token and a MAC allowlist. Before public deployment, replace these with per-device credentials, rate limits, secret rotation, structured audit logs, and a persistent device registry.
