import asyncio

import pytest

from companion_cloud.config import Settings
from companion_cloud.realtime import RealtimeBridge, RealtimeSessionError


class DummyDeviceWebSocket:
    async def send_text(self, _message):
        return None


class DummyUpstream:
    def __init__(self, events=None):
        self.events = list(events or [])
        self.sent = []
        self.closed = False

    async def recv(self):
        if not self.events:
            raise RuntimeError("upstream receive failed")
        return self.events.pop(0)

    async def send(self, message):
        self.sent.append(message)

    async def close(self):
        self.closed = True


def make_bridge():
    settings = Settings(
        openai_api_key="test-key",
        device_token="T" * 48,
        websocket_public_url="wss://cloud.example/xiaozhi/v1/",
        realtime_model="gpt-realtime-2.1",
        realtime_voice="marin",
        nostromo_instructions="You are NOSTROMO.",
        allowed_device_ids=frozenset({"AA:BB"}),
        memory_enabled=False,
    )
    return RealtimeBridge(
        DummyDeviceWebSocket(),
        settings,
        protocol_version=1,
        frame_duration_ms=60,
        device_id="AA:BB",
    )


def test_realtime_socket_closes_when_session_setup_fails(monkeypatch):
    bridge = make_bridge()
    upstream = DummyUpstream(events=[
        '{"type":"session.created"}',
        '{"type":"error","error":{"message":"bad session config"}}',
    ])

    async def fake_connect(_url, **_kwargs):
        return upstream

    monkeypatch.setattr("companion_cloud.realtime.connect", fake_connect)

    with pytest.raises(RealtimeSessionError, match="bad session config"):
        asyncio.run(bridge._connect_realtime())

    assert upstream.closed is True


def test_run_cancels_other_direction_and_closes_upstream_after_worker_error():
    bridge = make_bridge()
    upstream = DummyUpstream()
    cancelled = asyncio.Event()

    async def fake_connect():
        return upstream

    async def failing_device_reader():
        raise RuntimeError("device disconnected")

    async def waiting_realtime_reader():
        try:
            await asyncio.Event().wait()
        finally:
            cancelled.set()

    async def run_test():
        bridge._connect_realtime = fake_connect
        bridge._device_to_realtime = failing_device_reader
        bridge._realtime_to_device = waiting_realtime_reader
        with pytest.raises(RuntimeError, match="device disconnected"):
            await bridge.run()

    asyncio.run(run_test())

    assert cancelled.is_set()
    assert upstream.closed is True
    assert bridge._upstream is None


def test_run_cancels_other_direction_when_device_reader_returns_normally():
    bridge = make_bridge()
    upstream = DummyUpstream()
    cancelled = asyncio.Event()

    async def fake_connect():
        return upstream

    async def disconnected_device_reader():
        return None

    async def waiting_realtime_reader():
        try:
            await asyncio.Event().wait()
        finally:
            cancelled.set()

    async def run_test():
        bridge._connect_realtime = fake_connect
        bridge._device_to_realtime = disconnected_device_reader
        bridge._realtime_to_device = waiting_realtime_reader
        await bridge.run()

    asyncio.run(run_test())

    assert cancelled.is_set()
    assert upstream.closed is True
    assert bridge._upstream is None
