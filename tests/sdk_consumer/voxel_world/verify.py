#!/usr/bin/env python3
"""Package a voxel World with an installed Linux Release SDK and compare the package with Play.

See docs/modules/content/voxel.md.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tarfile

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "cliff_world"))

from verify import capture, compare  # noqa: E402  (the cliff trial's driver and frame reader)

ARCHIVE = "voxel-world-linux-x64.tar.gz"
# A desktop session's window and driver selection; nothing else reaches the package.
SESSION = ("HOME", "DISPLAY", "WAYLAND_DISPLAY", "XAUTHORITY", "XDG_RUNTIME_DIR", "VK_DRIVER_FILES")


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def package(world, sdk, output, arguments):
    build, prefix = output / "build", output / "package"
    subprocess.run([arguments.cmake, "-S", HERE, "-B", build, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
                    f"-DCMAKE_CXX_COMPILER={arguments.compiler}", f"-DCMAKE_PREFIX_PATH={sdk};{arguments.dependencies}",
                    f"-DLUDUS_VOXEL_WORLD={world}", *arguments.define], check=True)
    subprocess.run([arguments.cmake, "--build", build, "--parallel", str(arguments.jobs)], check=True)
    subprocess.run([arguments.cmake, "--install", build, "--prefix", prefix, "--strip"], check=True)
    with tarfile.open(output / ARCHIVE, "w:gz") as archive:
        archive.add(prefix, arcname="voxel-world")
    extracted = output / "extracted"
    with tarfile.open(output / ARCHIVE) as archive:
        archive.extractall(extracted, filter="data")
    return extracted / "voxel-world"


def check_relocated(folder, roots):
    """The package needs system libraries only and names no folder it was built from."""
    player = folder / "bin/voxel_player"
    listing = subprocess.run(["ldd", player], check=True, capture_output=True, text=True).stdout
    require("not found" not in listing, f"The package misses a library:\n{listing}")
    contents = player.read_bytes()
    for root in roots:
        require(str(root) not in listing, f"The package loads a library from {root}")
        require(os.fsencode(root) not in contents, f"The package names {root}")
    return sorted(line.split()[0] for line in listing.splitlines())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("world", type=Path, help="the folder holding the Editor's world.luplay")
    parser.add_argument("sdk", type=Path, help="installed Linux Release SDK")
    parser.add_argument("dependencies", type=Path, help="Conan folder with the SDK's Release dependencies")
    parser.add_argument("output", type=Path, help="new folder for the build, the package and results.json")
    parser.add_argument("--play", type=Path, required=True, help="ludus_terrain_player_trial from the Editor build")
    parser.add_argument("--cmake", default="cmake")
    parser.add_argument("--compiler", default="clang++")
    parser.add_argument("--jobs", type=int, default=2)
    parser.add_argument("--define", action="append", default=[], metavar="-DNAME=VALUE")
    arguments = parser.parse_args()
    sdk, output = arguments.sdk.resolve(), arguments.output.resolve()
    arguments.dependencies = arguments.dependencies.resolve()
    snapshot = arguments.world.resolve() / "world.luplay"
    output.mkdir(parents=True)
    folder = package(snapshot, sdk, output, arguments)
    libraries = check_relocated(folder, (sdk, output, HERE.parents[2]))
    environment = [f"{name}={os.environ[name]}" for name in SESSION if name in os.environ]
    release_frame, release = capture(["env", "-i", *environment, folder / "bin/voxel_player",
                                      folder / "share/voxel-world"], output / "release")
    play_frame, play = capture([arguments.play.resolve(), snapshot.parent], output / "play")
    require((release["width"], release["height"]) == (play["width"], play["height"]),
            "Play and the package drew different extents")
    results = dict(release=release, play=play, maxCode=compare(play_frame, release_frame), libraries=libraries,
                   archiveBytes=(output / ARCHIVE).stat().st_size, snapshotBytes=snapshot.stat().st_size,
                   snapshotSha256=hashlib.sha256(snapshot.read_bytes()).hexdigest())
    (output / "results.json").write_text(json.dumps(results, indent=2))
    print(json.dumps(results, indent=2))


if __name__ == "__main__":
    main()
