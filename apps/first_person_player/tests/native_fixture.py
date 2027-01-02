"""Drive a cooked floor and wall through the actual macOS player."""
import hashlib
import json
import math
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile


def make_fixture(path, orientation=(0, 0, 0, 1), behavior_bundle=None, flicker=False, *,
                 world="room", spawn="start", eye=(0, 1.601, 0), color=(180, 130, 70, 255),
                 renderer="raster", exceed_raster_materials=False, flicker_mode="single", switches=False,
                 response_route=False, pickup=False, door=False):
    # Indexed LUSCN. The wall faces +Z two metres in front of spawn.
    scene = bytearray(b"LUSCN01\0")

    def put(schema, *values):
        scene.extend(struct.pack("<" + schema, *values))

    meshes = [
        ([(-8, 0, -8), (-8, 0, 8), (8, 0, 8), (8, 0, -8)], (0, 1, 0)),
        ([(-1, 0, -2), (1, 0, -2), (1, 4, -2), (-1, 4, -2)], (0, 0, 1)),
    ]
    if response_route:
        # The first two meshes own all collision. Split the wall into two jambs below.
        meshes.extend([
            ([(-1, .005, -4.1), (-1, .005, -3.9), (1, .005, -3.9), (1, .005, -4.1)], (0, 1, 0)),
            ([(-.035, 0, -5), (.035, 0, -5), (.035, 3, -5), (-.035, 3, -5)], (0, 0, 1)),
        ])
    if pickup:
        # Amber diamond hanging in front of the blue wall. It has no static collision.
        meshes.append(([(0, 1.4, -1), (.2, 1.6, -1), (0, 1.8, -1), (-.2, 1.6, -1)], (0, 0, 1)))
    object_count = 1024 if exceed_raster_materials else len(meshes)
    material_count = 2 if response_route or pickup else 1
    put("5I10f", 5 if exceed_raster_materials else 4, len(meshes), material_count, material_count, object_count, 0, 1.6, 0, 0, 1.6, -1, 0, 1, 0, 1)
    put("3I4B", 1, 1, 4, *color)
    if response_route:
        put("3I4B", 1, 1, 4, 245, 245, 245, 255)
    if pickup:
        put("3I4B", 1, 1, 4, 250, 145, 15, 255)
    if exceed_raster_materials:
        # Version 5 admits 1024 placed objects. Emission power expands the shared
        # material per instance, so Raster must reject the 1025th material.
        put("2I5fIQfIfI", 0, 0, 0, .6, 1, 1, 1, 2, 1, 1, 0, 0, 0)
    else:
        put("2I5fIQfI", 0, 0, 0, .6, 0, 0, 0, 0, 0, 0, 0)
    if response_route or pickup:
        put("2I5fIQfI", 1, 0, 0, .6, 0, 0, 0, 0, 0, 0, 0)
    for index, (vertices, normal) in enumerate(meshes):
        if response_route and index == 1:
            put("2I", 8, 12)
            for left, right in [(-8, -.7), (.7, 8)]:
                for x, y in [(left, 0), (right, 0), (right, 3), (left, 3)]:
                    put("8f", x, y, -2, *normal, 0, 0)
            put("12I", 0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7)
            continue
        put("2I", 4, 6)
        for position in vertices:
            put("8f", *position, *normal, 0, 0)
        put("6I", 0, 1, 2, 0, 2, 3)
    for index in range(object_count):
        put("2I12fQ", min(index, len(meshes) - 1), int((response_route or pickup) and index >= 2),
            1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, index + 1)
    put("4I3f", 1, 3 if flicker or switches else 1, 0, 0, 0, 0, 0)
    sun = 1 if flicker else 100
    put("Q2I12f", 3, 0, 1, sun, sun, sun, 0, 0, 0, 0, -.8, -.6, 100, .9, .8)
    if flicker or switches:
        for source, x in [(4, -.62), (5, .62)]:
            put("Q2I12f", source, 1, 1, 100, 100, 100, x, 1.6, -1.7, 0, 0, -1, .74, .9, .8)
    zero = [0, 0, 0]
    sky = dict(enabled=True, anchorWorld=zero, upWorld=[0, 1, 0], toSunWorld=[0, .8, .6],
               solarIlluminance=[100]*3, solarRadiusRadians=.004675, sunSourceId="3", lightScene=True,
               celestialEnabled=False, starRadiance=0, toMoonWorld=[0, 0, 1], lunarPeakRadiance=zero,
               lunarRadiusRadians=0, milkyWayRadiance=0, galacticNorthWorld=[0, 1, 0],
               galacticCenterWorld=[0, 0, -1], toSunAtMoonWorld=zero,
               planets=[dict(directionWorld=[0, 1, 0], illuminance=zero)] * 8)
    digest = hashlib.sha256(scene).hexdigest()
    header = dict(version=2, renderer=renderer, world=world, source="room.world.json", worldSha256=digest,
                  sceneSha256=digest, entities=[dict(id="room"), dict(id=spawn, spawn=dict(
                      eyeWorld=eye, orientation=orientation, speed=4))],
                  objects=[dict(entity="room", sourceId=str(i + 1), staticCollider=i < 2)
                           for i in range(object_count)],
                  artifacts=[], warnings=[], earthObserver={}, atmosphere=sky, climate=None)
    if response_route:
        sky["enabled"] = False
    if pickup:
        header["entities"].append(dict(id="amber-shard"))
        header["objects"][2]["entity"] = "amber-shard"
    if behavior_bundle is not None:
        sky["enabled"] = False
        header["version"] = 3
        header["entities"].append(dict(id="switch", interactBehavior=dict(
            asset="1", revision="1", light="3", position=[0, 1.6, 0], reach=2)))
        if door:
            # The wall in front of the spawn is the door.
            header["entities"].append(dict(id="gate"))
            header["objects"][1]["entity"] = "gate"
            header["entities"][2]["interactBehavior"]["door"] = "gate"
        header["behaviorPackage"] = dict(bytes=behavior_bundle.hex(), sha256=hashlib.sha256(behavior_bundle).hexdigest())
    if flicker:
        sky["enabled"] = False
        header["version"] = {"single": 4, "weighted": 5, "random-intensity": 6}[flicker_mode]
        pattern = dict(enabled=True, minimumPercent=0, dipsPerMinute=60,
                       fadeDownMilliseconds=200, holdMilliseconds=100, recoveryMilliseconds=200,
                       irregularityPercent=0, seed=4)
        if flicker_mode == "weighted":
            # Keep the legacy envelope steady so the rendered dip can only come from the selected variant.
            pattern["minimumPercent"] = 100
            cutout = dict(weight=1, minimumPercent=0, fadeDownMilliseconds=200,
                          holdMilliseconds=100, recoveryMilliseconds=200)
            pattern["variants"] = [dict(cutout, weight=0), cutout, dict(cutout, weight=0)]
        if flicker_mode == "random-intensity":
            # Seed 7 cuts out at sample 5 and uses full brightness at samples 0 and 10.
            pattern = dict(enabled=True, seed=7, intensityDistribution=[
                dict(intensityPercent=0, chancePercent=5),
                dict(intensityPercent=50, chancePercent=0),
                dict(intensityPercent=75, chancePercent=0),
            ])
        header["entities"].append(dict(id="fixture", lightSourceId="4", light=dict(
            enabled=True, flicker=pattern)))
    if switches:
        sky["enabled"] = False
        header["version"] = 11
        header["entities"].extend([
            dict(id="entrance-switch", name="Switch", onInteract={
                "switch": "20", "action": "Toggle Light", "light": "4",
                "position": [1.4, 1.6, -2.5], "reach": 2, "startsOff": True,
            }),
            dict(id="neighbor-switch", name="Switch", onInteract={
                "switch": "21", "action": "Toggle Light", "light": "5",
                "position": [2.8, 1.6, -1.5], "reach": 1.5, "startsOff": False,
            }),
        ])
    path.write_bytes(json.dumps(header).encode() + b"\n" + scene)


