"""Advisory Welch trial for the RT1 area-light receiver. See renderer-systems.md."""
import argparse
import hashlib
import json
import math
from pathlib import Path
import statistics
import subprocess
import time

import numpy as np
from scipy.special import stdtr, stdtrit

from capture_hdr import HEADER_BYTES, PIXEL, REFERENCE_PROFILE_VERSION, decode

WIDTH, HEIGHT, SPP = 96, 64, 8
REPEATS, RUNS = 16, 10
PATH_RUNS = REPEATS * 2 * RUNS
FIRST_SEED = {"cpu": 2437000, "gpu": 2437000 + PATH_RUNS}
TRAVERSAL = {"cpu": "cpu_oracle", "gpu": "gpu_compute"}
RECORD_BYTES = HEADER_BYTES + WIDTH * HEIGHT * PIXEL.size
ALPHA, MARGIN = 0.05, 0.005
SCALE = 1.02
CONTROLS = ("unchanged", "injected", "unequal_variance")
PATCH = "40,24"
SIDE = 16
CROPS = {f"{x},{y}": (x, y) for x in (32, 40, 48) for y in (16, 24, 32)}
FLANKS = {"left": (8, 24), "right": (72, 24)}
REGIONS = {**CROPS, **FLANKS}
TESTS = ("gpu_cpu", "cpu_quadrature", "gpu_quadrature")


def write_json(path, value):
    with path.open("x", encoding="utf-8") as stream:
        json.dump(value, stream, allow_nan=False, indent=2)
        stream.write("\n")


def region(image, name):
    x, y = REGIONS[name]
    return image[..., y:y + SIDE, x:x + SIDE]


def quadrature(order):
    """Integrate the unblocked emitter independently at the actual orthographic pixel centres."""
    nodes, weights = np.polynomial.legendre.leggauss(order)
    half, depth, albedo, radiance = map(lambda x: float(np.float32(x)), (.4, -.6, .8, 4.4))
    height = .5 - depth
    x = 2 * (np.arange(WIDTH) + .5) / WIDTH - 1
    y = 1 - 2 * (np.arange(HEIGHT) + .5) / HEIGHT
    result = np.zeros((HEIGHT, WIDTH))
    for u, wu in zip(nodes, weights):
        for v, wv in zip(nodes, weights):
            distance2 = height**2 + (x - half*u)**2 + (y[:, None] - half*v)**2
            result += wu * wv * height**2 / distance2**2
    return result * (half**2 * albedo * radiance / math.pi)


# Thanks to Jung, Hanika and Dachsbacher, "Detecting Bias in Monte Carlo Renderers
# using Welch's t-test", JCGT 9(2), 2020, https://jcgt.org/published/0009/02/01/
# We compare complete seeded regional means. For the known integral the second
# variance term vanishes (one-sample t). See NIST/SEMATECH e-Handbook §1.3.5.3.
def compare(candidate, baseline, family_size):
    groups = [candidate] if isinstance(baseline, float) else [candidate, baseline]
    difference = statistics.mean(candidate) - (baseline if len(groups) == 1 else statistics.mean(baseline))
    row = dict(difference=difference, counts=[len(group) for group in groups],
               interval=None, p=None, adjusted_p=None, alert=None, decision="inconclusive")
    if min(row["counts"]) < 2:
        return row
    terms = [statistics.variance(group) / len(group) for group in groups]
    variance = sum(terms)
    if variance == 0:
        return row
    degrees = variance**2 / sum(term**2 / (len(group)-1) for term, group in zip(terms, groups))
    error = math.sqrt(variance)
    radius = float(stdtrit(degrees, 1 - ALPHA / (2 * family_size))) * error
    row.update(interval=[difference - radius, difference + radius], standard_error=error, df=degrees,
               p=float(2 * stdtr(degrees, -abs(difference) / error)))
    return row


# Thanks to Sture Holm, "A Simple Sequentially Rejective Multiple Test Procedure",
# Scand. J. Statist. 6 (1979), pp. 65–70, https://www.jstor.org/stable/4615733.
def adjust(rows):
    previous = 0.0
    available = sorted((row for row in rows if row["p"] is not None), key=lambda row: row["p"])
    for rank, row in enumerate(available):
        # Unavailable tests still occupy their place in the declared family.
        previous = max(previous, min(1., (len(rows) - rank) * row["p"]))
        row.update(adjusted_p=previous, alert=previous <= ALPHA)
        low, high = row["interval"]
        if row["alert"] and (low > MARGIN or high < -MARGIN):
            row["decision"] = "investigate"
        elif -MARGIN < low and high < MARGIN:
            row["decision"] = "within_margin"


