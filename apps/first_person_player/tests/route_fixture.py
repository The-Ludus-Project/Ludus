"""Exercise the installed macOS Raster player with two project-owned snapshots."""
import argparse
from decimal import Decimal
import hashlib
import json
import math
from pathlib import Path
import platform
import re
import shutil
from statistics import median
import subprocess
import tempfile

from native_fixture import make_fixture


def run(player, route, cwd, options=("--verify-fixture",)):
    run = subprocess.run(
        [player, "--world-route", route, *options],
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


def verify_round_trip(player, route, cwd, options=("--verify-fixture",)):
    output, samples = run(player, route, cwd, options)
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
    return output, samples


def verify_rejected(player, route, cwd, diagnostic):
    output, samples = run(player, route, cwd)
    if (output.count(diagnostic) != 2 or "Entered World" in output
            or {sample[0] for sample in samples.values()} != {"blue"}
            or samples[30][2][0] <= samples[23][2][0]):
        raise RuntimeError(f"Expected two rejected attempts and intact rendering and movement: {output[-5000:]}")
    print(f"Retained the outgoing World and input after two attempts reporting {diagnostic!r}.")


HITCH_BUDGET_NS = 100_000_000
INJECTED_HITCH_NS = 200_000_000
HITCH_FRAMES = {"idle": 3, "doorway": 17}
STEADY_EXCLUDED_FRAMES = (*HITCH_FRAMES.values(), 21)


def read_hitch_trace(path, site):
    with path.open(encoding="utf-8") as source:
        document = json.load(source, parse_float=Decimal)
    rows = document["traceEvents"]
    coverage = document["ludusHitchCapture"]
    if (coverage["frameBudgetNanoseconds"] != HITCH_BUDGET_NS or coverage["eventsDropped"]
            or coverage["eventsEvicted"] or coverage["firstCompleteBoundaryFrameId"] != 1
            or coverage["lastCompleteBoundaryFrameId"] != 31):
        raise RuntimeError(f"{site}: route trace lost coverage or recorded an unexpected budget")

    def ns(row):
        return int(rows[row]["ts"] * 1000)

    boundaries = {row["args"]["frameId"] - 1: index for index, row in enumerate(rows)
                  if row["name"] == "FrameMark" and "frameId" in row.get("args", {})}
    if set(boundaries) != set(range(31)):
        raise RuntimeError(f"{site}: expected every presented frame boundary in the trace")
    intervals = {frame: ns(boundaries[frame]) - ns(boundaries[frame - 1])
                 for frame in range(1, len(boundaries))}
    markers = {}
    for label, frame in HITCH_FRAMES.items():
        marker = "HitchNativeRouteIdle" if label == "idle" else "HitchNativeRouteDoorwayInput"
        found = [index for index, row in enumerate(rows) if row["name"] == marker and row["ph"] == "i"]
        if (len(found) != 1 or not boundaries[frame - 1] < found[0] < boundaries[frame]
                or not ns(boundaries[frame - 1]) <= ns(found[0]) <= ns(boundaries[frame])):
            raise RuntimeError(f"{site}: {marker} did not identify the scripted frame {frame}")
        markers[label] = found[0]
    delay = [index for index, row in enumerate(rows) if row["name"] == "HitchNativeRouteDelay"]
    if site == "control":
        if delay:
            raise RuntimeError("control unexpectedly recorded an injected delay")
        injection = None
    else:
        target = HITCH_FRAMES[site]
        if (len(delay) != 2 or [rows[row]["ph"] for row in delay] != ["B", "E"]
                or not markers[site] < delay[0] < delay[1] < boundaries[target]
                or not ns(markers[site]) <= ns(delay[0]) <= ns(delay[1]) <= ns(boundaries[target])
                or ns(delay[1]) - ns(delay[0]) < INJECTED_HITCH_NS
                or intervals[target] <= HITCH_BUDGET_NS):
            raise RuntimeError(f"{site}: exported trace does not establish the injected hitch on frame {target}")
        injection = {"frame": target, "scope_rows": delay, "observed_delay_ns": ns(delay[1]) - ns(delay[0]),
                     "frame_duration_ns": intervals[target], "probe_to_delay_ns": ns(delay[0]) - ns(markers[site])}
    steady = sorted(value for frame, value in intervals.items() if frame not in STEADY_EXCLUDED_FRAMES)
    peak_frame = max(intervals, key=intervals.get)
    above = [frame for frame, duration in intervals.items() if duration > HITCH_BUDGET_NS]
    return {"complete_frames": len(intervals), "intervals_ns": intervals,
            "steady_frame_count": len(steady), "steady_median_ns": median(steady),
            "steady_p95_ns": steady[math.ceil(.95 * len(steady)) - 1],
            "peak_frame": peak_frame, "peak_ns": intervals[peak_frame],
            "over_budget_count": len(above), "over_budget_frames": above,
            "marker_rows": markers, "boundary_rows": boundaries, "injection": injection,
            "trace_sha256": hashlib.sha256(path.read_bytes()).hexdigest()}


def verify_route_hitch(player, route, cwd, output):
    output.mkdir(parents=True)
    for fixture in (route, route.parent / "blue.luplay", route.parent / "green.luplay"):
        shutil.copyfile(fixture, output / fixture.name)
    results = {}
    reference = None
    for site in ("control", "doorway", "idle"):
        capture = output / f"{site}.perfetto.json"
        log, samples = verify_round_trip(player, route, cwd, ("--verify-route-hitch", site, capture))
        (output / f"{site}.log").write_text(log, encoding="utf-8")
        authored_result = {frame: sample[:4] for frame, sample in samples.items()}
        if reference is None:
            reference = authored_result
        elif authored_result != reference:
            raise RuntimeError(f"{site}: injected route changed the presented World, spawn, pose, or fixture pixel")
        results[site] = read_hitch_trace(capture, site)
    for site, target in HITCH_FRAMES.items():
        results[site]["injection"]["delta_from_control_ns"] = (
            results[site]["intervals_ns"][target] - results["control"]["intervals_ns"][target]
        )
    report = {
        "host": platform.platform(), "player_sha256": hashlib.sha256(player.read_bytes()).hexdigest(),
        "route_sha256": hashlib.sha256(route.read_bytes()).hexdigest(),
        "cooked_world_sha256": {
            name: hashlib.sha256((route.parent / name).read_bytes()).hexdigest()
            for name in ("blue.luplay", "green.luplay")
        },
        "timestamp_boundary": "CPU after successful Present return, before fixture pixel readback",
        "steady_excluded_frames": STEADY_EXCLUDED_FRAMES,
        "frame_budget_ns": HITCH_BUDGET_NS, "requested_delay_ns": INJECTED_HITCH_NS, "captures": results,
    }
    (output / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"Validated matched native route hitch captures in {output / 'report.json'}")


def verify_fade(player, route, cwd, manifest, green):
    door = manifest["doorways"][0]
    # Frame 21 is another fresh press. The latched door owns the transition through reveal.
    door["fade"] = {"out": [.25, .5, .5, 1, 1], "in": [.5, 0]}
    route.write_text(json.dumps(manifest), encoding="utf-8")
    opacity = {17: .25, 18: .5, 19: .5, 20: 1, 21: 1, 22: 1, 23: .5}

    def check_frames(accepted):
        output, samples = run(player, route, cwd, ("--verify-route-fade",))
        rows = re.findall(r"Drawable (\d+) extent (\d+) (\d+) scale (\S+) rgb (\d+) maximum (\d+)", output)
        draws = {
            int(frame): (int(width), int(height), float(scale), int(rgb), int(maximum))
            for frame, width, height, scale, rgb, maximum in rows
        }
        if draws.keys() != samples.keys() or len(rows) != len(samples):
            raise RuntimeError(f"Expected one drawable per route frame: {output[-5000:]}")
        width, height, scale = draws[18][:3]
        if (draws[19][:3] != (width + 37 * scale, height + 37 * scale, scale)
                or draws[30][:3] != draws[18][:3]):
            raise RuntimeError(f"Expected a resize during cover and restoration after reveal: {draws}")
        for frame, sample in samples.items():
            expected_world = "green" if accepted and frame >= 22 else "blue"
            if sample[0] != expected_world or not sample[3]:
                raise RuntimeError(f"Unexpected World or black graph export at {frame}: {sample}")
            alpha = opacity.get(frame, 0)
            rgb, maximum = draws[frame][3:]
            # BGRA8Unorm presentation preserves the graph's sRGB codes before black source-over.
            # Allow one code value for fixed-function blend rounding.
            for shift in (0, 8, 16):
                expected = ((sample[3] >> shift) & 255) * (1 - alpha)
                if abs(((rgb >> shift) & 255) - expected) > 1:
                    raise RuntimeError(f"Incorrect blend at {frame}, opacity {alpha}: {sample}, {draws[frame]}")
            if alpha == 1 and maximum != 0:
                raise RuntimeError(f"Uncovered drawable pixel at {frame}: {draws[frame]}")
        if not (samples[17][5] > samples[16][5] == samples[30][5] and samples[17][5] == samples[18][5]):
            raise RuntimeError(f"Expected bounded overlay storage and retirement: {samples}")
        if accepted:
            if (output.count("Entered World green") != 1 or samples[22][1] != "from-blue"
                    or samples[21][3] == samples[22][3]):
                raise RuntimeError("Expected the first distinct destination frame under black")
        elif (output.count("Cannot read the cooked World") != 1 or "Entered World" in output
              or samples[30][2][0] <= samples[24][2][0]):
            raise RuntimeError("Expected one rejected load and retained movement after reveal")
        print(f"Metal {width}x{height} at {scale}x to {draws[19][:2]}, accepted={accepted}, "
              f"export/drawable RGB {[(i, samples[i][3], draws[i][3]) for i in range(16, 25)]}, "
              f"resource bytes {[samples[i][5] for i in (16, 17, 30)]}")

    check_frames(True)
    green.unlink()
    check_frames(False)
    for invalid in ({"out": [.5], "in": [0]}, {"out": [1], "in": [.1]},
                    {"out": [-.1, 1], "in": [0]}, {"out": [1], "in": [1.1, 0]},
                    {"out": [], "in": [0]}, {"out": [1], "in": ["0"]}, None):
        door["fade"] = invalid
        route.write_text(json.dumps(manifest), encoding="utf-8")
        result = subprocess.run([player, "--world-route", route, "--verify-fixture"],
                                cwd=cwd, text=True, capture_output=True, timeout=90)
        if not result.returncode or "opacity arrays" not in result.stdout + result.stderr:
            raise RuntimeError(f"Expected actionable admission failure for fade {invalid}")


# The scripted approach covers eight net walking frames at 4 metres per second.
PICKUP_STOP_Z = -8 * 4 / 60


def verify_pickup(player, route, cwd, manifest):
    pickup = dict(world="blue", entity="amber-shard", position=[0, 1.6, -1], reach=.68, retention="session")
    manifest["pickups"] = [pickup]
    # Three strafe frames separate the two targets. Exercise the minimum valid route reach.
    manifest["doorways"][0].update(position=[.2, 1.6, PICKUP_STOP_Z], reach=.1)

    def play():
        route.write_text(json.dumps(manifest), encoding="utf-8")
        output, samples = run(player, route, cwd)
        prompts = re.findall(r"Pickup prompt (shown|cleared) at frame (\d+)\.", output)
        expected = [("shown", "8"), ("cleared", "11"), ("shown", "12"), ("cleared", "17")]
        if pickup["retention"] == "visit":
            expected.append(("shown", "26"))
        if prompts != expected or output.count("Collected pickup blue / amber-shard.") != 1:
            raise RuntimeError(f"Expected one fresh acquisition with prompts {expected}, got {prompts}: {output}")
        if [samples[i][0] for i in range(31)] != ["blue"] * 21 + ["green"] * 4 + ["blue"] * 6:
            raise RuntimeError(f"Expected a round trip on frames 21 and 25: {samples}")
        before, after = samples[16][3], samples[17][3]
        # The amber shard has more red than blue. Its removal reveals the blue wall.
        if (before >> 16 <= (before & 255) or after >> 16 >= (after & 255) or samples[16][2] != samples[17][2]
                or any(samples[i][3] != before for i in range(16))):
            raise RuntimeError(f"Held input must leave the visible shard until the stationary press: {samples}")
        expected_return = after if pickup["retention"] == "session" else before
        if any(samples[i][3] != expected_return for i in range(25, 31)):
            raise RuntimeError(f"Unexpected return visibility for {pickup['retention']}: {samples}")
        print(f"{pickup['retention']} pickup RGB before {before}, after {after}, return {samples[25][3]}.")
        return before, after

    first = play()
    if play() != first:
        raise RuntimeError("A new session did not restore the original pickup.")
    pickup["retention"] = "visit"
    if play() != first:
        raise RuntimeError("Visit retention changed the initial acquisition.")

    for change, repair in [({"entity": "missing"}, "missing: no prepared prop"),
                           ({"entity": "entrance"}, "entrance: no prepared prop"),
                           ({"entity": "room"}, "disable Static Collider"),
                           ({"reach": 0}, "set position"), ({"reach": 11}, "set position"),
                           ({"position": [1, 2]}, "set position")]:
        manifest["pickups"] = [dict(pickup, **change)]
        route.write_text(json.dumps(manifest), encoding="utf-8")
        result = subprocess.run([player, "--world-route", route, "--verify-fixture"],
                                cwd=cwd, text=True, capture_output=True, timeout=90)
        output = result.stdout + result.stderr
        if not result.returncode or "pickups[0] / blue /" not in output or repair not in output:
            raise RuntimeError(f"Expected a located repair for {change}: {output}")


def verify_routes(installed_player, hitch_output=None, fade=False, pickup=False):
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
        make_fixture(blue, world="blue", spawn="entrance", color=(45, 100, 220, 255), pickup=pickup)
        header, payload = blue.read_bytes().split(b"\n", 1)
        world = json.loads(header)
        world["entities"].append(dict(id="from-green", spawn=dict(
            eyeWorld=[0, 1.601, PICKUP_STOP_Z] if pickup else [0.5, 1.601, 0], orientation=[0, 0, 0, 1], speed=4,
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
        if pickup:
            verify_pickup(player, route, unrelated, manifest)
            return
        if fade:
            verify_fade(player, route, unrelated, manifest, green)
            return
        if hitch_output is not None:
            verify_route_hitch(player, route, unrelated, hitch_output)
            return
        verify_round_trip(player, route, unrelated)
        green.unlink()
        verify_rejected(player, route, unrelated, "Cannot read the cooked World")
        make_fixture(green, world="green", spawn="from-blue", eye=(0, 1.601, -2))
        verify_rejected(player, route, unrelated, "clear of walls")
        make_fixture(green, world="green", spawn="from-blue", renderer="reference")
        verify_rejected(player, route, unrelated, "prepared for the reference renderer")
        make_fixture(green, world="green", spawn="from-blue", exceed_raster_materials=True)
        verify_rejected(player, route, unrelated, "Raster graph rejected World green")
        green.write_bytes(accepted_green)
        manifest["doorways"][0]["spawn"] = "missing-spawn"
        publish()
        verify_rejected(player, route, unrelated, "Spawn missing-spawn is missing")
        manifest["doorways"][0]["spawn"] = "from-blue"
        publish()
        _, immediate = verify_round_trip(player, route, unrelated)

        # Also cover the stock SDK build, which has no drawable observer.
        manifest["doorways"][0]["fade"] = {"out": [.5, 1], "in": [.5, 0]}
        publish()
        _, faded = run(player, route, unrelated)
        if (faded[17][:4] != immediate[16][:4] or faded[18][:4] != faded[17][:4]
                or faded[19][:4] != immediate[17][:4] or faded[30][0] != "green"
                or not faded[17][5] > faded[16][5] == faded[30][5]):
            raise RuntimeError(f"Expected unchanged exports, delayed activation and retirement: {faded}")
        print("The installed player switched on frame 19 and retired the fade after reveal.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("player", type=Path)
    parser.add_argument("--hitch-output", type=Path, help="record and compare native doorway and idle hitches")
    parser.add_argument("--fade", action="store_true", help="inspect the test-enabled Metal player's presented fade")
    parser.add_argument("--pickup", action="store_true", help="verify pickup visibility and retention through Play")
    args = parser.parse_args()
    verify_routes(args.player.resolve(), args.hitch_output.resolve() if args.hitch_output is not None else None, args.fade, args.pickup)
