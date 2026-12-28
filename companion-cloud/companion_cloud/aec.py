from __future__ import annotations

from collections import OrderedDict

import numpy as np


class TimestampedEchoSuppressor:
    """Experimental timestamp-aligned spectral echo suppression for protocol v2.

    This is a conservative prototype, not a replacement for a production AEC3.
    It keeps the exact 16 kHz PCM frames sent to the speaker, then uses the
    timestamp echoed by firmware server-AEC builds to find the corresponding
    reference frame for microphone audio.
    """

    def __init__(
        self,
        max_reference_frames: int = 32,
        max_timestamp_distance_ms: int = 180,
        min_similarity: float = 0.90,
    ) -> None:
        self.max_reference_frames = max(4, max_reference_frames)
        self.max_timestamp_distance_ms = max(60, max_timestamp_distance_ms)
        self.min_similarity = min(max(min_similarity, 0.0), 1.0)
        self._references: OrderedDict[int, np.ndarray] = OrderedDict()
        self._last_timestamp: int | None = None

    @staticmethod
    def _timestamp_distance(left: int, right: int) -> int:
        """Signed 32-bit modular millisecond difference."""
        delta = (int(left) - int(right)) & 0xFFFFFFFF
        if delta >= 0x80000000:
            delta -= 0x100000000
        return delta

    def remember_reference(self, timestamp_ms: int, pcm16: bytes) -> None:
        samples = np.frombuffer(pcm16, dtype="<i2").astype(np.int16, copy=True)
        if samples.size == 0:
            return
        timestamp = int(timestamp_ms) & 0xFFFFFFFF
        self._references[timestamp] = samples
        self._references.move_to_end(timestamp)
        self._last_timestamp = timestamp
        while len(self._references) > self.max_reference_frames:
            self._references.popitem(last=False)

    def clear(self) -> None:
        self._references.clear()
        self._last_timestamp = None

    def _matching_reference(self, timestamp_ms: int) -> np.ndarray | None:
        if not self._references:
            return None
        timestamp = int(timestamp_ms) & 0xFFFFFFFF
        candidates = sorted(
            self._references.items(),
            key=lambda item: abs(self._timestamp_distance(item[0], timestamp)),
        )
        reference_timestamp, reference = candidates[0]
        if abs(self._timestamp_distance(reference_timestamp, timestamp)) > self.max_timestamp_distance_ms:
            return None
        return reference

    def process(self, timestamp_ms: int, pcm16: bytes) -> bytes:
        """Suppress likely speaker echo while leaving uncorrelated near-end speech intact."""
        if not pcm16:
            return pcm16
        reference = self._matching_reference(timestamp_ms)
        if reference is None:
            return pcm16

        microphone = np.frombuffer(pcm16, dtype="<i2").astype(np.float32)
        reference = reference.astype(np.float32)
        size = min(microphone.size, reference.size)
        if size < 160:
            return pcm16
        microphone = microphone[:size]
        reference = reference[:size]

        mic_rms = float(np.sqrt(np.mean(microphone * microphone)))
        ref_rms = float(np.sqrt(np.mean(reference * reference)))
        if mic_rms < 100.0 or ref_rms < 50.0:
            return pcm16

        window = np.hanning(size)
        mic_fft = np.fft.rfft(microphone * window)
        ref_fft = np.fft.rfft(reference * window)
        mic_mag = np.abs(mic_fft)
        ref_mag = np.abs(ref_fft)

        # Spectral-shape similarity is more useful here than time-domain correlation,
        # because the microphone hears the speaker through an acoustic room path.
        similarity = float(
            np.dot(mic_mag, ref_mag)
            / (np.linalg.norm(mic_mag) * np.linalg.norm(ref_mag) + 1e-8)
        )
        if similarity < self.min_similarity:
            return pcm16

        scale = float(
            np.dot(mic_mag, ref_mag) / (np.dot(ref_mag, ref_mag) + 1e-8)
        )
        # Limit the subtraction gain. The residual floor avoids hard spectral holes.
        subtraction = ref_mag * scale * 1.20
        cleaned_magnitude = np.maximum(mic_mag - subtraction, mic_mag * 0.12)
        cleaned = np.fft.irfft(cleaned_magnitude * np.exp(1j * np.angle(mic_fft)), n=size)

        # Additional attenuation only for a very high-confidence, reference-dominated frame.
        if similarity >= 0.985 and ref_rms > 500:
            cleaned *= 0.35

        cleaned = np.clip(np.rint(cleaned), -32768, 32767).astype("<i2")
        if microphone.size < np.frombuffer(pcm16, dtype="<i2").size:
            original = np.frombuffer(pcm16, dtype="<i2")
            cleaned = np.pad(cleaned, (0, original.size - cleaned.size))
        return cleaned.tobytes()
