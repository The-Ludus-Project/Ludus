"""Run the versioned RT1 fixtures with an installed reference_scene consumer."""
import argparse
import json
import math
from pathlib import Path
import platform
import struct
import subprocess
import tempfile
import time

import acceptance
import compare_pbrt
import rt1_fixtures as fixtures

HEADER = struct.Struct("<8s4I")
PIXEL = struct.Struct("<I12f")
PLANES = ("emission", "direct", "indirect", "total")
TRAVERSALS = {"cpu": "cpu_oracle", "acceptance": "cpu_oracle",
              "gpu-compute": "gpu_compute", "native": "native_queries"}
BACKENDS = {0: "vulkan", 3: "metal", 4: "d3d12"}


def sha(path):
    return acceptance.digest(path.read_bytes())


def read_capture(path, case, mode, counts=None):
    size, samples = case["extent"], case["samples"]
    if counts is not None:
        run, pixels = acceptance.verify_run(path, counts, size, samples, mode == "native")
    else:
        metadata, pixels = acceptance.hdr_decoder()((path / "capture.luhdr").read_bytes())
        run = dict(capture=metadata)
    metadata = run["capture"]
    expected = dict(width=size, height=size, target_samples=samples, minimum_samples=samples,
                    maximum_samples=samples, max_depth=case["depth"], seed=case["seed"], roulette_depth=3,
                    traversal=TRAVERSALS[mode], profile=acceptance.hdr_module().REFERENCE_PROFILE_VERSION,
                    sampler=1, center_rays=False, partial=False)
    for key, value in expected.items():
        if metadata.get(key) != value:
            raise ValueError(f"{mode}: expected {key}={value}, got {metadata.get(key)}")
    data = (path / "prefixes.bin").read_bytes()
    magic, backend, driver, known, software = HEADER.unpack_from(data)
    if magic != b"RT1AOV01" or backend not in BACKENDS or len(data) != HEADER.size + PIXEL.size * size**2 * samples:
        raise ValueError("Invalid RT1 prefix format, backend or sample count")
    device = (path / "adapter-name.txt").read_text().strip()
    revision = (path / "sdk-revision.txt").read_text().strip()
    if not device or revision in ("", "unknown") or run.get("backend", BACKENDS[backend]) != BACKENDS[backend]:
        raise ValueError("Missing or mismatched capture identity")
    if BACKENDS[backend] == "metal" and platform.system() == "Darwin":
        driver = subprocess.check_output(["sw_vers", "-buildVersion"], text=True).strip()
    run["identity"] = dict(backend=BACKENDS[backend], device=device, driver=driver or "unavailable",
                           software=bool(software) if known else None, sdk_revision=revision)
    run["prefixes_sha256"] = acceptance.digest(data)
    frames = memoryview(data)[HEADER.size:]
    final = {name: [] for name in PLANES}
    for index, record in enumerate(PIXEL.iter_unpack(frames)):
        sample, pixel = divmod(index, size**2)
        if record[0] != sample + 1 or not all(0 <= value < math.inf for value in record[1:]):
            raise ValueError(f"{mode}: incomplete or invalid prefix at pixel {pixel}, sample {sample}")
        total = record[10:]
        if any(not math.isclose(sum(record[1+c:10:3]), total[c], rel_tol=2e-7) for c in range(3)):
            raise ValueError(f"{mode}: component sum mismatch at pixel {pixel}, sample {sample}")
        if sample + 1 == samples:
            if total != pixels[pixel][:3]:
                raise ValueError(f"{mode}: LUHDR mismatch at pixel {pixel}, sample {sample}")
            for plane, offset in zip(PLANES, range(1, 13, 3)):
                final[plane].append(record[offset:offset+3])
    run["mean_rgb"] = {name: [math.fsum(channel) / len(rgb) for channel in zip(*rgb)]
                       for name, rgb in final.items()}
    return run, final, frames


def check_control(name, planes):
    zero = (0., 0., 0.)
    for index, (emission, direct, indirect, total) in enumerate(zip(*(planes[key] for key in PLANES))):
        if name == "emitter" and (total != (.5,) * 3 or emission != total or direct != zero or indirect != zero):
            raise ValueError(f"Expected pure 0.5 emission at pixel {index}")
        if name == "blocked" and total != zero:
            raise ValueError(f"Light leaked through the blocker at pixel {index}")
        if name == "clear" and (min(direct) <= 0 or direct != total or emission != zero or indirect != zero):
            raise ValueError(f"Expected only direct light at clear pixel {index}")
    if name == "room" and any(not any(min(rgb) > 0 for rgb in planes[key]) for key in PLANES):
        raise ValueError("Room must include visible emission, direct and multi-bounce indirect light")


