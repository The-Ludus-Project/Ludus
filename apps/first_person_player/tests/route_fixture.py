"""Exercise the installed macOS Raster player with two project-owned snapshots."""
import json
import math
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

from native_fixture import make_fixture


def run(player, route, cwd):
    run = subprocess.run(
        [player, "--world-route", route, "--verify-fixture"],
        cwd=cwd, text=True, capture_output=True, timeout=90,
    )
    output = run.stdout + run.stderr
    if run.returncode:
        raise RuntimeError(f"Route exited {run.returncode}: {output[-5000:]}")
    samples = {
        int(frame): (world, spawn, tuple(map(float, (x, y, z, yaw))), int(rgb), int(window), int(resources), int(peak))
        for frame, world, spawn, x, y, z, yaw, rgb, window, resources, peak in re.findall(
            r"Route frame (\d+) world (\S+) spawn (\S+) eye (\S+) (\S+) (\S+) yaw (\S+) rgb (\d+) window (\d+) resources (\d+) peak (\d+)",
            output,
        )
    }
    windows = {sample[4] for sample in samples.values()}
    if set(samples) != set(range(31)) or len(windows) != 1 or 0 in windows:
        raise RuntimeError(f"Expected every frame in a single native window: {output[-5000:]}")
    return output, samples


def verify_round_trip(player, route, cwd):
    output, samples = run(player, route, cwd)
    activations = re.findall(r"Entered World (\S+) at spawn (\S+)\.", output)
    if activations != [("green", "from-blue"), ("blue", "from-green")]:
        raise RuntimeError(f"Expected exactly two accepted fresh presses: {activations}\n{output[-5000:]}")
    expected = {
        0: ("blue", "entrance", (0, 1.601, 0, 0)),
        17: ("green", "from-blue", (0.25, 1.601, 0, .15)),
        21: ("blue", "from-green", (0.5, 1.601, 0, 0)),
    }
    for frame, (world, spawn, position) in expected.items():
        actual_world, actual_spawn, eye_and_yaw, rgb, *_ = samples[frame]
        if (actual_world, actual_spawn) != (world, spawn) or not rgb or not all(
            math.isclose(actual, wanted, abs_tol=1e-4)
            for actual, wanted in zip(eye_and_yaw, position)
        ):
            raise RuntimeError(f"Unexpected first presented pose or pixel at {frame}: {samples[frame]}")
    if (samples[1][0] != "blue" or samples[18][0] != "green" or samples[19][0] != "green"
            or samples[17][3] == samples[16][3] or samples[21][3] == samples[20][3]
            or "Route prompt for World green" not in output):
        raise RuntimeError(f"Expected prompt, distinct rendered rooms, and no held/out-of-range activation: {output[-5000:]}")
    initial_bytes = samples[16][5]
    active_bytes = samples[22][5]
    overlapping_bytes = samples[22][6]
    if not 0 < initial_bytes == active_bytes < overlapping_bytes:
        raise RuntimeError(f"Expected overlapping preparation followed by retirement: {samples[16]}, {samples[22]}")
    print("Metal presented both destinations at the authored poses in the original window.")
    print(f"Held and distant presses did not activate a door. Resources returned from peak {overlapping_bytes} to {active_bytes} bytes.")


def verify_rejected(player, route, cwd, diagnostic):
    output, samples = run(player, route, cwd)
    if (output.count(diagnostic) != 2 or "Entered World" in output
            or {sample[0] for sample in samples.values()} != {"blue"}
            or samples[30][2][0] <= samples[23][2][0]):
        raise RuntimeError(f"Expected two rejected attempts and intact rendering and movement: {output[-5000:]}")
    print(f"Retained the outgoing World and input after two attempts reporting {diagnostic!r}.")


def verify_routes(installed_player):
    with tempfile.TemporaryDirectory(prefix="ludus-world-route-") as temporary:
        root = Path(temporary)
        app = root / "Relocated Fixture.app" / "Contents"
        player = app / "MacOS" / installed_player.name
        content = app / "Resources"
        player.parent.mkdir(parents=True)
        content.mkdir()
        shutil.copy2(installed_player, player)
        unrelated = root / "unrelated-working-directory"
        unrelated.mkdir()

        blue = content / "blue.luplay"
        green = content / "green.luplay"
        make_fixture(blue, world="blue", spawn="entrance", color=(45, 100, 220, 255))
        header, payload = blue.read_bytes().split(b"\n", 1)
        world = json.loads(header)
        world["entities"].append(dict(id="from-green", spawn=dict(
            eyeWorld=[0.5, 1.601, 0], orientation=[0, 0, 0, 1], speed=4,
        )))
        blue.write_bytes(json.dumps(world).encode() + b"\n" + payload)
        make_fixture(
            green, orientation=(0, math.sin(.075), 0, math.cos(.075)), world="green",
            spawn="from-blue", eye=(.25, 1.601, 0), color=(55, 220, 95, 255),
        )
        accepted_green = green.read_bytes()

        manifest = {
            "version": 1,
            "start": {"world": "blue", "spawn": "entrance"},
            "worlds": [{"id": "blue", "snapshot": blue.name}, {"id": "green", "snapshot": green.name}],
            "doorways": [
                {"from": "blue", "to": "green", "spawn": "from-blue", "position": [0, 1.6, -1.1], "reach": .5},
                {"from": "green", "to": "blue", "spawn": "from-green", "position": [.25, 1.6, 0], "reach": .5},
            ],
        }
        route = content / "route.json"

        def publish():
            route.write_text(json.dumps(manifest), encoding="utf-8")

        publish()
        verify_round_trip(player, route, unrelated)
        green.unlink()
        verify_rejected(player, route, unrelated, "Cannot read the cooked World")
        make_fixture(green, world="green", spawn="from-blue", eye=(0, 1.601, -2))
        verify_rejected(player, route, unrelated, "clear of walls")
        make_fixture(green, world="green", spawn="from-blue", renderer="reference")
        verify_rejected(player, route, unrelated, "prepared for the reference renderer")
        make_fixture(green, world="green", spawn="from-blue", exceed_raster_materials=True)
        verify_rejected(player, route, unrelated, "Raster rejected World green")
        green.write_bytes(accepted_green)
        manifest["doorways"][0]["spawn"] = "missing-spawn"
        publish()
        verify_rejected(player, route, unrelated, "Spawn missing-spawn is missing")
        manifest["doorways"][0]["spawn"] = "from-blue"
        publish()
        verify_round_trip(player, route, unrelated)


if __name__ == "__main__":
    verify_routes(Path(sys.argv[1]).resolve())
