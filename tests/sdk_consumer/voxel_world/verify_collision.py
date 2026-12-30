#!/usr/bin/env python3
"""Package voxel Worlds with an installed macOS Release SDK, then edit and collide with their cells in the moved app.

See docs/modules/content/voxel.md, "Collide with edited cells".
"""
import argparse
import json
import math
import os
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[2]
for folder in ("scripts/python", "apps/first_person_player/tests", "tests/sdk_consumer/cliff_world"):
    sys.path.insert(0, str(REPO / folder))

import make_courtyard as courtyard  # noqa: E402
from ludus_tools import release, world_release  # noqa: E402
from ludus_tools.package_verify import file_digest  # noqa: E402
from ludus_tools.sdkstore import SdkStore  # noqa: E402
from release_fixture import extract_moved, write_descriptor, write_json  # noqa: E402
from verify import png  # noqa: E402  (the cliff trial's PNG writer)

WORLD = "voxels.world.json"
TEST_CASE = "[.voxel-collision-trial]"
# The course fixture: 0.25 m cells, chunk seams at 4 m and 8 m, a one-cell step at 6 m and a wall at 10 m.
COURSE_EYE = "3,2.2,2"
STEP_METRES, WALL_METRES = 6.0, 10.0
BOX_HALF = 0.2
STOP_TOLERANCE = 0.1
# Voxel Courtyard: 0.1 m cells. The player stands on the south path and looks along -Z over the pond.
COURTYARD_EYE = "6.4,2.2,9.4"
# One 60 Hz tick. docs/architecture/voxel-worlds.md declares this limit for the 95th percentile.
BUDGET_MILLISECONDS = 1000 / 60
ROUNDS = 12
FRESH_ROUNDS = 24
MAX_BUDGET_CHUNKS = 8


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def edit(operation, minimum, maximum, material=None):
    step = dict(editVoxels=operation, grid=0, minimum=minimum, maximum=maximum)
    return step if material is None else {**step, "material": material}


def drop(center, velocity=None):
    step = dict(dropBox=center, grid=0, halfExtents=[BOX_HALF] * 3)
    return step if velocity is None else {**step, "velocity": velocity}


def course_plan():
    """The steps of the Editor's own player test: slide, rest, dig, refuse a fill, climb the step."""
    return [
        drop([4, 1.2, 1]), drop([3, 0.75, 3.2], [8, 0, 0]), dict(waitTicks=90),
        edit("remove", [14, 0, 2], [17, 1, 5]), edit("add", [11, 2, 7], [12, 3, 8], 3), dict(waitTicks=30),
        dict(walkTo=[8.5, 2], within=0.3),
    ]


def course_picture_plan():
    """The same slide and hole, seen from behind the hole with the step and the wall ahead."""
    return [
        drop([3, 0.75, 3.2], [8, 0, 0]), drop([7, 1.2, 1.2]), edit("remove", [14, 0, 2], [17, 1, 5]),
        dict(waitTicks=90), dict(walkTo=[2.0, 2.0], within=0.2), dict(walkTo=[2.6, 2.0], within=0.2),
    ]


def measurement_plan():
    """Edits that rebuild one to eight chunks: open air at a chunk corner, the ground, a tree crown and a wall."""
    air, ground = ([47, 15, 63], [48, 16, 64]), ([30, 3, 46], [33, 3, 49])
    crown, wall = ([47, 20, 40], [48, 23, 43]), ([15, 10, 127], [15, 10, 127])
    cycle = [
        edit("add", *air, courtyard.BRICK), edit("remove", *air),
        edit("remove", *ground), edit("add", *ground, courtyard.GRASS),
        edit("paint", *crown, courtyard.ROOF), edit("paint", *crown, courtyard.LEAF),
        edit("remove", *wall), edit("add", *wall, courtyard.BRICK),
    ]
    return [dict(waitTicks=30), *cycle * ROUNDS, dict(waitTicks=30)]


