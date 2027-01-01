"""Freeze and reopen the mixed-World SDK comparison. Requires only the Python standard library."""

import hashlib
import json
import math
from pathlib import Path
import shutil
import struct
import subprocess
import sys

WORLD = Path(__file__).resolve().with_name("mixed.world.json")
ROUTES = ("scan", "ray_only", "hybrid", "wave")
STATES = ("clear", "moved", "removed", "restored", "pan", "incident", "outgoing")
ROLES = ("receiver", "blocker", "surface", "boundary")
PIXELS = 64 * 64
PATH = struct.Struct("<8f2If2If2I")  # shared_primary_record.slang
LIMITS = dict(distance=5e-4, absolute=5e-3, relative=1e-2, field=1.5e-3, power=4e-3,
              quadrature=0.005, standard_errors=5)


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def check_ownership(tooling, manifest):
    """Validate a broken copy with the installed compiler before reusing the published hybrid package."""
    sys.path.insert(0, str(tooling))
    from ludus_tools import render_graph_build
    from ludus_tools.errors import ToolingError

    draft = json.loads(manifest.read_text())
    render_graph_build.validate_manifest(draft)
    draft["operations"][0]["providers"].append("TriangleScan")
    try:
        render_graph_build.validate_manifest(draft)
    except ToolingError as error:
        require("overlapping triangle traversal ownership" in str(error), error)
        print(error)
    else:
        raise ValueError("accepted two owners for triangle traversal")


def describe(route, package):
    report = json.loads((package.parent / "package/build-report.json").read_text())
    published = report["query_collections"]
    active = json.loads(Path(str(package) + ".resources.json").read_text())["query_collections"]
    triangle = "TriangleScan" if route == "scan" else "TriangleBvh"
    for role, reducer in (("surface", "NearestSurface"), ("blocker", "AnyBlocker")):
        binding = active["operations"][role]
        require(binding == published["operations"][role] and binding["reducer"] == reducer and
                sorted(binding["providers"]) == sorted([triangle, "Analytic", "Field"]), (route, binding))
    require(active["callers"] and all(row["kernels"] for row in active["callers"]), route)
    return dict(package_sha256=digest(package), generation=report["generation"], bindings=active,
                counts=report["counts"], bytes=package.stat().st_size)


def compare_paths(reference, candidate):
    """Compare every raw record, including launch seed and the first continued interaction."""
    peak = 0
    for pixel, (left, right) in enumerate(zip(reference, candidate, strict=True)):
        for word in (3, 7, 8, 9, 11, 12, 14, 15):
            require(left[word] == right[word], (pixel, word, left, right))
        for word in (10, 13):
            require(abs(left[word] - right[word]) <= LIMITS["distance"] * max(1, left[word]), (pixel, word))
        for word in (0, 1, 2, 4, 5, 6):
            delta = abs(left[word] - right[word])
            peak = max(peak, delta)
            require(delta <= max(LIMITS["absolute"], LIMITS["relative"] * abs(left[word])), (pixel, word, delta))
    return peak


def read_paths(path):
    data = path.read_bytes()
    require(len(data) == len(STATES) * PIXELS * PATH.size, path)
    rows = list(PATH.iter_unpack(data))
    require(all(row[15] == 0xffffffff and all(map(math.isfinite, row)) for row in rows), path)
    return rows


