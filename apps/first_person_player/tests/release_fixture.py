"""Exercise the Editor Release adapter and run the signed World app away from its inputs."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile


REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / "scripts/python"))

import editor_tool
from ludus_tools import world_release
from ludus_tools.identity import load_prefix_manifest
from ludus_tools.package_verify import extract_archive, file_digest
from test_editor_tool import ProtocolClient

from native_fixture import add_earth_cycle, drive_sky_session, require_rendered_toggle

# The Earth cycle starts at 2026-06-22 18:00 UTC (days since J2000), 24 minutes before sunset at the
# add_earth_cycle observer. The fixture walk's 121 ticks advance a 60-second day by 48 minutes, from a
# solar elevation of +3.8° to -4.0° (NOAA low-precision solar position).
EVENING_DAYS = 9669.25
DAY_MILLISECONDS = 86_400_000
NOON_MILLISECONDS = int(9668.95 * DAY_MILLISECONDS)  # 10:48 UTC, near local solar noon.
NIGHT_MILLISECONDS = int(9669.4 * DAY_MILLISECONDS)  # 21:36 UTC.
# Two visible lamps with distinct names and intensities, so each package's outcome names its target.
LAMPS = {"lamp.a": ("Lamp A", -2, 60), "lamp.b": ("Lamp B", 2, 40)}
SWITCH = "wall.switch"
# The player's switch fixture presses from its spawn, behind the pillar, twice in clear view, then from a
# neighbor point out of reach (DriveSwitchFixture in main.cpp). The pillar blocks the second press.
SWITCH_POSITION = (1.4, 1.6, -2.5)
SWITCH_OUTCOMES = ("out-of-reach", "blocked", "off", "on", "out-of-reach")
# A movable blocker with a collider. It first stands in the forward walk; the saved move places it on the
# strafe path, so its old location becomes passable and its new location blocks. The blocked eye stops one
# player clearance from the collider face; the gate check measures that clearance (face Z -3.2, eye Z -2.958).
BLOCKER = "movable.blocker"
BLOCKER_PLACEMENTS = {"original": dict(x=0, z=-1.5, sx=1, sz=.4), "moved": dict(x=3, z=-2.958, sx=.4, sz=1)}
GATE_FACE_Z = -3.2
GATE_EYE_Z = -2.958
PLAYER_CLEARANCE = GATE_EYE_Z - GATE_FACE_Z
COLLISION_TOLERANCE = .03
# A second First Person Player used only through Play From Selected Spawn. The saved default stays `entrance`.
# Metres. Play's Development player and the Release player are separate builds of the same fixed-tick code.
PLAY_POSE_TOLERANCE = 1e-3
LOOKOUT = "lookout"
LOOKOUT_EYE = (3, 1.6, 1)


def write_json(path, value):
    path.write_text(json.dumps(value, indent=2) + "\n", encoding="utf-8")


def write_descriptor(project, sdk, name):
    project.mkdir()
    identity = load_prefix_manifest(sdk)
    write_json(project / "ludus.project.json", dict(
        version=2, name=name, provider="cmake", source_dir=".", preset="macos-clang-development",
        target="Game", run=dict(cwd=".", args=[]), engine=dict(version=identity.engine_version, components=[], features=[]),
        template=dict(id="minimal", version=7)))
    write_json(project / "ludus.lock.json", dict(schema_version=1, resolved=False,
        engine=dict(version=identity.engine_version, revision=""), template_version=7, packages=[]))


def make_project(project, sdk):
    write_descriptor(project, sdk, "Luau Release Switch")
    world = json.loads((REPO / "tests/fixtures/first_play/first-play.world.json").read_text())
    sun = next(entity for entity in world["entities"] if entity["id"] == "sun")
    fill = json.loads(json.dumps(sun))
    fill.update(id="fill", name="Fill")
    fill["components"]["light"].update(intensity=1)
    world["entities"].append(fill)
    world["entities"].append(dict(id="switch", name="Test Switch", components=dict(
        transform=dict(x=0, y=1.6, z=0, rx=0, ry=0, rz=0, sx=1, sy=1, sz=1),
        interactBehavior=dict(asset="0000000000000001", revision="1", light="sun", reach=2))))
    world_file = project / "switch.world.json"
    write_json(world_file, world)
    write_json(project / "ludus.start.json", dict(version=1, world=world_file.name, controller="firstPerson",
                                                   spawn="entrance", renderer="raster"))
    shutil.copytree(REPO / "apps/first_person_player/behaviors", project / "scripts")
    write_json(project / "ludus.scripts.json", dict(version=1, name="world", contract="scripts/contract.json",
                                                     package="scripts/package.json"))
    return world, world_file


def author_cycle_world(target, blocker="moved"):
    """The first-play room with an Earth day–night cycle, two lamps, a lookout spawn, a movable blocker at
    `blocker` and, unless `target` is None, a switch."""
    world = json.loads((REPO / "tests/fixtures/first_play/first-play.world.json").read_text())
    add_earth_cycle(world, EVENING_DAYS)
    for key, (name, x, intensity) in LAMPS.items():
        world["entities"].append(dict(id=key, name=name, components=dict(
            transform=dict(x=x, y=2.5, z=-1, rx=0, ry=0, rz=0, sx=1, sy=1, sz=1),
            light=dict(kind="point", enabled=True, r=1, g=.8, b=.6, intensity=intensity, startsOffInPlay=False,
                       range=6, innerAngle=25, outerAngle=30))))
    world["entities"].append(dict(id="pillar", name="Pillar", components=dict(
        transform=dict(x=.7, y=1.5, z=-1.875, rx=0, ry=0, rz=0, sx=.3, sy=3, sz=.3),
        renderable=dict(mesh="mesh.cube", texture="", visible=True, r=.3, g=.3, b=.8), staticCollider={})))
    placement = BLOCKER_PLACEMENTS[blocker]
    world["entities"].append(dict(id=BLOCKER, name="Movable Blocker", components=dict(
        transform=dict(x=placement["x"], y=1, z=placement["z"], rx=0, ry=0, rz=0, sx=placement["sx"], sy=2,
                       sz=placement["sz"]),
        renderable=dict(mesh="mesh.cube", texture="", visible=True, r=.2, g=.7, b=.3), staticCollider={})))
    x, y, z = LOOKOUT_EYE
    world["entities"].append(dict(id=LOOKOUT, name="Lookout", components=dict(
        transform=dict(x=x, y=y, z=z, rx=0, ry=0, rz=0, sx=1, sy=1, sz=1), firstPersonPlayer=dict(speed=6))))
    if target is not None:
        x, y, z = SWITCH_POSITION
        world["entities"].append(dict(id=SWITCH, name="Wall Switch", components=dict(
            transform=dict(x=x, y=y, z=z, rx=0, ry=0, rz=0, sx=.15, sy=.15, sz=.05),
            renderable=dict(mesh="mesh.cube", texture="", visible=True, r=.9, g=.9, b=.2),
            onInteract=dict(action="Toggle Light", light=target, reach=2))))
    return world


def make_cycle_project(project, sdk, target, blocker="moved"):
    write_descriptor(project, sdk, "Earth Cycle Release")
    world_file = project / "cycle.world.json"
    write_json(world_file, author_cycle_world(target, blocker))
    write_json(project / "ludus.start.json", dict(version=1, world=world_file.name, controller="firstPerson",
                                                   spawn="entrance", renderer="raster"))
    return world_file


def extract_moved(package_dir, work, expected_world, spawn="entrance"):
    """Extract the archive, move it away from its extraction path and check its saved World identity."""
    archive = package_dir / "game.zip"
    with tempfile.TemporaryDirectory(prefix="ludus-world-extract-") as directory:
        original = Path(directory) / "extracted"
        original.mkdir()
        manifest = extract_archive(archive, original)
        runtime = work / "moved app"
        work.mkdir()
        shutil.move(original, runtime)
    if manifest["world"]["worldSha256"] != expected_world or manifest["world"]["spawn"] != spawn:
        raise RuntimeError("The manifest did not identify the saved World and spawn")
    entries = {entry["path"] for entry in manifest["files"]}
    if any(name.endswith((".luau", ".world.json", ".lupack")) for name in entries):
        raise RuntimeError("The package includes authoring files or an extra script package")
    return runtime, manifest


def run_moved(runtime, manifest, work, *, offline=False):
    argv = [str(runtime / manifest["entryPoint"]), "--verify-fixture"]
    if offline:
        argv = ["/usr/bin/sandbox-exec", "-p", "(version 1) (allow default) (deny network*)", *argv]
    run = subprocess.run(argv, cwd=work, env={"PATH": "/usr/bin:/bin"}, capture_output=True, text=True, timeout=180)
    output = run.stdout + run.stderr
    (work / "play.log").write_text(output)
    if run.returncode or "World ready." not in run.stdout:
        raise RuntimeError(f"The moved app could not play: {output[-3000:]}")
    return output


def read_source_ids(snapshot):
    """Map authored entity IDs to the light and switch source IDs the player reports."""
    with snapshot.open("rb") as handle:
        header = json.loads(handle.readline())
    ids = {}
    for entity in header["entities"]:
        if "lightSourceId" in entity:
            ids[entity["id"]] = entity["lightSourceId"]
        if "onInteract" in entity:
            ids[entity["id"]] = entity["onInteract"]["switch"]
    return header, ids


def check_switch_run(output, ids, target):
    """Check one fixture run against the authored binding. Returns the observed attempts and final lights."""
    switch = ids[SWITCH]
    attempts = re.findall(r"WorldSwitchAttempt (\d+) (\d+) (\d+) ([\w-]+)", output)
    expected = [(switch, ids[target] if outcome in ("on", "off") else "0", outcome) for outcome in SWITCH_OUTCOMES]
    if [attempt[1:] for attempt in attempts] != expected:
        raise RuntimeError(f"Expected {expected} for {target}, got {attempts}")
    lights = {source: float(value) for source, value in re.findall(r"Switch fixture light (\d+) intensity (\S+)", output)}
    for key, (_, _, intensity) in LAMPS.items():
        if lights.get(ids[key]) != intensity:
            raise RuntimeError(f"{key} did not end at its authored intensity {intensity}: {lights}")
    return attempts, lights


def replay_cycle_switch(package_dir, work, expected_world, target, *, offline=False):
    runtime, manifest = extract_moved(package_dir, work, expected_world)
    header, ids = read_source_ids(runtime / world_release.SNAPSHOT)
    other = next(key for key in LAMPS if key != target)
    output = run_moved(runtime, manifest, work, offline=offline)
    attempts, lights = check_switch_run(output, ids, target)
    if any(attempt[2] == ids[other] for attempt in attempts):
        raise RuntimeError(f"The switch changed {other}, which the saved World does not bind")
    start = read_poses(output)[0]
    if max(abs(start[i] - (0, 1.6, 0)[i]) for i in range(3)) > .02:
        raise RuntimeError(f"The package did not start at the saved default spawn entrance: {start}")
    print(f"{package_dir.name} | {'network denied' if offline else 'normal'} | switch -> {target} "
          f"start={start[:3]} attempts={[attempt[3] for attempt in attempts]} lights={lights} "
          f"manifest v{header['version']}", flush=True)
    return runtime, manifest


def replay_cycle_sky(runtime, manifest, work):
    """Pause, scrub to noon and night, step and reset the relocated app's running Earth cycle."""
    control = work / "sky"
    control.mkdir()
    start = int(EVENING_DAYS * DAY_MILLISECONDS)
    frames = drive_sky_session([runtime / manifest["entryPoint"]], control, {"PATH": "/usr/bin:/bin"}, start,
                               (NOON_MILLISECONDS, NIGHT_MILLISECONDS), started_after=start)
    print(f"sky control | " + ", ".join(f"{name}={frame[1:6]}" for name, frame in frames.items()), flush=True)


