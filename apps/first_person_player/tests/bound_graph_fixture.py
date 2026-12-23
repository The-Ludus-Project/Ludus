"""WB5: two Worlds with distinct bound render graphs, in a relocated player and a packaged World app.

Blue plays Engine Raster through the shared binding. Green is bound to Dim, an authored copy of the
engine's default raster graph whose tone map exposure is a quarter, cooked for Metal with the real
graph build. The fixture compares the default and explicit choices, rejects a choice that belongs to
the other World while its bytes are present, rejects corrupt and stale tables, keeps the outgoing
World when the incoming World's runtime is damaged, recovers after repair, and packages green as a
World Release start that admits its graph from the app's own resources.
"""
import argparse
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

from native_fixture import make_fixture
from route_fixture import run as run_route

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "scripts/python"))

from ludus_tools import render_graph  # noqa: E402
from ludus_tools import render_graph_binding_cook as bound  # noqa: E402
from ludus_tools import render_graph_bindings as bindings  # noqa: E402
from ludus_tools import world_release  # noqa: E402
from ludus_tools.package_verify import inventory  # noqa: E402

BLUE = "blue.world.json"
GREEN = "green.world.json"
DIM_EXPOSURE = .25
FIRST_GREEN_FRAME = 17
FIRST_RETURN_FRAME = 21
LAST_FRAME = 30


def channels(rgb):
    return tuple((rgb >> shift) & 255 for shift in (16, 8, 0))


def is_dimmer(dim, raster):
    """Every channel of the Dim export is at most Raster's, and the pixel differs."""
    return dim != raster and all(a <= b for a, b in zip(channels(dim), channels(raster)))


def stage_project(project, default_graph):
    """An authored project: two Worlds and Dim, the default graph with a quarter exposure."""
    project.mkdir(parents=True)
    for world in (BLUE, GREEN):
        shutil.copyfile(ROOT / "tests/fixtures/first_play/first-play.world.json", project / world)
    package = project / "graphs/Dim"
    shutil.copytree(default_graph, package)
    root = json.loads((package / "main.lurender.json").read_text(encoding="utf-8"))
    tone_maps = [node for configuration in root["configurations"] for node in configuration["nodes"]
                 if node["kind"] == "ToneMap"]
    if not tone_maps:
        raise RuntimeError("The default graph has no tone map to dim.")
    for node in tone_maps:
        node["exposure"] = DIM_EXPOSURE
    (package / "main.lurender.json").write_bytes(render_graph.canonical_asset(root))
    policy = {
        "version": 1,
        "graphs": {"dim": "graphs/Dim/main.lurender.json"},
        "shared": {"allowed": [bindings.RASTER], "default": {"graph": bindings.RASTER, "configuration": "Default"}},
        "targets": [{"world": GREEN, "allowed": ["dim", bindings.RASTER],
                     "default": {"graph": "dim", "configuration": "Default"}}],
    }
    bindings.save(project, json.dumps(policy).encode())


def tools(helper, compiler, luslc):
    return lambda manifest: {"helper": str(helper), "compiler": str(compiler), "luslc": str(luslc)}


def make_snapshots(content):
    """Route snapshots whose manifests name the project Worlds that the table binds."""
    blue = content / "blue.luplay"
    green = content / "green.luplay"
    make_fixture(blue, world="blue", spawn="entrance", color=(45, 100, 220, 255))
    make_fixture(green, world="green", spawn="from-blue", eye=(.25, 1.601, 0), color=(55, 220, 95, 255))
    for path, source, extra in ((blue, BLUE, "from-green"), (green, GREEN, None)):
        header, payload = path.read_bytes().split(b"\n", 1)
        world = json.loads(header)
        world["source"] = source
        if extra is not None:
            world["entities"].append(dict(id=extra, spawn=dict(eyeWorld=[.5, 1.601, 0], orientation=[0, 0, 0, 1],
                                                               speed=4)))
        path.write_bytes(json.dumps(world).encode() + b"\n" + payload)
    route = content / "route.json"
    route.write_text(json.dumps({
        "version": 1,
        "start": {"world": "blue", "spawn": "entrance"},
        "worlds": [{"id": "blue", "snapshot": blue.name}, {"id": "green", "snapshot": green.name}],
        "doorways": [
            {"from": "blue", "to": "green", "spawn": "from-blue", "position": [0, 1.6, -1.1], "reach": .5},
            {"from": "green", "to": "blue", "spawn": "from-green", "position": [.25, 1.6, 0], "reach": .5},
        ],
    }), encoding="utf-8")
    return blue, green, route


def run_world(player, snapshot, spawn, cwd, options=()):
    run = subprocess.run([str(player), str(snapshot), spawn, "--verify-fixture", *options],
                         cwd=cwd, text=True, capture_output=True, timeout=120)
    return run.returncode, run.stdout + run.stderr


def first_sample(output):
    found = re.search(r"Fixture sample 0 rgb (\d+)", output)
    if found is None:
        raise RuntimeError(f"No first fixture sample: {output[-4000:]}")
    return int(found.group(1))


