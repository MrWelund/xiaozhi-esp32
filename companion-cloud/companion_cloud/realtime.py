from __future__ import annotations

import asyncio
import base64
import json
import logging
import time
from urllib.parse import quote

from websockets.asyncio.client import connect

from .aec import TimestampedEchoSuppressor
from .audio import OpusPcmBridge
from .config import Settings
from .memory import MemoryStore
from .protocol import pack_audio_packet, parse_audio_packet, parse_json_message

logger = logging.getLogger("nostromo.realtime")


class RealtimeSessionError(RuntimeError):
    pass


def _memory_tools() -> list[dict]:
    return [
        {
            "type": "function",
            "name": "remember_fact",
            "description": (
                "Save one stable, non-sensitive fact or preference for future conversations. "
                "Use when the owner explicitly asks you to remember something, or states a durable "
                "preference/project detail clearly worth retaining. Do not save one-off events, "
                "temporary states, credentials, passwords, API keys, exact addresses, or sensitive "
                "details about health, religion, politics, sexuality, or finances. Tell the owner "
                "briefly when a memory is saved."
            ),
            "parameters": {
                "type": "object",
                "properties": {
                    "category": {
                        "type": "string",
                        "enum": ["preference", "project", "workflow", "interest", "goal", "other"],
                    },
                    "fact": {
                        "type": "string",
                        "description": "A concise standalone fact, written so it makes sense in a future conversation.",
                    },
                },
                "required": ["category", "fact"],
                "additionalProperties": False,
            },
        },
        {
            "type": "function",
            "name": "search_memory",
            "description": (
                "Search the owner's saved long-term memories when a current question depends on "
                "something discussed earlier. Search only for relevant details; do not call for every turn."
            ),
            "parameters": {
                "type": "object",
                "properties": {
                    "query": {
                        "type": "string",
                        "description": "A short search phrase describing the remembered topic.",
                    }
                },
                "required": ["query"],
                "additionalProperties": False,
            },
        },
    ]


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
        # Protocol v2 carries the speaker-frame timestamp back with microphone audio.
        # The experimental AEC path stays disabled for v1/v3 transports.
        self.aec = TimestampedEchoSuppressor() if protocol_version == 2 else None
        self.session_id = ""
        self.tts_active = False
        self._upstream = None
        self._last_reference_timestamp: int | None = None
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

    def _tool_result(self, name: str, arguments: dict, call_id: str) -> dict:
        if self.memory_store is None or not self.device_id:
            return {"ok": False, "error": "Cloud memory is disabled for this device."}

        if name == "remember_fact":
            category = str(arguments.get("category", "")).strip().lower()
            fact = str(arguments.get("fact", "")).strip()
            saved = self.memory_store.remember_fact(
                self.device_id, category, fact, f"tool:{call_id}"
            )
            if not saved:
                return {
                    "ok": False,
                    "error": "The memory was not saved. It may be empty, too long, sensitive, or use an unsupported category.",
                }
            return {"ok": True, "saved": fact, "category": category}

        if name == "search_memory":
            query = str(arguments.get("query", "")).strip()[:160]
            results = self.memory_store.search_facts(self.device_id, query, limit=8)
            return {"ok": True, "memories": results}

        return {"ok": False, "error": "Unknown memory tool."}

    async def _execute_function_calls(self, event: dict) -> None:
        response = event.get("response") or {}
        if response.get("status") != "completed":
            return

        calls = [
            item for item in (response.get("output") or [])
            if isinstance(item, dict) and item.get("type") == "function_call"
        ]
        if not calls:
            return

        for call in calls[:4]:
            name = call.get("name", "")
            call_id = call.get("call_id", "")
            try:
                arguments = json.loads(call.get("arguments") or "{}")
                if not isinstance(arguments, dict):
                    raise ValueError("tool arguments must be a JSON object")
                result = self._tool_result(name, arguments, call_id)
            except (json.JSONDecodeError, ValueError, TypeError):
                result = {"ok": False, "error": "Invalid function arguments."}

            await self._upstream.send(json.dumps({
                "type": "conversation.item.create",
                "item": {
                    "type": "function_call_output",
                    "call_id": call_id,
                    "output": json.dumps(result, ensure_ascii=False, separators=(",", ":")),
                },
            }))

        await self._upstream.send(json.dumps({
            "type": "response.create",
            "response": {"output_modalities": ["audio"]},
        }))

    def _next_reference_timestamp(self) -> int:
        """Generate unique, frame-spaced monotonic timestamps for BinaryProtocol v2."""
        now = int(time.monotonic() * 1000) & 0xFFFFFFFF
        previous = self._last_reference_timestamp
        if previous is not None:
            elapsed = TimestampedEchoSuppressor._timestamp_distance(now, previous)
            if elapsed < self.codec.frame_duration_ms:
                now = (previous + self.codec.frame_duration_ms) & 0xFFFFFFFF
        self._last_reference_timestamp = now
        return now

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
        try:
            first = json.loads(await asyncio.wait_for(upstream.recv(), timeout=15))
            if first.get("type") != "session.created":
                raise RealtimeSessionError(
                    f"Realtime did not create a session: {first.get('type')}"
                )

            instructions = self.settings.nostromo_instructions
            if self.memory_store is not None:
                remembered_context = self.memory_store.build_context(self.device_id)
                if remembered_context:
                    instructions += "\n\n" + remembered_context

            session = {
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
            }
            if self.memory_store is not None:
                session["tools"] = _memory_tools()
                session["tool_choice"] = "auto"

            await upstream.send(json.dumps({"type": "session.update", "session": session}))

            async with asyncio.timeout(15):
                while True:
                    event = json.loads(await upstream.recv())
                    if event.get("type") == "session.updated":
                        break
                    if event.get("type") == "error":
                        detail = event.get("error", {}).get(
                            "message", "unknown configuration error"
                        )
                        raise RealtimeSessionError(detail)
            return upstream
        except BaseException:
            try:
                await upstream.close()
            except Exception:
                logger.exception("Failed to close Realtime socket after session setup failure")
            raise

    async def _device_to_realtime(self) -> None:
        while True:
            message = await self.device_ws.receive()
            if message["type"] == "websocket.disconnect":
                return
            if message.get("bytes") is not None:
                packet = parse_audio_packet(message["bytes"], self.protocol_version)
                pcm16 = self.codec.decode_opus_to_pcm16(packet.payload)
                if self.aec is not None and packet.timestamp_ms:
                    pcm16 = self.aec.process(packet.timestamp_ms, pcm16)
                pcm24 = self.codec.pcm16_to_realtime_pcm(pcm16)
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
                    await self._set_tts("interrupt" if self.protocol_version == 2 else "stop")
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
                if self.tts_active:
                    await self._set_tts("interrupt" if self.protocol_version == 2 else "stop")
            elif event_type == "response.created":
                self.codec.reset_output_buffer()
            elif event_type == "response.output_audio.delta":
                await self._set_tts("start")
                pcm24 = base64.b64decode(event.get("delta", ""))
                for opus_packet, reference_pcm16 in self.codec.realtime_pcm_to_frames(pcm24):
                    timestamp_ms = None
                    if self.aec is not None:
                        timestamp_ms = self._next_reference_timestamp()
                        self.aec.remember_reference(timestamp_ms, reference_pcm16)
                    await self.device_ws.send_bytes(
                        pack_audio_packet(opus_packet, self.protocol_version, timestamp_ms)
                    )
            elif event_type == "response.done":
                response = event.get("response") or {}
                response_status = response.get("status", "")
                if response_status in {"completed", "incomplete"}:
                    for opus_packet, reference_pcm16 in self.codec.finish_output_frames():
                        timestamp_ms = None
                        if self.aec is not None:
                            timestamp_ms = int(asyncio.get_running_loop().time() * 1000) & 0xFFFFFFFF
                            self.aec.remember_reference(timestamp_ms, reference_pcm16)
                        await self.device_ws.send_bytes(
                            pack_audio_packet(opus_packet, self.protocol_version, timestamp_ms)
                        )
                else:
                    self.codec.reset_output_buffer()
                await self._set_tts("stop")
                await self._execute_function_calls(event)
            elif event_type == "error":
                error = event.get("error", {})
                logger.error("Realtime API error: %s", error.get("message", "unknown error"))
                await self._set_tts("stop")
                raise RealtimeSessionError(error.get("message", "Realtime API error"))

    async def run(self) -> None:
        self._upstream = await self._connect_realtime()
        tasks: set[asyncio.Task] = set()
        try:
            tasks = {
                asyncio.create_task(self._device_to_realtime(), name="device-audio-reader"),
                asyncio.create_task(self._realtime_to_device(), name="realtime-audio-reader"),
            }
            done, _pending = await asyncio.wait(
                tasks, return_when=asyncio.FIRST_COMPLETED
            )
            for task in done:
                exception = task.exception()
                if exception is not None:
                    raise exception
        finally:
            # A device disconnect or an upstream failure must stop both directions.
            for task in tasks:
                if not task.done():
                    task.cancel()
            if tasks:
                await asyncio.gather(*tasks, return_exceptions=True)

            if self.tts_active:
                try:
                    await self._set_tts("stop")
                except Exception:
                    logger.debug("Could not send final TTS stop to disconnected device", exc_info=True)

            if self.aec is not None:
                self.aec.clear()

            if self._upstream is not None:
                try:
                    await self._upstream.close()
                except Exception:
                    logger.warning("Failed to close Realtime socket cleanly", exc_info=True)
                finally:
                    self._upstream = None
