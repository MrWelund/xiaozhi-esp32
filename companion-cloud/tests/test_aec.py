import numpy as np

from companion_cloud.aec import TimestampedEchoSuppressor


def test_timestamped_aec_removes_a_reference_dominated_echo():
    sample_rate = 16000
    samples = np.arange(960, dtype=np.float32)
    reference = (7000 * np.sin(2 * np.pi * 440 * samples / sample_rate)).astype("<i2")
    microphone = (reference.astype(np.float32) * 0.72).astype("<i2")

    aec = TimestampedEchoSuppressor(min_similarity=0.8)
    aec.remember_reference(123456, reference.tobytes())
    cleaned = np.frombuffer(aec.process(123456, microphone.tobytes()), dtype="<i2")

    assert cleaned.size == microphone.size
    assert np.sqrt(np.mean(cleaned.astype(np.float32) ** 2)) < (
        np.sqrt(np.mean(microphone.astype(np.float32) ** 2)) * 0.25
    )


def test_timestamped_aec_bypasses_missing_or_unrelated_reference():
    samples = np.arange(960, dtype=np.float32)
    reference = (7000 * np.sin(2 * np.pi * 440 * samples / 16000)).astype("<i2")
    microphone = (5000 * np.sin(2 * np.pi * 1700 * samples / 16000)).astype("<i2")
    aec = TimestampedEchoSuppressor(min_similarity=0.92)
    aec.remember_reference(5000, reference.tobytes())

    assert aec.process(7000, microphone.tobytes()) == microphone.tobytes()
    assert aec.process(5000, microphone.tobytes()) == microphone.tobytes()


def test_reference_cache_handles_32bit_timestamp_wraparound():
    reference = np.zeros(960, dtype="<i2")
    aec = TimestampedEchoSuppressor()
    aec.remember_reference(0xFFFFFFF0, reference.tobytes())
    assert aec._matching_reference(0x00000010) is not None


def test_reference_cache_is_bounded():
    reference = np.zeros(960, dtype="<i2")
    aec = TimestampedEchoSuppressor(max_reference_frames=4)
    for timestamp in range(10):
        aec.remember_reference(timestamp * 60, reference.tobytes())
    assert len(aec._references) == 4
