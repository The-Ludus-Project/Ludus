#!/usr/bin/env python3
"""Qualify a saved World's named scene-linear export on the selected Vulkan adapter."""
import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

FIXTURE = Path(__file__).resolve().parent
sys.path.insert(0, str(FIXTURE.parents[2] / "scripts/python"))
from capture_hdr import decode  # noqa: E402

EXPORT = "ComputeRayTracing/output"
PACKAGE = "compute_ray_tracing.lurgrt"
APP = "bin/project_brdf_capture"
WIDTH, HEIGHT = 64, 32
SAMPLES = 128
SEED = 1310
EYE = [0, 0, -4]
ENVIRONMENT = (1.5, 0.75, 0.375)
# Linear reflectance chosen at representable sRGB8 swatch values (188, 207, 240).
REFLECTANCE = (0.502886458033, 0.623960391675, 0.871367119199)
CASES = {"base": 1, "dark": 0, "double": 2}
COMPUTE_UNAVAILABLE = "[capability-unavailable:compute-storage]"

# The central rectangle is wholly inside the projected patch, including jitter at all four
# corners of every selected pixel. The extreme columns see the environment directly.
PATCH = tuple(row * WIDTH + column for row in range(10, 22) for column in range(24, 40))
BACKGROUND = tuple(row * WIDTH + column for row in range(10, 22) for column in (0, 1, 62, 63))
ROUNDING = 1e-5
# A uniform spherical light proposal contributes 4*max(0, cos(theta)) times the expected
# value. Its mean is 1, its second moment is 8/3. The paired reference's cosine-BSDF MIS
# proposal reduces variance. Use the spherical variance for all four estimators.
RELATIVE_TOLERANCE = 6 * math.sqrt((5 / 3) / (len(PATCH) * SAMPLES))
PERTURBATION = 1.25


def require(condition, message):
    if not condition:
        raise ValueError(message)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def read_export(package):
    names = json.loads(package.with_suffix(".lurgrt.resources.json").read_text())
    identity = digest(package)
    require(names["runtime_sha256"] == identity, "Resource names do not match the staged graph")
    exports = [operation["attachments"]["texture"]["resource"] for operation in names["operations"]
               if operation["kind"] == "Export" and operation["id"] == EXPORT]
    require(len(exports) == 1, f"Expected exactly one named export {EXPORT}, found {exports}")
    resources = [index for index, resource in enumerate(names["resources"]) if resource["name"] == exports[0]]
    require(len(resources) == 1, f"Could not resolve {EXPORT} to one cooked resource")
    return identity, resources[0]


def get_expectation(scale):
    # Thanks to Christiane Ulbricht, Alexander Wilkie and Werner Purgathofer,
    # Verification of Physically Based Rendering Algorithms (EG 2005 STAR, §5),
    # https://doi.org/10.2312/egst.20051046, for using analytically solvable scenes.
    # Integral of cos(theta) over a hemisphere is pi, cancelling the Lambertian 1/pi.
    incident = tuple(channel * scale for channel in ENVIRONMENT)
    return incident, tuple(rho * light for rho, light in zip(REFLECTANCE, incident))


def compare(mean, expected, relative):
    tolerance = [ROUNDING + relative * value for value in expected]
    error = [abs(actual - value) for actual, value in zip(mean, expected)]
    return dict(mean=mean, expected=expected, error=error, tolerance=tolerance,
                passed=all(delta <= limit for delta, limit in zip(error, tolerance)))