def run_fixture(player, path, spawn="start"):
    run = subprocess.run([player, path, spawn, "--verify-fixture"], capture_output=True, text=True, timeout=180)
    output = run.stdout + run.stderr
    if run.returncode:
        raise RuntimeError(f"Player exited {run.returncode} in {path.name}: {output[-4000:]}")
    # The Editor's Play job reports this stdout line as the first controllable frame
    # (BUILTIN_PLAYER_READY_MARKER in scripts/python/editor_tool.py).
    if "World ready." not in run.stdout:
        raise RuntimeError(f"The player did not report its first presented frame on stdout: {output[-4000:]}")
    poses = {int(frame): tuple(map(float, values)) for frame, *values in re.findall(
        r"Fixture frame (\d+) eye (\S+) (\S+) (\S+) yaw (\S+) pitch (\S+)", output)}
    return output, poses


def require_rendered_toggle(output):
    rgb = {int(frame): int(color) for frame, color in re.findall(r"Fixture sample (\d+) rgb (\d+)", output)}
    def brightness(color):
        return sum((color >> shift) & 255 for shift in (0, 8, 16))
    if not brightness(rgb[1]) < min(brightness(rgb[0]), brightness(rgb[6])):
        raise RuntimeError(f"The rendered center pixel did not darken and recover: {rgb}")


