import asyncio
import json

import pytest

from companion_cloud.config import Settings
from companion_cloud.realtime import RealtimeBridge


class DummyDeviceWebSocket:
    def __init__(self):
        self.text_messages = []

    async def send_text(self, message):
        self.text_messages.append(json.loads(message))


class DummyRealtimeStream:
    def __init__(self, events):
        self.events = events

    def __aiter__(self):
        return self._iterate()

    async def _iterate(self):
        for event in self.events:
            yield json.dumps(event)


def make_bridge(protocol_version):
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
    device = DummyDeviceWebSocket()
    bridge = RealtimeBridge(
        device, settings, protocol_version=protocol_version, frame_duration_ms=60,
        device_id="AA:BB",
    )
    bridge._upstream = DummyRealtimeStream([
        {"type": "input_audio_buffer.speech_started"},
    ])
    bridge.tts_active = True
    return bridge, device


@pytest.mark.parametrize(
    ("protocol_version", "expected_state"),
    [(1, "stop"), (2, "interrupt")],
)
def test_vad_interrupt_sends_protocol_appropriate_playback_state(protocol_version, expected_state):
    bridge, device = make_bridge(protocol_version)

    asyncio.run(bridge._realtime_to_device())

    assert device.text_messages == [{
        "session_id": "",
        "type": "tts",
        "state": expected_state,
    }]
    assert bridge.tts_active is False