def require_failure(returncode, output, marker, what):
    if returncode == 0 or marker not in output or "Fixture sample" in output:
        raise RuntimeError(f"Expected {what} to stop before the first frame with {marker}: {output[-4000:]}")
    print(f"{what}: {marker} reported before launch.")


def verify_route(player, route, cwd, package, raster):
    output, samples = run_route(player, route, cwd, ("--verify-fixture", "--bound-graphs", str(package)))
    activations = re.findall(r"Entered World (\S+) at spawn (\S+)\.", output)
    if activations != [("green", "from-blue"), ("blue", "from-green")]:
        raise RuntimeError(f"Expected one round trip: {activations}\n{output[-5000:]}")
    if (f"World graph engine:raster#Default for {BLUE}" not in output
            or re.search(rf"World graph dim#Default for {re.escape(GREEN)} \(artifact [0-9a-f]{{64}}", output) is None):
        raise RuntimeError(f"Expected each World to report its bound graph: {output[-5000:]}")
    for frame in range(LAST_FRAME + 1):
        world, _, pose, rgb, *_ = samples[frame]
        expected_world, expected_pose, expected_rgb = raster[frame][0], raster[frame][2], raster[frame][3]
        if world != expected_world or pose != expected_pose:
            raise RuntimeError(f"Bound graphs changed the route at frame {frame}: {samples[frame]} {raster[frame]}")
        is_green = FIRST_GREEN_FRAME <= frame < FIRST_RETURN_FRAME
        if is_green and not is_dimmer(rgb, expected_rgb):
            raise RuntimeError(f"Green did not draw with Dim at frame {frame}: {rgb} vs Raster {expected_rgb}")
        if not is_green and rgb != expected_rgb:
            raise RuntimeError(f"Blue did not draw with Engine Raster at frame {frame}: {rgb} vs {expected_rgb}")
    print(f"Route: blue Engine Raster {channels(samples[16][3])}, green Dim {channels(samples[FIRST_GREEN_FRAME][3])} "
          f"vs Raster {channels(raster[FIRST_GREEN_FRAME][3])}, return {channels(samples[FIRST_RETURN_FRAME][3])}.")
    return samples


def verify_rejected_transition(player, route, cwd, package, raster):
    output, samples = run_route(player, route, cwd, ("--verify-fixture", "--bound-graphs", str(package)))
    if (output.count("[bound-graph:Damaged]") != 2 or "Entered World" in output
            or {sample[0] for sample in samples.values()} != {"blue"}
            or any(samples[frame][3] != raster[0][3] for frame in (0, LAST_FRAME))
            or samples[LAST_FRAME][2][0] <= samples[23][2][0]):
        raise RuntimeError(f"Expected two rejected entries into green, with blue kept and moving: {output[-5000:]}")
    print("A damaged Dim runtime kept blue drawing and moving after two rejected entries into green.")


def package_world_app(base, project, player, green, helper_tools):
    """Package green as a World Release start and run the app from an unrelated directory."""
    (project / world_release.START_FILE).write_text(json.dumps(dict(
        version=1, world=GREEN, spawn="from-blue", controller="firstPerson", renderer="raster")))
    start = world_release.read_start(project)
    payload = base / "release"
    scratch = base / "release-scratch"
    scratch.mkdir()
    graph = world_release.package_bound_graph(
        root=project, start=start, payload=payload, scratch=scratch,
        features=[world_release.SDK_FEATURE, world_release.BOUND_GRAPH_FEATURE], tool_resolver=helper_tools)
    if graph is None or (graph["graph"], graph["configuration"]) != ("dim", "Default"):
        raise RuntimeError(f"Expected green's Dim start to be packaged: {graph}")
    entry = payload / world_release.ENTRY_POINT
    entry.parent.mkdir(parents=True)
    shutil.copy2(player, entry)
    shutil.copyfile(green, payload / world_release.SNAPSHOT)
    (payload / world_release.SPAWN).write_bytes(b"from-blue")
    digests = {record["path"]: record["sha256"] for record in inventory(payload)}
    world_release._verify_bound_graph(payload, GREEN, graph, digests)
    # Move the whole app, as a user extracting the archive elsewhere would.
    moved = base / "Moved Release"
    shutil.move(payload, moved)
    work = base / "release-work"
    work.mkdir()
    run = subprocess.run([str(moved / world_release.ENTRY_POINT), "--verify-fixture"], cwd=work, text=True,
                         capture_output=True, timeout=120, env={"PATH": "/usr/bin:/bin"})
    output = run.stdout + run.stderr
    if run.returncode or f"World graph dim#Default for {GREEN}" not in output:
        raise RuntimeError(f"The relocated World app did not admit its packaged graph: {output[-4000:]}")
    return first_sample(output)


