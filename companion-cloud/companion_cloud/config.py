from __future__ import annotations

import os
from dataclasses import dataclass
from urllib.parse import urlparse


def _env_bool(name: str, default: bool) -> bool:
    value = os.getenv(name)
    if value is None:
        return default
    return value.strip().lower() not in {"0", "false", "no", "off", ""}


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

    @classmethod
    def from_env(cls) -> "Settings":
        allowed_ids = frozenset(
            value.strip().upper()
            for value in os.getenv("ALLOWED_DEVICE_IDS", "").split(",")
            if value.strip()
        )
        return cls(
            openai_api_key=os.getenv("OPENAI_API_KEY", "").strip(),
            device_token=os.getenv("DEVICE_TOKEN", "").strip(),
            websocket_public_url=os.getenv("WEBSOCKET_PUBLIC_URL", "").strip(),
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
        )

    def allows_device(self, device_id: str | None) -> bool:
        candidate = (device_id or "").strip().upper()
        return bool(candidate) and candidate in self.allowed_device_ids

    def validate(self) -> None:
        if not self.openai_api_key:
            raise RuntimeError("OPENAI_API_KEY is not configured")
        if len(self.device_token) < 32:
            raise RuntimeError("DEVICE_TOKEN must contain at least 32 characters")
        if not self.allowed_device_ids:
            raise RuntimeError("ALLOWED_DEVICE_IDS must contain at least one permitted device MAC address")
        if self.memory_enabled and not self.memory_db_path:
            raise RuntimeError("MEMORY_DB_PATH must be set when cloud memory is enabled")
        parsed = urlparse(self.websocket_public_url)
        if parsed.scheme != "wss" or not parsed.netloc or not parsed.path.endswith("/xiaozhi/v1/"):
            raise RuntimeError("WEBSOCKET_PUBLIC_URL must be a public wss:// URL ending in /xiaozhi/v1/")