def summarize_paths(directory, runs):
    sources = {}
    for entity in json.loads(WORLD.read_text())["entities"]:
        identity = hashlib.sha256(entity["id"].encode()).digest()
        sources[entity["name"]] = int.from_bytes(identity[:4], "little")
    reference = read_paths(directory / "scan/paths.bin")
    for route in ROUTES[:-1]:
        path = directory / route / "paths.bin"
        rows = read_paths(path)
        runs[route].update(paths_sha256=digest(path), peak_error=compare_paths(reference, rows))
        for index, state in enumerate(STATES):
            pixels = rows[index * PIXELS:(index + 1) * PIXELS]
            means = [math.fsum(row[c] for row in pixels) / PIXELS for c in range(3)]
            direct = sum(row[7] > 0 for row in pixels)
            continued = sum(row[3] > 1 for row in pixels)
            require(direct and continued, (route, state, direct, continued))
            hits = {name: sum(row[9] == sources[name] for row in pixels)
                    for name in ("Knife", "Receiver", "Off-camera blocker")}
            require(hits["Knife"] and hits["Receiver"], (state, hits))
            if state in ("clear", "moved", "restored"):
                require(hits["Off-camera blocker"] == 0, (state, hits))
            runs[route]["states"][state].update(rgb=means, direct=direct, continued=continued, primary_hits=hits)
    # Moving an object outside the camera must affect shadows without replacing a primary hit.
    clear = reference[:PIXELS]
    moved = reference[PIXELS:2 * PIXELS]
    require(all(a[8:12] == b[8:12] for a, b in zip(clear, moved)), "off-camera primary changed")
    shadow = sum(a[7] > 0 and b[7] == 0 for a, b in zip(clear, moved))
    require(shadow > 0, "no blocked light sample")
    runs["scan"]["lost_light_samples"] = shadow
    states = runs["scan"]["states"]
    require(states["clear"]["primary_hits"] != states["pan"]["primary_hits"], "unchanged camera")


def read_wave(log):
    result = {state: {} for state in STATES}
    for processor in ("cpu", "gpu"):
        for revision, method, *values in lines(log, processor):
            state = STATES[int(revision) - 1]
            name = ("slice", "uniform", "midpoint")[int(method)]
            numbers = list(map(float, values))
            require(all(map(math.isfinite, numbers)), (state, name))
            record = result[state].setdefault(name, {})
            require(processor not in record, (state, name, processor))
            record[processor] = numbers
    for state, methods in result.items():
        reference = methods["midpoint"]["cpu"][0]
        for name in ("slice", "uniform", "midpoint"):
            record = methods[name]
            mean, second, control, _, _, _, draws, _ = record["cpu"]
            require(len(record["gpu"]) == 5, name)
            if name != "midpoint":
                error = math.sqrt((second - mean * mean) / (draws - 1))
                record["standard_error"] = error
                bound = LIMITS["quadrature"] + LIMITS["standard_errors"] * error
                require(error > 0 and abs(mean - reference) <= bound, (state, name, mean, reference, bound))
                if state == "clear":
                    require(abs(control - reference) > bound, "missing interference")
        if state in ("incident", "outgoing"):
            require(methods["midpoint"]["cpu"][3:5] == [1, 0], (state, methods["midpoint"]))
    require(result["pan"] == result["restored"], "camera movement changed the detector")
    require(result["clear"] == result["removed"] and result["restored"] == result["moved"], "stale Field")
    require(result["clear"]["midpoint"]["cpu"][0] > result["moved"]["midpoint"]["cpu"][0], "no shadow")
    channels = [list(map(float, values)) for values in lines(log, "channels")]
    require(len(channels) == len(STATES) and all(row[:3] == [3.5, 3.5, 7] for row in channels), channels)
    return dict(methods=result, channels=channels)


def lines(log, key):
    marker = key + ","
    return [line.split(marker, 1)[1].split(",") for line in log.splitlines() if marker in line]


