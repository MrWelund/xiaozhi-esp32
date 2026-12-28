from __future__ import annotations

import hmac
import json
import logging
import os
import time
import uuid

from dotenv import load_dotenv
from fastapi import FastAPI, HTTPException, Request, WebSocket, WebSocketDisconnect
from fastapi.responses import JSONResponse

from .config import Settings
from .memory import MemoryStore
from .protocol import ProtocolError, make_server_hello, parse_json_message
from .realtime import RealtimeBridge, RealtimeSessionError

load_dotenv()
logging.basicConfig(level=os.getenv("LOG_LEVEL", "INFO"))
logger = logging.getLogger("nostromo.server")

app = FastAPI(title="NOSTROMO CLOUD", version="0.3.0")


def _settings() -> Settings:
    settings = Settings.from_env()
    try:
        settings.validate()
    except RuntimeError as exc:
        raise HTTPException(status_code=503, detail=str(exc)) from exc
    return settings


def _bearer_token(header: str | None) -> str:
    if not header:
        return ""
    scheme, _, value = header.partition(" ")
    return value.strip() if scheme.lower() == "bearer" else ""


def _require_memory_admin(request: Request, settings: Settings) -> str:
    if not settings.memory_enabled:
        raise HTTPException(status_code=409, detail="Cloud memory is disabled")
    if len(settings.memory_admin_token) < 32:
        raise HTTPException(status_code=503, detail="MEMORY_ADMIN_TOKEN is not configured")

    supplied_token = _bearer_token(request.headers.get("authorization"))
    if not hmac.compare_digest(supplied_token, settings.memory_admin_token):
        raise HTTPException(status_code=401, detail="unauthorized")

    device_id = request.headers.get("Device-Id", "").strip().upper()
    if not settings.allows_device(device_id):
        raise HTTPException(status_code=403, detail="This device is not registered")
    return device_id


@app.get("/health")
async def health() -> dict:
    return {"service": "nostromo-cloud", "status": "ok"}


@app.post("/xiaozhi/ota/")
async def ota_configuration(request: Request):
    settings = _settings()
    device_id = request.headers.get("Device-Id", "").strip()
    client_id = request.headers.get("Client-Id", "").strip()
    if not device_id or not client_id:
        raise HTTPException(status_code=400, detail="Device-Id and Client-Id headers are required")
    if not settings.allows_device(device_id):
        raise HTTPException(status_code=403, detail="This device is not registered")

    try:
        body = await request.json()
    except Exception as exc:
        raise HTTPException(status_code=400, detail="OTA request must contain JSON") from exc
    if not isinstance(body, dict):
        raise HTTPException(status_code=400, detail="OTA request body must be a JSON object")

    device_token = settings.token_for_device(device_id)
    if not device_token:
        raise HTTPException(status_code=403, detail="No credential is configured for this device")
    response = {
        "websocket": {
            "url": settings.websocket_public_url,
            "token": device_token,
            "version": settings.websocket_protocol_version,
        },
        "server_time": {
            "timestamp": int(time.time() * 1000),
            "timezone_offset": 0,
        },
    }
    return JSONResponse(response)


@app.get("/admin/memory")
async def read_device_memory(request: Request):
    settings = _settings()
    device_id = _require_memory_admin(request, settings)
    store = MemoryStore(settings.memory_db_path)
    return {
        "device_id": device_id,
        "facts": store.recent_facts(device_id, limit=30),
        "recent_conversations": store.recent_messages(device_id, limit=30),
    }


@app.delete("/admin/memory")
async def forget_device_memory(request: Request):
    settings = _settings()
    device_id = _require_memory_admin(request, settings)
    deleted = MemoryStore(settings.memory_db_path).forget_device(device_id)
    return {"device_id": device_id, "deleted_records": deleted}


@app.websocket("/xiaozhi/v1/")
async def device_websocket(websocket: WebSocket):
    settings = Settings.from_env()
    try:
        settings.validate()
    except RuntimeError:
        await websocket.close(code=1013, reason="NOSTROMO CLOUD is not configured")
        return

    device_id = websocket.headers.get("device-id", "").strip().upper()
    if not settings.allows_device(device_id):
        await websocket.close(code=1008, reason="device is not registered")
        return
    expected_token = settings.token_for_device(device_id)
    supplied_token = _bearer_token(websocket.headers.get("authorization"))
    if not expected_token or not hmac.compare_digest(supplied_token, expected_token):
        await websocket.close(code=1008, reason="unauthorized")
        return
    if not websocket.headers.get("client-id"):
        await websocket.close(code=1008, reason="missing client identity")
        return

    await websocket.accept()
    session_id = str(uuid.uuid4())
    try:
        raw_hello = await websocket.receive_text()
        hello = parse_json_message(raw_hello)
        if hello.get("type") != "hello" or hello.get("transport") != "websocket":
            raise ProtocolError("expected WebSocket hello message")
        audio_params = hello.get("audio_params") or {}
        if audio_params.get("format") != "opus":
            raise ProtocolError("only Opus audio is supported")
        if audio_params.get("sample_rate") != 16000 or audio_params.get("channels") != 1:
            raise ProtocolError("prototype requires mono Opus at 16 kHz")
        frame_duration = int(audio_params.get("frame_duration", 60))
        protocol_version = int(hello.get("version", 1))
        if protocol_version not in (1, 2, 3):
            raise ProtocolError(f"unsupported protocol version {protocol_version}")

        await websocket.send_text(json.dumps(
            make_server_hello(session_id, sample_rate=16000, frame_duration=frame_duration),
            separators=(",", ":"),
        ))
        logger.info(
            "Device connected: device=%s client=%s protocol=%s frame=%sms memory=%s",
            device_id,
            websocket.headers.get("client-id"),
            protocol_version,
            frame_duration,
            "enabled" if settings.memory_enabled else "disabled",
        )

        memory_store = (
            MemoryStore(settings.memory_db_path, enabled=True)
            if settings.memory_enabled
            else None
        )
        bridge = RealtimeBridge(
            websocket,
            settings,
            protocol_version,
            frame_duration,
            device_id=device_id,
            memory_store=memory_store,
        )
        bridge.session_id = session_id
        await bridge.run()
    except WebSocketDisconnect:
        logger.info("Device disconnected: session=%s", session_id)
    except (ProtocolError, RealtimeSessionError, ValueError) as exc:
        logger.warning("Session %s ended: %s", session_id, exc)
        try:
            await websocket.close(code=1003, reason=str(exc)[:120])
        except RuntimeError:
            pass
    except Exception:
        logger.exception("Unexpected gateway error: session=%s", session_id)
        try:
            await websocket.close(code=1011, reason="gateway error")
        except RuntimeError:
            pass