def read_poses(output):
    return {int(frame): tuple(map(float, values)) for frame, *values in re.findall(
        r"Fixture frame (\d+) eye (\S+) (\S+) (\S+) yaw (\S+) pitch (\S+)", output)}


def expected_walk(blocker):
    """Blocked forward Z and final strafe X from the authored collider and its World transform."""
    placement = BLOCKER_PLACEMENTS[blocker]
    blocked = GATE_EYE_Z
    clear = 6.1
    if blocker == "original":
        blocked = placement["z"] + placement["sz"] / 2 + PLAYER_CLEARANCE
    else:
        clear = placement["x"] - placement["sx"] / 2 - PLAYER_CLEARANCE
    return blocked, clear


def check_walk(output, blocker, source):
    poses = read_poses(output)
    blocked, clear = expected_walk(blocker)
    if (max(abs(poses[0][i] - (0, 1.6, 0)[i]) for i in range(3)) > .02
            or abs(poses[59][2] - blocked) > COLLISION_TOLERANCE or abs(poses[120][0] - clear) > COLLISION_TOLERANCE):
        raise RuntimeError(f"{source} with the {blocker} blocker expected blocked Z {blocked:.3f} and clear X "
                           f"{clear:.3f}: {poses[0]}, {poses[59]}, {poses[120]}")
    return poses


