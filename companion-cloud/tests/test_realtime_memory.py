from companion_cloud.config import Settings
from companion_cloud.memory import MemoryStore
from companion_cloud.realtime import RealtimeBridge


class DummyWebSocket:
    pass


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
