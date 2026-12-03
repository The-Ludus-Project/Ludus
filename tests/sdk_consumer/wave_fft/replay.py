#!/usr/bin/env python3
"""Draw the checked optical FFT lattice and preserve per-sample numeric errors."""

import argparse
import cmath
import colorsys
import csv
import json
import math
from pathlib import Path

AXIS = 16
PLOTTED_CASES = ("mode-x", "two-modes")
BACKENDS = ("CPU", "GPU")
POINTS = {(x, y) for y in range(AXIS) for x in range(AXIS)}
UNRESOLVED = "#525661"


def read_fields(path):
    fields = {}
    floors = {}
    with path.open(newline="") as stream:
        for case, backend, x, y, real, imaginary, actual_real, actual_imaginary, floor in csv.reader(stream):
            x, y = int(x), int(y)
            values = tuple(map(float, (real, imaginary, actual_real, actual_imaginary, floor)))
            if (x, y) not in POINTS or not all(map(math.isfinite, values)) or values[-1] <= 0:
                raise ValueError(f"{case} {backend}: invalid field sample at {(x, y)}")
            if floors.setdefault(case, values[-1]) != values[-1]:
                raise ValueError(f"{case}: inconsistent resolution floor")
            expected, actual = complex(*values[:2]), complex(*values[2:4])
            reference = fields.setdefault((case, "Direct DFT"), {})
            if reference.setdefault((x, y), expected) != expected:
                raise ValueError(f"{case}: inconsistent direct DFT at {(x, y)}")
            backend_field = fields.setdefault((case, backend), {})
            if (x, y) in backend_field:
                raise ValueError(f"{case} {backend}: duplicate sample at {(x, y)}")
            backend_field[x, y] = actual
    for case in (*PLOTTED_CASES, "near-null", "constructive"):
        for backend in ("Direct DFT", *BACKENDS):
            if fields.get((case, backend), {}).keys() != POINTS:
                raise ValueError(f"{case} {backend}: incomplete 16 by 16 lattice")
    return fields, floors


def measure(reference, actual, floor):
    samples = []
    for x, y in sorted(POINTS, key=lambda point: (point[1], point[0])):
        expected, observed = reference[x, y], actual[x, y]
        difference = observed - expected
        valid = abs(expected) >= floor and abs(observed) >= floor
        samples.append({
            "x": x, "y": y,
            "expected": [expected.real, expected.imag],
            "actual": [observed.real, observed.imag],
            "real_error": difference.real, "imaginary_error": difference.imag,
            "power_error": abs(observed) ** 2 - abs(expected) ** 2,
            "relative_error": abs(difference) / abs(expected) if abs(expected) >= floor else None,
            "phase_error_rad": cmath.phase(observed * expected.conjugate()) if valid else None,
        })
    direct_power = math.fsum(abs(value) ** 2 for value in reference.values())
    actual_power = math.fsum(abs(value) ** 2 for value in actual.values())
    return {"phase_floor": floor, "direct_power": direct_power, "actual_power": actual_power,
            "power_error": actual_power - direct_power, "samples": samples}