def play_walk(editor, sdk, project, world, blocker, work):
    """Run the saved World as Editor Play does: the Editor's preparation and the SDK player, same inputs."""
    work.mkdir()
    snapshot = work / "play.luplay"
    subprocess.run([str(editor), "--prepare-world", str(project), world, "raster", str(snapshot)],
                   cwd=project, check=True, capture_output=True, timeout=180)
    # Editor Play launches the player bundled beside the Editor, as this does.
    run = subprocess.run([str(editor.parent / world_release.EXECUTABLE), str(snapshot), "entrance",
                          "--verify-fixture"], cwd=work, capture_output=True, text=True, timeout=180)
    if run.returncode:
        raise RuntimeError(f"Play run failed: {(run.stdout + run.stderr)[-3000:]}")
    return check_walk(run.stdout + run.stderr, blocker, "Play")


def replay_cycle_walk(package_dir, work, expected_world, blocker, play_poses):
    runtime, manifest = extract_moved(package_dir, work, expected_world)
    output = run_moved(runtime, manifest, work)
    poses = check_walk(output, blocker, "Release")
    for frame in (0, 59, 120):
        if max(abs(a - b) for a, b in zip(poses[frame][:3], play_poses[frame][:3])) > PLAY_POSE_TOLERANCE:
            raise RuntimeError(f"First divergence from Play at frame {frame}: {poses[frame]} vs {play_poses[frame]}")
    samples = {int(frame): (int(rgb), int(lights)) for frame, rgb, _, lights in re.findall(
        r"Fixture sample (\d+) rgb (\d+) textures (\d+) shadow lights (\d+)", output)}
    # The Sun sets during the walk while the Moon stays up, so the Sun's directional shadow drops out.
    if samples.get(0, (0, 0))[1] != 2 or samples.get(120, (0, 0))[1] != 1:
        raise RuntimeError(f"Expected the Sun and Moon to cast shadows at the start and only the Moon after sunset: {samples}")
    blocked, clear = expected_walk(blocker)
    print(f"{package_dir.name} | {blocker} blocker | expected blocked Z {blocked:.3f} clear X {clear:.3f} | "
          f"Release spawn={poses[0][:3]} blocked={poses[59][2]:.3f} clear={poses[120][0]:.3f} = Play | "
          f"evening samples={samples}", flush=True)
    return samples


