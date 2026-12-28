import numpy as np
import pytest

from companion_cloud.audio import AudioCodecError, OpusPcmBridge


def test_rejects_unsupported_opus_frame_duration():
    with pytest.raises(AudioCodecError):
        OpusPcmBridge(frame_duration_ms=30)


def test_opus_pcm_bridge_encodes_a_realtime_frame():
    codec = OpusPcmBridge(frame_duration_ms=20)
    # 20 ms at 24 kHz is 480 mono samples.
    source = np.zeros(24000 // 50, dtype="<i2").tobytes()
    packets = codec.realtime_pcm_to_opus(source)
    assert len(packets) == 1
    assert packets[0]
    decoded = codec.opus_to_realtime_pcm(packets[0])
    assert len(decoded) > 0


def test_output_buffer_can_be_flushed_on_interruption():
    codec = OpusPcmBridge(frame_duration_ms=20)
    # 10 ms at 24 kHz becomes 160 samples at 16 kHz, less than one 20 ms Opus frame.
    half_frame = np.zeros(240, dtype="<i2").tobytes()
    assert codec.realtime_pcm_to_opus(half_frame) == []
    assert codec._output_pcm.size > 0
    codec.reset_output_buffer()
    assert codec._output_pcm.size == 0
    assert codec._odd_byte == b""