def verify_switch(player):
    with tempfile.TemporaryDirectory(prefix="ludus-switch-") as directory:
        fixture = Path(directory) / "switches.luplay"
        make_fixture(fixture, switches=True)
        # The expected identities and outcomes are independent of the Editor inspector.
        expected = [
            ("20", "0", "out-of-reach"),
            ("20", "0", "blocked"),
            ("20", "4", "on"),
            ("20", "4", "off"),
            ("21", "5", "off"),
        ]
        for _ in range(2):
            run = subprocess.run([player, fixture, "start", "--verify-fixture"],
                                 capture_output=True, text=True, timeout=180)
            if run.returncode != 0:
                raise RuntimeError(run.stdout + run.stderr)
            attempts = re.findall(r"WorldSwitchAttempt (\d+) (\d+) (\d+) ([\w-]+)", run.stdout)
            observed = [attempt[1:] for attempt in attempts]
            if observed != expected:
                raise RuntimeError(f"Expected {expected}, got {attempts}.\n{run.stdout}")
            presses = re.findall(r"WorldSwitchInput (\d+) pressed", run.stdout)
            if [attempt[0] for attempt in attempts] != presses:
                raise RuntimeError(f"Expected one attempt per fresh press at {presses}, got {attempts}.")
            if " held" not in run.stdout or " cancelled" not in run.stdout:
                raise RuntimeError(f"The held or focus-loss sample was missing.\n{run.stdout}")
            lights = dict(re.findall(r"Switch fixture light (\d+) intensity ([\d.]+)", run.stdout))
            if float(lights.get("4", -1)) != 0 or float(lights.get("5", -1)) != 0:
                raise RuntimeError(f"Unexpected final light intensities: {lights}.")


def read_package(directory):
    directory = Path(directory).resolve()
    key = json.loads((directory / "current.json").read_text())["key"]
    return directory / key / "behavior.lupack"


def verify_door(player, light_directory, door_directory):
    """Walk to a closed door, press Use once or twice, and walk on through the player's own controls."""
    light, door = (read_package(directory).read_bytes() for directory in (light_directory, door_directory))
    with tempfile.TemporaryDirectory(prefix="ludus-door-") as temporary:
        root = Path(temporary)
        fixture = root / "door.luplay"
        make_fixture(fixture, behavior_bundle=door, door=True)
        for presses, expected in ((1, "stalled"), (2, "reached")):
            plan, result = root / f"plan-{presses}.json", root / f"result-{presses}"
            result.mkdir()
            plan.write_text(json.dumps(dict(version=1, steps=[
                dict(walkTo=[0, -1.4], within=.2), dict(interact=presses), dict(walkTo=[0, -4], within=.3)])))
            run = subprocess.run([player, fixture, "start", "--project-behavior", "--verify-walk", plan, result],
                                 capture_output=True, text=True, timeout=120)
            output = run.stdout + run.stderr
            walk = json.loads((result / "walk.json").read_text()) if (result / "walk.json").exists() else {}
            opened = output.count("opened Door gate.")
            if (walk.get("outcome") != expected or (run.returncode == 0) != (expected == "reached")
                    or opened != int(expected == "reached")):
                raise RuntimeError(f"{presses} presses: expected {expected}, got {walk} with {opened} openings: "
                                   f"{output[-3000:]}")
            if expected == "stalled" and not -1.85 < walk["eyeWorld"][2] < -1.7:
                raise RuntimeError(f"The walk did not stop at the closed door: {walk}")
            print(f"{presses} presses: {walk['outcome']} at {walk['eyeWorld']}")

        # A package without OpenDoor and a missing package each name their repair before the first frame.
        make_fixture(fixture, behavior_bundle=light, door=True)
        missing = root / "missing.luplay"
        header, scene = fixture.read_bytes().split(b"\n", 1)
        header = json.loads(header)
        del header["behaviorPackage"]
        missing.write_bytes(json.dumps(header).encode() + b"\n" + scene)
        for path, repair in ((fixture, "cannot open Door gate"), (missing, "no cooked script package")):
            run = subprocess.run([player, path, "start", "--project-behavior"], capture_output=True, text=True,
                                 timeout=60)
            output = run.stdout + run.stderr
            if run.returncode == 0 or repair not in output or "World ready." in output:
                raise RuntimeError(f"Expected the repair '{repair}': {output[-3000:]}")