def run_cycle(args):
    """Package the Earth-cycle World four times through the Editor adapter and replay each from a moved copy."""
    project = args.workspace / "cycle-project"
    world_file = make_cycle_project(project, args.sdk, None, "original")
    walks = {}
    for blocker in ("original", "moved"):
        write_json(world_file, author_cycle_world(None, blocker))
        digest = file_digest(world_file)
        play = play_walk(args.editor, args.sdk, project, world_file.name, blocker,
                         args.workspace / f"play-{blocker}")
        walks[blocker] = package(project, args.sdk, args.editor, f"cycle-walk-{blocker}")
        print(f"World revision {blocker}: {digest}", flush=True)
        replay_cycle_walk(walks[blocker], args.workspace / f"cycle-walk-{blocker}", digest, blocker, play)
    write_json(world_file, author_cycle_world("lamp.a"))
    digest_a = file_digest(world_file)
    first = package(project, args.sdk, args.editor, "cycle-a")
    archive_a = file_digest(first / "game.zip")
    runtime, manifest = replay_cycle_switch(first, args.workspace / "cycle-a", digest_a, "lamp.a")
    replay_cycle_sky(runtime, manifest, args.workspace / "cycle-a")
    if args.offline:
        replay_cycle_switch(first, args.workspace / "cycle-a-offline", digest_a, "lamp.a", offline=True)
    write_json(world_file, author_cycle_world("lamp.b"))
    second = package(project, args.sdk, args.editor, "cycle-b")
    if file_digest(first / "game.zip") != archive_a:
        raise RuntimeError("Packaging revision B changed the revision A archive")
    replay_cycle_switch(second, args.workspace / "cycle-b", file_digest(world_file), "lamp.b")
    for name, directory in (("walk original", walks["original"]), ("walk moved", walks["moved"]), ("A", first),
                            ("B", second)):
        print(f"archive {name}: {file_digest(directory / 'game.zip')}", flush=True)


