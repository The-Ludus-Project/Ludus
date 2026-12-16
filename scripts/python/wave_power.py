"""Export coherent fields on an outward-oriented control box for the native Wave power tab."""
import argparse
import cmath
import math
from pathlib import Path
import struct


def box_probes(center, extent, grid):
    """Yield (position, outward unit normal) in LUWAVE01 order, in world metres."""
    if not isinstance(grid, int) or not 8 <= grid <= 1024:
        raise ValueError("Use 8 to 1024 cells per side")
    if len(center) != 3 or not all(math.isfinite(x) for x in center):
        raise ValueError("Use a finite XYZ center")
    if len(extent) != 3 or not all(math.isfinite(x) and x > 0 for x in extent):
        raise ValueError("Use positive finite XYZ side lengths")
    for axis in range(3):
        u = (axis + 1) % 3
        v = (axis + 2) % 3
        for sign in (-1, 1):
            normal = tuple(sign if i == axis else 0 for i in range(3))
            point = list(center)
            point[axis] += sign * extent[axis] / 2
            for row in range(grid):
                point[v] = center[v] + ((row + 0.5) / grid - 0.5) * extent[v]
                for column in range(grid):
                    point[u] = center[u] + ((column + 0.5) / grid - 0.5) * extent[u]
                    yield tuple(point), normal


def scalar_probes(field, step):
    """Adapt a complex field(position) to (field, outward derivative). Keep both offsets in free space."""
    if not math.isfinite(step) or step <= 0:
        raise ValueError("Use a positive finite step in metres")

    def measure(point, normal):
        plus = tuple(x + step * n for x, n in zip(point, normal))
        minus = tuple(x - step * n for x, n in zip(point, normal))
        return field(point), (field(plus) - field(minus)) / (2 * step)

    return measure


def write_probes(output, sample, *, center, extent, grid, wavelength, reference=1.0,
                 electromagnetic=False, independent=None):
    """Write to a binary stream. sample(position, normal) returns (u, du/dn) or (E.xyz, H.xyz).

    Supply total complex peak fields using exp(+i omega t). For a stochastic solver pass
    two independently accumulated sample functions. Use one function for exact fields.
    """
    if not 1e-6 <= wavelength <= 1 or not math.isfinite(reference) or reference <= 0:
        raise ValueError("Use 1 µm to 1 m wavelength and finite positive reference power")
    samplers = (sample,) if independent is None else (sample, independent)
    components = 3 if electromagnetic else 1
    record = struct.Struct(f"<{4 * components}d")
    for index, (point, normal) in enumerate(box_probes(center, extent, grid)):
        if index == 0:
            output.write(struct.pack("<8siii5d", b"LUWAVE01", components, len(samplers),
                                     grid, wavelength, reference, *extent))
        for sampler in samplers:
            first, second = sampler(point, normal)
            if electromagnetic:
                if len(first) != 3 or len(second) != 3:
                    raise ValueError("Return three components each for E and H")
                values = (*first, *second)
            else:
                values = (first, second)
            data = [part for value in values for part in (value.real, value.imag)]
            if not all(map(math.isfinite, data)):
                raise ValueError(f"Nonfinite field at {point} with normal {normal}")
            output.write(record.pack(*data))


def main():
    parser = argparse.ArgumentParser(description="Write a balanced 1 W plane-wave control for Wave power")
    parser.add_argument("path", type=Path)
    args = parser.parse_args()
    wavelength = 0.005
    impedance = 376.730313668

    def plane(point, normal):
        electric = math.sqrt(2 * impedance) * cmath.exp(-2j * math.pi * point[2] / wavelength)
        return (electric, 0, 0), (0, electric / impedance, 0)

    try:
        with args.path.open("xb") as output:
            write_probes(output, plane, center=(0, 0, 0), extent=(1, 1, 1), grid=16,
                         wavelength=wavelength, electromagnetic=True)
    except OSError as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