def verify_flicker_pattern(player, mode):
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "flicker.luplay"
        make_fixture(path, flicker=True, flicker_mode=mode)
        output, _ = run_fixture(player, path)
        samples = [tuple(map(int, values)) for values in re.findall(
            r"Flicker sample (\d+) rgb (\d+) steady (\d+) meshes (\d+) shadow revision (\d+) maps (\d+)", output)]
        if len(samples) != 3:
            raise RuntimeError(f"Expected steady, dip and recovered samples: {output[-4000:]}")
        before, dip, after = samples
        def brightness(rgb):
            return sum((rgb >> shift) & 255 for shift in (0, 8, 16))
        if not (before[1] == after[1] and brightness(before[1]) > brightness(dip[1]) + 30):
            raise RuntimeError(f"The left fixture did not visibly dip and recover: {samples}")
        if before[2] == 0 or not before[2] == dip[2] == after[2]:
            raise RuntimeError(f"The right fixture did not stay lit at a constant intensity: {samples}")
        if not all(before[3:]) or not before[3:] == dip[3:] == after[3:]:
            raise RuntimeError(f"The intensity change recreated meshes or submitted a new shadow atlas: {samples}")
        print(f"Metal fixture, mode={mode} (frame, flickering RGB, steady RGB, meshes, shadow revision, maps): "
              f"{samples}")


def verify_flicker(player):
    for mode in ("single", "weighted", "random-intensity"):
        verify_flicker_pattern(player, mode)