def verify_cycle_package(argv):
    """Replay one package made elsewhere, such as by the Editor Release dialog."""
    parser = argparse.ArgumentParser(description=verify_cycle_package.__doc__)
    parser.add_argument("--package", type=lambda value: Path(value).resolve(), required=True)
    parser.add_argument("--world-sha256", required=True)
    parser.add_argument("--target", choices=sorted(LAMPS), required=True)
    parser.add_argument("--work", type=lambda value: Path(value).resolve(), required=True)
    args = parser.parse_args(argv)
    replay_cycle_switch(args.package, args.work, args.world_sha256, args.target)


def verify_play_start(argv):
    """Run a recorded Play snapshot from its launched spawn and check the first frame's eye and optional switch target."""
    parser = argparse.ArgumentParser(description=verify_play_start.__doc__)
    parser.add_argument("--player", type=lambda value: Path(value).resolve(), required=True)
    parser.add_argument("--snapshot", type=lambda value: Path(value).resolve(), required=True)
    parser.add_argument("--spawn", required=True)
    parser.add_argument("--target", choices=sorted(LAMPS))
    args = parser.parse_args(argv)
    run = subprocess.run([str(args.player), str(args.snapshot), args.spawn, "--verify-fixture"],
                         cwd=args.snapshot.parent, capture_output=True, text=True, timeout=180)
    output = run.stdout + run.stderr
    if run.returncode:
        raise RuntimeError(f"The recorded Play snapshot did not run: {output[-3000:]}")
    start = read_poses(output)[0]
    expected = LOOKOUT_EYE if args.spawn == LOOKOUT else (0, 1.6, 0)
    if max(abs(start[i] - expected[i]) for i in range(3)) > .02:
        raise RuntimeError(f"Play from {args.spawn} started at {start}, expected {expected}")
    if args.target is not None:
        _, ids = read_source_ids(args.snapshot)
        other = next(key for key in LAMPS if key != args.target)
        attempts, lights = check_switch_run(output, ids, args.target)
        if any(attempt[2] == ids[other] for attempt in attempts):
            raise RuntimeError(f"The switch changed {other}, which the snapshot does not bind")
        print(f"Play snapshot {args.snapshot.name} | spawn {args.spawn} start={start[:3]} "
              f"switch -> {args.target} attempts={[attempt[3] for attempt in attempts]} lights={lights}", flush=True)
        return
    print(f"Play snapshot {args.snapshot.name} | spawn {args.spawn} start={start[:3]}", flush=True)


def write_cycle_project(argv):
    """Write the redistributable Earth-cycle project with its switch bound to one lamp."""
    parser = argparse.ArgumentParser(description=write_cycle_project.__doc__)
    parser.add_argument("--project", type=lambda value: Path(value).resolve(), required=True)
    parser.add_argument("--sdk", type=lambda value: Path(value).resolve(), required=True)
    parser.add_argument("--target", choices=sorted(LAMPS), required=True)
    args = parser.parse_args(argv)
    make_cycle_project(args.project, args.sdk, args.target)


