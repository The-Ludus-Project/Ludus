"""Exercise the production sound loader with a short, non-musical room chime."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import wave


def write_cue(root, looping=False, cooldown=0):
    root.mkdir()
    clip = root / "impact.wav"
    shutil.copyfile(Path(__file__).resolve().parents[1] / "room-cues/room.wav", clip)
    with wave.open(str(clip)) as source:
        end = source.getnframes() if looping else 0
    catalog = {"version": 1, "resources": [
        {"id": "sound/impact", "kind": "sound", "path": "impact.json"},
        {"id": "source/impact", "kind": "audio-source", "path": "impact.wav"},
    ]}
    sound = {
        "version": 1, "id": "sound/impact", "bus": "sfx", "group": "impacts", "priority": 4,
        "gain": 0.5, "rate": 1, "spatial": {"mode": "none", "min_distance": 1, "max_distance": 100},
        "loop": {"enabled": looping, "begin_frame": 0, "end_frame": end},
        "policy": {"cooldown_ms": cooldown, "suppress_while_active": False}, "variations": ["source/impact"],
    }
    (root / "catalog.json").write_text(json.dumps(catalog), encoding="utf-8")
    (root / "impact.json").write_text(json.dumps(sound), encoding="utf-8")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as temporary:
        directory = Path(temporary)
        write_cue(directory / "impact")
        write_cue(directory / "loop", looping=True)
        write_cue(directory / "cooldown", cooldown=30)
        subprocess.run([Path(sys.argv[1]).resolve()], cwd=directory, check=True, timeout=50)
