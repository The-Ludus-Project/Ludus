"""Prepare two authored Worlds, relocate the Raster player and sample its presented flashlight."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

from native_fixture import read_package
from route_fixture import PICKUP_STOP_Z, run


def make_world(carry_only, *, attachment="Camera", offset_x=.02, intensity=180, range_metres=9,
               inner_angle=5, outer_angle=9):
    def entity(key, position, scale=(1, 1, 1), **components):
        transform = dict(zip(("x", "y", "z", "sx", "sy", "sz"), (*position, *scale)), rx=0, ry=0, rz=0)
        return dict(id=key, name=key, components=dict(transform=transform, **components))

    def mesh(name, red, green, blue):
        return dict(mesh="mesh." + name, visible=True, texture="", r=red, g=green, b=blue)

    rule = dict(player="eye", pickup="" if carry_only else "torch", carryOnly=carry_only,
                asset="0000000000000001", revision="1", reach=.68, attachment=attachment,
                offsetX=offset_x, offsetY=-.02, offsetZ=-.05, action="Flashlight (F)", startsOn=False,
                light="beam")
    entities = [
        entity("floor", (0, 0, 0), (16, 1, 16), renderable=mesh("plane", .4, .4, .4), staticCollider={}),
        entity("wall", (0, 2, -4), (10, 4, .2), renderable=mesh("cube", .3, .7, .8), staticCollider={}),
        entity("eye", (0, 1.601, 0), firstPersonPlayer=dict(speed=4), flashlight=rule),
        entity("beam", (0, 2, 0), light=dict(kind="spot", enabled=True, r=1, g=1, b=1,
                                            intensity=intensity, range=range_metres,
                                            innerAngle=inner_angle, outerAngle=outer_angle)),
        entity("fill", (1, 3, -2), light=dict(kind="point", enabled=True, r=1, g=1, b=1,
                                             intensity=2, range=8, innerAngle=25, outerAngle=30)),
    ]
    if not carry_only:
        entities.append(entity("torch", (0, 1.6, -1), (.2, .25, .15), renderable=mesh("cube", 1, .3, .05)))
    return dict(version=1, schema="ludus.world.default.v1", entities=entities)


def prepare(editor, root, snapshot, package_directory, world):
    source = root / f"{snapshot.stem}.world.json"
    source.write_text(json.dumps(world), encoding="utf-8")
    subprocess.run([editor, "--prepare-world", root, source.name, "raster", snapshot,
                    read_package(package_directory)], check=True, timeout=60)
    source.unlink()


def brightness(frames, index):
    return sum(frames[index][3].to_bytes(3, "big"))


def verify_route(executable, resources, cwd):
    worlds = []
    for name in ("hall", "gallery"):
        snapshot = resources / f"{name}.luplay"
        with snapshot.open("rb") as stream:
            identity = json.loads(stream.readline())["world"]
        worlds.append(dict(id=identity, snapshot=snapshot.name))
    hall, gallery = (entry["id"] for entry in worlds)
    route = resources / "route.json"
    route.write_text(json.dumps({
        "version": 1, "worlds": worlds, "start": {"world": hall, "spawn": "eye"},
        "doorways": [
            {"from": hall, "to": gallery, "spawn": "eye", "position": [.2, 1.6, PICKUP_STOP_Z], "reach": .1},
            {"from": gallery, "to": hall, "spawn": "eye", "position": [0, 1.6, 0], "reach": .5},
        ],
    }), encoding="utf-8")
    for _ in range(2):
        output, frames = run(executable, route, cwd)
        states = re.findall(r"Flashlight (available|carried and on|carried and off)\.", output)
        if states != ["available", "carried and off", "carried and on", "carried and on",
                      "carried and off", "carried and off", "carried and on"]:
            raise RuntimeError(f"Unexpected flashlight transitions {states}: {output}")
        if output.count(f"Collected pickup {hall} / torch.") != 1 or frames[21][0] != gallery or frames[25][0] != hall:
            raise RuntimeError(f"Expected one collection and a round trip: {output}")

        # A 100-count turn takes the wall centre outside the previous 9 degree cone.
        if (frames[16][3] == frames[17][3] or brightness(frames, 18) <= brightness(frames, 17)
                or abs(frames[22][2][3] - frames[21][2][3]) < .2 or brightness(frames, 22) <= brightness(frames, 23)
                or frames[25][3] == frames[0][3] or brightness(frames, 27) <= brightness(frames, 25)
                or frames[27][3] != frames[28][3]):
            raise RuntimeError(f"Expected pickup removal and a view-following beam: {frames}")
        print("Flashlight centre RGB", {i: frames[i][3] for i in (16, 17, 18, 21, 22, 23, 25, 27)})
    return route, frames


def verify_settings(editor, executable, package_directory, root, route, cwd, baseline):
    # After the return, frame 25 sees the wall with the torch off and 27 sees it on, from the same pose.
    # A 0.5 m lateral offset at the wall puts the centre ray between the 5 and 9 degree cone angles.
    def measure(**changes):
        world = make_world(False, **changes)
        prepare(editor, root, route.parent / "hall.luplay", package_directory, world)
        output, frames = run(executable, route, cwd)
        if (frames[25][3] != baseline[25][3] or frames[27][2] != baseline[27][2]
                or output.count("Flashlight carried and on.") != 3):
            raise RuntimeError(f"Changed reference pose, unlit wall or ownership for {changes}: {output}")
        return brightness(frames, 27)

    full = brightness(baseline, 27)
    off = brightness(baseline, 25)
    dim = measure(intensity=5)
    short = measure(range_metres=2)
    edge = measure(offset_x=.5)
    shoulder = measure(offset_x=.5, attachment="Right shoulder")
    wider = measure(offset_x=.5, inner_angle=8)
    narrower = measure(offset_x=.5, outer_angle=6)
    print("Flashlight wall RGB sums", dict(off=off, full=full, dim=dim, short=short, edge=edge,
                                          shoulder=shoulder, wider=wider, narrower=narrower), flush=True)
    if not (off < dim < full and short == off and off < edge < full and shoulder < edge and narrower < edge < wider):
        raise RuntimeError("Expected intensity, range, offset, attachment and each cone angle to affect the beam")


def verify(editor, player, package_directory):
    with tempfile.TemporaryDirectory(prefix="flashlight-") as directory:
        root = Path(directory).resolve()
        resources = root / "Flashlight.app/Contents/Resources"
        resources.mkdir(parents=True)
        executable = resources.parent / "MacOS" / player.name
        executable.parent.mkdir()
        shutil.copy2(player, executable)
        for name in ("hall", "gallery"):
            prepare(editor, root, resources / f"{name}.luplay", package_directory, make_world(name == "gallery"))
        cwd = root / "unrelated"
        cwd.mkdir()
        route, frames = verify_route(executable, resources, cwd)
        verify_settings(editor, executable, package_directory, root, route, cwd, frames)


def verify_viewport(editor_tests, package_directory):
    """Give the Qt test an unbound hall. The inspector authors the rule and all six beam settings."""
    with tempfile.TemporaryDirectory(prefix="flashlight-viewport-") as directory:
        hall = make_world(False, intensity=60, range_metres=7, inner_angle=4, outer_angle=12)
        player = next(entity for entity in hall["entities"] if entity["id"] == "eye")
        del player["components"]["flashlight"]
        source = Path(directory) / "hall.world.json"
        source.write_text(json.dumps(hall), encoding="utf-8")
        environment = dict(os.environ, LUDUS_FLASHLIGHT_HALL=str(source),
                           LUDUS_FLASHLIGHT_PACKAGE=str(read_package(package_directory)))
        subprocess.run([editor_tests, "[.flashlight-viewport]"], env=environment, check=True, timeout=240)


def verify_release(editor, sdk):
    """Export each Starting World, then replay both shipped snapshots through the extracted player."""
    from release_fixture import (extract_moved, file_digest, package, run_moved, world_release,
                                 write_descriptor, write_json)

    with tempfile.TemporaryDirectory(prefix="flashlight-release-") as directory:
        root = Path(directory).resolve()
        resources = root / "route"
        resources.mkdir()
        exports = {}
        with tempfile.TemporaryDirectory(dir=root) as source:
            project = Path(source) / "project"
            write_descriptor(project, sdk, "Flashlight")
            shutil.copytree(Path(__file__).resolve().parents[1] / "behaviors", project / "scripts")
            write_json(project / "ludus.scripts.json", dict(version=1, name="world", contract="scripts/contract.json",
                                                            package="scripts/package.json"))
            for name in ("hall", "gallery"):
                world = project / f"{name}.world.json"
                write_json(world, make_world(name == "gallery"))
                write_json(project / world_release.START_FILE, dict(version=1, world=world.name, controller="firstPerson",
                                                                    spawn="eye", renderer="raster"))
                archive = package(project, sdk, editor, name)
                runtime, manifest = extract_moved(archive, root / name, file_digest(world), spawn="eye")
                if not manifest["world"]["behavior"]:
                    raise RuntimeError(f"{name} exported without the project script")
                exports[name] = runtime, manifest
                # A route names sibling snapshots. Keep both signed apps intact.
                shutil.copyfile(runtime / world_release.SNAPSHOT, resources / f"{name}.luplay")
        cwd = root / "unrelated"
        cwd.mkdir()
        for name, (runtime, manifest) in exports.items():
            run_moved(runtime, manifest, root / name)
        runtime, manifest = exports["hall"]
        verify_route(runtime / manifest["entryPoint"], resources, cwd)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("editor", type=Path)
    parser.add_argument("player", type=Path, nargs="?")
    parser.add_argument("package_directory", type=Path, nargs="?")
    parser.add_argument("--release-sdk", type=Path)
    parser.add_argument("--viewport-tests", type=Path)
    args = parser.parse_args()
    if args.release_sdk and not args.player and not args.package_directory and not args.viewport_tests:
        verify_release(args.editor.resolve(), args.release_sdk.resolve())
    elif args.player and args.package_directory and not args.release_sdk:
        verify(args.editor.resolve(), args.player.resolve(), args.package_directory.resolve())
        if args.viewport_tests:
            verify_viewport(args.viewport_tests.resolve(), args.package_directory.resolve())
    else:
        parser.error("Supply the player and package directory, or --release-sdk with a Behavior-enabled Release SDK")
