"""Keep the exact installed player and its matching private symbols outside the payload."""
from pathlib import Path
import shutil
import subprocess
import sys

from elftools.elf.elffile import ELFFile

PLAYER = "ludus_world_demo"


def build_id(image: Path) -> str:
    with image.open("rb") as stream:
        section = ELFFile(stream).get_section_by_name(".note.gnu.build-id")
        identifiers = [] if section is None else [
            note["n_desc"] for note in section.iter_notes()
            if note["n_name"] == "GNU" and note["n_type"] == "NT_GNU_BUILD_ID"
        ]
    if len(identifiers) != 1:
        raise ValueError(f"Expected one ELF build ID in {image}")
    return identifiers[0]


def retain(original: Path, package: Path, symbols: Path):
    if symbols.resolve().is_relative_to(package.resolve()):
        raise ValueError("Install to a separate package directory outside the build tree.")
    installed = package / "bin" / PLAYER
    identity = build_id(installed)
    if len(identity) != 40 or build_id(original) != identity:
        raise ValueError("Rebuild and reinstall the player with --build-id=sha1.")
    destination = symbols / identity
    destination.mkdir(mode=0o700, parents=True, exist_ok=True)
    debug = destination / (PLAYER + ".debug")
    subprocess.run(["objcopy", "--only-keep-debug", original, debug], check=True)
    if build_id(debug) != identity:
        raise ValueError(f"Expected private debug file for {identity}")
    shutil.copyfile(installed, destination / PLAYER)
    print(f"Keep {destination} private for crash analysis.")


if __name__ == "__main__":
    retain(*(Path(argument) for argument in sys.argv[1:]))
