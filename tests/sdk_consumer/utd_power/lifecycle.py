"""Exercise the Editor's RV4 callback registry and RV5 baseline reader on one frozen measurement."""

import copy
import json
import math
from pathlib import Path
import struct
import subprocess

import numpy as np

from ludus_tools import render_callbacks, render_graph_scripts as scripts, render_results as results
import worker_test as protocol

from experiment import DRAWS, SAMPLING_LIMIT, SEED, require

WORLD = "aperture.world.json"
GRAPH = "graphs/main/main.lurender.json"
PRESET = "linux-clang-development"
BUILD = Path("out/build") / PRESET
CALLBACK = "render/callbacks/power.cpp"


def encode(document):
    return json.dumps(document, allow_nan=False).encode()


def declarations(report, is_sampled, rows):
    opening, sensor = (report["planes"][name] for name in ("opening", "sensor"))
    variables = []

    def slot(name, unit, value=None, kind="Float64", scope="Render"):
        variables.append(dict(id=name, name=name, namespace="PEC", type=kind, unit=unit, scope=scope,
                              default=value, writer="power" if value is None else None,
                              readers=[] if value is None else ["power"]))

    slot("slitWidth", "m", opening["width_m"], scope="Target")
    slot("measuredWidth", "m", opening["width_m"], scope="Target")
    slot("aperturePower", "W", opening["exhaustive_W"], scope="Target")
    pair = {"record": [{"id": name, "type": "Float64"} for name in ("exhaustive", "sampled")]}
    tiles = [{"exhaustive": math.fsum(tile[:, 0]) * sensor["area_per_point_m2"],
              "sampled": math.fsum(tile[:, 1]) * sensor["area_per_point_m2"]}
             for tile in np.split(rows, 16)]
    slot("tiles", "W", tiles, {"array": pair, "capacity": len(tiles)})
    slot("standardError", "W", report["sampling"][-1]["sigma_W"])
    slot("sampleCount", "", DRAWS, "UInt32")
    slot("seed", "", SEED, "UInt32")
    slot("isSummary", "", False, "Boolean")
    slot("isSampled", "", is_sampled, "Boolean")
    slot("sensorPower", "W")
    slot("sensorError", "W")
    slot("samplingPercent", "%")
    slot("balancePercent", "%")
    grants = [{**{key: row[key] for key in ("id", "type", "unit", "scope")},
               "access": "Write" if row["writer"] else "Read"} for row in variables]
    item = dict(id="power", source=CALLBACK, targets=[{"world": WORLD}], graph="main", root=GRAPH,
                configuration="Default", ports=[], cadence="RunOnce", bindings=grants)
    return dict(version=2, attachments=[item], variables=variables, sources=[])


def build(project):
    for command in (["cmake", "--preset", PRESET, "-DLUDUS_WARNINGS_AS_ERRORS=ON"],
                    ["cmake", "--build", "--preset", PRESET, "--parallel", "2"],
                    ["ctest", "--preset", PRESET]):
        step = subprocess.run(command, cwd=project, capture_output=True, text=True, timeout=300)
        require(step.returncode == 0, step.stdout + step.stderr)


def check_worker(directory, manifest, report, replay):
    """Exercise the same preview executable the Logic window launches, with real captured inputs."""
    operation, = manifest["operations"]
    slots = manifest["slots"]

    def request(run, **changes):
        def pack(slot):
            name = slot["id"]
            if name in changes:
                return render_callbacks.pack(slot["type"], changes[name])
            return bytes.fromhex(slot["default"])
        return protocol.evaluate(0, run, b"".join(pack(slots[i]) for i in operation["inputs"]))

    exact, sampled = report["planes"]["sensor"]["gpu_W"]
    messages = (request(1) + request(2, isSummary=True, tiles=[dict(exhaustive=exact, sampled=sampled)])
                + request(3, slitWidth=0.05) + request(4, tiles=[]) + request(5, aperturePower=0.0))
    reply = subprocess.run([directory / "diagnostic_worker"], input=messages, capture_output=True, timeout=30, check=True)
    frames = protocol.frames(reply.stdout)
    require(frames[0][3] == manifest["digest"].encode() + struct.pack("<I", 1), "Wrong preview registry")
    statuses = [protocol.status(data) for kind, _, _, data in frames if kind == protocol.RESULT]
    require([row[0] for row in statuses] == [protocol.READY, protocol.READY, protocol.INVALID_INPUT,
                                            protocol.UNRESOLVED, protocol.UNRESOLVED], "Unexpected preview result")
    expected = b"".join(bytes.fromhex(replay["values"][i]) for i in operation["outputs"])
    require(statuses[0][-1] == expected, "Editor preview and static player differ")
    values = dict(zip((slots[i]["id"] for i in operation["outputs"]),
                      struct.unpack("<4d", statuses[1][-1]), strict=True))
    require(abs(values["sensorPower"] - sampled) < 1e-12, "GPU summary was not consumed")
    require(all(not row[-1] for row in statuses[2:]), "Rejected snapshot published outputs")
    for run in (1, 2):
        traces = [data for kind, _, serial, data in frames if kind == protocol.TRACE and serial == run]
        for label in (b"Sampling (%)", b"Balance (%)", b"Samples per replica", b"Balance inconclusive"):
            require(sum(label in line for line in traces) == 1, f"Expected one trace per accepted run for {label}")