def package(project, sdk, editor, version, *, should_succeed=True):
    descriptor = project / "ludus.project.json"
    context = editor_tool._make_context(REPO)
    context.editor_executable = editor
    client = ProtocolClient(context)
    try:
        client.send(dict(protocol=1, job="0000000000000001", operation="package", project=str(descriptor),
                         expected_sha256=hashlib.sha256(descriptor.read_bytes()).hexdigest(),
                         profile=world_release.PROFILE, version=version, sdk=str(sdk)))
        events = client.events(timeout=180)
    finally:
        client.cleanup()
    result = events[-1]
    if should_succeed:
        if result["code"] != "Ok":
            raise RuntimeError(f"Release failed: {events[-12:]}")
        output = project / "out/packages" / world_release.PROFILE
        return next(candidate for candidate in output.iterdir() if (candidate / "package.json").is_file()
                    and json.loads((candidate / "package.json").read_text())["version"] == version)
    if result["code"] != "ReleaseFailed" or "Restore the World file" not in json.dumps(events):
        raise RuntimeError(f"Missing World did not produce a repairable diagnostic: {events[-12:]}")
    return None


def replay(package_dir, work, expected_intensity, expected_world, *, offline=False):
    archive = package_dir / "game.zip"
    runtime, manifest = extract_moved(package_dir, work, expected_world)
    output = run_moved(runtime, manifest, work, offline=offline)
    effects = [float(value) for value in re.findall(r"switch / Interact Behavior asset 1: light intensity (\S+)\.", output)]
    if effects != [0, expected_intensity]:
        raise RuntimeError(f"Expected the saved target to toggle twice, including its authored intensity: {effects}")
    require_rendered_toggle(output)
    poses = {int(frame): tuple(map(float, values)) for frame, *values in re.findall(
        r"Fixture frame (\d+) eye (\S+) (\S+) (\S+) yaw (\S+) pitch (\S+)", output)}
    if (abs(poses[0][1] - 1.6) > 0.02 or abs(poses[0][2]) > 0.02 or not -3.10 < poses[59][2] < -2.70
            or poses[120][0] < 3.5):
        raise RuntimeError(f"The saved spawn, gate collision, or clear strafe differed: {poses[0]}, {poses[59]}, {poses[120]}")
    print(f"{archive.parent.name} | {'network denied' if offline else 'normal'} | "
          f"spawn={poses[0][:3]} blocked={poses[59][2]:.3f} clear={poses[120][0]:.3f} lights={effects}", flush=True)


def main():
    if sys.argv[1:2] == ["verify-cycle-package"]:
        return verify_cycle_package(sys.argv[2:])
    if sys.argv[1:2] == ["verify-play-start"]:
        return verify_play_start(sys.argv[2:])
    if sys.argv[1:2] == ["write-cycle-project"]:
        return write_cycle_project(sys.argv[2:])
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--editor", type=lambda value: Path(value).resolve(), required=True)
    parser.add_argument("--sdk", type=lambda value: Path(value).resolve(), required=True)
    parser.add_argument("--workspace", type=lambda value: Path(value).resolve(), required=True)
    parser.add_argument("--offline", action="store_true", help="also exercise a launch with sandbox-exec denying network")
    parser.add_argument("--cycle-only", action="store_true",
                        help="package only the Earth-cycle World with its On Interact switch")
    args = parser.parse_args()
    args.workspace.mkdir()
    run_cycle(args)
    if args.cycle_only:
        return
    project = args.workspace / "project"
    world, world_file = make_project(project, args.sdk)
    digest_a = file_digest(world_file)
    first = package(project, args.sdk, args.editor, "fixture-a")
    archive_a = file_digest(first / "game.zip")
    replay(first, args.workspace / "run-a", 3, digest_a)
    if args.offline:
        replay(first, args.workspace / "run-a-offline", 3, digest_a, offline=True)

    backup = world_file.rename(world_file.with_suffix(".backup"))
    before = set(first.parent.iterdir())
    package(project, args.sdk, args.editor, "missing-world", should_succeed=False)
    if set(first.parent.iterdir()) != before or file_digest(first / "game.zip") != archive_a:
        raise RuntimeError("Failed Release changed the previous package")
    backup.rename(world_file)
    world["entities"][-1]["components"]["interactBehavior"]["light"] = "fill"
    write_json(world_file, world)
    second = package(project, args.sdk, args.editor, "fixture-b")
    if first == second or file_digest(first / "game.zip") != archive_a:
        raise RuntimeError("The saved retarget did not publish independently of the first package")
    replay(second, args.workspace / "run-b", 1, file_digest(world_file))


if __name__ == "__main__":
    main()
