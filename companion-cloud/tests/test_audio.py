import numpy as np
import pytest

from companion_cloud.audio import AudioCodecError, OpusPcmBridge


def test_rejects_unsupported_opus_frame_duration():
    with pytest.raises(AudioCodecError):
        OpusPcmBridge(frame_duration_ms=30)


def test_streaming_resampler_flushes_a_complete_opus_frame():
    codec = OpusPcmBridge(frame_duration_ms=20)
    # 20 ms at 24 kHz resamples to one 20 ms mono Opus frame at 16 kHz.
    source = np.zeros(24000 // 50, dtype="<i2").tobytes()
    packets = codec.realtime_pcm_to_opus(source)
    packets.extend(codec.finish_output_response())
    assert len(packets) == 1
    assert packets[0]


def test_streaming_resampler_preserves_state_between_audio_chunks():
    codec = OpusPcmBridge(frame_duration_ms=20)
    ten_ms = np.zeros(240, dtype="<i2").tobytes()
    packets = codec.realtime_pcm_to_opus(ten_ms)
    packets.extend(codec.realtime_pcm_to_opus(ten_ms))
    packets.extend(codec.finish_output_response())
    assert len(packets) == 1
    assert packets[0]


def test_realtime_audio_frames_keep_matching_pcm_reference():
    codec = OpusPcmBridge(frame_duration_ms=20)
    source = np.zeros(24000 // 50, dtype="<i2").tobytes()
    frames = codec.realtime_pcm_to_frames(source)
    frames.extend(codec.finish_output_frames())
    assert len(frames) == 1
    opus, pcm16 = frames[0]
    assert opus
    assert len(pcm16) == 320 * 2


def test_output_buffer_can_be_flushed_on_interruption():
    codec = OpusPcmBridge(frame_duration_ms=20)
    # 10 ms cannot complete the device's 20 ms Opus frame.
    half_frame = np.zeros(240, dtype="<i2").tobytes()
    assert codec.realtime_pcm_to_opus(half_frame) == []
    codec.reset_output_buffer()
    assert codec._output_pcm.size == 0
    assert codec._odd_byte == b""
