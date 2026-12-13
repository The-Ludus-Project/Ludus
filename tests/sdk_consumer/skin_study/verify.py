"""Capture raw SDK skin measurements and compare fitted distances with held-out views."""

import argparse
import hashlib
from itertools import product
import json
import math
from pathlib import Path
import subprocess
import sys
import tempfile

from diffusion import fit, predict_spread, response
from fixtures import CONTROLS, MARKS, RADII, ROOT, SPOT_SPAN, make_scene

sys.path.insert(0, str(ROOT / "scripts/python"))
from capture_hdr import decode  # noqa: E402

TRAVERSALS = {"cpu": "cpu_oracle", "gpu": "gpu_compute"}
FIT_CONTROLS = ("base", "dim", "far")
BUST_CONTROLS = ("base", "far", "rough")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def plan():
    for shape in RADII:
        for light in ("constant", "gradient"):
            for control in FIT_CONTROLS:
                yield shape, light, control, False
            yield shape, light, "base", True
    for region in ("flat", *MARKS):
        for control in BUST_CONTROLS if region in MARKS else ("base", "far"):
            yield region, "spot", control, False
            yield region, "spot", control, True


def name(case):
    shape, light, control, surface = case
    return f"{shape}-{light}-{control}-{'surface' if surface else 'total'}"


def capture(binary, output):
    for case in plan():
        folder = output / name(case)
        folder.mkdir()
        (folder / "scene.luscn").write_bytes(make_scene(*case))
        print(folder.name, flush=True)
        result = subprocess.run([binary, folder], timeout=420)
        if result.returncode:
            reason = {1: "invalid scene or output directory", 2: "compute device unavailable",
                      3: "reference capture failed"}.get(result.returncode, "process failed")
            raise RuntimeError(f"{folder}: {reason} (exit {result.returncode})")


def read_pairs(root):
    images = {key: {} for key in TRAVERSALS}
    pairs = {}
    cameras = {}
    for case in plan():
        key = name(case)
        folder = root / key
        scene = (folder / "scene.luscn").read_bytes()
        require(scene == make_scene(*case), f"{key}: changed fixture")
        record = {"scene": hashlib.sha256(scene).hexdigest()}
        for mode, traversal in TRAVERSALS.items():
            meta, pixels = decode((folder / f"{mode}.luhdr").read_bytes())
            require(meta["traversal"] == traversal and meta["center_rays"] and not meta["partial"]
                    and meta["minimum_samples"] == meta["maximum_samples"] == meta["target_samples"] == 48
                    and meta["seed"] == 2545 and meta["max_depth"] == 1 and meta["width"] == meta["height"] == 40,
                    f"{key}: invalid {mode} capture")
            camera = meta["world_to_clip"], meta["camera_position"]
            require(camera == cameras.setdefault((case[0], case[1] == "spot"), camera), f"{key}: camera mismatch")
            require(meta["scene_fingerprint"] == record.setdefault("fingerprint", meta["scene_fingerprint"]),
                    f"{key}: unmatched CPU/GPU scenes")
            record[mode] = meta["sha256"]
            images[mode][case] = list(zip(*(pixel[:3] for pixel in pixels)))
        errors = []
        for cpu, gpu in zip(images["cpu"][case], images["gpu"][case]):
            require(sum(cpu) > 0, f"{key}: missing signal")
            errors.append(sum(abs(a - b) for a, b in zip(cpu, gpu)) / sum(cpu))
        record["relative_l1"] = errors
        require(max(errors) < .01, f"{key}: raw RGB relative L1 {errors}")
        pairs[key] = record
    return images, pairs


def subtract_surface(images, region, light, control):
    total = images[region, light, control, False]
    # Same random addresses. The single-scattering dielectric lobe is independent
    # of albedo and positive distances, so one black capture serves each sky.
    surface = images[region, light, control if light == "spot" else "base", True]
    return [[a - b for a, b in zip(channel, dark)] for channel, dark in zip(total, surface)]


def noise_error(observations, distance):
    """RMS fit displacement for independent +/-0.5% noise on each diffuse mean."""
    errors = []
    for gains in product((.995, 1.005), repeat=2 * len(observations)):
        noisy = {r: ratio * gains[2 * i] / gains[2 * i + 1]
                 for i, (r, ratio) in enumerate(observations.items())}
        errors.append((fit(noisy) / distance - 1) ** 2)
    return math.sqrt(sum(errors) / len(errors))


def estimate(images):
    measurements = {}
    for region in RADII:
        for control in FIT_CONTROLS:
            constant, gradient = ([sum(c) / len(c) for c in subtract_surface(images, region, light, control)]
                                  for light in ("constant", "gradient"))
            require(min(constant) > 0, f"{region}: zero diffuse reflectance")
            measurements[region, control] = dict(constant=constant, gradient=gradient,
                                                 ratio=[g / c for g, c in zip(gradient, constant)])
    fits = {}
    for control in FIT_CONTROLS:
        channels = []
        for i, authored in enumerate(CONTROLS[control][1]):
            observations = {radius: measurements[region, control]["ratio"][i]
                            for region, radius in RADII.items() if radius}
            distance = fit(observations)
            # Report single-radius sensitivity as well as the joint fit. Apply
            # a signed 1% gain error to just the gradient image.
            sensitivity = {}
            for radius, ratio in observations.items():
                sensitivity[radius] = [fit({radius: ratio * gain}) for gain in (1.01, 1, .99)]
            channels.append(dict(distance=distance, relative_error=distance / authored - 1,
                                 sensitivity=sensitivity, noise_rms=noise_error(observations, distance),
                                 curvature_bias=fit({r / 1.05: v for r, v in observations.items()}) / distance - 1))
        fits[control] = channels
    return dict(signals={f"{r}-{c}": v for (r, c), v in measurements.items()}, fits=fits)