def family(raw, expected, names, count=RUNS):
    size = len(names) * len(TESTS)
    results = {}
    for name in names:
        cpu, gpu = (raw[path][name][:count] for path in TRAVERSAL)
        results[name] = dict(gpu_cpu=compare(gpu, cpu, size),
                             cpu_quadrature=compare(cpu, expected[name], size),
                             gpu_quadrature=compare(gpu, expected[name], size))
    adjust([row for tests in results.values() for row in tests.values()])
    return results


def read_run(data, path, index, identity):
    meta, pixels = decode(data)
    expected = dict(width=WIDTH, height=HEIGHT, profile=REFERENCE_PROFILE_VERSION, target_samples=SPP, minimum_samples=SPP,
                    maximum_samples=SPP, max_depth=1, roulette_depth=1, sampler=1, light_count=0,
                    flags=6 | (1 if path == "cpu" else 64), traversal=TRAVERSAL[path],
                    world_to_clip=np.eye(4).ravel().tolist(), camera_position=[0, 0, 1],
                    environment=[0, 0, 0], texture_mip=0, secondary_distance=1e6, seed=FIRST_SEED[path] + index)
    for key, value in expected.items():
        if meta.get(key) != value:
            raise ValueError(f"{path} run {index}: expected {key}={value}, got {meta.get(key)}. Recapture the fixture.")
    if not int(meta["scene_fingerprint"], 16):
        raise ValueError("Missing scene identity. Recapture the native receiver.")
    run = {key: meta.pop(key) for key in ("seed", "sha256", "flags", "traversal")}
    if identity and meta != identity:
        raise ValueError("Scene or capture profile changed. Regenerate both ensembles together.")
    identity.update(meta)
    return run, np.asarray(pixels, dtype=float)[:, 0].reshape(HEIGHT, WIDTH)


def read_phase(root, start, identity):
    records, images = {}, {}
    for path in TRAVERSAL:
        source = root / f"{path}.luhdrs"
        if source.stat().st_size != PATH_RUNS * RECORD_BYTES:
            raise ValueError(f"{source} must contain {PATH_RUNS} complete LUHDR records. Rerun capture.")
        records[path], images[path] = [], []
        with source.open("rb") as stream:
            stream.seek(start * RECORD_BYTES)
            for index in range(start, start + RUNS):
                record, image = read_run(stream.read(RECORD_BYTES), path, index, identity)
                records[path].append(record)
                images[path].append(image)
        images[path] = np.stack(images[path])
    return records, images


def estimates(images, control, oracle, names):
    gpu = images["gpu"]
    if control == "injected":
        gpu = gpu.copy()
        region(gpu, PATCH)[:] *= SCALE
    elif control == "unequal_variance":
        # A synthetic zero-mean residual with four times the original variance under the null.
        gpu = oracle + 2 * (gpu - oracle)
    return {path: {name: region(image, name).mean(axis=(1, 2)).tolist() for name in names}
            for path, image in (("cpu", images["cpu"]), ("gpu", gpu))}


# Thanks to Savvides, Henelius, Oikarinen and Puolamäki, "Visual Data Exploration as a
# Statistical Testing Procedure: Within-view and Between-view Multiple Comparisons",
# TVCG 29(9), 2023, https://doi.org/10.1109/TVCG.2022.3175532. Use a fresh holdout
# for the selected view, keeping the same two sentinel regions for every comparison.
def discover(images, oracle, expected):
    exploratory, frozen = {}, {}
    for control in CONTROLS:
        raw = estimates(images, control, oracle, REGIONS)
        differences = {name: statistics.mean(raw["gpu"][name]) - statistics.mean(raw["cpu"][name])
                       for name in CROPS}
        selected = max(CROPS, key=lambda name: abs(differences[name]))
        names = [selected, *FLANKS]
        frozen[control] = names
        exploratory[control] = dict(raw=raw, differences=differences, selected=selected,
                                    exploratory_tests=family(raw, expected, names))
    return exploratory, frozen


def confirm(images, oracle, expected, frozen):
    results = {}
    for control, names in frozen.items():
        raw = estimates(images, control, oracle, names)
        results[control] = dict(raw=raw, tests=family(raw, expected, names))
    return results


