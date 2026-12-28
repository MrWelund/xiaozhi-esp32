from __future__ import annotations

import asyncio
import base64
import json
import logging
from urllib.parse import quote

from websockets.asyncio.client import connect

from .audio import OpusPcmBridge
from .config import Settings
from .memory import MemoryStore
from .protocol import pack_audio_packet, parse_audio_packet, parse_json_message

logger = logging.getLogger("nostromo.realtime")


class RealtimeSessionError(RuntimeError):
    pass


class RealtimeBridge:
    def __init__(
        self,
        device_ws,
        settings: Settings,
        protocol_version: int,
        frame_duration_ms: int,
        device_id: str = "",
        memory_store: MemoryStore | None = None,
    ):
        self.device_ws = device_ws
        self.settings = settings
        self.protocol_version = protocol_version
        self.device_id = (device_id or "").strip().upper()
        self.memory_store = memory_store
        self.codec = OpusPcmBridge(frame_duration_ms)
        self.session_id = ""
        self.tts_active = False
        self._upstream = None
        self._pending_assistant_transcripts: dict[str, dict[str, tuple[str, str]]] = {}

    def _remember_server_event(self, event: dict) -> None:
        if self.memory_store is None or not self.device_id:
            return

        event_type = event.get("type")
        if event_type == "conversation.item.input_audio_transcription.completed":
            transcript = event.get("transcript", "")
            self.memory_store.store_message(
                self.device_id,
                "user",
                transcript,
                event.get("event_id", ""),
            )
        elif event_type == "response.output_audio_transcript.done":
            transcript = event.get("transcript", "")
            response_id = event.get("response_id", "")
            item_id = event.get("item_id", "")
            event_id = event.get("event_id", "")
            if transcript and response_id and item_id and event_id:
                self._pending_assistant_transcripts.setdefault(response_id, {})[item_id] = (
                    transcript,
                    event_id,
                )
        elif event_type == "response.done":
            response = event.get("response") or {}
            response_id = response.get("id", "")
            status = response.get("status", "")
            pending = self._pending_assistant_transcripts.pop(response_id, {})
            # A cancelled/incomplete answer may contain speech the owner never heard.
            # Do not place that partial answer into long-term conversation memory.
            if status == "completed":
                for transcript, event_id in pending.values():
                    self.memory_store.store_message(
                        self.device_id, "assistant", transcript, event_id
                    )

    async def _send_device_json(self, message: dict) -> None:
        await self.device_ws.send_text(json.dumps(message, ensure_ascii=False, separators=(",", ":")))

    async def _set_tts(self, state: str) -> None:
        if state == "start" and self.tts_active:
            return
        if state == "stop" and not self.tts_active:
            return
        self.tts_active = state == "start"
        await self._send_device_json({
            "session_id": self.session_id,
            "type": "tts",
            "state": state,
        })

    async def _connect_realtime(self):
        url = f"wss://api.openai.com/v1/realtime?model={quote(self.settings.realtime_model, safe='')}"
        upstream = await connect(
            url,
            additional_headers={"Authorization": f"Bearer {self.settings.openai_api_key}"},
            open_timeout=15,
            close_timeout=5,
            ping_interval=20,
            max_size=16 * 1024 * 1024,
        )
        first = json.loads(await asyncio.wait_for(upstream.recv(), timeout=15))
        if first.get("type") != "session.created":
            await upstream.close()
            raise RealtimeSessionError(f"Realtime did not create a session: {first.get('type')}")

        instructions = self.settings.nostromo_instructions
        if self.memory_store is not None:
            remembered_context = self.memory_store.build_context(self.device_id)
            if remembered_context:
                instructions += "\n\n" + remembered_context

        await upstream.send(json.dumps({
            "type": "session.update",
            "session": {
                "type": "realtime",
                "output_modalities": ["audio"],
                "audio": {
                    "input": {
                        "format": {"type": "audio/pcm", "rate": OpusPcmBridge.REALTIME_RATE},
                        "transcription": {
                            "model": "gpt-transcribe",
                            "languages": ["ru"],
                        },
                        "turn_detection": {
                            "type": "semantic_vad",
                            "interrupt_response": True,
                            "create_response": True,
                        },
                    },
                    "output": {
                        "format": {"type": "audio/pcm", "rate": OpusPcmBridge.REALTIME_RATE},
                        "voice": self.settings.realtime_voice,
                    },
                },
                "instructions": instructions,
            },
        }))

        async with asyncio.timeout(15):
            while True:
                event = json.loads(await upstream.recv())
                if event.get("type") == "session.updated":
                    break
                if event.get("type") == "error":
                    await upstream.close()
                    detail = event.get("error", {}).get("message", "unknown configuration error")
                    raise RealtimeSessionError(detail)
        return upstream

    async def _device_to_realtime(self) -> None:
        while True:
            message = await self.device_ws.receive()
            if message["type"] == "websocket.disconnect":
                return
            if message.get("bytes") is not None:
                packet = parse_audio_packet(message["bytes"], self.protocol_version)
                pcm24 = self.codec.opus_to_realtime_pcm(packet.payload)
                if pcm24 and self._upstream is not None:
                    await self._upstream.send(json.dumps({
                        "type": "input_audio_buffer.append",
                        "audio": base64.b64encode(pcm24).decode("ascii"),
                    }))
                continue

            raw_text = message.get("text")
            if not raw_text:
                continue
            event = parse_json_message(raw_text)
            event_type = event.get("type")
            if event_type == "abort":
                # Do not send response.cancel for a listening-only wake-word event.
                if self.tts_active:
                    await self._upstream.send(json.dumps({"type": "response.cancel"}))
                    await self._set_tts("stop")
                self.codec.reset_output_buffer()
            elif event_type == "listen" and event.get("state") == "stop":
                logger.debug("Device listen-stop received for session %s", self.session_id)
            elif event_type == "mcp":
                logger.info("MCP request received but tool forwarding is not in this prototype")

    async def _realtime_to_device(self) -> None:
        async for raw in self._upstream:
            event = json.loads(raw)
            self._remember_server_event(event)
            event_type = event.get("type")

            if event_type == "input_audio_buffer.speech_started":
                # Realtime cancels automatically; clear partial samples and stop local playback.
                self.codec.reset_output_buffer()
                await self._set_tts("stop")
            elif event_type == "response.created":
                self.codec.reset_output_buffer()
                await self._set_tts("start")
            elif event_type == "response.output_audio.delta":
                await self._set_tts("start")
                pcm24 = base64.b64decode(event.get("delta", ""))
                for opus_packet in self.codec.realtime_pcm_to_opus(pcm24):
                    await self.device_ws.send_bytes(
                        pack_audio_packet(opus_packet, self.protocol_version)
                    )
            elif event_type == "response.done":
                response = event.get("response") or {}
                response_status = response.get("status", "")
                if response_status in {"completed", "incomplete"}:
                    for opus_packet in self.codec.finish_output_response():
                        await self.device_ws.send_bytes(
                            pack_audio_packet(opus_packet, self.protocol_version)
                        )
                else:
                    self.codec.reset_output_buffer()
                await self._set_tts("stop")
            elif event_type == "error":
                error = event.get("error", {})
                logger.error("Realtime API error: %s", error.get("message", "unknown error"))
                await self._set_tts("stop")
                raise RealtimeSessionError(error.get("message", "Realtime API error"))

    async def run(self) -> None:
        self._upstream = await self._connect_realtime()
        try:
            tasks = {
                asyncio.create_task(self._device_to_realtime(), name="device-audio-reader"),
                asyncio.create_task(self._realtime_to_device(), name="realtime-audio-reader"),
            }
            done, pending = await asyncio.wait(tasks, return_when=asyncio.FIRST_COMPLETED)
            for task in done:
                exception = task.exception()
                if exception:
                    raise exception
            for task in pending:
                task.cancel()
            await asyncio.gather(*pending, return_exceptions=True)
        finally:
            await self._set_tts("stop")
            await self._upstream.close()
