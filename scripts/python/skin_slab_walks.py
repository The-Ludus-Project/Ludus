"""Offline nearest-exit comparison for the plane-parallel skin controls (#2548)."""

from dataclasses import asdict, dataclass
import json
from math import exp, expm1, hypot, log1p, pi, sqrt
from random import Random
from statistics import mean, stdev
from time import process_time


@dataclass(frozen=True)
class Slab:
    name: str
    thickness: float  # optical depth
    near_first: bool = False


SLABS = (Slab("front", 10), Slab("back", 1), Slab("opposite", 5, near_first=True))
ALBEDO = 0.95
IRRADIANCE = 3.0
PHASE_SCORE = IRRADIANCE / (4 * pi)
NEAR_PROBABILITY = 0.6
REPLICATES = 16
REFERENCE_WALKS = 524288
SECONDS = 0.2
CHUNK = 256


@dataclass
class Batch:
    walks: int = 0
    flights: int = 0
    front: int = 0
    rear: int = 0
    peak: float = 1.0
    reflected: float = 0.0
    transmitted: float = 0.0


# Thanks to Johannes Meng, Johannes Hanika and Carsten Dachsbacher, "Improving the
# Dwivedi Sampling Scheme", CGF 35(4), §3.1, https://doi.org/10.1111/cgf.12947.
# Adapt the closest-surface direction only. Reselect the nearer plane at each
# scatter and tilt just the hemisphere probability, keeping physical flights.
def sample_direction(unit, near_sign):
    if unit < NEAR_PROBABILITY:
        return near_sign * (1 - unit / NEAR_PROBABILITY), 0.5 / NEAR_PROBABILITY
    far_probability = 1 - NEAR_PROBABILITY
    return -near_sign * ((unit - NEAR_PROBABILITY) / far_probability), 0.5 / far_probability


def trace(batch, draw, slab, biased, count, albedo=ALBEDO):
    """Accumulate walk totals. The opposite control conditions only the first flight."""
    thickness = slab.thickness
    first_mass = -expm1(-thickness / 2) if slab.near_first else 1.0
    batch.walks += count
    batch.flights += count
    for _ in range(count):
        depth = -log1p(-draw() * first_mass)
        weight = 1.0
        while True:
            if depth >= thickness:
                batch.rear += 1
                break
            if depth <= 0:
                batch.front += 1
                break
            if draw() >= albedo:
                break

            # Same axial next-event scores as MeasurePlaneParallelSlab. Only
            # the prefix leading to this collision belongs in its likelihood.
            score = PHASE_SCORE * weight
            batch.reflected += score * exp(-depth)
            batch.transmitted += score * exp(depth - thickness)
            if biased:
                cosine, ratio = sample_direction(draw(), -1 if depth <= thickness / 2 else 1)
                weight *= ratio
                if weight > batch.peak:
                    batch.peak = weight
            else:
                cosine = 2 * draw() - 1
            depth -= cosine * log1p(-draw())
            batch.flights += 1


def run_batch(slab, seed, biased, timed):
    draw = Random(seed).random
    batch = Batch()
    start = process_time()
    if timed:
        while process_time() - start < SECONDS:
            trace(batch, draw, slab, biased, CHUNK)
    else:
        trace(batch, draw, slab, biased, REFERENCE_WALKS)
    elapsed = process_time() - start
    return dict(seed=seed, seconds=elapsed, **asdict(batch))


def summarize(batches, reference=None):
    walks = sum(row["walks"] for row in batches)
    result = {
        "walks": walks,
        "seconds": sum(row["seconds"] for row in batches),
        "flightsPerWalk": sum(row["flights"] for row in batches) / walks,
        "frontFraction": sum(row["front"] for row in batches) / walks,
        "rearFraction": sum(row["rear"] for row in batches) / walks,
        "maxWeight": max(row["peak"] for row in batches),
    }
    for detector in ("reflected", "transmitted"):
        values = [row[detector] / row["walks"] for row in batches]
        estimate = mean(values)
        error = stdev(values) / sqrt(len(values))
        measurement = {"mean": estimate, "se": error}
        if reference is None:
            if not 0 < error <= 0.005 * estimate:
                raise ValueError(f"{detector}: reference SE exceeds 0.5%, increase REFERENCE_WALKS")
        else:
            target = reference[detector]
            measurement["rmse"] = sqrt(mean((value - target["mean"]) ** 2 for value in values))
            discrepancy = (estimate - target["mean"]) / hypot(error, target["se"])
            measurement["combinedSEs"] = discrepancy
            if not abs(discrepancy) <= 4:
                raise ValueError(f"{detector}: {discrepancy} combined SEs, check sampling and weights")
        result[detector] = measurement
    return result


def compare(slab, seed):
    reference = [run_batch(slab, seed + i, False, False) for i in range(REPLICATES)]
    baseline = summarize(reference)
    runs = {"ordinary": [], "nearest": []}
    for i in range(REPLICATES):
        for biased in (i % 2 == 0, i % 2 != 0):
            stream = seed + REPLICATES + 2 * i + int(biased)
            runs["nearest" if biased else "ordinary"].append(run_batch(slab, stream, biased, True))
    return {
        "slab": asdict(slab),
        "reference": baseline,
        **{name: summarize(rows, baseline) for name, rows in runs.items()},
        "batches": {"reference": reference, **runs},
    }


if __name__ == "__main__":
    print(json.dumps({
        "albedo": ALBEDO,
        "irradiance": IRRADIANCE,
        "nearProbability": NEAR_PROBABILITY,
        "secondsPerTrial": SECONDS,
        "cases": [compare(slab, 2548 + i * 3 * REPLICATES) for i, slab in enumerate(SLABS)],
    }, indent=2, allow_nan=False))