def verify(player, behavior_bundle=None):
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "room.luplay"
        make_fixture(path)
        for file, spawn, repair in [(path, "absent", "Choose an existing"), (path.with_suffix(".missing"), "start", "Prepare the World")]:
            failed = subprocess.run([player, file, spawn], capture_output=True, text=True, timeout=15)
            if failed.returncode == 0 or repair not in failed.stdout + failed.stderr:
                raise RuntimeError(f"Expected repair '{repair}': {failed.stdout}{failed.stderr}")
        output, poses = run_fixture(player, path)
        # Walk into the wall, then strafe right along an unobstructed route.
        if not (-1.80 < poses[59][2] < -1.70 and poses[120][0] > 3.5
                and max(p[1] for p in poses.values()) > 2.3 and poses[120][3] < 0):
            raise RuntimeError(f"Unexpected movement: {poses[59]}, {poses[120]}")
        samples = [tuple(map(int, values)) for values in
                   re.findall(r"Fixture sample (\d+) rgb (\d+) textures (\d+) shadow lights (\d+)", output)]
        if (len(samples) != 2 or samples[0][1] == samples[1][1]
                or any(not (rgb and textures and lights) for _, rgb, textures, lights in samples)):
            raise RuntimeError(f"Expected distinct wall and sky pixels with textures and shadow maps: {samples}")
        print(f"Metal presented {len(poses)} frames. Wall hit z={poses[59][2]}, clear strafe x={poses[120][0]}.")
        # Thanks to Eric Arnebäck, Showing the Correctness of Quaternion Rotation,
        # https://erkaman.github.io/posts/quaternion_rotation.html, for the vector action.
        # A quarter-turn pitch followed by +90° yaw sends local -Z to ±Y and +X
        # to -Z. The down quaternion uses the equivalent negated representation.
        for spawn, orientation, expected_pitch in (
            ("look-up", (0.5, 0.5, -0.5, 0.5), 1.4),
            ("look-down", (0.5, -0.5, -0.5, -0.5), -1.4),
        ):
            vertical_path = path.with_name(f"{spawn}.luplay")
            make_fixture(vertical_path, orientation)
            _, poses = run_fixture(player, vertical_path)
            _, _, _, yaw, pitch = poses[0]
            if (not math.isclose(yaw, math.pi / 2, abs_tol=1e-5)
                    or not math.isclose(pitch, expected_pitch, abs_tol=1e-5)
                    or poses[59][0] >= -3.5
                    or not math.isclose(poses[120][3], yaw - 0.0025, abs_tol=1e-5)):
                raise RuntimeError(f"Unexpected {spawn} poses: {poses[0]}, {poses[59]}, {poses[120]}")
            print(f"Metal presented {len(poses)} frames at {spawn}. Initial yaw={yaw}, pitch={pitch}.")
        if behavior_bundle is not None:
            script_path = path.with_name("behavior.luplay")
            make_fixture(script_path, behavior_bundle=Path(behavior_bundle).read_bytes())
            unacknowledged = subprocess.run([player, script_path, "start"], capture_output=True, text=True, timeout=15)
            if unacknowledged.returncode == 0 or "--project-behavior" not in unacknowledged.stderr:
                raise RuntimeError(f"Expected the explicit paired-cook launch diagnostic: {unacknowledged.stderr}")
            output, _ = run_fixture(player, script_path)
            effects = [float(value) for value in re.findall(
                r"switch / Interact Behavior asset 1: light intensity (\S+)\.", output)]
            if effects != [0, 100]:
                raise RuntimeError(f"Expected two reachable presses, with held and out-of-range presses ignored: {effects}")
            require_rendered_toggle(output)
            print("The real Raster player dispatched both script presses and applied their light changes.")


def verify_editor_preparation(editor, player, behavior_bundle, fixture_world):
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        authored = json.loads(Path(fixture_world).read_text())
        authored["entities"].append(dict(id="switch", name="Luau Switch", components=dict(
            transform=dict(x=0, y=1.6, z=0, rx=0, ry=0, rz=0, sx=1, sy=1, sz=1),
            interactBehavior=dict(asset="0000000000000001", revision="1", light="sun", reach=2))))
        world = root / "fixture.world.json"
        world.write_text(json.dumps(authored))
        snapshot = root / "fixture.luplay"
        prepare = [editor, "--prepare-world", root, world.name, "raster", snapshot, behavior_bundle]
        prepared = subprocess.run(prepare, cwd=root, capture_output=True, text=True, timeout=60)
        if prepared.returncode != 0:
            raise RuntimeError(f"Could not prepare the authored binding: {prepared.stdout}{prepared.stderr}")
        accepted = snapshot.read_bytes()
        header = json.loads(accepted.split(b"\n", 1)[0])
        if header["version"] != 3 or not any(
                row["id"] == "switch" and row["interactBehavior"]["asset"] == "1" for row in header["entities"]):
            raise RuntimeError("The saved World binding did not survive Editor preparation")
        output, _ = run_fixture(player, snapshot, "entrance")
        effects = [float(value) for value in re.findall(
            r"switch / Interact Behavior asset 1: light intensity (\S+)\.", output)]
        if effects != [0, 3]:
            raise RuntimeError(f"Editor-prepared World did not apply the selected behavior: {effects}")
        require_rendered_toggle(output)
        authored["entities"][-1]["components"]["interactBehavior"]["light"] = ""
        world.write_text(json.dumps(authored))
        rejected = subprocess.run(prepare, cwd=root, capture_output=True, text=True, timeout=60)
        if (rejected.returncode == 0 or "choose an enabled World Light" not in rejected.stderr
                or snapshot.read_bytes() != accepted):
            raise RuntimeError(f"An invalid target must preserve the accepted snapshot: {rejected.stderr}")
        print("Editor preparation retained the binding and preserved the accepted snapshot after an invalid target.")


