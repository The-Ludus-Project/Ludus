"""Run the shared-clock layering fixture, retain WAVs and independently verify PCM vs trace."""
import array
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import wave

from generate_layering_fixture import (
    INCOMING_BASE_MARKER_OFFSET,
    INCOMING_LAYER_MARKER_OFFSET,
    INTENSITY_FRAME,
    LAYER_RAMP_FRAMES,
    MARKER_TRANSIENT,
    RATE,
    STEM0_POST_TRANSIENT,
    STEM0_PRE_TRANSIENT,
    STEM1_POST_TRANSIENT,
    STEM1_PRE_TRANSIENT,
    STEM_TRANSIENT,
    STINGER_FRAME,
    STINGER_MARKER_OFFSET,
    TRANSITION_FRAME,
)


# ma_linear_resampler introduces a documented 1-frame interpolation latency at unity rate
# (ma_linear_resampler_get_output_latency == 1), whereas streamed stems bypass it.
RESIDENT_RESAMPLER_LATENCY_FRAMES = 1


def read_wav_stereo(path):
    with wave.open(str(path), "rb") as source:
        if source.getnchannels() != 2 or source.getframerate() != RATE or source.getsampwidth() != 2:
            raise ValueError(f"Unexpected WAV format in {path}")
        samples = array.array("h", source.readframes(source.getnframes()))
    if sys.byteorder != "little":
        samples.byteswap()
    return samples[0::2], samples[1::2]


