"""RS6: one graph with render scripts, shared by two Worlds, in a hosted, a relocated and a packaged player.

The graph is an authored copy of the engine's default raster graph. A required script drives its tone map
exposure from the red mean of a 4 x 2 export, which a second required script reads back after each render. A
development script reads another 4 x 2 export and reports it as text. The fixture cooks the graph for development
and for shipping, plays the same route with both, and compares the values of every required script and the drawn
pixels. It then captures a frame, switches Worlds, and rejects stale, damaged and unsupported logic.

With --hosted-tests the development route also runs inside an Editor viewport, through the hidden case
[native-hosted-render-logic] of the Editor tests.
"""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile

import bound_graph_fixture as routes
from bound_graph_fixture import BLUE, GREEN, FIRST_GREEN_FRAME, FIRST_RETURN_FRAME, LAST_FRAME
from bound_graph_fixture import first_sample, require_failure, run_world
from route_fixture import run as run_route

from ludus_tools import render_graph, world_release
from ludus_tools import render_graph_binding_cook as bound
from ludus_tools import render_graph_bindings as bindings
from ludus_tools import render_graph_scripts as scripts
from ludus_tools import render_logic_cook as logic
from ludus_tools import render_script_compiler as compiler
from ludus_tools.errors import ToolingError
from ludus_tools.package_verify import inventory

GRAPH = "look"
ROOT_FILE = "graphs/Look/main.lurender.json"
CONFIGURATION = "Default"
PROBE_EXTENT = [4, 2]
# render_callbacks::OperationState::Ready.
OPERATION_READY = 2
FIRST_EXPOSURE = .25
HOSTED_CASE = "[native-hosted-render-logic]"
SOURCES = {
    # The first render has no measured value, so it draws the declared default of history.
    "exposure": f"api.WriteFloat32(1, {FIRST_EXPOSURE} + event.Inputs[1])\n",
    "meter": "api.WriteFloat32(1, event.Result or 0)\n",
    "debug": "api.WriteFloat32(1, event.Result or 0)\napi.Report(event.Result or 0)\n",
}
# Text that only the development script or the private project files contain.
PRIVATE_TEXT = (b"debug", b"trail", b".luau", b"private-capture", b"local-watch")
TRACE = re.compile(r"\[render-trace\] (\w+) generation=(\d+) capture=(\d+) render=(\d+) operation=(\S+) state=(\d+) "
                   r"values=(\S*)")


def require(condition, message, output=""):
    if not condition:
        raise RuntimeError(message + (f"\n{output[-6000:]}" if output else ""))


def add_probe(configuration, name):
    """Sample the finished image into a fixed 4 x 2 color export, one more pass after the scene."""
    color = next(node for node in configuration["nodes"] if node["id"] == "color")
    configuration["nodes"] += [
        dict(color, id=f"{name}Color", extent=PROBE_EXTENT),
        {"id": name, "kind": "Upscale", "algorithm": "bilinear"},
        {"id": f"{name}Image", "kind": "Export", "type": "ColorTexture"}]
    configuration["edges"] += [{"from": source, "to": target} for source, target in (
        ("antialias.color", f"{name}.color"), (f"{name}Color.texture", f"{name}.destination"),
        (f"{name}.color", f"{name}Image.texture"))]


def make_ports():
    exposure = {"id": "gain", "kind": "Input", "producer": "Main/tonemap", "port": "exposure", "version": 0,
                "layout": "Float32", "access": "Write", "cadence": "BeforeRender"}
    probes = [{"id": f"{name}_image", "kind": "Export", "producer": f"Main/{name}", "port": "color", "version": 1,
               "resource": f"Main/{name}Color", "layout": {"format": "RGBA8Unorm", "extent": PROBE_EXTENT},
               "access": "Read", "cadence": "EveryRender"} for name in ("meter", "debug")]
    return exposure, *probes


def variable(identity, scope, readers, writer, default=0.0, **fields):
    return {"id": identity, "namespace": "Look", "name": identity, "type": "Float32", "scope": scope,
            "default": default, "readers": readers, "writer": writer, **fields}


def grant(row, access):
    return {"id": row["id"], "type": row["type"], "scope": row["scope"], "unit": "", "access": access}


