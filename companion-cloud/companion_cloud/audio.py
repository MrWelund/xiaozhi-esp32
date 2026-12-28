from __future__ import annotations

import numpy as np
import opuslib
import soxr


class AudioCodecError(RuntimeError):
    pass


class OpusPcmBridge:
    """Streaming mono Opus/16 kHz ↔ PCM16/24 kHz bridge for Realtime."""

    DEVICE_RATE = 16000
    REALTIME_RATE = 24000

    def __init__(self, frame_duration_ms: int = 60) -> None:
        if frame_duration_ms not in (10, 20, 40, 60):
            raise AudioCodecError(f"unsupported Opus frame duration: {frame_duration_ms} ms")
        self.frame_duration_ms = frame_duration_ms
        self.frame_samples = self.DEVICE_RATE * frame_duration_ms // 1000
        self.decoder = opuslib.Decoder(self.DEVICE_RATE, 1)
        self._make_output_encoder()
        self.input_resampler = self._make_resampler(self.DEVICE_RATE, self.REALTIME_RATE)
        self.output_resampler = self._make_resampler(self.REALTIME_RATE, self.DEVICE_RATE)
        self._output_pcm = np.empty(0, dtype=np.int16)
        self._odd_byte = b""

    @staticmethod
    def _make_resampler(source_rate: int, target_rate: int):
        return soxr.ResampleStream(
            source_rate,
            target_rate,
            1,
            dtype="int16",
            quality="MQ",
        )

    def _make_output_encoder(self) -> None:
        self.encoder = opuslib.Encoder(
            self.DEVICE_RATE, 1, opuslib.APPLICATION_VOIP
        )

    def decode_opus_to_pcm16(self, packet: bytes) -> bytes:
        try:
            pcm = self.decoder.decode(packet, self.frame_samples, False)
        except Exception as exc:
            raise AudioCodecError("failed to decode device Opus frame") from exc
        return np.frombuffer(pcm, dtype="<i2").astype(np.int16, copy=False).tobytes()

    def pcm16_to_realtime_pcm(self, pcm16: bytes) -> bytes:
        if not pcm16:
            return b""
        samples = np.frombuffer(pcm16, dtype="<i2")
        try:
            resampled = self.input_resampler.resample_chunk(
                samples.astype(np.int16, copy=False), last=False
            )
        except Exception as exc:
            raise AudioCodecError("failed to resample device PCM to Realtime rate") from exc
        return resampled.astype("<i2", copy=False).tobytes()

    def opus_to_realtime_pcm(self, packet: bytes) -> bytes:
        return self.pcm16_to_realtime_pcm(self.decode_opus_to_pcm16(packet))

    def _encode_available_frames(self) -> list[tuple[bytes, bytes]]:
        packets: list[tuple[bytes, bytes]] = []
        while self._output_pcm.size >= self.frame_samples:
            frame = self._output_pcm[: self.frame_samples].copy()
            self._output_pcm = self._output_pcm[self.frame_samples :]
            frame_bytes = frame.astype("<i2", copy=False).tobytes()
            try:
                encoded = self.encoder.encode(frame_bytes, self.frame_samples)
            except Exception as exc:
                raise AudioCodecError("failed to encode Realtime audio as Opus") from exc
            packets.append((encoded, frame_bytes))
        return packets

    def reset_output_buffer(self) -> None:
        """Drop partial audio and reset output resampling/Opus state after interruption."""
        self._output_pcm = np.empty(0, dtype=np.int16)
        self._odd_byte = b""
        self.output_resampler = self._make_resampler(
            self.REALTIME_RATE, self.DEVICE_RATE
        )
        self._make_output_encoder()

    def finish_output_frames(self) -> list[tuple[bytes, bytes]]:
        """Flush resampler delay and encode the final partial Opus frame for a completed reply."""
        try:
            tail = self.output_resampler.resample_chunk(
                np.empty(0, dtype=np.int16), last=True
            )
            if tail.size:
                self._output_pcm = np.concatenate((self._output_pcm, tail))
            packets = self._encode_available_frames()

            if self._output_pcm.size:
                # The device decoder only accepts complete fixed-duration Opus frames.
                # Zero-pad the final short tail so no spoken samples are silently dropped.
                frame = np.zeros(self.frame_samples, dtype=np.int16)
                count = min(self._output_pcm.size, self.frame_samples)
                frame[:count] = self._output_pcm[:count]
                frame_bytes = frame.astype("<i2", copy=False).tobytes()
                try:
                    packets.append((self.encoder.encode(frame_bytes, self.frame_samples), frame_bytes))
                except Exception as exc:
                    raise AudioCodecError("failed to encode final Realtime Opus frame") from exc
            return packets
        finally:
            self.reset_output_buffer()

    def finish_output_response(self) -> list[bytes]:
        """Compatibility helper returning only the Opus payloads."""
        return [packet for packet, _pcm16 in self.finish_output_frames()]

    def realtime_pcm_to_frames(self, pcm24: bytes) -> list[tuple[bytes, bytes]]:
        """Convert a Realtime chunk into (Opus payload, matching 16 kHz PCM reference) frames."""
        if not pcm24:
            return []
        data = self._odd_byte + pcm24
        complete_size = len(data) - (len(data) % 2)
        self._odd_byte = data[complete_size:]
        if complete_size == 0:
            return []

        samples24 = np.frombuffer(data[:complete_size], dtype="<i2")
        try:
            samples16 = self.output_resampler.resample_chunk(
                samples24.astype(np.int16, copy=False), last=False
            )
        except Exception as exc:
            raise AudioCodecError("failed to resample Realtime PCM audio") from exc

        if samples16.size:
            self._output_pcm = np.concatenate((self._output_pcm, samples16))
        return self._encode_available_frames()

    def realtime_pcm_to_opus(self, pcm24: bytes) -> list[bytes]:
        """Compatibility helper returning only the Opus payloads."""
        return [packet for packet, _pcm16 in self.realtime_pcm_to_frames(pcm24)]