def write_wav_from_f32(raw_path, wav_path):
    samples = array.array("f")
    samples.frombytes(raw_path.read_bytes())
    pcm = array.array("h", (round(max(-1.0, min(1.0, value)) * 32767) for value in samples))
    if sys.byteorder != "little":
        pcm.byteswap()
    with wave.open(str(wav_path), "wb") as rendered:
        rendered.setparams((2, 2, RATE, len(samples) // 2, "NONE", "not compressed"))
        rendered.writeframes(pcm.tobytes())
    return samples


def check_right_spike(right, frame, expected_int16, tolerance_int16=4):
    actual = right[frame]
    if abs(actual - expected_int16) > tolerance_int16:
        raise ValueError(f"Right spike mismatch at frame {frame}: expected {expected_int16}, got {actual}")


def verify(executable, content, output_dir):
    output_dir.mkdir(parents=True, exist_ok=True)
    content = Path(content)
    trace_path = output_dir / "layering-trace.json"
    low_wav = output_dir / "layering-low-intensity.wav"
    high_wav = output_dir / "layering-high-intensity.wav"

    with tempfile.TemporaryDirectory(dir=output_dir) as directory:
        low_raw = Path(directory) / "low.f32"
        high_raw = Path(directory) / "high.f32"
        subprocess.run([executable, str(content), str(low_raw), str(high_raw), str(trace_path)], check=True)
        low_f32 = write_wav_from_f32(low_raw, low_wav)
        high_f32 = write_wav_from_f32(high_raw, high_wav)

    trace = json.loads(trace_path.read_text(encoding="utf-8"))
    runs = {run["label"]: run for run in trace["runs"]}
    low_run = runs["low"]
    high_run = runs["high"]

    if low_run["transition_applied_frame"] != TRANSITION_FRAME or high_run["transition_applied_frame"] != TRANSITION_FRAME:
        raise ValueError(f"Transition frames did not match {TRANSITION_FRAME}: {runs}")
    if low_run["stinger_applied_frame"] != STINGER_FRAME or high_run["stinger_applied_frame"] != STINGER_FRAME:
        raise ValueError(f"Stinger frames did not match {STINGER_FRAME}: {runs}")
    if low_run["transition_count"] != 1 or high_run["transition_count"] != 1:
        raise ValueError("Expected exactly one transition per run")
    if low_run["stinger_count"] != 1 or high_run["stinger_count"] != 1:
        raise ValueError("Expected exactly one stinger per run")

    low_left, low_right = read_wav_stereo(low_wav)
    high_left, high_right = read_wav_stereo(high_wav)
    explore_layer_left, _ = read_wav_stereo(content / "explore-layer.wav")
    arrive_layer_left, _ = read_wav_stereo(content / "arrive-layer.wav")

    # Verify independent stem transients from retained WAVs.
    incoming_marker = TRANSITION_FRAME + INCOMING_BASE_MARKER_OFFSET
    incoming_layer_marker = TRANSITION_FRAME + INCOMING_LAYER_MARKER_OFFSET
    stinger_marker = STINGER_FRAME + STINGER_MARKER_OFFSET + RESIDENT_RESAMPLER_LATENCY_FRAMES

    check_right_spike(low_right, STEM0_PRE_TRANSIENT, STEM_TRANSIENT)
    check_right_spike(low_right, STEM1_PRE_TRANSIENT, 0)
    check_right_spike(low_right, STEM0_POST_TRANSIENT, STEM_TRANSIENT)
    check_right_spike(low_right, STEM1_POST_TRANSIENT, 0)
    check_right_spike(low_right, incoming_marker, MARKER_TRANSIENT)
    check_right_spike(low_right, incoming_layer_marker, 0)
    check_right_spike(low_right, stinger_marker, -MARKER_TRANSIENT)

    check_right_spike(high_right, STEM0_PRE_TRANSIENT, STEM_TRANSIENT)
    check_right_spike(high_right, STEM1_PRE_TRANSIENT, 0)
    check_right_spike(high_right, STEM0_POST_TRANSIENT, STEM_TRANSIENT)
    check_right_spike(high_right, STEM1_POST_TRANSIENT, STEM_TRANSIENT // 2)
    check_right_spike(high_right, incoming_marker, MARKER_TRANSIENT)
    check_right_spike(high_right, incoming_layer_marker, STEM_TRANSIENT // 2)
    check_right_spike(high_right, stinger_marker, -MARKER_TRANSIENT)

    # Confirm exact marker sets from independent WAV reader agree with engine trace.
    low_pos = [frame for frame, value in enumerate(low_right) if value > 3276]
    high_pos = [frame for frame, value in enumerate(high_right) if value > 3276]
    low_neg = [frame for frame, value in enumerate(low_right) if value < -3276]
    high_neg = [frame for frame, value in enumerate(high_right) if value < -3276]

    expected_low_pos = [STEM0_PRE_TRANSIENT, STEM0_POST_TRANSIENT, incoming_marker]
    expected_high_pos = [
        STEM0_PRE_TRANSIENT,
        STEM0_POST_TRANSIENT,
        STEM1_POST_TRANSIENT,
        incoming_marker,
        incoming_layer_marker,
    ]
    if low_pos != expected_low_pos or high_pos != expected_high_pos:
        raise ValueError(f"Unexpected positive PCM markers: low={low_pos}, high={high_pos}")
    if low_neg != [stinger_marker] or high_neg != [stinger_marker]:
        raise ValueError(f"Unexpected negative stinger markers: low={low_neg}, high={high_neg}")
    if low_run["positive_markers"] != low_pos or high_run["positive_markers"] != high_pos:
        raise ValueError("Trace positive markers disagreed with WAV PCM")
    if low_run["negative_markers"] != low_neg or high_run["negative_markers"] != high_neg:
        raise ValueError("Trace negative markers disagreed with WAV PCM")

    # Verify pre-intensity identity and exact authored 240-frame linear gain ramp on left channel.
    ramp_tolerance = 0.00005
    max_ramp_error = 0.0
    for frame in range(INTENSITY_FRAME):
        if low_left[frame] != high_left[frame] or low_right[frame] != high_right[frame]:
            raise ValueError(f"Pre-intensity mismatch at frame {frame}")
    for frame in range(INTENSITY_FRAME, TRANSITION_FRAME):
        elapsed = frame - INTENSITY_FRAME + 1
        fraction = min(elapsed, LAYER_RAMP_FRAMES) / LAYER_RAMP_FRAMES
        expected_delta = (explore_layer_left[frame] / 32767.0) * 0.5 * fraction
        actual_delta = high_f32[frame * 2] - low_f32[frame * 2]
        error = abs(actual_delta - expected_delta)
        max_ramp_error = max(max_ramp_error, error)
        if error > ramp_tolerance:
            raise ValueError(f"Layer ramp mismatch at frame {frame}: expected {expected_delta}, got {actual_delta}")

    # Verify intensity propagates continuously across the quantized transition boundary.
    max_incoming_error = 0.0
    for frame in range(TRANSITION_FRAME, len(low_left)):
        source_frame = frame - TRANSITION_FRAME
        expected_delta = (arrive_layer_left[source_frame] / 32767.0) * 0.5
        actual_delta = high_f32[frame * 2] - low_f32[frame * 2]
        error = abs(actual_delta - expected_delta)
        max_incoming_error = max(max_incoming_error, error)
        if error > ramp_tolerance:
            raise ValueError(f"Incoming layer continuity mismatch at frame {frame}: expected {expected_delta}, got {actual_delta}")

    print(
        f"Verified shared-clock layering: transition={TRANSITION_FRAME}, stinger={stinger_marker}, "
        f"max_ramp_error={max_ramp_error:.6f}, max_incoming_error={max_incoming_error:.6f}, "
        f"wavs=({low_wav.name}, {high_wav.name})"
    )


if __name__ == "__main__":
    verify(sys.argv[1], sys.argv[2], Path(sys.argv[3]))
