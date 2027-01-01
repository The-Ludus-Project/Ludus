"""Matched scalar soft-PEC current through an opening and a parallel receiver."""

from dataclasses import dataclass
import math
import subprocess

import numpy as np

SEED = 3895
DRAWS = 256
GRID = 128
REPEATS = 32
SAMPLING_LIMIT = 0.01
BALANCE_LIMIT = 0.02


def require(ok, problem):
    if not ok:
        raise RuntimeError(problem)


def draws(seed, count, samples):
    """Independent binomial counts are sufficient for the two equiprobable rim slices."""
    streams = np.random.SeedSequence(seed).spawn(2)
    return np.column_stack([2 * np.random.default_rng(stream).binomial(samples, 0.5, count) / samples - 1
                            for stream in streams])


@dataclass(frozen=True)
class Plane:
    width: float
    height: float
    distance: float
    grid: int

    @property
    def weight(self):
        return self.width * self.height / self.grid**2


def probes(shape, plane, *, edges=True, divisor=64):
    x = (np.arange(plane.grid) + 0.5) / plane.grid - 0.5
    u, v = np.meshgrid(x * plane.width, x * plane.height)
    step = shape[3] / divisor
    require(plane.distance > step, "Keep both normal derivative offsets on the transmitted side.")
    header = [shape, (plane.distance, step, int(edges), u.size)]
    return np.vstack((header, np.column_stack((u.ravel(), v.ravel(), draws(SEED, u.size, DRAWS))))).astype("f")


def snapshot(oracle, data):
    reply = subprocess.run([oracle], input=data.tobytes(), capture_output=True, timeout=120, check=True)
    values = np.frombuffer(reply.stdout, dtype="d").reshape(-1, 4)
    require(len(values) == len(data) - 1 and np.isfinite(values).all(), "Incomplete or nonfinite CPU snapshot")
    return values[-1], values[:-1]


def statistics(rows, weight):
    # J(A,B) = J0 + (A+B)L/2 + ABQ. A and B are independent signed means
    # with variance 1/N. The same draw is retained across all three stencil points.
    exact, _, linear, quadratic = rows.T
    reference = math.fsum(exact) * weight
    levels = []
    for count in (1, 16, DRAWS):
        variance = linear**2 / (2 * count) + quadratic**2 / count**2
        sigma = math.sqrt(math.fsum(variance)) * weight
        errors = []
        biased = []
        for run in range(REPEATS):
            a, b = draws([SEED, count, run + 1], len(rows), count).T
            errors.append(np.sum((a + b) * linear / 2 + a * b * quadratic) * weight)
            biased.append(np.sum(a * linear + a * a * quadratic) * weight)
        spread = np.std(errors, ddof=1)
        require(0.5 * sigma < spread < 1.6 * sigma, "Replica spread disagrees with the exact variance")
        require(abs(np.mean(errors)) < 4 * sigma / math.sqrt(REPEATS), "Slice mean differs from exhaustive")
        levels.append(dict(draws=count, sigma_W=sigma, measured_sigma_W=spread, mean_error_W=np.mean(errors),
                           reused_stream_error_W=np.mean(biased)))
    require(levels[-1]["measured_sigma_W"] < levels[0]["measured_sigma_W"] / 8, "No sampling convergence")
    require(levels[0]["reused_stream_error_W"] > 0.1 * reference, "Single-stream bias control disappeared")
    return levels


