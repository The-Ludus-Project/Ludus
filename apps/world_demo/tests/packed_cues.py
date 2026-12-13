"""Run the pilot from relocated packs with no loose labels in the working directory."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from package_room_cues import build_pack


def main():
    executable, pack_tool, fixture = map(Path, sys.argv[1:])
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as temporary:
        root = Path(temporary)
        source = root / "source"
        package = root / "relocated player"
        package.mkdir()
        shutil.copytree(fixture, source)
        for name in ("rooms", "missing"):
            if name == "missing":
                (source / "post-west.wav").unlink()
            archive = root / f"{name}.lupak"
            build_pack(pack_tool, source, archive)
            archive.rename(package / archive.name)
        shutil.rmtree(source)
        subprocess.run([executable.resolve()], cwd=package, check=True, timeout=45)


if __name__ == "__main__":
    main()