def add_earth_cycle(authored, starting_days):
    """Drive the World's `sun` light from the Earth with a Moon, an Atmosphere and a 60-second day.

    `starting_days` is the authored instant in days since J2000. The observer is the redistributable
    fixture location used by every Earth-cycle check.
    """
    sun = next(entity for entity in authored["entities"] if entity["id"] == "sun")
    sun["components"]["light"].update(celestialRole="Dynamic Celestial", celestialDriver="Earth Sun")
    moon = json.loads(json.dumps(sun))
    moon.update(id="moon", name="Earth Moon")
    moon["components"]["light"]["celestialDriver"] = "Earth Moon"
    authored["entities"].append(moon)
    # The legacy fixture has no Atmosphere. Add the same built-in component used by the World inspector.
    authored["entities"].append(dict(id="atmosphere", name="Atmosphere", components=dict(
        transform=sun["components"]["transform"], atmosphere=dict(preset="Earth clear sky", sun="sun", moon="moon", solarRadius=.26786))))
    authored["earth_observer"] = dict(celestialTime=starting_days,
                                      celestialLatitude=42.64, celestialLongitude=18.11,
                                      celestialTimeZone="Europe/Zagreb", dayNightCycle=True, dayLengthSeconds=60)


def drive_sky_session(argv, control, env, starting, scrubs, *, started_after):
    """Freeze, scrub twice, step once and reset one player session through its accepted Metal frames.

    `argv` launches the player; `--sky-control` is appended. `starting` is the authored instant in
    milliseconds since J2000 for an authored 60-second day, `scrubs` the two requested instants and
    `started_after` an instant the running clock must pass first. Returns the accepted presented
    records by name. Check forbidden updates after each scrub, in the spirit of Marelly, Harel and
    Kugler, Multiple Instances and Symbolic Variables in Executable Sequence Charts (OOPSLA 2002),
    sections 1–2.
    """
    import time

    log = control / "player.log"
    with log.open("w") as output:
        process = subprocess.Popen([*map(str, argv), "--sky-control", str(control)], stdout=output,
                                   stderr=subprocess.STDOUT, env=env, cwd=control)
        try:
            serial = 0

            def accepted_frame(check):
                deadline = time.monotonic() + 30
                while time.monotonic() < deadline and process.poll() is None:
                    try:
                        frame = struct.unpack("<QqQQQQqqq", (control / "sky-presented").read_bytes())
                    except (FileNotFoundError, struct.error):
                        time.sleep(.025)
                        continue
                    if check(frame):
                        return frame
                    time.sleep(.025)
                raise RuntimeError(f"No accepted sky frame for command {serial}: {log.read_text()[-4000:]}")

            def command(kind, value=0):
                nonlocal serial
                serial += 1
                pending = control / "command.tmp"
                pending.write_bytes(struct.pack("<QQq", serial, kind, value))
                pending.replace(control / "sky-command")
                return accepted_frame(lambda frame: frame[0] == serial)

            running = accepted_frame(lambda frame: frame[1] > started_after and frame[4] > 1)
            paused = command(1)
            first = command(4, scrubs[0])
            repeated = command(4, scrubs[1])
            if (paused[3] != 1 or first[1] != scrubs[0]
                    or repeated[1] != scrubs[1] or paused[4:] != first[4:]
                    or paused[4:] != repeated[4:]):
                raise RuntimeError(f"Scrub changed gameplay or missed the requested time: {paused, first, repeated}")
            speed = command(5, 200)
            stepped = command(3)
            reset = command(6)
            time.sleep(.15)
            frozen = command(5, 100)
            expected = starting + reset[5] * 86_400_000 / (60 * 1_000_000_000)
            if (speed[2] != 200 or speed[4:] != repeated[4:]
                    or stepped[4] != paused[4] + 1 or stepped[1] != repeated[1] + 48_000
                    or reset[2:4] != (100, 1) or reset[4:] != stepped[4:]
                    or abs(reset[1] - expected) > 1 or frozen[1:] != reset[1:]):
                raise RuntimeError(f"Step or Reset diverged: {paused, speed, stepped, reset, frozen, expected}")
            return dict(running=running, paused=paused, daylight=first, repeated=repeated, stepped=stepped,
                        reset=reset)
        finally:
            if process.poll() is None:
                process.terminate()
            process.wait(timeout=15)