def run(oracle, device, world, output):
    screen, light, detector = [entity["components"] for entity in world["entities"]]
    hole = screen["analyticSurface"]["construction"]["nodes"][1]
    settings = detector["virtualDetector"]
    wavelength = settings["wavelength"]
    height = light["transform"]["z"]
    shape = (hole["width"] / 2, hole["height"] / 2, height, wavelength)
    sensor = Plane(settings["width"], settings["height"], -detector["transform"]["z"], GRID)
    opening = Plane(hole["width"], hole["height"], wavelength / 32, GRID)
    report = dict(seed=SEED, draws_per_replica=DRAWS, repeats=REPEATS, wavelength_m=wavelength,
                  source_height_m=height, polarization="scalar soft PEC, exp(-ikr)/r, 1 W isotropic",
                  step_m=wavelength / 64, device=device.info, planes={})
    powers = {}
    for name, plane in (("opening", opening), ("sensor", sensor)):
        data = probes(shape, plane)
        total, rows = snapshot(oracle, data)
        revision = 1
        state, reduced, gpu = device.submit(data, revision)(revision, snapshot=True)
        require(state == "Current", "The audited readback lost its target")
        # A second submission exercises the summary-only path with no per-point readback.
        pending = device.submit(data, revision)
        # A slit edit intervenes before the sensor readback. Audit its bytes but never publish it as current.
        if name == "sensor":
            revision += 1
        state, summary, _ = pending(revision)
        if name == "sensor":
            report["late_readback"] = state
        require(np.array_equal(summary, reduced), "Frozen summary changed on replay")
        limit = 0.0002 if name == "opening" else 0.00003
        np.testing.assert_allclose(gpu, rows, atol=limit, rtol=0)
        np.testing.assert_allclose(reduced * plane.weight, total * plane.weight, atol=2e-7, rtol=0)
        np.testing.assert_allclose(reduced, gpu.sum(axis=0), atol=0.0001, rtol=2e-5)
        np.savez(output / (name + ".npz"), probes=data, cpu=rows, gpu=gpu, summary=summary)
        powers[name] = total * plane.weight

        def integrate(grid, scale=1.0, divisor=64, edges=True):
            target = Plane(plane.width * scale, plane.height * scale, plane.distance, grid)
            return snapshot(oracle, probes(shape, target, divisor=divisor, edges=edges))[0][0] * target.weight

        reference = powers[name][0]
        coarse = integrate(GRID // 2)
        fine = integrate(GRID * 2)
        small_step = integrate(GRID, divisor=128)
        require(abs(reference - fine) < 0.01 * reference, "Refine the area quadrature")
        require(abs(reference - small_step) < 0.005 * reference, "Refine the flux stencil")
        report["planes"][name] = dict(width_m=plane.width, height_m=plane.height, distance_m=plane.distance,
                                      grid=GRID, area_per_point_m2=plane.weight, exhaustive_W=reference,
                                      sampled_W=powers[name][1], gpu_W=(reduced[:2] * plane.weight).tolist(),
                                      max_raw_error_W_m2=np.max(abs(gpu - rows)), grids_W=[coarse, reference, fine],
                                      half_step_W=small_step)
        if name == "sensor":
            report["sampling"] = statistics(rows, plane.weight)
            clipped = integrate(GRID // 2, scale=0.25)
            wide = integrate(GRID * 2, scale=2)
            require(clipped < reference * 0.9 and abs(wide - reference) < 0.05 * reference,
                    "Inspect the clipped and expanded footprints")
            report["footprints_W"] = [clipped, reference, wide]
            # At least one lit point loses power to coherent interference.
            direct = probes(shape, plane, edges=False)
            _, control = snapshot(oracle, direct)
            require(np.any((control[:, 0] > 0) & (rows[:, 0] < 0.8 * control[:, 0])), "No destructive interference")
            require(np.array_equal(control[:, 0], control[:, 1]), "Direct-only sampling changed the field")
            _, _, raw = device.submit(direct, revision)(revision, snapshot=True)
            np.testing.assert_allclose(raw, control, atol=limit, rtol=0)
        else:
            a, b = shape[:2]
            geometric = math.atan2(a * b, height * math.sqrt(height**2 + a**2 + b**2)) / math.pi
            direct = integrate(GRID, edges=False, divisor=128)
            require(abs(direct - geometric) < 0.002 * geometric, "Direct-only current misses the solid angle")
            report.update(direct_W=direct, geometric_control_W=geometric)
    exact, sampled = powers["sensor"][:2]
    aperture = powers["opening"][0]
    sigma = report["sampling"][-1]["sigma_W"]
    require(min(aperture, exact) > 0 and abs(sampled - exact) + 2 * sigma < SAMPLING_LIMIT * exact,
            "Sampling residual and uncertainty exceed the fixed-grid tolerance")
    report.update(sampling_percent=100 * (sampled - exact) / exact, balance_percent=100 * (exact - aperture) / aperture,
                  sampling_limit_percent=100 * SAMPLING_LIMIT, balance_limit_percent=100 * BALANCE_LIMIT,
                  balance="Inconclusive: omitted flux and near-rim model error are unbounded.")
    return report