def measure(executable, package, route, directory):
    directory.mkdir(parents=True, exist_ok=True)
    mode = "--mixed-wave" if route == "wave" else "--mixed-rgb"
    run = subprocess.run([executable, package.parent, package.name, WORLD.parent, WORLD.name, mode],
                         cwd=directory, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=120)
    (directory / "run.log").write_text(run.stdout)
    if run.returncode:
        print(run.stdout, file=sys.stderr)
        raise SystemExit(77 if run.returncode == 77 else 1)
    (stage, device), = lines(run.stdout, "device")
    states = {}
    for revision, state, members, outside, elapsed, submission in lines(run.stdout, "state"):
        require(state == STATES[int(revision) - 1], revision)
        states[state] = dict(members=int(members), outside=int(outside), elapsed_ns=int(elapsed),
                             submission_ns=int(submission), roles={})
    require(tuple(states) == STATES, states)
    for revision, prepare, draw in lines(run.stdout, "timing"):
        states[STATES[int(revision) - 1]].update(prepare_ns=int(prepare), draw_to_completion_ns=int(draw))
    for revision, role, *counts in lines(run.stdout, "role"):
        state = states[STATES[int(revision) - 1]]
        values = list(map(int, counts))
        require(len(values) == 6 and sum(values) == state["members"], values)
        state["roles"][ROLES[int(role)]] = values
    require(all(len(row["roles"]) == len(ROLES) for row in states.values()), states)
    for state, record in states.items():
        for role in ("blocker", "surface"):
            require(record["roles"][role][0] == record["members"], (route, state, record))
        require(record["roles"]["boundary"][1] == int(state != "removed"), state)
        require(record["prepare_ns"] > 0 and record["draw_to_completion_ns"] > 0, state)
    if route != "wave":
        require(states["moved"]["outside"] == 1 and states["removed"]["outside"] == 0, route)
    result = dict(device=device.strip(), stage_ns=int(stage), states=states)
    if route == "wave":
        result.update(read_wave(run.stdout))
    return result


def capture(executable, packages, directory):
    inputs = {name: describe(name, package) for name, package in zip(ROUTES, packages, strict=True)}
    results = {name: measure(executable, package, name, directory / name)
               for name, package in zip(ROUTES, packages, strict=True)}
    summarize_paths(directory, results)
    report = dict(version=1, world_sha256=digest(WORLD), limits=LIMITS, inputs=inputs, results=results)
    (directory / "comparison.json").write_text(json.dumps(report, indent=2) + "\n")
    return report


def reopen(directory, current):
    frozen = json.loads((directory / "comparison.json").read_text())
    for key in ("version", "world_sha256", "limits", "inputs"):
        require(frozen[key] == current[key], f"frozen {key} changed")
    for route in ROUTES:
        before = frozen["results"][route]
        after = current["results"][route]
        for state in STATES:
            require(before["states"][state]["roles"] == after["states"][state]["roles"], (route, state))
        if route == "wave":
            require(before["methods"] == after["methods"] and before["channels"] == after["channels"], route)
        else:
            raw = directory / route / "paths.bin"
            require(before["paths_sha256"] == digest(raw), raw)
            compare_paths(read_paths(raw), read_paths(directory / "replay" / route / "paths.bin"))
        print(route, after["device"], "stage ns", before["stage_ns"], after["stage_ns"])


def stage(destination):
    """Copy just the authoring inputs and test references, leaving all engine code to the SDK."""
    destination.mkdir(parents=True)
    root = WORLD.parents[3]
    for source in [WORLD.parent, WORLD.parent.parent / "rg2/shared_primary",
                   root / "tests/scenes/diffraction/virtual-detector/authoring"]:
        shutil.copytree(source, destination / source.relative_to(root), ignore=shutil.ignore_patterns("__pycache__"))
    references = Path("modules/graphics/renderer/tests")
    (destination / references).mkdir(parents=True)
    for name in ("wave_screens_reference.h", "wave_half_plane_point_reference.h", "wave_fresnel_reference.h"):
        shutil.copyfile(root / references / name, destination / references / name)


if __name__ == "__main__":
    if sys.argv[1] == "--stage":
        stage(Path(sys.argv[2]))
    else:
        tooling, manifest, binary, destination, *graphs = [Path(arg).resolve() for arg in sys.argv[1:] if arg != "--reopen"]
        check_ownership(tooling, manifest)
        if "--reopen" not in sys.argv:
            capture(binary, graphs, destination)
        reopen(destination, capture(binary, graphs, destination / "replay"))