def capture(project, report, is_sampled):
    with np.load(project.parent / "sensor.npz") as snapshot:
        document = declarations(report, is_sampled, snapshot["cpu"])
    scripts.save(project, encode(document), apply=True)
    build(project)
    directory = project / BUILD
    manifest = json.loads((directory / "ludus-callbacks/diagnostic/manifest.json").read_text())
    replay = json.loads(subprocess.check_output([directory / "diagnostic_replay"], timeout=30))
    require(replay["evaluations"] == 1 and replay["operations"] == [2], "Expected one successful RunOnce callback")
    if is_sampled:
        check_worker(directory, manifest, report, replay)
    source = dict(frame=1, render=1, revision=1, generation=1, sample=DRAWS if is_sampled else 1, epoch=1)
    writers = {row["id"]: row["writer"] or "" for row in document["variables"]}
    rows = []
    for slot, value in zip(manifest["slots"], replay["values"], strict=True):
        name = slot["id"]
        require(len(bytes.fromhex(value)) == slot["bytes"], f"Missing {name}")
        if name in ("samplingPercent", "balancePercent"):
            expected = report["sampling_percent" if name == "samplingPercent" else "balance_percent"]
            require(abs(struct.unpack("<d", bytes.fromhex(value))[0] - expected) < 1e-10, f"Wrong {name}")
        rows.append(dict(id=name, state="Current", problem="", writer=writers[name], version=1, source=source, bytes=value))
    device = report["device"]
    return dict(version=1, graph="main", root=GRAPH, configuration="Default", target={"world": WORLD},
                sidecar=(project / scripts.FILE_NAME).read_text(), sources={}, world=json.loads((project / WORLD).read_text()),
                assets="", view=dict(width=800, height=600, world_to_clip=[float(i == j) for i in range(4) for j in range(4)]),
                environment={"device": {"adapterName": device["device"], "backend": device["backend_type"]}},
                values=rows)


def verify(project, report):
    graph = project / GRAPH
    reference = capture(project, report, False)
    field = dict(id="sensorPower", uncertainty=dict(kind="Variable", variable="sensorError"),
                 tolerance=dict(absolute=0, relative=SAMPLING_LIMIT))
    reference["result"] = dict(name="PEC exhaustive", fields=[field], variables=["slitWidth", "measuredWidth"],
                               settings=[], is_view_fixed=False, comparison="")
    path = results.save(project, graph, encode(reference))["path"]
    original = (project / path).read_bytes()
    sampled = capture(project, report, True)

    def compare(data, verdict, allow=True):
        result = results.compare_capture(project, path, graph, encode(data), allows_method_change=allow)
        require(result["verdict"] == verdict, results.describe(result))
        return result

    compare(sampled, "Rejected", allow=False)
    comparison = compare(sampled, "Passed")
    moved = copy.deepcopy(sampled)
    moved["view"]["world_to_clip"][12] = 0.25
    compare(moved, "Passed")
    changed = copy.deepcopy(sampled)
    screen = changed["world"]["entities"][0]["components"]["analyticSurface"]
    screen["construction"]["nodes"][1]["width"] *= 0.5
    rejected = compare(changed, "Rejected")
    require(any(item["code"] == "SceneChanged" for item in rejected["problems"]), "Slit edit did not change the scene")
    # Neither a biased result nor an unresolved one may pass with the same reference.
    for variable, value, verdict in (("sensorPower", report["footprints_W"][0], "Failed"),
                                     ("sensorError", report["sampling"][0]["sigma_W"], "Unresolved")):
        control = copy.deepcopy(sampled)
        next(row for row in control["values"] if row["id"] == variable)["bytes"] = struct.pack("<d", value).hex()
        compare(control, verdict)
    late = copy.deepcopy(sampled)
    next(row for row in late["values"] if row["id"] == "sensorPower")["state"] = report["late_readback"]
    stale = compare(late, "Rejected")
    require(any(item["code"] == "Stale" for item in stale["problems"]), "Late readback became current")
    require(original == (project / path).read_bytes(), "Comparison replaced the accepted baseline")
    report["baseline"] = dict(path=path, verdict=comparison["verdict"], changed_slit=rejected["problems"],
                              late=stale["problems"])
