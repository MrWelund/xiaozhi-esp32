import asyncio
import json

from companion_cloud.config import Settings
from companion_cloud.memory import MemoryStore
from companion_cloud.realtime import RealtimeBridge


class DummyWebSocket:
    pass


class DummyUpstream:
    def __init__(self):
        self.events = [
            {"type": "session.created"},
            {"type": "session.updated"},
        ]
        self.sent = []

    async def recv(self):
        return json.dumps(self.events.pop(0))

    async def send(self, raw):
        self.sent.append(json.loads(raw))

    async def close(self):
        return None


def make_bridge(tmp_path):
    settings = Settings(
        openai_api_key="test-key",
        device_token="T" * 48,
        websocket_public_url="wss://cloud.example/xiaozhi/v1/",
        realtime_model="gpt-realtime-2.1",
        realtime_voice="marin",
        nostromo_instructions="You are NOSTROMO.",
        allowed_device_ids=frozenset({"AA:BB"}),
        memory_db_path=str(tmp_path / "memory.sqlite3"),
    )
    store = MemoryStore(settings.memory_db_path)
    return RealtimeBridge(
        DummyWebSocket(), settings, protocol_version=1, frame_duration_ms=60,
        device_id="aa:bb", memory_store=store,
    ), store


def test_realtime_input_transcript_is_stored(tmp_path):
    bridge, store = make_bridge(tmp_path)
    bridge._remember_server_event({
        "type": "conversation.item.input_audio_transcription.completed",
        "event_id": "input-event",
        "item_id": "input-item",
        "transcript": "Привет, это проверка памяти.",
    })
    messages = store.recent_messages("AA:BB")
    assert messages == [{"role": "user", "text": "Привет, это проверка памяти."}]


def test_only_completed_assistant_responses_are_remembered(tmp_path):
    bridge, store = make_bridge(tmp_path)
    bridge._remember_server_event({
        "type": "response.output_audio_transcript.done",
        "event_id": "output-event-1",
        "response_id": "response-cancelled",
        "item_id": "item-1",
        "transcript": "Это неполный ответ.",
    })
    bridge._remember_server_event({
        "type": "response.done",
        "response": {"id": "response-cancelled", "status": "cancelled"},
    })
    assert store.count_messages("AA:BB") == 0

    bridge._remember_server_event({
        "type": "response.output_audio_transcript.done",
        "event_id": "output-event-2",
        "response_id": "response-complete",
        "item_id": "item-2",
        "transcript": "Это завершённый ответ.",
    })
    bridge._remember_server_event({
        "type": "response.done",
        "response": {"id": "response-complete", "status": "completed"},
    })
    assert store.recent_messages("AA:BB") == [
        {"role": "assistant", "text": "Это завершённый ответ."}
    ]


def test_realtime_session_uses_supported_audio_and_memory_tools(tmp_path, monkeypatch):
    bridge, store = make_bridge(tmp_path)
    store.remember_fact("AA:BB", "preference", "Prefers concise answers.", "seed")
    upstream = DummyUpstream()
    connect_calls = {}

    async def fake_connect(url, **kwargs):
        connect_calls["url"] = url
        connect_calls["kwargs"] = kwargs
        return upstream

    monkeypatch.setattr("companion_cloud.realtime.connect", fake_connect)
    result = asyncio.run(bridge._connect_realtime())

    assert result is upstream
    assert connect_calls["url"].endswith("model=gpt-realtime-2.1")
    session_update = upstream.sent[0]
    audio_input = session_update["session"]["audio"]["input"]
    assert audio_input["format"] == {"type": "audio/pcm", "rate": 24000}
    assert audio_input["transcription"] == {"model": "gpt-transcribe", "languages": ["ru"]}
    assert audio_input["turn_detection"]["type"] == "semantic_vad"
    assert session_update["session"]["tools"][0]["name"] == "remember_fact"
    assert session_update["session"]["tools"][1]["name"] == "search_memory"
    assert "Prefers concise answers." in session_update["session"]["instructions"]


def test_function_tool_calls_save_facts_and_resume_audio_reply(tmp_path):
    bridge, store = make_bridge(tmp_path)
    upstream = DummyUpstream()
    bridge._upstream = upstream

    event = {
        "response": {
            "status": "completed",
            "output": [
                {
                    "type": "function_call",
                    "name": "remember_fact",
                    "call_id": "call-save-1",
                    "arguments": json.dumps({
                        "category": "preference",
                        "fact": "Prefers a short friendly tone.",
                    }),
                }
            ],
        }
    }
    asyncio.run(bridge._execute_function_calls(event))

    assert store.search_facts("AA:BB", "friendly tone")[0]["fact"] == "Prefers a short friendly tone."
    assert upstream.sent[0]["item"]["type"] == "function_call_output"
    assert upstream.sent[0]["item"]["call_id"] == "call-save-1"
    assert upstream.sent[1] == {
        "type": "response.create",
        "response": {"output_modalities": ["audio"]},
    }


def test_protocol_v2_reference_timestamps_are_unique_and_frame_spaced(tmp_path, monkeypatch):
    bridge, _store = make_bridge(tmp_path)
    bridge.protocol_version = 2
    times = iter([100.000, 100.000, 100.250])
    monkeypatch.setattr("companion_cloud.realtime.time.monotonic", lambda: next(times))

    first = bridge._next_reference_timestamp()
    second = bridge._next_reference_timestamp()
    third = bridge._next_reference_timestamp()

    assert (second - first) & 0xFFFFFFFF == 60
    assert (third - second) & 0xFFFFFFFF == 250
