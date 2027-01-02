"""Start packaged World apps that cannot run, and check what each one tells its player.

A subprocess is not a desktop launch, so every app has to log the message and exit without waiting for a click.
Pass --keep to leave the damaged apps in a folder and open them from Finder, where the message appears.
"""
import argparse
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys
import tempfile

from native_fixture import make_fixture

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "scripts/python"))

from ludus_tools import world_release  # noqa: E402

NAME = "Courtyard"
SPAWN = "start"
# A failed start exits within a second. The limit only has to end a run that waits for a click.
EXIT_SECONDS = 30
DAMAGED_FILES = f"“{NAME}” can’t start because some of its files are missing or damaged."
DAMAGED_GRAPH = f"“{NAME}” can’t start because its graphics files can’t be used."


def package(directory, player):
    """Lay out a World Release app that would start, under its own folder."""
    entry = directory / world_release.ENTRY_POINT
    snapshot = directory / world_release.SNAPSHOT
    entry.parent.mkdir(parents=True)
    snapshot.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(player, entry)
    make_fixture(snapshot, spawn=SPAWN)
    (directory / world_release.SPAWN).write_bytes(SPAWN.encode())
    info = plistlib.dumps(world_release.application_info(NAME))
    (directory / world_release.APP / "Contents/Info.plist").write_bytes(info)
    return entry, snapshot


def truncate_world(snapshot):
    snapshot.write_bytes(snapshot.read_bytes()[:snapshot.stat().st_size // 2])


def damage_graphs(snapshot):
    graphs = snapshot.parent / Path(world_release.BOUND_GRAPHS).name
    graphs.mkdir()
    (graphs / "bindings.json").write_bytes(b"{")


CASES = {
    "truncated-world": (truncate_world, DAMAGED_FILES),
    "missing-world": (Path.unlink, DAMAGED_FILES),
    "rejected-graph": (damage_graphs, DAMAGED_GRAPH),
}


def verify(base, player, *, should_run=True):
    for name, (damage, message) in CASES.items():
        entry, snapshot = package(base / name, player)
        damage(snapshot)
        if not should_run:
            continue
        run = subprocess.run([str(entry)], cwd=base, env={"PATH": "/usr/bin:/bin"}, capture_output=True, text=True,
                             timeout=EXIT_SECONDS)
        output = run.stdout + run.stderr
        if run.returncode != 1 or message not in output:
            raise RuntimeError(f"{name}: expected exit 1 and {message!r}, got {run.returncode}: {output[-3000:]}")
        # Options mark an unattended run, which keeps its log lines only.
        fixture = subprocess.run([str(entry), "--verify-fixture"], cwd=base, env={"PATH": "/usr/bin:/bin"},
                                 capture_output=True, text=True, timeout=EXIT_SECONDS)
        output = fixture.stdout + fixture.stderr
        if fixture.returncode != 1 or message in output:
            raise RuntimeError(f"{name}: the fixture run ended with {fixture.returncode}: {output[-3000:]}")
        print(f"{name}: {message}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("player", type=lambda value: Path(value).resolve())
    parser.add_argument("--keep", type=lambda value: Path(value).resolve(),
                        help="write the damaged apps to this new folder for a Finder check and do not run them")
    args = parser.parse_args()
    if args.keep is not None:
        args.keep.mkdir()
        verify(args.keep, args.player, should_run=False)
        print(f"Open each app under {args.keep} from Finder.")
        return
    with tempfile.TemporaryDirectory(prefix="ludus-packaged-failure-") as temporary:
        verify(Path(temporary), args.player)


if __name__ == "__main__":
    main()
