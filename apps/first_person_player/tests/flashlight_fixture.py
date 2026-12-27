"""Prepare two authored Worlds, relocate the Raster player and sample its presented flashlight."""
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

from native_fixture import read_package
from route_fixture import PICKUP_STOP_Z, run


def make_world(carry_only):
    def entity(key, position, scale=(1, 1, 1), **components):
        transform = dict(zip(("x", "y", "z", "sx", "sy", "sz"), (*position, *scale)), rx=0, ry=0, rz=0)
        return dict(id=key, name=key, components=dict(transform=transform, **components))

    def mesh(name, red, green, blue):
        return dict(mesh="mesh." + name, visible=True, texture="", r=red, g=green, b=blue)

    rule = dict(player="eye", pickup="" if carry_only else "torch", carryOnly=carry_only,
                asset="0000000000000001", revision="1", reach=.68, attachment="Camera",
                offsetX=.02, offsetY=-.02, offsetZ=-.05, action="Flashlight (F)", startsOn=False,
                light="beam")
    entities = [
        entity("floor", (0, 0, 0), (16, 1, 16), renderable=mesh("plane", .4, .4, .4), staticCollider={}),
        entity("wall", (0, 2, -4), (10, 4, .2), renderable=mesh("cube", .3, .7, .8), staticCollider={}),
        entity("eye", (0, 1.601, 0), firstPersonPlayer=dict(speed=4), flashlight=rule),
        entity("beam", (0, 2, 0), light=dict(kind="spot", enabled=True, r=1, g=1, b=1,
                                            intensity=180, range=9, innerAngle=5, outerAngle=9)),
        entity("fill", (1, 3, -2), light=dict(kind="point", enabled=True, r=1, g=1, b=1,
                                             intensity=2, range=8, innerAngle=25, outerAngle=30)),
    ]
    if not carry_only:
        entities.append(entity("torch", (0, 1.6, -1), (.2, .25, .15), renderable=mesh("cube", 1, .3, .05)))
    return dict(version=1, schema="ludus.world.default.v1", entities=entities)


def verify(editor, player, package_directory):
    with tempfile.TemporaryDirectory(prefix="flashlight-") as directory:
        root = Path(directory)
        resources = root / "Flashlight.app/Contents/Resources"
        resources.mkdir(parents=True)
        executable = resources.parent / "MacOS" / player.name
        executable.parent.mkdir()
        shutil.copy2(player, executable)
        worlds = []
        for name in ("hall", "gallery"):
            source = root / f"{name}.world.json"
            source.write_text(json.dumps(make_world(name == "gallery")), encoding="utf-8")
            snapshot = resources / f"{name}.luplay"
            subprocess.run([editor, "--prepare-world", root, source.name, "raster", snapshot,
                            read_package(package_directory)], check=True, timeout=60)
            identity = json.loads(snapshot.read_bytes().split(b"\n", 1)[0])["world"]
            worlds.append(dict(id=identity, snapshot=snapshot.name))
            source.unlink()
        hall, gallery = (entry["id"] for entry in worlds)
        route = resources / "route.json"
        route.write_text(json.dumps({
            "version": 1, "worlds": worlds, "start": {"world": hall, "spawn": "eye"},
            "doorways": [
                {"from": hall, "to": gallery, "spawn": "eye", "position": [.2, 1.6, PICKUP_STOP_Z], "reach": .1},
                {"from": gallery, "to": hall, "spawn": "eye", "position": [0, 1.6, 0], "reach": .5},
            ],
        }), encoding="utf-8")
        cwd = root / "unrelated"
        cwd.mkdir()
        for _ in range(2):
            output, frames = run(executable, route, cwd)
            states = re.findall(r"Flashlight (available|carried and on|carried and off)\.", output)
            if states != ["available", "carried and off", "carried and on", "carried and on",
                          "carried and off", "carried and off", "carried and on"]:
                raise RuntimeError(f"Unexpected flashlight transitions {states}: {output}")
            if output.count(f"Collected pickup {hall} / torch.") != 1 or frames[21][0] != gallery or frames[25][0] != hall:
                raise RuntimeError(f"Expected one collection and a round trip: {output}")

            def brightness(index):
                return sum(frames[index][3].to_bytes(3, "big"))

            # A 100-count turn takes the wall centre outside the previous 9 degree cone.
            if (frames[16][3] == frames[17][3] or brightness(18) <= brightness(17)
                    or abs(frames[22][2][3] - frames[21][2][3]) < .2 or brightness(22) <= brightness(23)
                    or frames[25][3] == frames[0][3] or brightness(27) <= brightness(25)
                    or frames[27][3] != frames[28][3]):
                raise RuntimeError(f"Expected pickup removal and a view-following beam: {frames}")
            print("Flashlight centre RGB", {i: frames[i][3] for i in (16, 17, 18, 21, 22, 23, 25, 27)})


if __name__ == "__main__":
    verify(*(Path(argument).resolve() for argument in sys.argv[1:]))