def stage_project(project, default_graph):
    """Two Worlds that share one graph, its three scripts, and files that a player must never contain."""
    project.mkdir(parents=True, exist_ok=True)
    for world in (BLUE, GREEN):
        shutil.copyfile(routes.ROOT / "tests/fixtures/first_play/first-play.world.json", project / world)
    package = (project / ROOT_FILE).parent
    shutil.copytree(default_graph, package)
    root = json.loads((project / ROOT_FILE).read_text(encoding="utf-8"))
    configuration = next(item for item in root["configurations"] if item["id"] == CONFIGURATION)
    for name in ("meter", "debug"):
        add_probe(configuration, name)
    gain, meter_image, debug_image = make_ports()
    configuration["script_endpoints"] = {"version": 1, "ports": [gain, meter_image, debug_image]}
    (project / ROOT_FILE).write_bytes(render_graph.canonical_asset(root))
    bindings.save(project, json.dumps({
        "version": 1, "graphs": {GRAPH: ROOT_FILE},
        "shared": {"allowed": [GRAPH, bindings.RASTER], "default": {"graph": GRAPH, "configuration": CONFIGURATION}},
        "targets": []}).encode())
    measured = variable("measured", "Render", ["meter"], "meter", default=None)
    history = variable("history", "Target", ["exposure"], None, carry={"from": "measured", "missing": "Keep"})
    trail = variable("trail", "Target", ["debug"], "debug")
    base = {"targets": scripts.ALL_ELIGIBLE, "graph": GRAPH, "root": ROOT_FILE, "configuration": CONFIGURATION}
    for name, body in SOURCES.items():
        (project / f"{name}.luau").write_text("--!strict\n" + body)
    (project / scripts.FILE_NAME).write_text(json.dumps({
        "version": 2, "variables": [measured, history, trail], "sources": [], "attachments": [
            {**base, "id": "exposure", "source": "exposure.luau", "ports": [gain],
             "bindings": [grant(history, "Read")]},
            {**base, "id": "meter", "source": "meter.luau", "ports": [meter_image],
             "bindings": [grant(measured, "Write")]},
            {**base, "id": "debug", "source": "debug.luau", "ports": [debug_image], "purpose": "Development",
             "bindings": [grant(trail, "Write")]}]}))
    private = project / ".ludus"
    private.mkdir()
    (private / "watches.json").write_text('["local-watch"]')
    (private / "frame.gputrace").write_text("private-capture")


def read_trace(output):
    """The values that every required script published, in order."""
    return [(event, int(generation), int(capture), int(render), operation, int(state), values)
            for event, generation, capture, render, operation, state, values in TRACE.findall(output)]


def float_of(values):
    return struct.unpack("<f", bytes.fromhex(values))[0]


def verify_trace(trace, output):
    """Each activation starts from the declared default, follows its own measured value, and never another World's."""
    require({row[4] for row in trace} == {"exposure", "meter"}, "Expected both required scripts in the trace.", output)
    # A value without a default stays empty until its script publishes one, and every finished render has both.
    finished = {row[5] for row in trace if row[0] == "finish"}
    require(finished == {OPERATION_READY} and all(row[6] for row in trace if row[0] == "finish"),
            "A script did not settle.", output)
    empty = [(row[0], row[3], row[4]) for row in trace if not row[6]]
    require(empty == [("activate", 0, "meter"), ("render", 1, "meter")] * 3,
            f"Each activation must start without a measured value: {empty}", output)
    history = {}
    for event, generation, _, _, operation, _, values in trace:
        if event in ("render", "finish") and values:
            rows = history.setdefault((generation, operation), [])
            value = float_of(values)
            if not rows or rows[-1] != value:
                rows.append(value)
    require(sorted({key[0] for key in history}) == [1, 2, 3], f"Expected three activations: {history}", output)
    for generation in (1, 2, 3):
        exposures = history[(generation, "exposure")]
        measured = history[(generation, "meter")]
        # The walk changes the picture, so later values may follow. The first pair states the isolation.
        require(exposures[0] == FIRST_EXPOSURE and len(exposures) >= 2 and
                abs(exposures[1] - FIRST_EXPOSURE - measured[0]) < 1e-6,
                f"Activation {generation} did not start from its own values: {exposures[:3]} {measured[:3]}", output)
    require(history[(1, "meter")][0] != history[(2, "meter")][0], f"Both Worlds measured the same: {history}", output)
    return history