def measure(path, incident, expected, *, traversal=None, graph=None, scene_identity=None):
    metadata, pixels = decode(path.read_bytes())
    require((metadata["width"], metadata["height"]) == (WIDTH, HEIGHT), f"{path}: unexpected extent")
    require(not metadata["partial"] and metadata["target_samples"] == SAMPLES
            and metadata["minimum_samples"] == metadata["maximum_samples"] == SAMPLES,
            f"{path}: incomplete capture or unexpected sample count")
    require(metadata["camera_position"] == EYE, f"{path}: camera moved from the saved eye")
    if traversal is not None:
        require(metadata["traversal"] == traversal and metadata["seed"] == SEED
                and metadata["max_depth"] == 1 and metadata["center_rays"] and metadata["light_count"] == 0,
                f"{path}: reference settings changed")
        require(compare(metadata["environment"], incident, 0)["passed"],
                f"{path}: reference environment is {metadata['environment']}, expected {incident}")
    else:
        identity, resource = graph
        require(metadata["kind"] == "render_graph" and metadata["package_identity"] == identity
                and metadata["output_resource"] == resource and metadata["failed_pixels"] == 0
                and metadata["scene_identity"] == scene_identity,
                f"{path}: graph or scene identity, named route or failure count differs")

    mean = tuple(math.fsum(pixels[index][channel] for index in PATCH) / len(PATCH) for channel in range(3))
    patch = compare(mean, expected, RELATIVE_TOLERANCE)
    # Check every background sample against incident radiance. This also rejects a
    # graph that returns a flat patch colour everywhere or applies display conversion.
    background_error = [max(abs(pixels[index][channel] - incident[channel]) for index in BACKGROUND)
                        for channel in range(3)]
    return dict(metadata=metadata, patch=patch, background_max_error=background_error,
                passed=patch["passed"] and max(background_error) <= ROUNDING)


def run(command, cwd, env, log):
    process = subprocess.run(command, cwd=cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             timeout=900, text=True)
    log.write_text(process.stdout)
    require(process.returncode == 0, f"{command[0]} exited {process.returncode}; see {log}")
    return process.stdout


def check_dependencies(package, env, evidence):
    linked = subprocess.check_output(["ldd", str(package / APP)], env=env, text=True)
    (evidence / "sdk-libraries.txt").write_text(linked)
    for line in linked.splitlines():
        require("not found" not in line, f"Missing packaged SDK dependency: {line}")
        if " => /" in line:
            dependency = Path(line.split(" => ", 1)[1].split(" (", 1)[0]).resolve()
            require(any(dependency.is_relative_to(root) for root in (package, Path("/usr/lib"), Path("/lib"))),
                    f"SDK dependency outside the package or system libraries: {dependency}")


