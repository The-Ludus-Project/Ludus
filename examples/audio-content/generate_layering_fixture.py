"""Generate the aligned two-stem C6 shared-clock layering fixture at 48 kHz."""
import json
import math
from pathlib import Path
import struct
import sys
import wave

RATE = 48000
# At 120 quarter notes/minute one 4/4 bar lasts two seconds (96,000 frames).
BEAT = RATE // 2
BAR = RATE * 2
STEM0_PRE_TRANSIENT = 12000
STEM1_PRE_TRANSIENT = 18000
INTENSITY_FRAME = BEAT
LAYER_RAMP_FRAMES = 240
STEM0_POST_TRANSIENT = BEAT + 4000
STEM1_POST_TRANSIENT = BEAT + 6000
TRANSITION_FRAME = BEAT * 2
INCOMING_BASE_MARKER_OFFSET = 384
INCOMING_LAYER_MARKER_OFFSET = 6000
STINGER_FRAME = BEAT * 3
STINGER_MARKER_OFFSET = 512

STEM_TRANSIENT = 16000
MARKER_TRANSIENT = 20000
BASE_NOTES = ((220.0, 261.63, 329.63, 392.0), (293.66, 349.23, 440.0, 523.25))
LAYER_NOTES = ((554.37, 659.25, 783.99, 987.77), (587.33, 698.46, 880.0, 1046.50))


def write_stereo_wav(path, frames):
    pcm = bytearray()
    for left, right in frames:
        pcm.extend(struct.pack("<hh", max(-32767, min(32767, left)), max(-32767, min(32767, right))))
    with wave.open(str(path), "wb") as output:
        output.setparams((2, 2, RATE, len(frames), "NONE", "not compressed"))
        output.writeframes(pcm)


def build_stem(notes, amplitude, right_markers):
    frames = []
    for frame in range(2 * BAR):
        beat, offset = divmod(frame % BAR, BEAT)
        frequency = notes[beat]
        envelope = min(1.0, offset / 240, (BEAT - offset) / 240)
        left = round(amplitude * envelope * math.sin(2 * math.pi * frequency * offset / RATE))
        right = right_markers.get(frame, 0)
        frames.append((left, right))
    return frames


def build_stinger():
    length = BEAT // 2
    frames = []
    for frame in range(length):
        envelope = min(1.0, frame / 64) * math.exp(-frame / 3600.0)
        left = round(6000 * envelope * math.sin(2 * math.pi * 1318.51 * frame / RATE))
        right = -MARKER_TRANSIENT if frame == STINGER_MARKER_OFFSET else 0
        frames.append((left, right))
    return frames


def generate(root):
    root.mkdir(parents=True, exist_ok=True)
    stem_specs = (
        ("explore-base", BASE_NOTES[0], 9000, {STEM0_PRE_TRANSIENT: STEM_TRANSIENT, STEM0_POST_TRANSIENT: STEM_TRANSIENT}),
        ("explore-layer", LAYER_NOTES[0], 6000, {STEM1_PRE_TRANSIENT: STEM_TRANSIENT, STEM1_POST_TRANSIENT: STEM_TRANSIENT}),
        ("arrive-base", BASE_NOTES[1], 9000, {INCOMING_BASE_MARKER_OFFSET: MARKER_TRANSIENT}),
        ("arrive-layer", LAYER_NOTES[1], 6000, {INCOMING_LAYER_MARKER_OFFSET: STEM_TRANSIENT}),
    )
    resources = []
    for name, notes, amplitude, markers in stem_specs:
        write_stereo_wav(root / f"{name}.wav", build_stem(notes, amplitude, markers))
        resources.append({"id": f"source/{name}", "kind": "audio-source", "path": f"{name}.wav"})
    write_stereo_wav(root / "stinger.wav", build_stinger())
    resources.append({"id": "source/stinger", "kind": "audio-source", "path": "stinger.wav"})

    sections = []
    for name in ("explore", "arrive"):
        sections.append({
            "id": name,
            "loop_begin_frame": BAR,
            "loop_end_frame": 2 * BAR,
            "layers": [
                {"source": f"source/{name}-base", "gain_curve": [[0, 1], [1, 1]]},
                {"source": f"source/{name}-layer", "gain_curve": [[0, 0], [1, 0.5]]},
            ],
        })

    score = {
        "version": 2,
        "id": "music/layered",
        "bus": "music",
        "priority": 6,
        "gain": 1,
        "tempo": {"numerator": 120, "denominator": 1},
        "meter": {"beats": 4, "unit": 4},
        "initial_state": "exploring",
        "states": [
            {"id": "exploring", "section": "explore"},
            {"id": "arrived", "section": "arrive"},
        ],
        "sections": sections,
        "transitions": [{"from": "explore", "to": "arrive", "quantize": "beat", "fade_frames": 0}],
        "layer_ramp_frames": LAYER_RAMP_FRAMES,
        "max_stingers": 1,
        "stingers": [{"id": "stinger", "sound": "sound/stinger", "quantize": "beat"}],
    }
    sound = {
        "version": 1,
        "id": "sound/stinger",
        "bus": "music",
        "group": "accents",
        "priority": 6,
        "gain": 1,
        "rate": 1,
        "spatial": {"mode": "none", "min_distance": 1, "max_distance": 100},
        "loop": {"enabled": False, "begin_frame": 0, "end_frame": 0},
        "policy": {"cooldown_ms": 0, "suppress_while_active": False},
        "variations": ["source/stinger"],
    }
    resources.append({"id": sound["id"], "kind": "sound", "path": "stinger.json"})
    resources.append({"id": score["id"], "kind": "music", "path": "layered.json"})
    catalog = {"version": 1, "resources": resources}
    for filename, value in (("stinger.json", sound), ("layered.json", score), ("catalog.json", catalog)):
        (root / filename).write_text(json.dumps(value, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    generate(Path(sys.argv[1]))