def verify_faults(fields, floors, reports):
    case = "mode-x"
    reference = fields[case, "Direct DFT"]
    signed = {point: value.conjugate() for point, value in reference.items()}
    swapped = {(x, y): reference[y, x] for x, y in POINTS}
    # Independent analytic value at (1, 0): mode (7, 0), one metre period and distance,
    # wavelength 1/64 m. A swap removes the x-dependent phase and conjugation negates it.
    spatial_angle = math.tau * 7 / AXIS
    sample_angle = spatial_angle - math.pi * 49 / 64
    for name, field, expected in (("Phase sign reversed", signed, -2 * sample_angle),
                                  ("Axes swapped", swapped, -spatial_angle)):
        fields[case, name] = field
        report = measure(reference, field, floors[case])
        reports[f"{case}/{name}"] = report
        sample = next(row for row in report["samples"] if (row["x"], row["y"]) == (1, 0))
        wrapped_expected = math.remainder(expected, math.tau)
        if sample["phase_error_rad"] is None or not math.isclose(
                sample["phase_error_rad"], wrapped_expected, abs_tol=2e-6):
            raise ValueError(f"{name}: incorrect diagnostic location or phase at (1, 0)")
        if abs(sample["phase_error_rad"]) < 0.5 or abs(report["power_error"]) > 1e-10:
            raise ValueError(f"{name}: expected phase error with conserved power")
        if max(abs(abs(field[point]) - abs(reference[point])) for point in POINTS) > 2e-7:
            raise ValueError(f"{name}: the single-mode intensity is no longer a negative control")
    if reports["two-modes/GPU"]["samples"][0]["phase_error_rad"] is not None:
        raise ValueError("Expected the two-mode cancellation at (0, 0) to be unresolved")
    for backend in BACKENDS:
        receiver_index = (AXIS // 2) * AXIS + AXIS // 2
        if reports[f"near-null/{backend}"]["samples"][receiver_index]["phase_error_rad"] is not None:
            raise ValueError(f"{backend}: expected the receiver cancellation to be unresolved")
        if reports[f"constructive/{backend}"]["samples"][receiver_index]["phase_error_rad"] is None:
            raise ValueError(f"{backend}: expected the constructive receiver phase to be resolved")


def color(angle, value):
    # Thanks to Poelke and Polthier, "Domain Coloring of Complex Functions", CG&A 32(5), §3,
    # https://www.mi.fu-berlin.de/en/math/groups/ag-geom/publications/db/ieee_article_old_low_v3_1.pdf.
    # Cyclic hue encodes the complex argument; shared brightness encodes amplitude.
    rgb = colorsys.hsv_to_rgb((angle / math.tau) % 1, 0.84, value)
    return "#" + "".join(f"{round(component * 255):02x}" for component in rgb)


def render(path, fields, floors, reports):
    amplitude_limit = max(abs(value) for (case, _), grid in fields.items()
                          if case in PLOTTED_CASES for value in grid.values())
    cell_width = 8
    panel_width = AXIS * cell_width
    rows = [
        ("Single mode", "mode-x", ("Direct DFT", "CPU", "GPU")),
        ("Two modes", "two-modes", ("Direct DFT", "CPU", "GPU")),
        ("Injected faults", "mode-x", ("Direct DFT", "Phase sign reversed", "Axes swapped")),
    ]
    svg = ['<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 866 671" role="img">',
           '<title>Optical FFT phase replay</title>',
           '<desc>Columns show the direct DFT, two measured fields and their wrapped phase errors. '
           'The last row substitutes deliberately altered fields. Gray marks unresolved phase.</desc>',
           '<rect width="866" height="671" fill="#141820"/>',
           '<g font-family="system-ui,sans-serif" fill="#eff2fa">',
           '<text x="20" y="29" font-size="18">Optical FFT phase replay</text>',
           '<text x="20" y="51" font-size="12">x →, y ↓ · (0, 0) at the top left of each panel · same periodic lattice and amplitude scale</text>']
    for row, (title, case, backends) in enumerate(rows):
        y = 95 + row * 168
        svg.append(f'<text x="20" y="{y + 15}" font-size="13">{title}</text>')
        panels = [(backend, False) for backend in backends] + [(backend, True) for backend in backends[1:]]
        for column, (backend, is_error) in enumerate(panels):
            x = 154 + column * 140
            label = ("Δ phase " if is_error else "") + backend
            if is_error and title == "Injected faults":
                label = f"Δ phase ({'reversed' if backend == 'Phase sign reversed' else 'swapped'})"
            svg.append(f'<text x="{x}" y="{y - 7}" font-size="10">{label}</text>')
            field = fields[case, backend]
            reference = fields[case, "Direct DFT"]
            samples = reports.get(f"{case}/{backend}", {}).get("samples", ())
            tile_paths = {}
            for point in sorted(POINTS, key=lambda p: (p[1], p[0])):
                value = field[point]
                if min(abs(value), abs(reference[point])) < floors[case]:
                    fill = UNRESOLVED
                elif is_error:
                    angle = samples[point[1] * AXIS + point[0]]["phase_error_rad"]
                    fill = color(angle, 0.22 + 0.78 * abs(angle) / math.pi)
                else:
                    fill = color(cmath.phase(value), abs(value) / amplitude_limit)
                tile_paths.setdefault(fill, []).append(
                    f'M{point[0] * cell_width} {point[1] * cell_width}h{cell_width}v{cell_width}h-{cell_width}z')
            svg.append(f'<g transform="translate({x},{y})" shape-rendering="crispEdges">')
            svg.extend(f'<path fill="{fill}" d="{"".join(tiles)}"/>' for fill, tiles in tile_paths.items())
            svg.append(f'<rect width="{panel_width}" height="{panel_width}" fill="none" stroke="#707782"/>')
            if is_error and title == "Injected faults":
                svg.append(f'<rect x="{cell_width}" y="0" width="{cell_width}" height="{cell_width}" '
                           'fill="none" stroke="#ffffff"/>')
            svg.append("</g>")
    svg.append('<text x="20" y="607" font-size="12">Phase hue</text>')
    for step in range(80):
        rgb = color(-math.pi + math.tau * step / 80, 1)
        svg.append(f'<rect x="{111 + step * 4}" y="595" width="4" height="13" fill="{rgb}"/>')
    svg.extend([
        '<text x="108" y="626" font-size="10">−π</text><text x="268" y="626" font-size="10">0</text>'
        '<text x="426" y="626" font-size="10">π</text>',
        f'<rect x="470" y="595" width="13" height="13" fill="{UNRESOLVED}"/>'
        '<text x="491" y="606" font-size="12">Phase unresolved</text>',
        '<text x="625" y="606" font-size="12">Outlined fault sample (1, 0)</text>',
        f'<text x="20" y="651" font-size="12">Field brightness 0 to {amplitude_limit:.4g} · '
        'Difference brightness increases with |Δ phase| to π</text>',
        '</g></svg>',
    ])
    path.write_text("\n".join(svg) + "\n", encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("replay", type=Path, help="CSV from the native GPU optical FFT test")
    parser.add_argument("image", type=Path, help="SVG output")
    parser.add_argument("report", type=Path, help="per-sample JSON output")
    args = parser.parse_args()
    fields, floors = read_fields(args.replay)
    reports = {f"{case}/{backend}": measure(fields[case, "Direct DFT"], fields[case, backend], floor)
               for case, floor in floors.items() for backend in BACKENDS}
    verify_faults(fields, floors, reports)
    render(args.image, fields, floors, reports)
    args.report.write_text(json.dumps(reports, indent=2, allow_nan=False) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
