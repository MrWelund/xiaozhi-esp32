# NOSTROMO CLOUD — Companion gateway (prototype)

This folder is an isolated server-side prototype. It does not alter the NOSTROMO ESP32 firmware or Orb Renderer.

## Current scope

- Device-compatible OTA configuration at `POST /xiaozhi/ota/`.
- Device-allowlisted, Bearer-authenticated Xiaozhi-compatible WebSocket endpoint at `/xiaozhi/v1/`.
- Protocol v1 raw-Opus transport by default; protocol v2 timestamped transport can be enabled explicitly for an experimental server-AEC firmware build.
- Opus 16 kHz mono ↔ PCM16 24 kHz mono conversion using streaming sample-rate converters; protocol v2 can align server-speaker reference frames with timestamped microphone frames.
- OpenAI Realtime speech-to-speech session with semantic VAD and Russian input transcription.
- Persistent per-device conversation transcripts plus explicit long-term facts.
- Realtime tools for saving a non-sensitive fact and searching saved facts.
- Owner-only API to inspect or delete one device's memory.
- Docker packaging and automated protocol, audio, memory and enrollment tests.

## Cloud memory

NOSTROMO has two memory layers:

1. **Conversation memory.** The gateway stores text transcripts of user and assistant turns. Raw microphone and speaker audio are never written to disk. Assistant turns are saved only after a response completes; cancelled/partial responses are discarded.
2. **Long-term facts.** Realtime exposes `remember_fact` and `search_memory` tools. The model can save stable preferences, project details, workflows, interests and goals, and search these facts in later conversations. Duplicate facts are updated rather than multiplied.

The memory tool instructions prohibit storing credentials, passwords, API keys, exact addresses, or sensitive categories such as health, religion, politics, sexuality and finances. This is a prototype guardrail, not a substitute for review before public multi-user deployment.

Memory settings:
- `MEMORY_ENABLED=true` enables memory (default).
- `MEMORY_DB_PATH=/data/nostromo_memory.sqlite3` selects the SQLite database.
- `MEMORY_ADMIN_TOKEN` is a separate secret (minimum 32 characters) for the owner-only administration endpoints.

The Docker image exposes `/data` as a volume. Use a persistent named volume, for example:

```bash
docker volume create nostromo-memory
docker run --env-file .env -v nostromo-memory:/data -p 8000:8000 nostromo-cloud
```

The database is plaintext SQLite. Keep its volume private and use encrypted storage at the hosting-provider level before storing real conversations. Disable memory with `MEMORY_ENABLED=false`.

Inspect one enrolled device's memory:

```bash
curl 'https://<your-host>/admin/memory' \
  -H "Authorization: Bearer $MEMORY_ADMIN_TOKEN" \
  -H "Device-Id: AA:BB:CC:DD:EE:FF"
```

Delete all memory for one enrolled device:

```bash
curl -X DELETE 'https://<your-host>/admin/memory' \
  -H "Authorization: Bearer $MEMORY_ADMIN_TOKEN" \
  -H "Device-Id: AA:BB:CC:DD:EE:FF"
```

The admin API only returns or deletes data for a MAC address in the configured allowlist. Semantic fact extraction is model-driven; the memory schema and tool handlers are deterministic, but the live model's decisions about when to save/search still require real-device evaluation.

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
- `DEVICE_TOKEN` — fallback shared token for one-device prototype mode, at least 32 characters
- `DEVICE_TOKENS_JSON` — optional JSON map of each allowed MAC address to its own unique token; when set, every allowed device must have a token in the map
- `MEMORY_ADMIN_TOKEN` — use a different random secret of at least 32 characters
- `ALLOWED_DEVICE_IDS` — comma-separated MAC allowlist; for this single-device prototype, enter the NOSTROMO MAC address from its boot log
- `WEBSOCKET_PUBLIC_URL` — public WSS URL ending in `/xiaozhi/v1/`
- `WEBSOCKET_PROTOCOL_VERSION=1` — keep 1 for the stable firmware; use 2 only after installing the separate AEC-enabled experimental firmware

The OTA endpoint will not return a WebSocket token to a device whose MAC is not allowlisted. It returns that device's individual token when `DEVICE_TOKENS_JSON` is configured, otherwise the single-device fallback. The ESP32 uses the returned token as `Authorization: Bearer <device-token>`. Do not put the OpenAI key or memory admin token in firmware.

The preferred mode is one unique value per MAC in `DEVICE_TOKENS_JSON`. The shared `DEVICE_TOKEN` remains only as a single-device fallback for initial prototype testing. The MAC allowlist is an enrollment guard, not cryptographic device identity. Before public production use, move to hardware-backed device identity and a persistent device registry.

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

No OTA URL or protocol version has been changed on the physical device by this repository change.

## Architecture

```text
NOSTROMO ESP32 (existing firmware, Opus 16 kHz)
       |
       | HTTPS OTA configuration + WSS /xiaozhi/v1/
       v
NOSTROMO CLOUD gateway
       | Opus decode / streaming resample / PCM16 24 kHz
       v
OpenAI Realtime API (speech-to-speech, semantic VAD, memory tools)
       |
       | audio + transcript events + memory function calls
       v
NOSTROMO CLOUD gateway
       | SQLite per-device transcripts and long-term facts
       | streaming resample / Opus encode / protocol v1
       v
NOSTROMO ESP32 speaker + unchanged Orb Renderer
```

## Important limitations of this first cut

**Voice interruption is not yet hardware-verified.** The stable firmware uses simplex I2S channels and does not enable server AEC by default. A separate experimental protocol-v2 server-AEC path is now implemented: each speaker frame is timestamped, its exact 16 kHz PCM reference is retained briefly in the gateway, and matching timestamped microphone frames pass through conservative spectral echo suppression before Realtime VAD. The NOSTROMO board has separate I2S RX and TX controllers, so simultaneous capture/playback is possible; however, natural speech-over-speech interruption still requires an isolated firmware build with `CONFIG_USE_SERVER_AEC` and an acoustic test on the physical board. The stable firmware is intentionally untouched.

The current firmware still does not report the exact playback position when an interruption occurs. The gateway can stop future audio and align echo-reference frames in protocol v2, but cannot yet tell OpenAI precisely how many milliseconds of the previous reply were physically heard. Correct Realtime conversation truncation requires playback progress reporting and a corresponding `conversation.item.truncate` event.

The prototype uses one shared WebSocket token and a MAC allowlist. Before public deployment, replace these with per-device credentials, rate limits, secret rotation, structured audit logs, and a persistent device registry.