def verify(editor, installed, driver, evidence):
    evidence.mkdir(parents=True, exist_ok=True)
    env = {"PATH": "/usr/bin:/bin", "LANG": "C.UTF-8", "VK_DRIVER_FILES": str(driver), "QT_QPA_PLATFORM": "offscreen"}
    if "GALLIVM_PERF" in os.environ:
        env["GALLIVM_PERF"] = os.environ["GALLIVM_PERF"]
    source = (FIXTURE / "patch.pbrt").read_text()
    base_scale = '"float scale" [1]'
    require(source.count(base_scale) == 1, "Expected one constant environment scale in the authored scene")
    report = dict(export=EXPORT, package_sha256=digest(installed / PACKAGE), driver_manifest=str(driver),
                  samples=SAMPLES, patch_pixels=len(PATCH), background_pixels=len(BACKGROUND),
                  relative_tolerance=RELATIVE_TOLERANCE, absolute_tolerance=ROUNDING, cases={})
    failures = []
    with tempfile.TemporaryDirectory() as scratch:
        directory = Path(scratch)
        package = directory / "relocated-app"
        shutil.copytree(installed, package)
        check_dependencies(package, env, evidence)
        graph = read_export(package / PACKAGE)
        report["export_resource"] = graph[1]
        saved_view_hash = None
        for name, scale in CASES.items():
            case = evidence / name
            case.mkdir(exist_ok=False)
            authored = case / "patch.pbrt"
            authored.write_text(source.replace(base_scale, f'"float scale" [{scale}]'))
            editor_env = dict(env, LUDUS_ANALYTIC_RADIANCE_SOURCE=str(authored),
                              LUDUS_ANALYTIC_RADIANCE_OUTPUT=str(case), LUDUS_ANALYTIC_RADIANCE_EXPORT=EXPORT,
                              LUDUS_ANALYTIC_RADIANCE_GRAPH=str(package / PACKAGE))
            log = run([editor, "[.analytic-radiance]", "--allow-running-no-tests"], directory, editor_env,
                      case / "editor.log")
            require("Editor Vulkan adapter:" in log, f"{case}: no Editor Vulkan adapter reported")
            incident, expected = get_expectation(scale)
            manifest = json.loads((case / "scene.manifest.json").read_text())
            scene_hash = digest(case / "scene.luscn")
            require(manifest["sceneSha256"] == scene_hash, f"{case}: cooked scene differs from World export")
            view_hash = digest(case / "view.bin")
            if saved_view_hash is None:
                saved_view_hash = view_hash
            require(saved_view_hash == view_hash, f"{case}: environment scale changed the exported camera")
            entry = dict(environment=incident, reflectance=REFLECTANCE, scene_sha256=scene_hash, view_sha256=view_hash,
                         world_sha256=digest(case / "patch.world.json"), captures={})
            report["cases"][name] = entry
            captures = entry["captures"]
            captures["editor_cpu"] = measure(case / "editor-cpu.luhdr", incident, expected, traversal="cpu_oracle")
            if COMPUTE_UNAVAILABLE in log:
                entry["gpu_status"] = COMPUTE_UNAVAILABLE
                print(f"{COMPUTE_UNAVAILABLE} {name}: only CPU reference evidence was collected")
            else:
                captures["editor_gpu"] = measure(case / "editor-gpu.luhdr", incident, expected, traversal="gpu_compute")
                for key in ("world_to_clip", "scene_fingerprint", "profile", "sampler"):
                    require(captures["editor_cpu"]["metadata"][key] == captures["editor_gpu"]["metadata"][key],
                            f"{case}: CPU and GPU references disagree on {key}")
                entry["reference_parity"] = compare(captures["editor_gpu"]["patch"]["mean"],
                                                    captures["editor_cpu"]["patch"]["mean"], 0.01)
                if not entry["reference_parity"]["passed"]:
                    failures.append(f"{name}: CPU and GPU region means differ by more than 1%")
                # The Editor's World identity guards its frozen extraction. The SDK hashes the bundle it reads.
                editor_identity = (case / "editor-scene-identity.txt").read_text().strip()
                captures["editor_graph"] = measure(case / "editor-graph.lurgcap", incident, expected,
                                                   graph=graph, scene_identity=editor_identity)
                for asset in ("scene.luscn", "view.bin"):
                    shutil.copyfile(case / asset, package / asset)
                sdk_log = run([package / APP, "--radiance", str(graph[1]), "sdk.lurgcap"], package, env, case / "sdk.log")
                require("SDK Vulkan adapter" in sdk_log, f"{case}: no SDK Vulkan adapter reported")
                shutil.move(package / "sdk.lurgcap", case / "sdk.lurgcap")
                captures["sdk_graph"] = measure(case / "sdk.lurgcap", incident, expected,
                                                graph=graph, scene_identity=scene_hash)
                for key in ("world_to_clip", "accumulation_pass"):
                    require(captures["editor_graph"]["metadata"][key] == captures["sdk_graph"]["metadata"][key],
                            f"{case}: Editor and SDK graphs disagree on {key}")

            for route, result in captures.items():
                if not result["passed"]:
                    failures.append(f"{name}/{route}: {result['patch']}; background error {result['background_max_error']}")
                if name == "base":
                    changed = (expected[0] * PERTURBATION, *expected[1:])
                    result["perturbed_expected_red"] = compare(result["patch"]["mean"], changed, RELATIVE_TOLERANCE)
                    if result["perturbed_expected_red"]["passed"]:
                        failures.append(f"{name}/{route}: the perturbed expected red channel passed")
    (evidence / "comparison.json").write_text(json.dumps(report, indent=2) + "\n")
    require(not failures, "\n".join(failures))
    print(f"Analytic comparisons and perturbed-channel checks passed; evidence in {evidence}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for argument in ("editor", "package", "driver", "evidence"):
        parser.add_argument(f"--{argument}", required=True, type=lambda path: Path(path).resolve())
    args = parser.parse_args()
    verify(args.editor, args.package, args.driver, args.evidence)


if __name__ == "__main__":
    main()