def prepare_camera_shot(editor, fixture_world, root):
    """Prepare a World whose switch starts a one-second shot that looks at the floor, away from the red gate."""
    authored = json.loads(Path(fixture_world).read_text())
    authored["entities"].append(dict(id="switch", name="Camera switch", components=dict(
        transform=dict(x=0, y=1.6, z=0, rx=0, ry=0, rz=0, sx=1, sy=1, sz=1),
        interactSequence=dict(clip="shot.luseq.json", reach=2))))
    ticks = 48000
    down = [-math.sqrt(.5), 0, 0, math.sqrt(.5)]
    lens = dict(projection="perspective-finite", vertical_fov_radians=.9, vertical_span=14,
                minimum_visible_width=0, near=.1, far=200)
    keys = [dict(tick=tick, interpolation="linear", value=[x, 3, 2]) for tick, x in ((0, -.5), (ticks - 1, .5))]
    shot = dict(
        format="ludus.sequence", version=1, sequence="6e2a8c4f-1d3b-4a7e-9f5c-2b8d4e6a1c40",
        world=dict(document="", path="fixture.world.json"),
        ticks_per_second=ticks, playback=dict(start=0, end=ticks),
        bindings=[dict(id=1, label="Handheld", kind="sequence-camera", camera=dict(
            position=[-.5, 3, 2], rotation=down, lens=lens, output=1, revision=1))],
        tracks=[dict(id=10, label="Position", binding=1, channel="camera-position", enabled=True, keys=keys)],
        camera_selection=[dict(start=0, end=ticks, camera=1)])
    world = root / "fixture.world.json"
    world.write_text(json.dumps(authored))
    shot["world"]["digest"] = hashlib.sha256(world.read_bytes()).hexdigest()
    (root / "shot.luseq.json").write_text(json.dumps(shot))
    snapshot = root / "fixture.luplay"
    prepared = subprocess.run([editor, "--prepare-world", root, world.name, "raster", snapshot],
                              cwd=root, capture_output=True, text=True, timeout=60)
    if prepared.returncode != 0:
        raise RuntimeError(f"Could not prepare the camera shot: {prepared.stdout}{prepared.stderr}")
    return snapshot


def verify_camera_shot(player, editor, fixture_world):
    """Start a saved camera shot with E in the real player and return to the walking view when it ends."""
    with tempfile.TemporaryDirectory() as directory:
        output, _ = run_fixture(player, prepare_camera_shot(editor, fixture_world, Path(directory)), "entrance")
    for message in ("switch / Interact Sequence camera started.", "switch / Interact Sequence camera completed.",
                    "Interact Sequence presented its final pose"):
        if output.count(message) != 1:
            raise RuntimeError(f"Expected one '{message}': {output[-4000:]}")

    def read_color(moment):
        match = re.search(rf"Sequence fixture {moment} center RGB (\d+)", output)
        if match is None:
            raise RuntimeError(f"The player did not report the {moment} pixel: {output[-4000:]}")
        value = int(match[1])
        return value >> 16 & 255, value >> 8 & 255, value & 255

    def is_red(color):
        return color[0] > 2 * max(color[1], color[2], 1)

    colors = {moment: read_color(moment) for moment in ("before", "during", "after")}
    if [is_red(color) for color in colors.values()] != [True, False, True] or colors["before"] != colors["after"]:
        raise RuntimeError(f"Expected the gate, the floor, then the same gate view: {colors}")
    print(f"Native Play showed the saved shot and returned to the walking view: {colors}")