def play_hosted(tests, player, route, package, work):
    """Run the route inside an Editor viewport and return the player's log."""
    log = work / "hosted.log"
    arguments = ["--world-route", str(route), "--verify-fixture", "--bound-graphs", str(package),
                 "--trace-render-logic"]
    environment = {**os.environ, "LUDUS_HOSTED_RENDER_LOGIC": json.dumps(
        {"player": str(player), "arguments": arguments, "log": str(log)})}
    run = subprocess.run([str(tests), HOSTED_CASE], cwd=work, env=environment, text=True, capture_output=True,
                         timeout=300)
    output = run.stdout + run.stderr
    if "[capability-unavailable:" in output:
        print("The hosted route needs a Cocoa desktop session: " + output.strip()[-400:])
        return None
    require(run.returncode == 0 and log.is_file(), "The hosted route failed.", output)
    return log.read_text(encoding="utf-8", errors="replace")


def cook(project, output, helper_tools, script_tools, *, is_shipping):
    result = bound.cook(project=project, output=output, profile="metal", worlds=(BLUE, GREEN),
                        tool_resolver=helper_tools, is_shipping=is_shipping,
                        script_compiler=compiler.make_provider(script_tools, is_shipping=is_shipping))
    require(result["logic"] == 1, f"Expected one payload for both Worlds: {result}")
    return result


def verify_shipping_package(package, development):
    """The shipping package holds neither the development script nor anything private to the project."""
    names = {record["path"] for record in inventory(package)}
    require(not any("luau" in name or "gputrace" in name or "watches" in name for name in names),
            f"The package contains source or private files: {sorted(names)}")
    for text in PRIVATE_TEXT:
        for path in (package / bound.LOGIC).iterdir():
            require(text not in path.read_bytes(), f"{path.name} contains {text!r}.")
    manifest = bound.verify_package(package)
    require(manifest["flavor"] == "shipping" and "debug.luau" not in manifest["scripts"],
            f"Expected shipping logic without the development script: {manifest['scripts']}")
    sizes = [(directory / bound.select_choice(bound.verify_package(directory), "world", BLUE)["runtime"]).stat().st_size
             for directory in (package, development)]
    require(sizes[0] < sizes[1], f"The shipping graph kept the development passes: {sizes}")


