# NOSTROMO CLOUD — Companion gateway (prototype)

This folder is an isolated server-side prototype. It does not alter the NOSTROMO ESP32 firmware or Orb Renderer.

## Current scope

- Device-compatible OTA configuration at `POST /xiaozhi/ota/`.
- Authenticated Xiaozhi-compatible WebSocket endpoint at `/xiaozhi/v1/`.
- Protocol v1 raw-Opus packet transport (the OTA response deliberately pins version 1).
- Opus 16 kHz mono ↔ PCM16 24 kHz mono conversion.
- OpenAI Realtime speech-to-speech session, semantic VAD and server-side interruption.
- Docker image and protocol unit tests.

Not implemented yet: persistent cloud memory, tools/MCP forwarding, per-device credential provisioning, playback-position acknowledgements/truncation, deployment infrastructure, and hardware-in-the-loop verification.

## Requirements

- Python 3.12+
- A server with public HTTPS/WSS ingress (not a home PC)
- OpenAI API key with Realtime API access
- A long random device token

## Configure

Copy `.env.example` to `.env` and set:

- `OPENAI_API_KEY`
- `DEVICE_TOKEN` — use a random secret of at least 32 characters
- `WEBSOCKET_PUBLIC_URL` — public WSS URL ending in `/xiaozhi/v1/`

The ESP32 sends `Authorization: Bearer <DEVICE_TOKEN>`. Do not put the OpenAI key in firmware.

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
docker run --env-file .env -p 8000:8000 nostromo-cloud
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
       | PCM16 24 kHz / audio events
       v
NOSTROMO CLOUD gateway
       | resample / Opus encode / binary protocol v1
       v
NOSTROMO ESP32 speaker + unchanged Orb Renderer
```

## Important limitations of this first cut

The ESP32 protocol currently sends microphone packets without a playback-position acknowledgement. The gateway can stop future audio immediately on Realtime VAD interruption, but cannot yet tell OpenAI exactly how many milliseconds of the previous reply were physically heard. Correct conversation truncation needs a playback progress signal or a small, separately reviewed firmware change. The stable firmware is intentionally untouched.

The OTA endpoint authenticates using one shared prototype token. Before public deployment, replace this with per-device credentials, rate limits, secret rotation, structured audit logs, and a persistent device registry.