def verify_day_night(editor, player, fixture_world):
    """Exercise the cooked World and the Play bar's commands through accepted Metal frames."""
    import os

    midnight = int(9668.5 * 86_400_000)
    starting = midnight - 10_000
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        authored = json.loads(Path(fixture_world).read_text())
        add_earth_cycle(authored, starting / 86_400_000)
        world = root / "fixture.world.json"
        saved = json.dumps(authored).encode()
        world.write_bytes(saved)
        snapshot = root / "fixture.luplay"
        prepared = subprocess.run([editor, "--prepare-world", root, world.name, "raster", snapshot],
                                  cwd=root, capture_output=True, text=True, timeout=60)
        if prepared.returncode != 0:
            raise RuntimeError(f"Cannot prepare the authored Earth cycle: {prepared.stdout}{prepared.stderr}")
        accepted = snapshot.read_bytes()
        header = json.loads(accepted.split(b"\n", 1)[0])
        if header["version"] != 10 or len(header["earthObserver"]["cycleLights"]) != 2:
            raise RuntimeError(f"Expected both Earth lights in the prepared cycle: {header['earthObserver']}")

        # Freeze, scrub twice, step once and reset at the same simulation tick.
        for zone in ("UTC", "Pacific/Honolulu"):
            control = root / zone.replace("/", "-")
            control.mkdir()
            frames = drive_sky_session([player, snapshot, "entrance"], control, {**os.environ, "TZ": zone},
                                       starting, (midnight + 43_200_000, midnight + 10_000), started_after=midnight)
            print(f"Metal Play {zone}: " + ", ".join(f"{name}={frame}" for name, frame in frames.items()))
        if world.read_bytes() != saved or snapshot.read_bytes() != accepted:
            raise RuntimeError("Sky session commands changed the saved World or the prepared snapshot")


def verify_standalone_capture(player):
    """The editor's standalone fallback: one capture of the frame after the first playable one, then exit."""
    import os
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "room.luplay"
        make_fixture(path)
        captures = Path(directory) / "capture"
        captures.mkdir()
        environment = {**os.environ, "MTL_CAPTURE_ENABLED": "1"}
        run = subprocess.run([player, path, "start", "--capture-next-frame", captures], capture_output=True, text=True,
                             timeout=180, env=environment)
        output = run.stdout + run.stderr
        if run.returncode != 0:
            raise SystemExit(f"The standalone capture failed ({run.returncode}):\n{output}")
        manifests = sorted(captures.glob("*.manifest.json"))
        if len(manifests) != 1:
            raise SystemExit(f"Expected one capture manifest, found {[m.name for m in manifests]}:\n{output}")
        manifest = json.loads(manifests[0].read_text())
        if (manifest.get("targetRole") != "Standalone" or manifest.get("targetName") != "First-person player"
                or not isinstance(manifest.get("producerIdentity"), int) or manifest["producerIdentity"] <= 0):
            raise SystemExit(f"The manifest does not name the standalone player: {manifest}")
        if manifest.get("capturedFrame", 0) <= manifest.get("requestedFrame", 0):
            raise SystemExit(f"The capture must follow its request: {manifest}")
        if not (captures / manifest["artifact"]).exists():
            raise SystemExit(f"The artifact {manifest['artifact']} is missing")
        if "Captured frame" not in output:
            raise SystemExit(f"The player did not report the capture:\n{output}")
        # Without the capture layer the player names the repair and exits with an error.
        refused = Path(directory) / "refused"
        refused.mkdir()
        environment.pop("MTL_CAPTURE_ENABLED")
        failed = subprocess.run([player, path, "start", "--capture-next-frame", refused], capture_output=True,
                                text=True, timeout=180, env=environment)
        if failed.returncode == 0 or "MTL_CAPTURE_ENABLED=1" not in failed.stdout + failed.stderr:
            raise SystemExit(f"A player without Metal capture must refuse:\n{failed.stdout}{failed.stderr}")
        if any(refused.iterdir()):
            raise SystemExit("A refused capture must write nothing")


if __name__ == "__main__":
    if sys.argv[1] == "--write":
        make_fixture(Path(sys.argv[2]))
    elif sys.argv[1] == "--flicker":
        verify_flicker(sys.argv[2])
    elif len(sys.argv) == 3 and sys.argv[1] == "--switch":
        verify_switch(sys.argv[2])
    elif sys.argv[1] == "--door":
        verify_door(*sys.argv[2:])
    elif sys.argv[1] == "--day-night":
        verify_day_night(sys.argv[3], sys.argv[2], sys.argv[4])
    elif sys.argv[1] == "--camera-shot":
        verify_camera_shot(*sys.argv[2:])
    elif sys.argv[1] == "--standalone-capture":
        verify_standalone_capture(sys.argv[2])
    else:
        package = None
        if len(sys.argv) > 2:
            package = read_package(sys.argv[2])
        if len(sys.argv) > 3:
            verify_editor_preparation(sys.argv[3], sys.argv[1], package, sys.argv[4])
        else:
            verify(sys.argv[1], package)
