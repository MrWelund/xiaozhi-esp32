import json

from fastapi.testclient import TestClient

from companion_cloud import server
from companion_cloud.config import Settings


TOKEN = "T" * 48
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
