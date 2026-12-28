from __future__ import annotations

import numpy as np
import opuslib
import soxr


class AudioCodecError(RuntimeError):
    pass


class OpusPcmBridge:
    """Converts the device's mono Opus/16 kHz frames to/from Realtime PCM16/24 kHz."""

    DEVICE_RATE = 16000
    REALTIME_RATE = 24000

    def __init__(self, frame_duration_ms: int = 60) -> None:
        if frame_duration_ms not in (10, 20, 40, 60):
            raise AudioCodecError(f"unsupported Opus frame duration: {frame_duration_ms} ms")
        self.frame_duration_ms = frame_duration_ms
        self.frame_samples = self.DEVICE_RATE * frame_duration_ms // 1000
        self.decoder = opuslib.Decoder(self.DEVICE_RATE, 1)
        self.encoder = opuslib.Encoder(self.DEVICE_RATE, 1, opuslib.APPLICATION_VOIP)
        self._output_pcm = np.empty(0, dtype=np.int16)
        self._odd_byte = b""

    @staticmethod
    def _resample(samples: np.ndarray, source_rate: int, target_rate: int) -> np.ndarray:
        if samples.size == 0:
            return np.empty(0, dtype=np.int16)
        converted = soxr.resample(
            samples.astype(np.float32), source_rate, target_rate, quality="MQ"
        )
        return np.clip(np.rint(converted), -32768, 32767).astype(np.int16)

    def reset_output_buffer(self) -> None:
        """Discard partial PCM samples from an interrupted assistant response."""
        self._output_pcm = np.empty(0, dtype=np.int16)
        self._odd_byte = b""

    def opus_to_realtime_pcm(self, packet: bytes) -> bytes:
        try:
            pcm = self.decoder.decode(packet, self.frame_samples, False)
        except Exception as exc:
            raise AudioCodecError("failed to decode device Opus frame") from exc
        samples = np.frombuffer(pcm, dtype="<i2")
        resampled = self._resample(samples, self.DEVICE_RATE, self.REALTIME_RATE)
        return resampled.astype("<i2", copy=False).tobytes()

    def realtime_pcm_to_opus(self, pcm24: bytes) -> list[bytes]:
        if not pcm24:
            return []
        data = self._odd_byte + pcm24
        complete_size = len(data) - (len(data) % 2)
        self._odd_byte = data[complete_size:]
        if complete_size == 0:
            return []
        samples24 = np.frombuffer(data[:complete_size], dtype="<i2")
        samples16 = self._resample(samples24, self.REALTIME_RATE, self.DEVICE_RATE)
        self._output_pcm = np.concatenate((self._output_pcm, samples16))

        packets: list[bytes] = []
        while self._output_pcm.size >= self.frame_samples:
            frame = self._output_pcm[: self.frame_samples]
            self._output_pcm = self._output_pcm[self.frame_samples :]
            try:
                encoded = self.encoder.encode(frame.astype("<i2", copy=False).tobytes(), self.frame_samples)
            except Exception as exc:
                raise AudioCodecError("failed to encode Realtime audio as Opus") from exc
            packets.append(encoded)
        return packets
