"""Build the World Demo pilot pack with reproducible starting marks and fixed speech."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import wave


def build_pack(pack_tool: Path, fixture: Path, destination: Path):
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=destination.parent) as temporary:
        source = Path(temporary) / "content"
        shutil.copytree(fixture, source)
        with wave.open(str(source / "room.wav")) as sound:
            if sound.getnframes() * 1000 != sound.getframerate() * 150:
                raise RuntimeError("Room sound must last 150 ms for both gap conditions")
        room = json.loads((source / "room.world.json").read_text())
        player, = (entity for entity in room["entities"] if "player" in entity["components"])
        for mark, x, y in (("split", 2, 0), ("corner", 0, 5.5), ("tie", -3, -1), ("far", -6, 0)):
            player["components"]["transform"].update(x=x, y=y)
            (source / f"{mark}.world.json").write_text(json.dumps(room, indent=2) + "\n")
        subprocess.run([sys.executable, pack_tool, source, destination], check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("destination", type=Path)
    arguments = parser.parse_args()
    demo = Path(__file__).resolve().parent
    build_pack(demo.parents[1] / "scripts/pack", demo / "room-cues", arguments.destination)


if __name__ == "__main__":
    main()
