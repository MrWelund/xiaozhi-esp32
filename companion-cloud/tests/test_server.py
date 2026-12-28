import json

from fastapi.testclient import TestClient

from companion_cloud import server
from companion_cloud.config import Settings
from companion_cloud.memory import MemoryStore


TOKEN = "T" * 48
ADMIN_TOKEN = "A" * 48
ALLOWED_MAC = "AA:BB:CC:DD:EE:FF"


def settings():
    return Settings(
        openai_api_key="test-openai-key",
        device_token=TOKEN,
        websocket_public_url="wss://cloud.example/xiaozhi/v1/",
        realtime_model="gpt-realtime-2.1",
        realtime_voice="marin",
        nostromo_instructions="You are NOSTROMO.",
        allowed_device_ids=frozenset({ALLOWED_MAC}),
        memory_admin_token=ADMIN_TOKEN,
    )


def test_health_is_available_without_secrets():
    with TestClient(server.app) as client:
        response = client.get("/health")
    assert response.status_code == 200
    assert response.json()["status"] == "ok"


def test_ota_rejects_unregistered_device(monkeypatch):
    monkeypatch.setattr(server, "_settings", settings)
    headers = {"Device-Id": "11:22:33:44:55:66", "Client-Id": "device-uuid"}
    with TestClient(server.app) as client:
        response = client.post("/xiaozhi/ota/", headers=headers, json={})
    assert response.status_code == 403


def test_ota_returns_compatible_websocket_config_only_to_allowlisted_device(monkeypatch):
    monkeypatch.setattr(server, "_settings", settings)
    headers = {"Device-Id": ALLOWED_MAC.lower(), "Client-Id": "device-uuid"}
    with TestClient(server.app) as client:
        response = client.post("/xiaozhi/ota/", headers=headers, json={"version": 2})
    assert response.status_code == 200
    body = response.json()
    assert body["websocket"] == {
        "url": "wss://cloud.example/xiaozhi/v1/",
        "token": TOKEN,
        "version": 1,
    }
    assert body["server_time"]["timezone_offset"] == 0
    assert "firmware" not in body


def test_memory_admin_can_read_and_delete_only_registered_device(monkeypatch, tmp_path):
    monkeypatch.setattr(
        server,
        "_settings",
        lambda: Settings(
            openai_api_key="test-openai-key",
            device_token=TOKEN,
            websocket_public_url="wss://cloud.example/xiaozhi/v1/",
            realtime_model="gpt-realtime-2.1",
            realtime_voice="marin",
            nostromo_instructions="You are NOSTROMO.",
            allowed_device_ids=frozenset({ALLOWED_MAC}),
            memory_db_path=str(tmp_path / "memory.sqlite3"),
            memory_admin_token=ADMIN_TOKEN,
        ),
    )
    store = MemoryStore(str(tmp_path / "memory.sqlite3"))
    store.store_message(ALLOWED_MAC, "user", "Удалить эту запись", "test-event")
    store.remember_fact(ALLOWED_MAC, "preference", "Любит краткие ответы", "fact-event")

    with TestClient(server.app) as client:
        denied = client.get(
            "/admin/memory",
            headers={"Authorization": f"Bearer {TOKEN}", "Device-Id": ALLOWED_MAC},
        )
        read = client.get(
            "/admin/memory",
            headers={"Authorization": f"Bearer {ADMIN_TOKEN}", "Device-Id": ALLOWED_MAC},
        )
        deleted = client.delete(
            "/admin/memory",
            headers={"Authorization": f"Bearer {ADMIN_TOKEN}", "Device-Id": ALLOWED_MAC},
        )

    assert denied.status_code == 401
    assert read.status_code == 200
    assert read.json()["facts"][0]["fact"] == "Любит краткие ответы"
    assert read.json()["recent_conversations"][0]["text"] == "Удалить эту запись"
    assert deleted.status_code == 200
    assert deleted.json()["deleted_records"] == 2


def test_ota_uses_individual_device_token(monkeypatch):
    from companion_cloud.config import Settings

    per_device_token = "N" * 48
    monkeypatch.setattr(
        server,
        "_settings",
        lambda: Settings(
            openai_api_key="test-openai-key",
            device_token="S" * 48,
            websocket_public_url="wss://cloud.example/xiaozhi/v1/",
            realtime_model="gpt-realtime-2.1",
            realtime_voice="marin",
            nostromo_instructions="You are NOSTROMO.",
            allowed_device_ids=frozenset({ALLOWED_MAC}),
            device_tokens={ALLOWED_MAC: per_device_token},
        ),
    )
    headers = {"Device-Id": ALLOWED_MAC, "Client-Id": "device-uuid"}
    with TestClient(server.app) as client:
        response = client.post("/xiaozhi/ota/", headers=headers, json={})
    assert response.status_code == 200
    assert response.json()["websocket"]["token"] == per_device_token


def test_websocket_authenticates_with_token_assigned_to_device(monkeypatch):
    import os

    async def fake_run(self):
        return None

    monkeypatch.setenv("OPENAI_API_KEY", "test-openai-key")
    monkeypatch.setenv("DEVICE_TOKEN", "")
    monkeypatch.setenv("DEVICE_TOKENS_JSON", '{"' + ALLOWED_MAC + '": "' + ("N" * 48) + '"}')
    monkeypatch.setenv("ALLOWED_DEVICE_IDS", ALLOWED_MAC)
    monkeypatch.setenv("WEBSOCKET_PUBLIC_URL", "wss://cloud.example/xiaozhi/v1/")
    monkeypatch.setenv("MEMORY_ENABLED", "false")
    monkeypatch.setattr("companion_cloud.server.RealtimeBridge.run", fake_run)

    headers = {
        "Authorization": "Bearer " + ("N" * 48),
        "Device-Id": ALLOWED_MAC,
        "Client-Id": "device-uuid",
    }
    hello = {
        "type": "hello",
        "version": 1,
        "transport": "websocket",
        "audio_params": {
            "format": "opus",
            "sample_rate": 16000,
            "channels": 1,
            "frame_duration": 60,
        },
    }
    with TestClient(server.app) as client:
        with client.websocket_connect("/xiaozhi/v1/", headers=headers) as websocket:
            websocket.send_json(hello)
            reply = websocket.receive_json()
    assert reply["type"] == "hello"
    assert reply["transport"] == "websocket"


def test_ota_selects_timestamped_protocol_v2_only_when_configured(monkeypatch):
    from companion_cloud.config import Settings

    monkeypatch.setattr(
        server,
        "_settings",
        lambda: Settings(
            openai_api_key="test-openai-key",
            device_token=TOKEN,
            websocket_public_url="wss://cloud.example/xiaozhi/v1/",
            realtime_model="gpt-realtime-2.1",
            realtime_voice="marin",
            nostromo_instructions="You are NOSTROMO.",
            allowed_device_ids=frozenset({ALLOWED_MAC}),
            websocket_protocol_version=2,
        ),
    )
    headers = {"Device-Id": ALLOWED_MAC, "Client-Id": "device-uuid"}
    with TestClient(server.app) as client:
        response = client.post("/xiaozhi/ota/", headers=headers, json={})
    assert response.status_code == 200
    assert response.json()["websocket"]["version"] == 2