# Thanks to Tim Weyrich et al., “Analysis of Human Faces Using a Measurement-Based
# Skin Reflectance Model”, SIGGRAPH 2006, pp. 1013–1024, https://www.merl.com/publications/TR2006-071
# Separate surface, color and diffusion. These synthetic controls infer no subject parameters.
def measure_spot(images, region, control):
    surface = images[region, "spot", control, True][0]
    diffuse = subtract_surface(images, region, "spot", control)
    side = math.isqrt(len(surface))
    pitch = SPOT_SPAN / side
    squared = [pitch ** 2 * ((i % side + .5 - side / 2) ** 2 + (i // side + .5 - side / 2) ** 2)
               for i in range(len(surface))]
    spread = []
    for channel in diffuse:
        disk = [(v, r2) for v, r2 in zip(channel, squared) if r2 <= (SPOT_SPAN / 2) ** 2]
        total = sum(v for v, _ in disk)
        require(total > 0, f"{region}: no diffuse light in disk")
        spread.append(math.sqrt(sum(v * r2 for v, r2 in disk) / total))
    peak = max(surface)
    half_area = sum(v >= peak / 2 for v in surface) * pitch ** 2
    return dict(spread=spread, peak=peak, width=2 * math.sqrt(half_area / math.pi))


def analyze(images):
    result = estimate(images)
    result["spots"] = {}
    for region in ("flat", *MARKS):
        for control in BUST_CONTROLS if region in MARKS else ("base", "far"):
            spot = measure_spot(images, region, control)
            if region == "flat":
                spot["predicted"] = [predict_spread(c["distance"]) for c in result["fits"][control]]
            result["spots"][f"{region}-{control}"] = spot
    return result


def validate(result):
    signals = result["signals"]
    fits = result["fits"]
    for region in RADII:
        for light in ("constant", "gradient"):
            base = signals[f"{region}-base"][light]
            dim = signals[f"{region}-dim"][light]
            require(max(abs(2 * d / b - 1) for b, d in zip(base, dim)) < .005, f"{region}: albedo scaling")
    for light in ("constant", "gradient"):
        require(max(abs(a / b - 1) for a, b in zip(signals["flat-base"][light], signals["flat-far"][light])) < .005,
                f"{light}: the flat control acquired a distance signal")
    for control, channels in fits.items():
        require(max(abs(c["relative_error"]) for c in channels) < .10, f"{control}: distance recovery")
        require(max(abs(x - response(0, 1)) for x in signals[f"flat-{control}"]["ratio"]) < .01,
                "unexpected flat response")
    for base, dim, far in zip(fits["base"], fits["dim"], fits["far"]):
        require(abs(base["distance"] / dim["distance"] - 1) < .005 and far["distance"] > base["distance"],
                "failed to distinguish distance and color")
    spots = result["spots"]
    for region in ("flat", *MARKS):
        base, far = (spots[f"{region}-{c}"] for c in ("base", "far"))
        require(all(a < b for a, b in zip(base["spread"], far["spread"])), f"{region}: missing spread change")
        require(base["width"] == far["width"] and abs(base["peak"] / far["peak"] - 1) < .005,
                f"{region}: distance altered the highlight")
        if region == "flat":
            for spot in (base, far):
                require(max(abs(a / b - 1) for a, b in zip(spot["spread"], spot["predicted"])) < .05,
                        "flat spot prediction")
        else:
            rough = spots[f"{region}-rough"]
            require(rough["width"] > base["width"] and rough["peak"] < base["peak"], f"{region}: roughness")
            require(max(abs(a / b - 1) for a, b in zip(rough["spread"], base["spread"])) < .005,
                    f"{region}: roughness altered diffuse spread")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--binary", type=Path)
    source.add_argument("--replay", type=Path)
    parser.add_argument("--output", type=Path, default=Path("out"))
    args = parser.parse_args()
    root = args.replay
    if args.binary:
        args.output.mkdir(parents=True, exist_ok=True)
        root = Path(tempfile.mkdtemp(prefix="skin-", dir=args.output)).resolve()
        print(root, flush=True)
        capture(args.binary.resolve(), root)
    images, pairs = read_pairs(root)
    results = {mode: analyze(data) for mode, data in images.items()}
    for result in results.values():
        validate(result)
    report = root / "measurements.json"
    report.write_text(json.dumps(dict(pairs=pairs, **results), indent=2, allow_nan=False) + "\n")
    print(report)


if __name__ == "__main__":
    main()
