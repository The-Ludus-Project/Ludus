"""Optional TVCG 29(8) phrase-identity check (kept outside the main C6 validation gate)."""
import array
import json
import math
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import wave

RATE = 48000
BEAT = RATE // 2
BAR = RATE * 2
TRANSITION_FRAME = BAR * 2
EXPLORE_ACCENT_OFFSET = 0
ARRIVE_ACCENT_OFFSET = BEAT
ACCENT_LEVEL = 20000


def write_phrase_fixture(root):
    root.mkdir(parents=True, exist_ok=True)
    specs = (
        ("explore", (220.0, 261.63, 329.63, 392.0), EXPLORE_ACCENT_OFFSET, ACCENT_LEVEL),
        ("arrive", (293.66, 349.23, 440.0, 523.25), ARRIVE_ACCENT_OFFSET, -ACCENT_LEVEL),
    )
    resources = []
    sections = []
    for name, notes, accent_offset, accent_value in specs:
        pcm = bytearray()
        for frame in range(BAR):
            beat, offset = divmod(frame, BEAT)
            envelope = min(1.0, offset / 240, (BEAT - offset) / 240)
            left = round(9000 * envelope * math.sin(2 * math.pi * notes[beat] * offset / RATE))
            right = accent_value if frame == accent_offset else 0
            pcm.extend(struct.pack("<hh", left, right))
        with wave.open(str(root / f"{name}.wav"), "wb") as output:
            output.setparams((2, 2, RATE, BAR, "NONE", "not compressed"))
            output.writeframes(pcm)
        resources.append({"id": f"source/{name}", "kind": "audio-source", "path": f"{name}.wav"})
        sections.append({
            "id": name,
            "loop_begin_frame": 0,
            "loop_end_frame": BAR,
            "layers": [{"source": f"source/{name}", "gain_curve": [[0, 1], [1, 1]]}],
        })
    score = {
        "version": 2,
        "id": "music/phrase",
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
        "transitions": [{"from": "explore", "to": "arrive", "quantize": "bar", "fade_frames": 0}],
        "layer_ramp_frames": 240,
        "max_stingers": 0,
        "stingers": [],
    }
    resources.append({"id": score["id"], "kind": "music", "path": "phrase.json"})
    for filename, value in (("phrase.json", score), ("catalog.json", {"version": 1, "resources": resources})):
        (root / filename).write_text(json.dumps(value, indent=2) + "\n", encoding="utf-8")


def verify(executable, content_dir, output_dir):
    content_dir = Path(content_dir)
    output_dir = Path(output_dir)
    output_dir.mkdir(parents=True, exist_ok=True)
    write_phrase_fixture(content_dir)
    report_path = output_dir / "phrase-identity-report.json"
    wav_path = output_dir / "phrase-identity.wav"
    with tempfile.TemporaryDirectory(dir=output_dir) as directory:
        raw_path = Path(directory) / "phrase.f32"
        subprocess.run([executable, str(content_dir), str(raw_path), str(report_path)], check=True)
        samples = array.array("f")
        samples.frombytes(raw_path.read_bytes())
    pcm = array.array("h", (round(max(-1.0, min(1.0, value)) * 32767) for value in samples))
    if sys.byteorder != "little":
        pcm.byteswap()
    with wave.open(str(wav_path), "wb") as rendered:
        rendered.setparams((2, 2, RATE, len(samples) // 2, "NONE", "not compressed"))
        rendered.writeframes(pcm.tobytes())

    report = json.loads(report_path.read_text(encoding="utf-8"))
    with wave.open(str(wav_path), "rb") as rendered:
        data = array.array("h", rendered.readframes(rendered.getnframes()))
    if sys.byteorder != "little":
        data.byteswap()
    right = data[1::2]
    positives = [frame for frame, value in enumerate(right) if value > 6000]
    negatives = [frame for frame, value in enumerate(right) if value < -6000]
    if positives != [0, BAR] or negatives != [TRANSITION_FRAME + ARRIVE_ACCENT_OFFSET]:
        raise ValueError(f"Unexpected phrase accents: positives={positives}, negatives={negatives}")

    for cadence in report["cadences"]:
        if cadence["wrong_section_cues"] != 0 or cadence["duplicate_cues"] != 0:
            raise ValueError(f"Phrase identity errors: {cadence}")
        if cadence["max_audio_offset_frames"] != 0 or cadence["control_wrong_section_cues"] != 1:
            raise ValueError(f"Unexpected offset or control result: {cadence}")
        for marker in cadence["markers"]:
            latency = marker["presented_frame"] - marker["source_frame"]
            if latency < 0 or latency >= cadence["cadence_frames"]:
                raise ValueError(f"Presentation latency out of bounds: {marker} for {cadence['cadence_frames']}")
    print(f"Verified optional phrase-identity fixture across {len(report['cadences'])} cadences in {output_dir}")


if __name__ == "__main__":
    verify(sys.argv[1], sys.argv[2], Path(sys.argv[3]))
