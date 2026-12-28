# NOSTROMO CLOUD on Render

This is a deployment template only. Creating the Render service is a separate, billable action and has not been performed.

## What the Blueprint creates

- One Docker web service in Render's Frankfurt region.
- The lowest paid web-service compute tier (`0.5c-512mb`) for the first single-device prototype.
- A 1 GB persistent disk mounted at `/data` for the SQLite conversation and fact memory.
- A `/health` health check.
- No automatic deploys after the initial creation; deployments remain manual.
- Randomly generated `DEVICE_TOKEN` and `MEMORY_ADMIN_TOKEN` values.

The current Render list price for the selected compute tier is $7/month. A 1 GB persistent disk is $0.25/month. OpenAI API usage and any applicable bandwidth overages are separate. The 512 MB instance is a prototype starting point; monitor memory use and resize it if required.

## Create the service

1. Open Render and choose **New → Blueprint**.
2. Connect `MrWelund/xiaozhi-esp32` and select branch `companion-cloud-poc`.
3. Review the Blueprint: region Frankfurt, one instance, paid compute, and the 1 GB disk.
4. When prompted, enter:
   - `OPENAI_API_KEY`: a project API key with Realtime API access.
   - `ALLOWED_DEVICE_IDS`: the NOSTROMO board MAC address, exactly as shown in its boot log.
5. Apply the Blueprint. Render generates the device and memory-admin tokens. Do not copy either secret into the repository or firmware.
6. Confirm the service responds at `https://<render-host>/health` with `{"service":"nostromo-cloud","status":"ok"}`.

The service derives its WebSocket URL from Render's `RENDER_EXTERNAL_HOSTNAME` as `wss://<render-host>/xiaozhi/v1/`. An explicit `WEBSOCKET_PUBLIC_URL` environment variable can override this when a custom domain is added.

## Before connecting the physical board

- Check `/health` and review service logs.
- Confirm that `/xiaozhi/ota/` is configured for the enrolled MAC and returns protocol version 1.
- Keep the existing NOSTROMO firmware and xiaozhi.me endpoint as the rollback path.
- Do not change the board's OTA endpoint until the live OpenAI session and audio path have been verified separately.
- Never put `OPENAI_API_KEY` or `MEMORY_ADMIN_TOKEN` in ESP32 firmware, Git, or chat messages.

The current CI only mocks the OpenAI Realtime connection. Hardware audio quality, interruption timing, and memory behaviour still require a live API test followed by an explicit, controlled device test.