def make_plan():
    return dict(fixture="hybrid_area_shadow_tests: unobstructed", units="scene-linear Direct.R",
                traversal=TRAVERSAL, width=WIDTH, height=HEIGHT, spp=SPP, first_seed=FIRST_SEED,
                runs_per_phase_per_path=RUNS, repetitions=REPEATS, phases=["discovery", "confirmation"],
                controls=CONTROLS, patch=PATCH, scale=SCALE, variance_multiplier=4,
                top_left=REGIONS, side=SIDE, select="largest absolute GPU minus CPU, first tie",
                frozen_family=["selected", *FLANKS], tests=TESTS, alpha=ALPHA, practical_margin=MARGIN,
                adjustment="two-sided Holm within control and repetition", intervals="simultaneous Bonferroni t",
                target="positive patch error within one margin of the quadrature prediction",
                minimum_recovery=0.8, review_counts=[RUNS, 2, 1])


def analyze(root, plan):
    oracle = quadrature(16)
    discrepancy = float(np.max(np.abs(oracle - quadrature(8))))
    if discrepancy > 1e-9:
        raise ValueError("Emitter quadrature did not converge. Check fixture geometry and integration order.")
    expected = {name: float(region(oracle, name).mean()) for name in REGIONS}
    target = expected[PATCH] * (SCALE - 1)
    identity, repetitions = {}, []
    for index in range(REPEATS):
        start = index * 2 * RUNS
        records, images = read_phase(root, start, identity)
        exploration, frozen = discover(images, oracle, expected)
        repetitions.append(dict(discovery_records=records, exploratory=exploration, frozen=frozen))
    # Persist every selection (including controls) before decoding a single confirmation pixel.
    write_json(root / "frozen.json", dict(tests=TESTS, families=[r["frozen"] for r in repetitions]))
    for index, trial in enumerate(repetitions):
        records, images = read_phase(root, (index * 2 + 1) * RUNS, identity)
        trial["confirmation_records"] = records
        trial["confirmation"] = confirm(images, oracle, expected, trial["frozen"])
        name = trial["frozen"]["injected"][0]
        tests = trial["confirmation"]["injected"]["tests"][name]
        delta = tests["gpu_cpu"]
        trial["recovered"] = (name == PATCH and delta["decision"] == "investigate" and
                              abs(delta["difference"] - target) <= MARGIN and
                              tests["gpu_quadrature"]["decision"] == "investigate" and
                              tests["gpu_quadrature"]["difference"] > 0 and
                              tests["cpu_quadrature"]["decision"] == "within_margin")
    summary = summarize(repetitions, plan["minimum_recovery"])
    return dict(advisory=True, plan=plan, profile=identity, quadrature=expected,
                max_quadrature_change=discrepancy, target_difference=target,
                repetitions=repetitions, summary=summary)


def summarize(repetitions, minimum_recovery):
    result = {}
    for control in CONTROLS:
        counts = {}
        for phase, field in (("exploratory", "exploratory_tests"), ("confirmation", "tests")):
            families = [r[phase][control][field] for r in repetitions]
            counts[phase] = dict(
                any_pair_alert=sum(any(t["gpu_cpu"]["alert"] for t in f.values()) for f in families),
                any_alert=sum(any(t["alert"] for tests in f.values() for t in tests.values()) for f in families),
                flank_alert=sum(any(f[name]["gpu_cpu"]["alert"] for name in FLANKS) for f in families),
                inconclusive=sum(any(t["gpu_cpu"]["decision"] == "inconclusive" for t in f.values())
                                 for f in families))
        result[control] = counts
    hits = sum(r["recovered"] for r in repetitions)
    result.update(repetitions=len(repetitions), recovered=hits, sensitivity=hits / len(repetitions),
                  injection_status="detected" if hits >= minimum_recovery * len(repetitions) else "inconclusive")
    return result


def capture(binary, root):
    root.mkdir(parents=True, exist_ok=False)
    plan = make_plan()
    write_json(root / "plan.json", plan)
    start = time.perf_counter()
    subprocess.run([binary.resolve(), "[.rt1-bias]"], cwd=root, check=True)
    captured = time.perf_counter()
    backend = {b"\x00": "Vulkan", b"\x03": "Metal", b"\x04": "Direct3D12"}.get((root / "backend").read_bytes())
    adapter = (root / "adapter-name").read_text(encoding="utf-8")
    identity = (root / "adapter-id").read_bytes()
    if not backend or not adapter.strip() or len(identity) != 16 or not any(identity):
        raise ValueError("Missing native adapter identity. Capture on an identified physical adapter.")
    report = analyze(root, plan)
    report.update(backend=backend, adapter=adapter, adapter_id=identity.hex(),
                  executable_sha256=hashlib.sha256(binary.read_bytes()).hexdigest(),
                  capture_seconds=captured-start, analysis_seconds=time.perf_counter()-captured)
    write_json(root / "native-report.json", report)
    print("Advisory report saved. Run --review before inspecting native-report.json.")


