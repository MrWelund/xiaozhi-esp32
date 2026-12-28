import struct

import pytest

from companion_cloud.protocol import (
    ProtocolError,
    make_server_hello,
    pack_audio_packet,
    parse_audio_packet,
)


def test_protocol_v1_round_trip():
    payload = b"opus-frame"
    assert parse_audio_packet(pack_audio_packet(payload, 1), 1).payload == payload


def test_protocol_v2_round_trip_and_timestamp():
    payload = b"opus-frame"
    frame = pack_audio_packet(payload, 2, timestamp_ms=1234)
    parsed = parse_audio_packet(frame, 2)
    assert parsed.payload == payload
    assert parsed.timestamp_ms == 1234
    assert struct.unpack("!H", frame[:2])[0] == 2


def test_protocol_v3_round_trip():
    payload = b"opus-frame"
    frame = pack_audio_packet(payload, 3)
    assert parse_audio_packet(frame, 3).payload == payload


def test_invalid_packet_lengths_are_rejected():
    with pytest.raises(ProtocolError):
        parse_audio_packet(struct.pack("!HHIII", 2, 0, 0, 0, 99) + b"x", 2)
    with pytest.raises(ProtocolError):
        parse_audio_packet(struct.pack("!BBH", 0, 0, 8) + b"x", 3)


def test_hello_matches_firmware_contract():
    hello = make_server_hello("test-session", 16000, 60)
    assert hello["type"] == "hello"
    assert hello["transport"] == "websocket"
    assert hello["session_id"] == "test-session"
    assert hello["audio_params"] == {
        "format": "opus",
        "sample_rate": 16000,
        "channels": 1,
        "frame_duration": 60,
    }