def find_control_failure(case, mode, frames):
    size = case["extent"]
    for index, record in enumerate(PIXEL.iter_unpack(frames)):
        planes = {name: [record[start:start+3]] for name, start in zip(PLANES, range(1, 13, 3))}
        try:
            check_control(case["name"], planes)
        except ValueError:
            return dict(mode=mode, sample=record[0]-1, x=index % size, y=(index // size) % size, rgb=planes)
    return None


def compare(case, cpu, other):
    left, right = cpu[0], other[0]
    if left["identity"] != right["identity"]:
        raise ValueError("Adapter or SDK changed between traversals")
    # Only traversal bits and the image digest may differ in a matched pair.
    def contract(run):
        fields = run["capture"].copy()
        fields["flags"] &= ~(1 | 64)
        del fields["traversal"], fields["sha256"]
        return fields
    if contract(left) != contract(right):
        raise ValueError("Mismatched RT1 scene or capture settings")
    absolute, relative = case["absolute"], case["relative"]
    metrics = {name: acceptance.rgb_metrics(cpu[1][name], other[1][name], absolute, relative)
               for name in PLANES}
    passed = all(row["passed"] for row in metrics.values())
    first = None
    if not passed:
        # Scan in sample order. A running mean can return inside tolerance later.
        for index, (a, b) in enumerate(zip(PIXEL.iter_unpack(cpu[2]), PIXEL.iter_unpack(other[2]))):
            for name, offset in zip(PLANES, range(1, 13, 3)):
                x, y = a[offset:offset+3], b[offset:offset+3]
                if math.dist(x, y) > absolute + relative * max(math.hypot(*x), math.hypot(*y)):
                    size = case["extent"]
                    first = dict(sample=a[0]-1, x=index % size, y=(index // size) % size,
                                 component=name, cpu=x, compared=y)
                    break
            if first:
                break
    return dict(passed=passed, components=metrics, first_failing_prefix=first)


def capture(binary, bundle, directory, case, mode, counts):
    path = directory / mode
    path.mkdir()
    command = [binary, bundle, path, str(case["extent"]), str(case["samples"]), "report-" + mode]
    if counts is None:
        command.extend([str(case["depth"]), str(case["seed"])])
    with (path / "capture.log").open("wb") as log:
        result = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, timeout=1830)
    if result.returncode:
        if result.returncode in (4, 6):
            raise ValueError(f"{mode} device or capability admission failed at step {result.returncode}. "
                             f"Check the backend and {mode}/capture.log. No fallback.")
        raise ValueError(f"{mode} stopped at step {result.returncode}. Inspect {mode}/capture.log.")
    return read_capture(path, case, mode, counts)


def run_case(args, attempt, case, row):
    directory = attempt / case["name"]
    directory.mkdir()
    bundle, counts = fixtures.prepare(case, directory, args.binary, args.staircase2)
    scene = bundle / "scene.luscn"
    row["bundle_sha256"] = sha(scene)
    if row["bundle_sha256"] != case["bundle_sha256"]:
        raise ValueError("Unexpected scene digest. Rebuild the installed sample and check the fixture version.")
    manifest = bundle / "manifest.json"
    if manifest.exists():
        row["manifest"] = json.loads(manifest.read_text())
        if not isinstance(row["manifest"], dict) or row["manifest"].get("bundle_sha256") != row["bundle_sha256"]:
            raise ValueError("Stale cooked scene digest")
    modes = ["acceptance", "native"] if counts else ["cpu"] + (["gpu-compute"] if args.gpu else [])
    row["comparison"] = "cpu_native_queries" if counts else "paired_cpu_gpu" if args.gpu else "cpu_control"
    captures = []
    for mode in modes:
        observation = capture(args.binary, bundle, directory, case, mode, counts)
        row["runs"][mode] = observation[0]
        captures.append(observation)
        if sha(scene) != row["bundle_sha256"]:
            raise ValueError("Scene changed during capture")
    if len(captures) == 2:
        row["parity"] = compare(case, *captures)
        if not row["parity"]["passed"]:
            raise ValueError("Paired RGB tolerance exceeded. Inspect components and first_failing_prefix.")
    for mode, (_, planes, frames) in zip(modes, captures):
        try:
            check_control(case["name"], planes)
        except ValueError:
            if case["name"] in ("emitter", "blocked", "clear"):
                row["first_failing_prefix"] = find_control_failure(case, mode, frames)
            raise
    return bundle


def independent(args, directory, cooked, row):
    room = fixtures.ROOM.read_text()
    row.update(comparison="independent_rt1_pbrt", required_pbrt_revision=compare_pbrt.REVISION,
               binary_sha256=sha(args.pbrt), room_sha256=acceptance.digest(room.encode()),
               extent=compare_pbrt.SIZE, samples=compare_pbrt.SAMPLES, seeds=list(compare_pbrt.SEEDS),
               standard_errors=compare_pbrt.STANDARD_ERRORS, relative_limit=compare_pbrt.MEAN_LIMIT, depths={})
    for depth in compare_pbrt.DEPTHS:
        destination = directory / f"independent-{depth}"
        destination.mkdir()
        row["depths"][depth] = compare_pbrt.render_depth(args, destination, room, cooked, depth)
    if sha(args.pbrt) != row["binary_sha256"]:
        raise ValueError("pbrt binary changed during capture")
    if not all(r["passed"] for r in row["depths"].values()):
        raise ValueError("Independent comparison failed. Inspect mean differences and intervals.")


def publish(path, report):
    with tempfile.NamedTemporaryFile("w", dir=path.parent, delete=False) as pending:
        json.dump(report, pending, indent=2, allow_nan=False)
        pending.write("\n")
    Path(pending.name).replace(path)


def run(args):
    started = time.monotonic()
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    attempt = Path(tempfile.mkdtemp(prefix="attempt-", dir=output))
    report = dict(version=fixtures.VERSION, attempt=attempt.name, passed=False,
                  host=platform.platform(), cases=[], gpu_compute="requested" if args.gpu else "not_requested",
                  native_queries="requested" if args.staircase2 else "not_requested",
                  independent="requested" if args.pbrt else "not_requested")
    cases = list(fixtures.ROUTINE)
    if args.staircase2:
        cases.append(fixtures.STAIRCASE)
    try:
        report["binary_sha256"] = sha(args.binary)
        if not cases:
            raise ValueError("Missing fixture list")
        for case in cases:
            row = dict(settings=case, runs={}, passed=False)
            report["cases"].append(row)
            before = time.monotonic()
            try:
                bundle = run_case(args, attempt, case, row)
                if case["name"] == "room" and args.pbrt:
                    report["independent"] = dict(passed=False, identity=row["runs"]["cpu"]["identity"])
                    independent(args, attempt / "room", bundle, report["independent"])
                    report["independent"]["passed"] = True
                row["passed"] = True
            except (ValueError, OSError, subprocess.SubprocessError, struct.error) as error:
                row["failure"] = str(error)
            row["seconds"] = time.monotonic() - before
        if sha(args.binary) != report["binary_sha256"]:
            raise ValueError("Consumer changed during capture")
        for row in report["cases"]:
            for mode, run in row["runs"].items():
                path = attempt / row["settings"]["name"] / mode
                if sha(path / "capture.luhdr") != run["capture"]["sha256"] or sha(path / "prefixes.bin") != run["prefixes_sha256"]:
                    raise ValueError(f"Stale evidence at {path}")
        report["passed"] = all(row["passed"] for row in report["cases"])
    except (ValueError, OSError) as error:
        report["failure"] = str(error)
    report["seconds"] = time.monotonic() - started
    publish(attempt / "report.json", report)
    # A single atomic rename commits the report. No previous raw evidence is modified.
    publish(output / "latest.json", report)
    if report["passed"]:
        publish(output / "accepted.json", report)
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--gpu", action="store_true", help="Require paired GPU compute on the routine fixtures")
    parser.add_argument("--staircase2", type=Path, help="Require dense CPU/native parity on this cooked bundle")
    parser.add_argument("--pbrt", type=Path, help="Run the full independent neutral-room comparison")
    args = parser.parse_args()
    args.binary = args.binary.resolve()
    report = run(args)
    path = args.output / report["attempt"] / "report.json"
    print(f"{path} ({report['seconds']:.3f} s)")
    if not report["passed"]:
        if "failure" in report:
            print(report["failure"])
        for row in report["cases"]:
            if "failure" in row:
                print(row["settings"]["name"], row["failure"])
        parser.exit(1, f"RT1 regression failed. Inspect {path}\n")


if __name__ == "__main__":
    main()