# Thanks to Jessica Hullman, "Why Authors Don't Visualize Uncertainty", TVCG 26(1),
# §4.3, https://vis.csail.mit.edu/classes/6.859/readings/pdfs/Hullman-WhyAuthorsDontVisualizeUncertainty.pdf
# Hold the estimates and tests fixed across views. These are illustrative cases,
# selected after inference. They never enter the repeated-ensemble alert rates.
def review_cases(report):
    cases = {}
    for index, trial in enumerate(report["repetitions"]):
        for control in ("injected", "unchanged"):
            name = trial["frozen"][control][0]
            result = trial["confirmation"][control]
            tests = result["tests"][name]
            pair = tests["gpu_cpu"]
            if control == "injected":
                if trial["recovered"]:
                    cases.setdefault("B", dict(repetition=index, region=name, tests=tests))
                continue
            if "A" in cases or any(t["decision"] != "within_margin" for t in tests.values()):
                continue
            subsets = [family(result["raw"], report["quadrature"], trial["frozen"][control], n)[name]
                       for n in (2, 1)]
            small = subsets[0]["gpu_cpu"]
            if not small["interval"] or abs(small["difference"] - pair["difference"]) > MARGIN / 2:
                continue
            low, high = small["interval"]
            if low <= 0 <= high and (low <= -MARGIN or high >= MARGIN):
                for label, rows in zip("CAD", (tests, *subsets)):
                    cases[label] = dict(repetition=index, region=name, tests=rows)
    return dict(sorted(cases.items()))


def display(cases, extended):
    lines = ["GPU minus CPU, scene-linear direct red. Two-sided Holm-adjusted Welch tests."]
    if extended:
        lines.append(f"Practical margin ±{MARGIN}. Intervals have {1-ALPHA:.0%} simultaneous coverage.")
    for label, case in cases.items():
        row = case["tests"]["gpu_cpu"]
        adjusted = "unavailable" if row["adjusted_p"] is None else f'{row["adjusted_p"]:.4g}'
        line = f'{label}  {case["region"]}  {row["difference"]:+.6f}  adjusted p={adjusted}'
        if extended:
            interval = row["interval"]
            bounds = "unavailable" if interval is None else f"[{interval[0]:+.6f}, {interval[1]:+.6f}]"
            line += f'  n={row["counts"][0]} per path  interval {bounds}'
        lines.append(line)
    return "\n".join(lines)


def score(cases, answers):
    decisions = {"i": "investigate", "m": "inconclusive", "w": "within_margin"}
    if len(answers) != len(cases) or any(key not in decisions for key in answers):
        raise ValueError("Enter one i, m or w per case in display order.")
    result = {}
    for (label, case), key in zip(cases.items(), answers):
        expected = case["tests"]["gpu_cpu"]["decision"]
        choice = decisions[key]
        result[label] = dict(answer=choice, expected=expected, correct=choice == expected,
                             false_reassurance=choice == "within_margin" and choice != expected,
                             spurious_escalation=choice == "investigate" and choice != expected)
    return result


def review(root):
    if (root / "review.json").exists():
        raise ValueError("A review is already recorded. Keep it and use a new directory for the next trial.")
    report = json.loads((root / "native-report.json").read_text())
    if report["plan"] != json.loads(json.dumps(make_plan())):
        raise ValueError("Review with the script revision used for this capture to keep the criteria fixed.")
    cases = review_cases(report)
    if len(cases) != 4:
        raise ValueError("Inconclusive trial. Retain this report and repeat with a new predeclared seed block.")
    responses = {}
    for view in ("estimate", "interval"):
        print(display(cases, view == "interval"))
        start = time.perf_counter()
        while True:
            answers = input("Which regions warrant investigation (i), more evidence (m) or are within margin (w)? "
                            "Enter four letters in order: ").strip().lower()
            try:
                responses[view] = dict(calls=score(cases, answers), seconds=time.perf_counter()-start)
                break
            except ValueError as error:
                print(error)
    write_json(root / "review.json", dict(cases=cases, responses=responses))
    print(json.dumps(responses, indent=2))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--capture", type=Path, metavar="LUDUS_RENDERER_RENDER_TESTS")
    mode.add_argument("--review", action="store_true")
    args = parser.parse_args()
    try:
        if args.review:
            review(args.directory)
        else:
            capture(args.capture, args.directory)
    except FileExistsError as error:
        parser.error(f"{error.filename} exists. Use a fresh destination to preserve previous evidence.")
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
