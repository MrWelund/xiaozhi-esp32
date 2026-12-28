from __future__ import annotations

import json
import os
from dataclasses import dataclass, field
from urllib.parse import urlparse


def _env_bool(name: str, default: bool) -> bool:
    value = os.getenv(name)
    if value is None:
        return default
    return value.strip().lower() not in {"0", "false", "no", "off", ""}


def _device_tokens_from_env() -> dict[str, str]:
    raw = os.getenv("DEVICE_TOKENS_JSON", "").strip()
    if not raw:
        return {}
    try:
        values = json.loads(raw)
    except json.JSONDecodeError as exc:
        raise RuntimeError("DEVICE_TOKENS_JSON must be a valid JSON object") from exc
    if not isinstance(values, dict):
        raise RuntimeError("DEVICE_TOKENS_JSON must be a JSON object mapping MAC addresses to tokens")
    result: dict[str, str] = {}
    for device_id, token in values.items():
        if not isinstance(device_id, str) or not isinstance(token, str):
            raise RuntimeError("DEVICE_TOKENS_JSON keys and values must be strings")
        normalized_id = device_id.strip().upper()
        if not normalized_id or normalized_id in result:
            raise RuntimeError("DEVICE_TOKENS_JSON contains an empty or duplicate device ID")
        result[normalized_id] = token.strip()
    return result


@dataclass(frozen=True)
class Settings:
    openai_api_key: str
    device_token: str
    websocket_public_url: str
    realtime_model: str
    realtime_voice: str
    nostromo_instructions: str
    allowed_device_ids: frozenset[str]
    memory_enabled: bool = True
    memory_db_path: str = "/data/nostromo_memory.sqlite3"
    memory_admin_token: str = ""
    device_tokens: dict[str, str] = field(default_factory=dict)
    websocket_protocol_version: int = 1

    @classmethod
    def from_env(cls) -> "Settings":
        allowed_ids = frozenset(
            value.strip().upper()
            for value in os.getenv("ALLOWED_DEVICE_IDS", "").split(",")
            if value.strip()
        )
        websocket_public_url = os.getenv("WEBSOCKET_PUBLIC_URL", "").strip()
        if not websocket_public_url:
            render_hostname = os.getenv("RENDER_EXTERNAL_HOSTNAME", "").strip()
            if render_hostname:
                websocket_public_url = f"wss://{render_hostname}/xiaozhi/v1/"
        return cls(
            openai_api_key=os.getenv("OPENAI_API_KEY", "").strip(),
            device_token=os.getenv("DEVICE_TOKEN", "").strip(),
            websocket_public_url=websocket_public_url,
            realtime_model=os.getenv("REALTIME_MODEL", "gpt-realtime-2.1").strip(),
            realtime_voice=os.getenv("REALTIME_VOICE", "marin").strip(),
            nostromo_instructions=os.getenv(
                "NOSTROMO_INSTRUCTIONS",
                "You are NOSTROMO, a warm and attentive AI companion. Speak naturally in Russian.",
            ).strip(),
            allowed_device_ids=allowed_ids,
            memory_enabled=_env_bool("MEMORY_ENABLED", True),
            memory_db_path=os.getenv(
                "MEMORY_DB_PATH", "/data/nostromo_memory.sqlite3"
            ).strip(),
            memory_admin_token=os.getenv("MEMORY_ADMIN_TOKEN", "").strip(),
            device_tokens=_device_tokens_from_env(),
            websocket_protocol_version=int(os.getenv("WEBSOCKET_PROTOCOL_VERSION", "1").strip()),
        )

    def allows_device(self, device_id: str | None) -> bool:
        candidate = (device_id or "").strip().upper()
        return bool(candidate) and candidate in self.allowed_device_ids

    def token_for_device(self, device_id: str | None) -> str:
        candidate = (device_id or "").strip().upper()
        if not self.allows_device(candidate):
            return ""
        if self.device_tokens:
            return self.device_tokens.get(candidate, "")
        return self.device_token

    def validate(self) -> None:
        if not self.openai_api_key:
            raise RuntimeError("OPENAI_API_KEY is not configured")
        if not self.allowed_device_ids:
            raise RuntimeError("ALLOWED_DEVICE_IDS must contain at least one permitted device MAC address")
        if self.device_tokens:
            missing = self.allowed_device_ids.difference(self.device_tokens)
            if missing:
                raise RuntimeError("DEVICE_TOKENS_JSON must contain a token for every allowed device")
            if any(len(token) < 32 for token in self.device_tokens.values()):
                raise RuntimeError("Every per-device token in DEVICE_TOKENS_JSON must contain at least 32 characters")
        elif len(self.device_token) < 32:
            raise RuntimeError("DEVICE_TOKEN must contain at least 32 characters")
        if self.websocket_protocol_version not in {1, 2, 3}:
            raise RuntimeError("WEBSOCKET_PROTOCOL_VERSION must be 1, 2, or 3")
        if self.memory_enabled and not self.memory_db_path:
            raise RuntimeError("MEMORY_DB_PATH must be set when cloud memory is enabled")
        parsed = urlparse(self.websocket_public_url)
        if parsed.scheme != "wss" or not parsed.netloc or not parsed.path.endswith("/xiaozhi/v1/"):
            raise RuntimeError("WEBSOCKET_PUBLIC_URL must be a public wss:// URL ending in /xiaozhi/v1/")
