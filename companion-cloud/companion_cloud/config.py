from __future__ import annotations

import os
from dataclasses import dataclass
from urllib.parse import urlparse


@dataclass(frozen=True)
class Settings:
    openai_api_key: str
    device_token: str
    websocket_public_url: str
    realtime_model: str
    realtime_voice: str
    nostromo_instructions: str

    @classmethod
    def from_env(cls) -> "Settings":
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
        )

    def validate(self) -> None:
        if not self.openai_api_key:
            raise RuntimeError("OPENAI_API_KEY is not configured")
        if len(self.device_token) < 32:
            raise RuntimeError("DEVICE_TOKEN must contain at least 32 characters")
        parsed = urlparse(self.websocket_public_url)
        if parsed.scheme != "wss" or not parsed.netloc or not parsed.path.endswith("/xiaozhi/v1/"):
            raise RuntimeError("WEBSOCKET_PUBLIC_URL must be a public wss:// URL ending in /xiaozhi/v1/")
