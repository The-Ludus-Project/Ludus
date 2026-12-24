"""Walk the First Person starter and the Locked Door Room in Play and in moved Release exports.

Every walk uses the player's own look, movement, jump and interact controls (walk_trial.h) and saves its outcome.
"""
import argparse
import json
import math
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

from release_fixture import REPO, editor_tool, extract_moved, file_digest, package, write_json

from ludus_tools import first_person_template as starter
from ludus_tools import world_release
from ludus_tools.behavior_workspace import arguments, cooked_package, load
from ludus_tools.create import create_project
from ludus_tools.identity import load_prefix_manifest

LOCKED_DOOR = REPO / "examples/locked-door-room"
LOCKED_DOOR_WORLD = "worlds/locked-door.world.json"
DOOR_Z = -5
RUN_SECONDS = 180
POSE_TOLERANCE = .02

STARTER_ROUTE = [{"walkTo": [0, -11], "within": .5}]
STARTER_JOURNEY = [*STARTER_ROUTE, {"interact": 1}]
# The same route as held keys: forward for 168 ticks, with one jump before the barrier.
STARTER_TIMELINE = [{"walkTo": [0, -11], "within": .5, "holdForwardTicks": 168, "jumpAtTicks": [90]}]


def door_route(presses):
    return [{"walkTo": [0, -3.6], "within": .3}, {"interact": presses}, {"walkTo": [0, -9], "within": .5}]


def read_world(project, world):
    return json.loads((project / world).read_text())


def find_entity(world, key):
    return next(entity for entity in world["entities"] if entity["id"] == key)


class Walker:
    """Launches one prepared World per walk and reads the result the player saved."""

    def __init__(self, workspace):
        self.workspace = workspace
        self.rows = []

    def _begin(self, name, steps):
        directory = self.workspace / "walks" / name
        output = directory / "result"
        output.mkdir(parents=True)
        plan = directory / "plan.json"
        write_json(plan, dict(version=1, steps=steps))
        return directory, ["--verify-walk", str(plan), str(output)]

    def _finish(self, name, directory, log, is_clean_exit, expected):
        (directory / "player.log").write_text(log)
        saved = directory / "result/walk.json"
        if not saved.is_file():
            raise RuntimeError(f"{name} saved no walk result: {log[-3000:]}")
        walk = json.loads(saved.read_text())
        if walk["outcome"] != expected or is_clean_exit != (expected == "reached"):
            raise RuntimeError(f"{name} expected {expected}, got {walk['outcome']} at {walk['eyeWorld']}: {log[-3000:]}")
        eye = [round(value, 3) for value in walk["eyeWorld"]]
        self.rows.append(dict(walk=name, outcome=walk["outcome"], step=f"{walk['step']}/{walk['steps']}",
                              ticks=walk["ticks"], eye=eye))
        print(f"{name} | {walk['outcome']} at step {walk['step']}/{walk['steps']} eye={eye} ticks={walk['ticks']}",
              flush=True)
        return walk, log

    def play(self, name, player, snapshot, spawn, steps, expected="reached", *, has_behavior=False):
        """Run Editor Play's supervised native stage on a World the Editor prepared."""
        directory, walk = self._begin(name, steps)
        events = []
        control, parent = os.pipe()
        try:
            os.set_blocking(control, False)
            writer = editor_tool.ProtocolWriter("walk", lambda line: events.append(json.loads(line)))
            context = editor_tool.ToolContext(REPO, None, None, builtin_player=player)
            operation = editor_tool.Operation(context, writer, "walk", "play", snapshot, "", control)
            options = ["--project-behavior"] if has_behavior else []
            result = operation._run_runtime(player, directory, [str(snapshot), spawn, *options, *walk],
                                            os.environ.copy(), is_builtin=True)
        finally:
            os.close(control)
            os.close(parent)
        log = "".join(event["text"] for event in events if event["type"] == "output")
        if not result.cleanup_confirmed or not any(event["type"] == "runtime_ready" for event in events):
            raise RuntimeError(f"{name} did not reach a controllable frame: {result.message} {log[-3000:]}")
        return self._finish(name, directory, log, result.outcome == "success", expected)

    def release(self, name, runtime, manifest, steps, expected="reached", *, offline=False):
        """Run a moved export with its own executable and a plain environment."""
        directory, walk = self._begin(name, steps)
        argv = [str(runtime / manifest["entryPoint"]), *walk]
        if offline:
            argv = ["/usr/bin/sandbox-exec", "-p", "(version 1) (allow default) (deny network*)", *argv]
        run = subprocess.run(argv, cwd=directory, env={"PATH": "/usr/bin:/bin"}, capture_output=True, text=True,
                             timeout=RUN_SECONDS)
        return self._finish(name, directory, run.stdout + run.stderr, run.returncode == 0, expected)


