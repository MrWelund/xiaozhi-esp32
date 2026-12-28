from __future__ import annotations

import json
import struct
import time
from dataclasses import dataclass
from typing import Any


class ProtocolError(ValueError):
    pass


@dataclass(frozen=True)
class AudioPacket:
    payload: bytes
    timestamp_ms: int = 0


def parse_audio_packet(data: bytes, version: int) -> AudioPacket:
    """Parse the exact binary headers used by the ESP32 firmware."""
    if version == 1:
        if not data:
            raise ProtocolError("empty Opus packet")
        return AudioPacket(payload=data)

    if version == 2:
        header_size = struct.calcsize("!HHIII")
        if len(data) < header_size:
            raise ProtocolError("truncated protocol v2 header")
        packet_version, packet_type, _reserved, timestamp, payload_size = struct.unpack(
            "!HHIII", data[:header_size]
        )
        if packet_version != 2 or packet_type != 0:
            raise ProtocolError("unsupported protocol v2 packet")
        payload = data[header_size:]
        if payload_size != len(payload) or not payload:
            raise ProtocolError("protocol v2 payload length mismatch")
        return AudioPacket(payload=payload, timestamp_ms=timestamp)

    if version == 3:
        header_size = struct.calcsize("!BBH")
        if len(data) < header_size:
            raise ProtocolError("truncated protocol v3 header")
        packet_type, _reserved, payload_size = struct.unpack("!BBH", data[:header_size])
        if packet_type != 0:
            raise ProtocolError("unsupported protocol v3 packet type")
        payload = data[header_size:]
        if payload_size != len(payload) or not payload:
            raise ProtocolError("protocol v3 payload length mismatch")
        return AudioPacket(payload=payload)

    raise ProtocolError(f"unsupported negotiated protocol version: {version}")


def pack_audio_packet(payload: bytes, version: int, timestamp_ms: int | None = None) -> bytes:
    if not payload:
        raise ProtocolError("cannot send an empty Opus packet")
    if version == 1:
        return payload
    if version == 2:
        timestamp = int(time.monotonic() * 1000) & 0xFFFFFFFF if timestamp_ms is None else timestamp_ms
        return struct.pack("!HHIII", 2, 0, 0, timestamp & 0xFFFFFFFF, len(payload)) + payload
    if version == 3:
        if len(payload) > 0xFFFF:
            raise ProtocolError("protocol v3 payload exceeds 65535 bytes")
        return struct.pack("!BBH", 0, 0, len(payload)) + payload
    raise ProtocolError(f"unsupported negotiated protocol version: {version}")


def parse_json_message(raw: str) -> dict[str, Any]:
    try:
        message = json.loads(raw)
    except json.JSONDecodeError as exc:
        raise ProtocolError("invalid JSON from device") from exc
    if not isinstance(message, dict):
        raise ProtocolError("device JSON message must be an object")
    return message


def make_server_hello(session_id: str, sample_rate: int = 16000, frame_duration: int = 60) -> dict[str, Any]:
    return {
        "type": "hello",
        "transport": "websocket",
        "session_id": session_id,
        "audio_params": {
            "format": "opus",
            "sample_rate": sample_rate,
            "channels": 1,
            "frame_duration": frame_duration,
        },
    }