def fresh_plan():
    """As many edits of the same kinds, each at its own cells, so that no mesh returns to an earlier state."""
    steps = []
    for index in range(FRESH_ROUNDS):
        x, z = index % 6, index // 6
        air, wall = [45 + x, 20 + index % 5, 60 + z], [12 + 3 * (index % 16), 10 + index % 4 + 5 * (index // 16), 127]
        ground, crown = [22 + 2 * x, 3, 72 + 2 * z], [36 + 2 * x, 17 + 2 * z, 40 + index % 3]
        steps += [
            edit("add", air, air, courtyard.BRICK),
            edit("remove", ground, [ground[0] + 1, 3, ground[2] + 1]),
            edit("paint", crown, [value + size for value, size in zip(crown, (1, 1, 2))], courtyard.ROOF),
            edit("remove", wall, wall),
        ]
    return [dict(waitTicks=30), *steps, dict(waitTicks=30)]


def picture_plan():
    """A crater, a brick block and boxes that rest on what the edits left."""
    return [
        edit("remove", [66, 1, 38], [79, 3, 47]), edit("add", [48, 4, 44], [57, 11, 49], courtyard.BRICK),
        drop([5.3, 1.6, 4.7]), drop([6.9, 1.0, 4.4]), drop([7.5, 1.0, 4.2]), drop([6.1, 0.9, 5.2]),
        dict(waitTicks=120),
    ]


def write_courtyard(path, tiles):
    voxels = courtyard.make_courtyard()
    width, depth = courtyard.WIDTH, courtyard.DEPTH
    tiled = {(x + i * width, y + j * depth, z): index for (x, y, z), index in voxels.items()
             for i in range(tiles) for j in range(tiles)}
    try:
        courtyard.WIDTH, courtyard.DEPTH = width * tiles, depth * tiles
        path.write_bytes(courtyard.encode(tiled))
    finally:
        courtyard.WIDTH, courtyard.DEPTH = width, depth


def package(name, eye, tiles, root, output, arguments):
    """Author the World with the Editor's test, package it with the installed SDK and move the extracted app."""
    project = root / name
    write_descriptor(project, arguments.sdk, f"Voxel {name}")
    if tiles != 0:
        write_courtyard(project / "model.vox", tiles)
    environment = {**os.environ, "QT_QPA_PLATFORM": "offscreen", "LUDUS_VOXEL_WORLD": str(project),
                   "LUDUS_VOXEL_EYE": eye}
    subprocess.run([arguments.editor_tests, TEST_CASE], env=environment, check=True, timeout=300)
    spawn = (project / "spawn.txt").read_text()
    write_json(project / world_release.START_FILE, dict(version=1, world=WORLD, spawn=spawn,
                                                        controller="firstPerson", renderer="raster"))
    package_folder = release.package_project(project, profile=world_release.PROFILE, version="1.0.0",
                                             store=SdkStore(root / "store"), sdk=arguments.sdk,
                                             editor=arguments.editor)
    work = output / name
    runtime, manifest = extract_moved(package_folder, work, file_digest(project / WORLD), spawn)
    return runtime / manifest["entryPoint"], work


def play(player, work, name, steps, *, capture=False, exit_code=0):
    """Run one plan in the packaged app with an empty environment and return its records."""
    result, frames = work / name, work / f"{name}-frame"
    result.mkdir()
    # Compact, because the player admits at most 16 KiB of plan.
    (work / f"{name}.json").write_text(json.dumps(dict(version=1, steps=steps), separators=(",", ":")))
    command = [player, "--verify-walk", work / f"{name}.json", result]
    if capture:
        frames.mkdir()
        command += ["--raster-trial", frames]
    run = subprocess.run(command, cwd=work, env={"PATH": "/usr/bin:/bin"}, capture_output=True, text=True, timeout=180)
    log = run.stdout + run.stderr
    (work / f"{name}.log").write_text(log)
    require(run.returncode == exit_code, f"{name} exited with {run.returncode}: {log[-3000:]}")
    if capture:
        size = json.loads((frames / "timings.json").read_text())
        pixels = (frames / "frame.rgba").read_bytes()
        (work / f"{name}.png").write_bytes(png(size["width"], size["height"], pixels))
    record = result / "voxels.json"
    return json.loads((result / "walk.json").read_text()), json.loads(record.read_text()) if record.exists() else {}


def percentile(values, fraction):
    ordered = sorted(values)
    return ordered[max(0, math.ceil(fraction * len(ordered)) - 1)]


def summarize(edits):
    rows = {}
    # Collision and drawing publish in turn, so their sum is the whole edit.
    edits = [{**row, "wholeEditMilliseconds": row["editToCollisionMilliseconds"] + row["drawGeometryMilliseconds"]}
             for row in edits]
    for key in ("rebuildMilliseconds", "editToCollisionMilliseconds", "drawGeometryMilliseconds",
                "wholeEditMilliseconds", "rendererMilliseconds"):
        values = [row[key] for row in edits]
        rows[key] = dict(median=percentile(values, 0.5), p95=percentile(values, 0.95), maximum=max(values))
    return dict(edits=len(edits), rebuiltMeshes=max(row["rebuiltMeshes"] for row in edits),
                rebuiltColliders=max(row["rebuiltColliders"] for row in edits),
                colliderTriangles=max(row["colliderTriangles"] for row in edits), **rows)


def check_course(player, work):
    walk, voxels = play(player, work, "course", course_plan())
    statuses = [row["status"] for row in voxels["edits"]]
    require(walk["outcome"] == "reached", f"The player did not climb the step: {walk['outcome']}")
    require(statuses == ["success", "occupied"] and voxels["revision"] == 2, f"Unexpected edits: {voxels['edits']}")
    fallen, slid = (box["positionWorld"] for box in voxels["boxes"])
    require(fallen[1] < 0.5, f"The box kept standing on removed cells: {fallen}")
    require(abs(slid[0] - (STEP_METRES - BOX_HALF)) < STOP_TOLERANCE, f"The box did not stop at the step: {slid}")
    play(player, work, "picture", course_picture_plan(), capture=True)
    blocked, _ = play(player, work, "wall", [dict(walkTo=[11, 2], within=0.3)], exit_code=1)
    require(blocked["outcome"] == "stalled", f"The wall did not stop the player: {blocked['outcome']}")
    require(blocked["eyeWorld"][0] < WALL_METRES, "The player went through the wall")
    return dict(boxes=voxels["boxes"], statuses=statuses, blockedAt=blocked["eyeWorld"])


def measure_edits(player, work, name, plan):
    _, voxels = play(player, work, name, plan)
    edits = voxels["edits"]
    require(all(row["status"] == "success" for row in edits), "An edit failed")
    require(voxels["revision"] == len(edits) + 1, "The revision did not follow the edits")
    return summarize(edits)


def check_edits(player, work, tiles):
    summary = measure_edits(player, work, "edits", measurement_plan())
    fresh = measure_edits(player, work, "fresh", fresh_plan())
    if tiles == 1:
        require(summary["rebuiltMeshes"] <= MAX_BUDGET_CHUNKS, "The plan rebuilt more chunks than the budget covers")
        play(player, work, "picture", picture_plan(), capture=True)
    return {**summary, "withoutRepeats": fresh, "isWithinBudget": summary["editToCollisionMilliseconds"]["p95"] <= BUDGET_MILLISECONDS}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("sdk", "editor", "editor-tests", "output"):
        parser.add_argument(f"--{name}", type=lambda value: Path(value).resolve(), required=True)
    arguments = parser.parse_args()
    arguments.output.mkdir(parents=True)
    results = dict(budgetMilliseconds=BUDGET_MILLISECONDS)
    with tempfile.TemporaryDirectory(prefix="ludus-voxel-") as directory:
        root = Path(directory).resolve()
        worlds = {name: package(name, eye, tiles, root, arguments.output, arguments) for name, eye, tiles in
                  (("course", COURSE_EYE, 0), ("courtyard", COURTYARD_EYE, 1), ("large", COURTYARD_EYE, 2))}
    # The projects, their cells and the SDK store are gone. Only the moved apps remain.
    results["course"] = check_course(*worlds["course"])
    results["courtyard"] = check_edits(*worlds["courtyard"], 1)
    results["large"] = check_edits(*worlds["large"], 2)
    write_json(arguments.output / "results.json", results)
    print(json.dumps(results, indent=2))


if __name__ == "__main__":
    main()
