from __future__ import annotations

from collections import OrderedDict

import numpy as np


class TimestampedEchoSuppressor:
    """Experimental timestamp-aligned spectral echo suppression for protocol v2.

    This is a conservative prototype, not a replacement for a production AEC3.
    It keeps exact 16 kHz PCM frames sent to the speaker, then uses the timestamp
    echoed by firmware server-AEC builds to find a matching microphone reference.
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
        while len(self._references) > self.max_reference_frames:
            self._references.popitem(last=False)

    def clear(self) -> None:
        self._references.clear()

    def _candidate_references(self, timestamp_ms: int) -> list[np.ndarray]:
        timestamp = int(timestamp_ms) & 0xFFFFFFFF
        candidates = [
            (abs(self._timestamp_distance(reference_timestamp, timestamp)), reference)
            for reference_timestamp, reference in self._references.items()
        ]
        candidates = [
            (distance, reference)
            for distance, reference in candidates
            if distance <= self.max_timestamp_distance_ms
        ]
        candidates.sort(key=lambda item: item[0])
        return [reference for _distance, reference in candidates[:5]]

    def process(self, timestamp_ms: int, pcm16: bytes) -> bytes:
        """Suppress likely speaker echo while leaving uncorrelated near-end speech intact."""
        if not pcm16:
            return pcm16
        microphone_original = np.frombuffer(pcm16, dtype="<i2")
        microphone = microphone_original.astype(np.float32)
        mic_rms = float(np.sqrt(np.mean(microphone * microphone)))
        if mic_rms < 100.0:
            return pcm16

        best_similarity = -1.0
        best_reference = None
        best_size = 0
        best_mic_fft = None
        best_ref_fft = None
        best_mic_mag = None
        best_ref_mag = None

        for reference_samples in self._candidate_references(timestamp_ms):
            size = min(microphone.size, reference_samples.size)
            if size < 160:
                continue
            reference = reference_samples[:size].astype(np.float32)
            ref_rms = float(np.sqrt(np.mean(reference * reference)))
            if ref_rms < 50.0:
                continue

            window = np.hanning(size)
            mic_fft = np.fft.rfft(microphone[:size] * window)
            ref_fft = np.fft.rfft(reference * window)
            mic_mag = np.abs(mic_fft)
            ref_mag = np.abs(ref_fft)
            similarity = float(
                np.dot(mic_mag, ref_mag)
                / (np.linalg.norm(mic_mag) * np.linalg.norm(ref_mag) + 1e-8)
            )
            if similarity > best_similarity:
                best_similarity = similarity
                best_reference = reference
                best_size = size
                best_mic_fft = mic_fft
                best_ref_fft = ref_fft
                best_mic_mag = mic_mag
                best_ref_mag = ref_mag

        if (
            best_reference is None
            or best_similarity < self.min_similarity
            or best_mic_fft is None
            or best_ref_fft is None
            or best_mic_mag is None
            or best_ref_mag is None
        ):
            return pcm16

        ref_rms = float(np.sqrt(np.mean(best_reference * best_reference)))
        scale = float(
            np.dot(best_mic_mag, best_ref_mag)
            / (np.dot(best_ref_mag, best_ref_mag) + 1e-8)
        )
        # Limit the subtraction gain. The residual floor avoids hard spectral holes.
        subtraction = best_ref_mag * scale * 1.20
        cleaned_magnitude = np.maximum(best_mic_mag - subtraction, best_mic_mag * 0.12)
        cleaned = np.fft.irfft(
            cleaned_magnitude * np.exp(1j * np.angle(best_mic_fft)),
            n=best_size,
        )

        # Additional attenuation only for a very high-confidence, reference-dominated frame.
        if best_similarity >= 0.985 and ref_rms > 500:
            cleaned *= 0.35

        cleaned = np.clip(np.rint(cleaned), -32768, 32767).astype("<i2")
        if best_size < microphone_original.size:
            cleaned = np.pad(
                cleaned,
                (0, microphone_original.size - cleaned.size),
            )
        return cleaned.tobytes()