class Fixture:
    def __init__(self, args):
        self.args = args
        self.player = args.editor.parent / world_release.EXECUTABLE
        self.walker = Walker(args.workspace)
        self.identities = {}

    def prepare(self, project, world, name, behavior=None):
        snapshot = self.args.workspace / f"{name}.luplay"
        argv = [str(self.args.editor), "--prepare-world", str(project), world, "raster", str(snapshot)]
        run = subprocess.run([*argv, *([str(behavior)] if behavior else [])], cwd=project, capture_output=True,
                             text=True, timeout=RUN_SECONDS)
        if run.returncode:
            raise RuntimeError(f"Could not prepare {world}: {run.stdout}{run.stderr}")
        return snapshot

    def cook(self, project, name):
        output = self.args.workspace / f"cook-{name}"
        sdk = self.args.sdk
        subprocess.run([sys.executable, str(sdk / "share/Ludus/behavior/behavior_cook.py"),
                        *arguments(project, output, sdk)], cwd=project, check=True, timeout=RUN_SECONDS)
        return cooked_package(output / load(project)["name"])

    def export(self, project, sdk, name, world, spawn=starter.SPAWN):
        packaged = package(project, sdk, self.args.editor, name)
        digest = file_digest(project / world)
        runtime, manifest = extract_moved(packaged, self.args.workspace / f"moved-{name}", digest, spawn)
        self.identities[name] = dict(world=digest, archive=file_digest(packaged / "game.zip"),
                                     snapshot=manifest["world"]["snapshotSha256"],
                                     behavior=manifest["world"]["behavior"])
        return packaged, runtime, manifest

    def make_starter(self, name, sdk):
        project = self.args.workspace / name
        create_project(project, name=name.replace("-", "_"), template_id="first-person",
                       engine_version=load_prefix_manifest(sdk).engine_version, preset="macos-clang-development")
        return project

    def check_starter(self):
        """The starter needs no script provider: it packages with an SDK that has none."""
        sdk = self.args.native_sdk
        if "Behavior" in load_prefix_manifest(sdk).features:
            raise RuntimeError("Pass a Release SDK without the Behavior provider as --native-sdk")
        project = self.make_starter("starter", sdk)
        world_file = project / starter.WORLD_RELPATH
        play = self.prepare(project, starter.WORLD_RELPATH, "starter")
        _, log = self.walker.play("starter play", self.player, play, starter.SPAWN, STARTER_JOURNEY)
        if len(re.findall(r"WorldSwitchAttempt \d+ \d+ \d+ on", log)) != 1:
            raise RuntimeError(f"The starter's switch did not turn its lamp on: {log[-2000:]}")
        self.walker.play("starter play timeline", self.player, play, starter.SPAWN, STARTER_TIMELINE)
        packaged, runtime, manifest = self.export(project, sdk, "starter", starter.WORLD_RELPATH)
        archive = file_digest(packaged / "game.zip")
        self.walker.release("starter release", runtime, manifest, STARTER_JOURNEY)
        self.walker.release("starter release offline", runtime, manifest, STARTER_JOURNEY, offline=True)
        self.walker.release("starter release timeline", runtime, manifest, STARTER_TIMELINE)

        authored = read_world(project, starter.WORLD_RELPATH)
        blocked = json.loads(json.dumps(authored))
        blocked["entities"].append(starter.make_block("test.wall", "Blocking Wall", (0, 1.5, -9), (8, 3, .3),
                                                      starter.WALL_COLOR))
        write_json(world_file, blocked)
        play = self.prepare(project, starter.WORLD_RELPATH, "starter-blocked")
        walk, _ = self.walker.play("starter play blocked", self.player, play, starter.SPAWN, STARTER_ROUTE, "stalled")
        if abs(walk["eyeWorld"][2] - (-9 + .15 + .24)) > POSE_TOLERANCE:
            raise RuntimeError(f"The stall did not name the blocking wall: {walk['eyeWorld']}")

        # One layout edit: move the practice block onto the route. The walk is unchanged.
        find_entity(authored, starter.PRACTICE_OBSTACLE)["components"]["transform"]["x"] = 0
        write_json(world_file, authored)
        play = self.prepare(project, starter.WORLD_RELPATH, "starter-moved")
        self.walker.play("starter play moved block", self.player, play, starter.SPAWN, STARTER_JOURNEY)
        self.walker.play("starter play moved block timeline", self.player, play, starter.SPAWN, STARTER_TIMELINE,
                         "missed")
        _, runtime, manifest = self.export(project, sdk, "starter-moved", starter.WORLD_RELPATH)
        self.walker.release("starter release moved block", runtime, manifest, STARTER_JOURNEY)
        if file_digest(packaged / "game.zip") != archive:
            raise RuntimeError("Packaging the edited starter changed the first archive")

    def check_spawn_variant(self):
        """Two projects from one template stay independent when one moves and turns its Player Spawn."""
        baseline = self.make_starter("spawn-baseline", self.args.native_sdk)
        variant = self.make_starter("spawn-variant", self.args.native_sdk)
        before = file_digest(baseline / starter.WORLD_RELPATH)
        world = read_world(variant, starter.WORLD_RELPATH)
        spawn = find_entity(world, starter.SPAWN)["components"]["transform"]
        spawn.update(x=2.5, z=-9, ry=90)
        write_json(variant / starter.WORLD_RELPATH, world)
        poses = {"spawn-baseline": (0, starter.EYE_HEIGHT, 0, 0), "spawn-variant": (2.5, starter.EYE_HEIGHT, -9, math.pi / 2)}
        for project in (baseline, variant):
            name = project.name
            play = self.prepare(project, starter.WORLD_RELPATH, name)
            _, runtime, manifest = self.export(project, self.args.native_sdk, name, starter.WORLD_RELPATH)
            for walk, _ in (self.walker.play(f"{name} play", self.player, play, starter.SPAWN, [{"interact": 1}]),
                            self.walker.release(f"{name} release", runtime, manifest, [{"interact": 1}])):
                start = walk["path"][0][1:]
                if max(abs(a - b) for a, b in zip(start, poses[name])) > POSE_TOLERANCE:
                    raise RuntimeError(f"{name} started at {start}, expected {poses[name]}")
        if file_digest(baseline / starter.WORLD_RELPATH) != before:
            raise RuntimeError("Editing one project changed the other")

    def check_door(self):
        """Change the saved script from two interactions to three and compare Play with a moved export."""
        project = self.args.workspace / "locked-door"
        shutil.copytree(LOCKED_DOOR, project)
        script = project / "scripts/open_door.luau"
        source = script.read_text()
        if "INTERACTIONS_TO_OPEN = 2" not in source:
            raise RuntimeError("The example's authored count changed. Update this fixture's control case.")
        packages = {}
        for count in (2, 3):
            script.write_text(source.replace("INTERACTIONS_TO_OPEN = 2", f"INTERACTIONS_TO_OPEN = {count}"))
            name = f"door-{count}"
            behavior = self.cook(project, name)
            play = self.prepare(project, LOCKED_DOOR_WORLD, name, behavior)
            packages[count], runtime, manifest = self.export(project, self.args.sdk, name, LOCKED_DOOR_WORLD)
            self.identities[name]["package"] = file_digest(behavior)
            for presses in (2, 3):
                expected = "reached" if presses >= count else "stalled"
                walks = [self.walker.play(f"{name} play {presses} presses", self.player, play, starter.SPAWN,
                                          door_route(presses), expected, has_behavior=True),
                         self.walker.release(f"{name} release {presses} presses", runtime, manifest,
                                             door_route(presses), expected)]
                for walk, log in walks:
                    opened = len(re.findall(r"opened Door exit\.door", log))
                    if opened != (1 if expected == "reached" else 0):
                        raise RuntimeError(f"{name}: expected the door to open once in a passing walk: {log[-2000:]}")
                    if expected == "stalled" and not DOOR_Z < walk["eyeWorld"][2] < DOOR_Z + .5:
                        raise RuntimeError(f"{name}: the stall was not at the closed door: {walk['eyeWorld']}")
        if len({identity["archive"] for identity in (self.identities["door-2"], self.identities["door-3"])}) != 2:
            raise RuntimeError("The changed script did not change the archive")
        self.check_missing_package(runtime, manifest)

    def check_missing_package(self, runtime, manifest):
        """Remove the one artifact only this app needs from a disposable copy of its export, then restore it."""
        copy = self.args.workspace / "door-incomplete"
        shutil.copytree(runtime, copy, symlinks=True)
        snapshot = copy / world_release.SNAPSHOT
        complete = snapshot.read_bytes()
        line, scene = complete.split(b"\n", 1)
        header = json.loads(line)
        del header["behaviorPackage"]
        snapshot.write_bytes(json.dumps(header).encode() + b"\n" + scene)
        directory, walk = self.walker._begin("door incomplete", door_route(3))
        run = subprocess.run([str(copy / manifest["entryPoint"]), *walk], cwd=directory, env={"PATH": "/usr/bin:/bin"},
                             capture_output=True, text=True, timeout=RUN_SECONDS)
        log = run.stdout + run.stderr
        if run.returncode == 0 or "no cooked script package" not in log or "World ready." in log:
            raise RuntimeError(f"The incomplete export did not name its missing script package: {log[-2000:]}")
        print("door incomplete | refused before the first frame: no cooked script package", flush=True)
        snapshot.write_bytes(complete)
        self.walker.release("door restored", copy, manifest, door_route(3))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    path = lambda value: Path(value).resolve()
    parser.add_argument("--editor", type=path, required=True, help="Development Editor beside its first-person player")
    parser.add_argument("--sdk", type=path, required=True, help="macOS Release SDK with the Behavior provider")
    parser.add_argument("--native-sdk", type=path, required=True, help="macOS Release SDK without the Behavior provider")
    parser.add_argument("--workspace", type=path, required=True, help="absent directory for projects and evidence")
    parser.add_argument("--only", choices=("starter", "spawn", "door"), help="run one part")
    args = parser.parse_args()
    args.workspace.mkdir()
    fixture = Fixture(args)
    parts = dict(starter=fixture.check_starter, spawn=fixture.check_spawn_variant, door=fixture.check_door)
    for name, check in parts.items():
        if args.only in (None, name):
            check()
    write_json(args.workspace / "report.json", dict(walks=fixture.walker.rows, identities=fixture.identities))
    print(json.dumps(fixture.identities, indent=2), flush=True)


if __name__ == "__main__":
    main()
