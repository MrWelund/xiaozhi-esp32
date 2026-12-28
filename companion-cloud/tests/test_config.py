import pytest

from companion_cloud.config import Settings


def sample_settings(allowed=frozenset()):
    return Settings(
        openai_api_key="api-key",
        device_token="X" * 48,
        websocket_public_url="wss://cloud.example/xiaozhi/v1/",
        realtime_model="gpt-realtime-2.1",
        realtime_voice="marin",
        nostromo_instructions="You are NOSTROMO.",
        allowed_device_ids=allowed,
    )


def test_device_allowlist_is_case_insensitive():
    config = sample_settings(frozenset({"AA:BB:CC:DD:EE:FF"}))
    assert config.allows_device("aa:bb:cc:dd:ee:ff")
    assert not config.allows_device("11:22:33:44:55:66")
    assert not config.allows_device(None)


def test_configuration_fails_closed_without_device_allowlist():
    with pytest.raises(RuntimeError, match="ALLOWED_DEVICE_IDS"):
        sample_settings().validate()
