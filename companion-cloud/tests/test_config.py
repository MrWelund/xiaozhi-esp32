from companion_cloud.config import Settings


def test_per_device_token_is_selected_by_mac():
    config = Settings(
        openai_api_key="api-key",
        device_token="S" * 48,
        websocket_public_url="wss://cloud.example/xiaozhi/v1/",
        realtime_model="gpt-realtime-2.1",
        realtime_voice="marin",
        nostromo_instructions="You are NOSTROMO.",
        allowed_device_ids=frozenset({"AA:BB", "11:22"}),
        device_tokens={"AA:BB": "A" * 48, "11:22": "B" * 48},
    )
    assert config.token_for_device("aa:bb") == "A" * 48
    assert config.token_for_device("11:22") == "B" * 48
    assert config.token_for_device("33:44") == ""


def test_shared_token_is_used_only_for_allowlisted_devices():
    config = Settings(
        openai_api_key="api-key",
        device_token="S" * 48,
        websocket_public_url="wss://cloud.example/xiaozhi/v1/",
        realtime_model="gpt-realtime-2.1",
        realtime_voice="marin",
        nostromo_instructions="You are NOSTROMO.",
        allowed_device_ids=frozenset({"AA:BB"}),
    )
    assert config.token_for_device("aa:bb") == "S" * 48
    assert config.token_for_device("11:22") == ""


def test_validation_requires_credentials_for_every_allowed_device():
    config = Settings(
        openai_api_key="api-key",
        device_token="",
        websocket_public_url="wss://cloud.example/xiaozhi/v1/",
        realtime_model="gpt-realtime-2.1",
        realtime_voice="marin",
        nostromo_instructions="You are NOSTROMO.",
        allowed_device_ids=frozenset({"AA:BB", "11:22"}),
        device_tokens={"AA:BB": "A" * 48},
    )
    try:
        config.validate()
    except RuntimeError as exc:
        assert "every allowed device" in str(exc)
    else:
        raise AssertionError("configuration should reject a missing per-device token")


def test_env_parser_loads_json_device_token_map(monkeypatch):
    monkeypatch.setenv("OPENAI_API_KEY", "api-key")
    monkeypatch.setenv("DEVICE_TOKEN", "")
    monkeypatch.setenv("DEVICE_TOKENS_JSON", '{"aa:bb": "' + ("K" * 48) + '"}')
    monkeypatch.setenv("ALLOWED_DEVICE_IDS", "AA:BB")
    monkeypatch.setenv("WEBSOCKET_PUBLIC_URL", "wss://cloud.example/xiaozhi/v1/")
    config = Settings.from_env()
    config.validate()
    assert config.token_for_device("AA:BB") == "K" * 48


def test_websocket_protocol_version_defaults_to_stable_v1(monkeypatch):
    monkeypatch.setenv("OPENAI_API_KEY", "api-key")
    monkeypatch.setenv("DEVICE_TOKEN", "S" * 48)
    monkeypatch.setenv("ALLOWED_DEVICE_IDS", "AA:BB")
    monkeypatch.setenv("WEBSOCKET_PUBLIC_URL", "wss://cloud.example/xiaozhi/v1/")
    monkeypatch.delenv("WEBSOCKET_PROTOCOL_VERSION", raising=False)
    assert Settings.from_env().websocket_protocol_version == 1


def test_websocket_protocol_version_rejects_unknown_value():
    config = Settings(
        openai_api_key="api-key",
        device_token="S" * 48,
        websocket_public_url="wss://cloud.example/xiaozhi/v1/",
        realtime_model="gpt-realtime-2.1",
        realtime_voice="marin",
        nostromo_instructions="You are NOSTROMO.",
        allowed_device_ids=frozenset({"AA:BB"}),
        websocket_protocol_version=4,
    )
    try:
        config.validate()
    except RuntimeError as exc:
        assert "WEBSOCKET_PROTOCOL_VERSION" in str(exc)
    else:
        raise AssertionError("configuration should reject unsupported WebSocket protocol versions")


def test_render_hostname_builds_secure_websocket_url(monkeypatch):
    monkeypatch.delenv("WEBSOCKET_PUBLIC_URL", raising=False)
    monkeypatch.setenv("RENDER_EXTERNAL_HOSTNAME", "nostromo-cloud.onrender.com")
    config = Settings.from_env()
    assert config.websocket_public_url == "wss://nostromo-cloud.onrender.com/xiaozhi/v1/"


def test_explicit_websocket_url_overrides_render_hostname(monkeypatch):
    monkeypatch.setenv("RENDER_EXTERNAL_HOSTNAME", "nostromo-cloud.onrender.com")
    monkeypatch.setenv("WEBSOCKET_PUBLIC_URL", "wss://voice.example.com/xiaozhi/v1/")
    config = Settings.from_env()
    assert config.websocket_public_url == "wss://voice.example.com/xiaozhi/v1/"