def verify_rejections(player, green, unrelated, package, base):
    """A player refuses required logic that is damaged, stale or from another script compiler."""
    options = ("--trace-render-logic", "--bound-graphs")
    manifest = bound.verify_package(package)
    record, = manifest["logic"].values()

    def reject(what, marker, change):
        broken = base / "broken"
        shutil.rmtree(broken, ignore_errors=True)
        shutil.copytree(package, broken)
        change(broken)
        require_failure(*run_world(player, green, "from-blue", unrelated, (*options, str(broken))), marker, what)

    def damage(broken):
        path = broken / record["path"]
        data = path.read_bytes()
        path.write_bytes(data[:-1] + bytes([data[-1] ^ 1]))

    def rewrite(broken, offset_of, replacement):
        """Replace bytes of the payload and publish the new digest, as a mismatched tool would."""
        path = broken / record["path"]
        data = path.read_bytes()
        offset = data.index(bytes.fromhex(offset_of))
        data = data[:offset] + bytes.fromhex(replacement) + data[offset + len(replacement) // 2:]
        name = bound.build.digest(data)
        path.unlink()
        (broken / bound.LOGIC / (name + logic.SUFFIX)).write_bytes(data)
        table = broken / bound.MANIFEST
        old = path.name[:-len(logic.SUFFIX)]
        table.write_text(table.read_text().replace(old, name))

    header = logic.read_header((package / record["path"]).read_bytes())
    reject("Damaged render logic", "[render-logic:", damage)
    reject("Render logic of another graph", "[render-logic:Stale]",
           lambda broken: rewrite(broken, header["artifact"], "5a" * (len(header["artifact"]) // 2)))
    reject("Render logic of another script compiler", "[render-logic:",
           lambda broken: rewrite(broken, header["profile"], "5a" * (len(header["profile"]) // 2)))
    reject("Missing render logic", "[render-logic:", lambda broken: (broken / record["path"]).unlink())


def verify_capture(player, green, unrelated, package, base):
    """A capture launch names its activation, and draws the values of an ordinary launch."""
    captures = base / "captures"
    captures.mkdir()
    run = subprocess.run([str(player), str(green), "from-blue", "--bound-graphs", str(package), "--trace-render-logic",
                          "--capture-next-frame", str(captures)], cwd=unrelated, text=True, capture_output=True,
                         timeout=180, env={**os.environ, "MTL_CAPTURE_ENABLED": "1"})
    output = run.stdout + run.stderr
    require(run.returncode == 0 and "Captured frame" in output, "The capture launch failed.", output)
    captured = read_trace(output)
    ordinary = read_trace(run_world(player, green, "from-blue", unrelated,
                                    ("--bound-graphs", str(package), "--trace-render-logic"))[1])
    require({row[2] for row in captured} == {1} and {row[2] for row in ordinary} == {0},
            "The capture launch did not name its own activation.", output)
    # Both launches show the same still view; only the capture identity differs.
    count = min(len(captured), len(ordinary), 6)
    require(count == 6 and [row[:2] + row[3:] for row in captured[:count]] ==
            [row[:2] + row[3:] for row in ordinary[:count]],
            f"The capture changed the scripts: {captured[:count]} {ordinary[:count]}", output)


def package_world_app(base, project, player, green, helper_tools, script_tools):
    """Package green as a World Release start and play it from its own resources."""
    (project / world_release.START_FILE).write_text(json.dumps(dict(
        version=1, world=GREEN, spawn="from-blue", controller="firstPerson", renderer="raster")))
    start = world_release.read_start(project)
    payload = base / "release"
    scratch = base / "release-scratch"
    scratch.mkdir()
    features = [world_release.SDK_FEATURE, world_release.BOUND_GRAPH_FEATURE]
    provider = compiler.make_provider(script_tools, is_shipping=True)
    try:
        world_release.package_bound_graph(root=project, start=start, payload=payload, scratch=scratch / "refused",
                                          features=features, tool_resolver=helper_tools, script_compiler=provider)
    except ToolingError as error:
        require(world_release.RENDER_LOGIC_FEATURE in str(error), f"Unexpected refusal: {error}")
    else:
        raise RuntimeError("A player without render scripts must be refused.")
    graph = world_release.package_bound_graph(
        root=project, start=start, payload=payload, scratch=scratch,
        features=[*features, world_release.RENDER_LOGIC_FEATURE], tool_resolver=helper_tools, script_compiler=provider)
    entry = payload / world_release.ENTRY_POINT
    entry.parent.mkdir(parents=True)
    shutil.copy2(player, entry)
    shutil.copyfile(green, payload / world_release.SNAPSHOT)
    (payload / world_release.SPAWN).write_bytes(b"from-blue")
    digests = {record["path"]: record["sha256"] for record in inventory(payload)}
    world_release._verify_bound_graph(payload, GREEN, graph, digests)
    moved = base / "Moved Release"
    shutil.move(payload, moved)
    work = base / "release-work"
    work.mkdir()
    run = subprocess.run([str(moved / world_release.ENTRY_POINT), "--verify-fixture", "--trace-render-logic"], cwd=work,
                         text=True, capture_output=True, timeout=120, env={"PATH": "/usr/bin:/bin"})
    output = run.stdout + run.stderr
    require(run.returncode == 0 and "[render-text]" not in output, "The World app failed.", output)
    return first_sample(output), read_trace(output)


def verify(player, default_graph, helper, slang, luslc, script_tools, hosted_tests):
    with tempfile.TemporaryDirectory(prefix="ludus-render-logic-") as temporary:
        base = Path(temporary).resolve()
        project = base / "project"
        stage_project(project, default_graph)
        helper_tools = routes.tools(helper, slang, luslc)
        development = cook(project, base / "development", helper_tools, script_tools, is_shipping=False)
        shipping = cook(project, base / "shipping", helper_tools, script_tools, is_shipping=True)
        require((development["stripped_exports"], shipping["stripped_exports"]) == (0, 1),
                f"Expected shipping to strip one export: {development} {shipping}")

        app = base / "Relocated Fixture.app" / "Contents"
        relocated = app / "MacOS" / player.name
        content = app / "Resources"
        relocated.parent.mkdir(parents=True)
        content.mkdir()
        shutil.copy2(player, relocated)
        packages = {}
        for name, result in (("development", development), ("shipping", shipping)):
            packages[name] = content / name
            shutil.move(result["package"], packages[name])
        verify_shipping_package(packages["shipping"], packages["development"])
        unrelated = base / "unrelated-working-directory"
        unrelated.mkdir()
        _, green, route = routes.make_snapshots(content)

        outputs = {}
        samples = {}
        for name, package in packages.items():
            outputs[name], samples[name] = run_route(relocated, route, unrelated, (
                "--verify-fixture", "--bound-graphs", str(package), "--trace-render-logic"))
        traces = {name: read_trace(output) for name, output in outputs.items()}
        history = verify_trace(traces["development"], outputs["development"])
        require(traces["shipping"] == traces["development"], "Shipping changed a required value.", outputs["shipping"])
        for frame in range(LAST_FRAME + 1):
            require(samples["shipping"][frame][:4] == samples["development"][frame][:4],
                    f"Shipping drew frame {frame} differently: {samples['shipping'][frame]} "
                    f"{samples['development'][frame]}")
        require("[render-text] debug" in outputs["development"] and "[render-text]" not in outputs["shipping"],
                "Only the development player may report text.", outputs["shipping"])
        # The feedback restarts in each World: the first frame draws the default exposure, the next one the measured.
        for frame in (0, FIRST_GREEN_FRAME, FIRST_RETURN_FRAME):
            drawn = samples["shipping"]
            require(drawn[frame][3] != drawn[frame + 1][3], f"The exposure did not follow at frame {frame}: "
                    f"{drawn[frame]} {drawn[frame + 1]}")
        print(f"Relocated: development and shipping published {len(traces['shipping'])} equal values and drew equal "
              f"pixels. Exposures: {[history[(generation, 'exposure')][:2] for generation in (1, 2, 3)]}.")

        if hosted_tests is not None:
            hosted = play_hosted(hosted_tests, player, route, packages["development"], base)
            if hosted is not None:
                require(read_trace(hosted) == traces["development"], "The hosted route published other values.", hosted)
                print("Hosted: the Editor viewport published the values of the relocated player.")

        verify_capture(relocated, green, unrelated, packages["shipping"], base)
        print("A capture launch kept its own identity and the values of an ordinary launch.")
        verify_rejections(relocated, green, unrelated, packages["shipping"], base)

        rgb, trace = package_world_app(base, project, player, green, helper_tools, script_tools)
        code, output = run_world(relocated, green, "from-blue", unrelated, (
            "--bound-graphs", str(packages["shipping"]), "--trace-render-logic"))
        require(code == 0 and rgb == first_sample(output) and trace == read_trace(output),
                f"The World app drew {rgb} and published {trace[:4]}.", output)
        print(f"The moved World app published the same values and drew {routes.channels(rgb)}.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("player", type=Path)
    parser.add_argument("--default-graph", type=Path, required=True)
    parser.add_argument("--helper", type=Path, required=True)
    parser.add_argument("--compiler", type=Path, required=True)
    parser.add_argument("--luslc", type=Path, required=True)
    parser.add_argument("--script-tools", type=Path, required=True)
    parser.add_argument("--hosted-tests", type=Path)
    values = parser.parse_args()
    if sys.platform != "darwin":
        parser.error("the first-person player needs macOS")
    verify(values.player.resolve(), values.default_graph.resolve(), values.helper.resolve(), values.compiler.resolve(),
           values.luslc.resolve(), values.script_tools.resolve(),
           None if values.hosted_tests is None else values.hosted_tests.resolve())