def verify(player, default_graph, helper, compiler, luslc):
    with tempfile.TemporaryDirectory(prefix="ludus-bound-graphs-") as temporary:
        base = Path(temporary).resolve()
        project = base / "project"
        stage_project(project, default_graph)
        helper_tools = tools(helper, compiler, luslc)
        cooked = bound.cook(project=project, output=base / "cooked", profile="metal", tool_resolver=helper_tools)
        # Each of Dim's configurations is one artifact, allowed for green only.
        if cooked["targets"] != 2 or cooked["graphs"] != ["dim", bindings.RASTER] or cooked["artifacts"] < 1:
            raise RuntimeError(f"Expected two Worlds and Dim's artifacts: {cooked}")
        revision = cooked["binding"]["sha256"]

        # A relocated app layout run from an unrelated working directory, as in route_fixture.
        app = base / "Relocated Fixture.app" / "Contents"
        relocated = app / "MacOS" / player.name
        content = app / "Resources"
        relocated.parent.mkdir(parents=True)
        content.mkdir()
        shutil.copy2(player, relocated)
        package = content / "bound-graphs"
        shutil.copytree(cooked["package"], package)
        shutil.rmtree(base / "cooked")
        unrelated = base / "unrelated-working-directory"
        unrelated.mkdir()
        blue, green, route = make_snapshots(content)

        _, raster = run_route(relocated, route, unrelated)
        verify_route(relocated, route, unrelated, package, raster)

        # Default and explicit choices for green, against Engine Raster without a table.
        green_raster = first_sample(run_world(relocated, green, "from-blue", unrelated)[1])
        code, output = run_world(relocated, green, "from-blue", unrelated, ("--bound-graphs", str(package)))
        green_default = first_sample(output)
        code, output = run_world(relocated, green, "from-blue", unrelated,
                                 ("--bound-graphs", str(package), "--graph", "dim", "--configuration", "Default",
                                  "--binding-revision", revision))
        green_explicit = first_sample(output)
        code, output = run_world(relocated, green, "from-blue", unrelated,
                                 ("--bound-graphs", str(package), "--graph", bindings.RASTER))
        green_explicit_raster = first_sample(output)
        if not (is_dimmer(green_default, green_raster) and green_explicit == green_default
                and green_explicit_raster == green_raster):
            raise RuntimeError(f"Green choices: default {green_default}, explicit Dim {green_explicit}, explicit "
                               f"Raster {green_explicit_raster}, no table {green_raster}")
        print(f"Green: default and explicit Dim {channels(green_default)}, explicit and unbound Raster "
              f"{channels(green_raster)}.")

        # Dim's bytes are in the table, but it belongs only to green.
        require_failure(*run_world(relocated, blue, "entrance", unrelated, ("--bound-graphs", str(package),
                                                                            "--graph", "dim")),
                        "[bound-graph:Denied]", "Dim requested for blue")
        require_failure(*run_world(relocated, green, "from-blue", unrelated,
                                   ("--bound-graphs", str(package), "--binding-revision", "0" * 64)),
                        "[bound-graph:Stale]", "A stale binding revision")
        require_failure(*run_world(relocated, green, "from-blue", unrelated, ("--graph", "dim")),
                        "--bound-graphs", "A graph request without a table")
        corrupt = base / "corrupt"
        shutil.copytree(package, corrupt)
        table = corrupt / bound.MANIFEST
        accepted_table = table.read_bytes()
        inconsistent = json.loads(accepted_table)
        inconsistent["profile"] = "spirv"  # No artifact carries the profile the table claims.
        for what, data in (("A truncated table", accepted_table[:len(accepted_table) // 2]),
                           ("A table naming a profile its artifacts lack", json.dumps(inconsistent).encode())):
            table.write_bytes(data)
            require_failure(*run_world(relocated, green, "from-blue", unrelated, ("--bound-graphs", str(corrupt))),
                            "[bound-graph:Malformed]", what)

        # A damaged runtime fails the entry into green at a frame boundary; repair restores the round trip.
        # Damage green's default runtime, found through the table; Dim's other configuration is not used.
        selection = bound.select_choice(bound.verify_package(package), "world", GREEN)
        runtime = package / selection["runtime"]
        accepted = runtime.read_bytes()
        runtime.write_bytes(accepted[:-1] + bytes([accepted[-1] ^ 1]))
        verify_rejected_transition(relocated, route, unrelated, package, raster)
        runtime.write_bytes(accepted)
        verify_route(relocated, route, unrelated, package, raster)

        packaged = package_world_app(base, project, player, green, helper_tools)
        if packaged != green_default:
            raise RuntimeError(f"The World app drew {packaged}, Play drew {green_default}")
        print(f"The moved World app admitted Dim from its own resources and drew {channels(packaged)}.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("player", type=Path)
    parser.add_argument("--default-graph", type=Path, required=True)
    parser.add_argument("--helper", type=Path, required=True)
    parser.add_argument("--compiler", type=Path, required=True)
    parser.add_argument("--luslc", type=Path, required=True)
    args = parser.parse_args()
    verify(args.player.resolve(), args.default_graph.resolve(), args.helper.resolve(), args.compiler.resolve(),
           args.luslc.resolve())
