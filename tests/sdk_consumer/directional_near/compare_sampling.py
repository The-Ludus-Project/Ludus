"""Compare directional allocations on the measured doorway route (NumPy 2)."""

import argparse
import csv
from dataclasses import dataclass
import hashlib
import json
import math
from pathlib import Path
from time import perf_counter_ns

import numpy as np

from contact import contact, thin_blocker
from static_far import evaluate_static
from shadow_maps import (
    END,
    FOV,
    HEIGHT,
    INTERIOR,
    NEAR,
    STEP,
    TOP,
    WHOLE,
    WIDTH,
    Doorway,
    Tile,
    blend,
    stabilized,
    whole,
)

PAGE = 64
PAGE_LIMIT = (NEAR // PAGE) ** 2
PAGE_STEP = STEP / 4
MIDDLE_END = 32
BANDS = (0, 10, 12, 14, 16, 30, MIDDLE_END, 401)
EDGE = np.linspace(0, 0.95, 191)


@dataclass(frozen=True)
class View:
    eye: tuple
    target_y: float
    fov: float = FOV
    strip: bool = False

    def axes(self):
        forward = np.array((0.0, self.target_y, 0)) - self.eye
        forward /= np.linalg.norm(forward)
        right = np.cross(forward, (0, 0, 1))
        right /= np.linalg.norm(right)
        return np.array([right, np.cross(right, forward), forward])

    def receivers(self, scene):
        """Cast camera rays, discarding sky and floor samples hidden by either quad."""
        row, column = np.indices((HEIGHT, WIDTH))
        focal = HEIGHT / (2 * math.tan(self.fov / 2))
        screen = np.stack(
            ((column + 0.5 - WIDTH / 2) / focal, (HEIGHT / 2 - row - 0.5) / focal, np.ones_like(row)), axis=-1
        )
        axes = self.axes()
        dx, dy, dz = (screen @ axes).T
        ex, ey, ez = self.eye
        with np.errstate(divide="ignore", invalid="ignore"):
            depth = -ez / dz
            # A thin, receiver-only horizontal shelf in front of the doorway.
            if self.strip:
                shelf = (1.5 - ez) / dz
                depth = np.where((shelf > 0) & (np.abs(ey + dy * shelf - 7.25) < 0.06), shelf, depth)
            wall = (scene.wall - ex) / dx
            y = np.abs(ey + dy * wall)
            z = ez + dz * wall - scene.base
            hidden = (wall > 0) & (wall < depth) & (y > scene.opening) & (y < 4) & (z >= 0) & (z <= TOP)
            roof = (scene.base + TOP - ez) / dz
            hidden |= (
                (roof > 0)
                & (roof < depth)
                & (np.abs(ex + dx * roof - scene.wall) <= 0.25)
                & (np.abs(ey + dy * roof) <= 4)
            )
        valid = (depth >= 0.01) & (depth < 400) & ~(scene.opaque & hidden)
        points = np.stack((ex + dx * depth, ey + dy * depth, ez + dz * depth))[..., valid]
        return points, depth[valid], valid

    def project(self, points):
        axes = self.axes()
        cx, cy, depth = axes @ (points - np.array(self.eye)[:, None])
        # Thanks to Lloyd, Tuft, Yoon and Manocha, Warping and Partitioning for Low Error
        # Shadow Maps (EGSR 2006, §5, https://gamma-web.iacs.umd.edu/WNP/files/WNP-REVISED.pdf). Keep the two directional maxima separate.
        focal = HEIGHT / (2 * math.tan(self.fov / 2))

        def footprint(axis):
            return (
                focal
                * np.hypot(axes[0, axis] - cx / depth * axes[2, axis], axes[1, axis] - cy / depth * axes[2, axis])
                / depth
            )

        return depth, footprint(0), footprint(1)


def choose_end(depths):
    # Thanks to Lauritzen, Salvi and Lefohn, Sample Distribution Shadow Maps
    # https://www.intel.com/content/www/us/en/developer/articles/technical/sample-distribution-shadow-maps.html
    # (I3D 2011). One bounded percentile instead of optimized partitions.
    if not depths.size:
        return END
    rank = math.ceil(0.9 * depths.size) - 1
    return float(np.clip(math.ceil(np.partition(depths, rank)[rank]), END, 20))


def demand(scene, points, previous):
    # Thanks to Giegl and Wimmer, Queried Virtual Shadow Maps (I3D 2007).
    # https://www.cg.tuwien.ac.at/research/publications/2007/GIEGL-2007-QV1/
    # Count visible receivers per world page, without GPU query feedback.
    x, y, z = points
    uv = np.stack(((scene.rise * x - scene.side * z) / scene.length, y))
    keys = np.floor(uv / ((PAGE - 2) * PAGE_STEP)).astype(int).T
    unique, inverse, counts = np.unique(keys, axis=0, return_inverse=True, return_counts=True)
    order = np.argsort(-counts, kind="stable")[:PAGE_LIMIT]
    admitted = np.zeros(len(unique), dtype=bool)
    admitted[order] = True
    requests = set(map(tuple, unique))
    return admitted[inverse.reshape(-1)], requests, set(map(tuple, unique[order])), len(requests - previous)


def contour(values):
    crossings = np.flatnonzero((values[:-1] >= 0.5) & (values[1:] < 0.5))
    if not crossings.size:
        return None
    i = crossings[0]
    return float(EDGE[i] + (EDGE[i + 1] - EDGE[i]) * (values[i] - 0.5) / (values[i] - values[i + 1]))


def measured_route(path):
    poses = []
    with path.open() as stream:
        for row in csv.reader(stream):
            if row[:2] != ["cascade", "0"] or row[3] != "1" or int(row[2]) > 44:
                continue
            if int(row[2]) != len(poses) + 1 or int(row[4]) != len(poses) % 2:
                raise ValueError("Expected consecutive revisions alternating Sun and Moon")
            y, x, distance, height = map(float, row[5:9])
            poses.append(
                (View((x, y + distance, height), y), Doorway(1 if row[4] == "0" else -1), int(row[10]) / 255)
            )
    if len(poses) != 44 or {p.eye[1] - p.target_y for p, _, _ in poses[24:]} != {3, 9, 10, 11, 12, 16}:
        raise ValueError(
            "Expected 24 World poses and 20 split probes from LUDUS_MEASURE_DIRECTIONAL_REPLAY=1, recorded with the "
            "10-12 m forward-depth split this study compares (revisions before issue 4860)"
        )
    return poses


def routes(poses):
    for side in (1, -1):
        yield "shared", [(view, scene, measured) for view, scene, measured in poses if scene.side == side]
        for name, scene, fov in (
            ("oblique", Doorway(side), 0.7),
            ("wide", Doorway(side), 1.35),
            ("opening", Doorway(side, opening=0.06), FOV),
            ("remote", Doorway(side, 0.05, 1500 * side, 74), FOV),
        ):
            moves = [(0, d) for d in (3, 9, 10, 11, 12, 14, 15, 16, 29, 31, 32, 40)]
            moves += [(-3, 9), (0, -9), (0, 11), (0, 3)]
            yield name, [(View((x, d - 1, 2), -1, fov, d == 11), scene, None) for x, d in moves]


def statistics(values):
    a = np.asarray(values)
    return dict(
        mean=float(a.mean()),
        median=float(np.median(a)),
        p95=float(np.quantile(a, 0.95, method="inverted_cdf")),
        maximum=float(a.max()),
    )


def sample_pages(scene, points):
    # Pages have one border tap per side and the same world lattice.
    size = (PAGE - 2) * PAGE_STEP
    u = (scene.rise * points[0] - scene.side * points[2]) / scene.length
    center = (np.floor(u / size) + 0.5) * size
    vertical = (np.floor(points[1] / size) + 0.5) * size
    high = (-scene.side * center + PAGE * PAGE_STEP / 2) / scene.rise + PAGE_STEP
    span = (PAGE * PAGE_STEP + (scene.base + TOP) * scene.length) / scene.rise + 2 * PAGE_STEP
    page = Tile(center, vertical, PAGE_STEP, PAGE_STEP, high - span, span, PAGE, PAGE)
    return page.sample(scene, *points)


def sample_layout(name, end, fov, scene, samples, depth, near, far, fine, coarse, middle, middle_fits):
    """Visibility and largest contributing tap footprint, excluding zero-weight levels."""
    weight = blend(depth, end)
    supported = near.fits(end, fov)
    if not supported:
        weight = np.ones_like(depth)

    other = coarse
    du = np.where(weight > 0, far.du, near.du)
    dv = np.where(weight > 0, far.dv, near.dv)
    if name == "middle":
        narrow = whole(scene, WHOLE * 3 // 4)
        # Thanks to redorav, The Rendering of Middle Earth: Shadow of Mordor,
        # https://www.elopezr.com/the-rendering-of-middle-earth-shadow-of-mordor/
        # Shadow Maps. Test three ranges with Ludus's own fixed byte budget.
        last = blend(depth, MIDDLE_END) if middle_fits else np.ones_like(depth)
        other = middle.sample(scene, *samples) * (1 - last) + narrow.sample(scene, *samples) * last
        du = np.where(weight > 0, np.where(last > 0, narrow.du, middle.du), near.du)
        dv = np.where(weight > 0, np.where(last > 0, narrow.dv, middle.dv), near.dv)
    result = fine * (1 - weight) + other * weight
    return result, du, dv, supported


def replay(poses):
    errors, drift, misses, frames, times, residuals = {}, {}, {}, [], [], []
    for route, sequence in routes(poses):
        previous_depth = np.array([])
        previous_pages = set()
        previous_requests = set()
        previous_edge = {}
        for index, (view, scene, measured) in enumerate(sequence):
            points, depths, valid = view.receivers(scene)
            start = perf_counter_ns()
            current = choose_end(depths)
            times.append(perf_counter_ns() - start)
            ends = dict(
                shipped=END,
                shifted=16,
                current=current,
                stale=choose_end(previous_depth),
                sparse=choose_end(depths[::128]),
                middle=END,
            )
            previous_depth = depths
            if measured is not None and not valid[WIDTH // 2, HEIGHT // 2]:
                raise ValueError("Expected to see the central receiver")
            centre = np.cumsum(valid.ravel()).reshape(valid.shape)[WIDTH // 2, HEIGHT // 2] - 1
            resident, requests, loaded, new = demand(scene, points, previous_pages)
            frame = dict(
                route=route,
                light=scene.side,
                index=index,
                end=ends,
                requests=len(requests),
                new=len(requests - previous_requests),
                nonresident=new,
                fills=len(loaded - previous_pages),
                fallback=int((~resident).sum()),
                pixels=len(depths),
                shelf=int((points[2] > 1).sum()),
            )
            previous_requests = requests
            previous_pages = loaded
            # Fixed independent probes track the positive doorway edge even
            # when a camera turn moves it outside the visible receiver set.
            probes = np.stack((np.zeros_like(EDGE), EDGE, np.zeros_like(EDGE)))
            samples = np.hstack((points, probes))
            depth, px, py = view.project(samples)
            n = len(depths)
            truth = scene.visible(*points)
            near = stabilized(scene, view.eye)
            far = whole(scene)
            fine = near.sample(scene, *samples)
            coarse = far.sample(scene, *samples)
            middle = stabilized(scene, view.eye, STEP * 2)
            frame["disabled"] = []
            frame["middle_fits"] = middle.fits(MIDDLE_END, view.fov)
            frame["scores"] = {}
            frame["centre_depth"] = float(depths[centre])
            frame["centre_truth"] = float(truth[centre])
            for name, end in ends.items():
                result, du, dv, supported = sample_layout(
                    name,
                    end,
                    view.fov,
                    scene,
                    samples,
                    depth,
                    near,
                    far,
                    fine,
                    coarse,
                    middle,
                    frame["middle_fits"],
                )
                if not supported:
                    frame["disabled"].append(name)
                edge = contour(result[n:])
                if edge is None and scene.visible(0, 0.95) == 0:
                    misses[name] = misses.get(name, 0) + 1
                elif edge is not None and previous_edge.get(name) is not None:
                    drift.setdefault(name, []).append(abs(previous_edge[name] - edge))
                previous_edge[name] = edge
                maps = 1 + int(supported) + int(name == "middle" and frame["middle_fits"])
                frame["scores"][name] = dict(
                    edge=edge,
                    centre=float(result[centre]) if valid[WIDTH // 2, HEIGHT // 2] else None,
                    cold_draws=2 * maps,
                    cold_triangles=24 * maps,
                    mae=float(np.abs(result[:n] - truth).mean()),
                )
                if measured is not None and name == "shipped":
                    residuals.append(abs(measured - result[centre]))
                record(
                    errors,
                    name,
                    depths,
                    result[:n],
                    truth,
                    px[:n] * du[:n] * scene.length / scene.rise,
                    py[:n] * dv[:n],
                )
            refined = sample_pages(scene, points)
            result = np.where(resident, refined, coarse[:n])
            frame["scores"]["pages"] = dict(
                fill_draws=2 * frame["fills"],
                fill_triangles=24 * frame["fills"],
                mae=float(np.abs(result - truth).mean()),
            )
            record(
                errors,
                "pages",
                depths,
                result,
                truth,
                px[:n] * np.where(resident, PAGE_STEP, far.du) * scene.length / scene.rise,
                py[:n] * np.where(resident, PAGE_STEP, far.dv),
            )
            frames.append(frame)
    if max(residuals) > 12 / 255:
        raise ValueError(f"Offline baseline diverges from measured centre by {max(residuals):.5f}")
    return dict(
        frames=frames,
        sdk_delta=statistics(residuals),
        depth_ns=statistics(times),
        drift={key: statistics(values) for key, values in drift.items()},
        lost=misses,
        bands={
            key: {
                band: dict(count=sum(map(len, values)), **statistics(np.concatenate(values)), x=x, y=y)
                for band, (values, x, y) in by_depth.items()
            }
            for key, by_depth in errors.items()
        },
    )


def record(errors, name, depth, visibility, truth, x, y):
    bands = errors.setdefault(name, {})
    for low, high in zip(BANDS, BANDS[1:]):
        mask = (depth >= low) & (depth < high)
        if mask.any():
            values, dx, dy = bands.get(low, ([], 0, 0))
            values.append(np.abs(visibility[mask] - truth[mask]))
            bands[low] = values, max(dx, float(x[mask].max())), max(dy, float(y[mask].max()))


def pitch_sweep():
    # Thanks to Wimmer, Scherzer and Purgathofer, Light Space Perspective
    # Shadow Maps, EGSR 2004 §§4.3–4.4, n_opt / sin(gamma). Bound the warp
    # to the stabilized square with a 1 m design near distance.
    # https://www.cg.tuwien.ac.at/research/vr/lispsm/wimmer-egsr04-lispsm.pdf
    scene = Doorway()
    eye = (0, 0, 2)
    fov = 1.35
    tile = stabilized(scene, eye)
    x = np.zeros_like(EDGE)
    stable = tile.sample(scene, x, EDGE)
    results = []
    for degrees in (0, 0.01, 0.1, 0.25, 0.5, 1, 2, 5, 15, 30, 45, 60, 75, 89):
        gamma = math.radians(degrees)
        pitch = math.pi / 4 + gamma
        warp = INTERIOR * STEP * math.sin(gamma) / (1 + math.sqrt(END))
        warped = tile.sample(scene, x, EDGE, warp=warp)
        depth = eye[0] * math.cos(pitch) + eye[2] * math.sin(pitch)
        focal = HEIGHT / (2 * math.tan(fov / 2))
        offset = eye[2] * math.cos(pitch) - eye[0] * math.sin(pitch)
        result = dict(
            angle=degrees,
            in_view=abs(offset / depth) <= math.tan(fov / 2) and scene.opening * focal / depth <= WIDTH / 2,
        )
        for name, values, factor in (("stable", stable, 0), ("warp", warped, warp)):
            divisor = 1 + factor * 0.5
            # Inverse Jacobian includes transverse shear at the edge.
            dx = STEP * scene.length * divisor**2 / (1 + factor)
            dy = scene.opening * factor * divisor / (INTERIOR * (1 + factor))
            size_x = focal * math.hypot(eye[2] * dx, dy * depth + scene.opening * math.cos(pitch) * dx) / depth**2
            size_y = focal * STEP * divisor / depth
            edge = contour(values)
            previous = results[-1][name]["edge"] if results else edge
            result[name] = dict(
                x=size_x,
                y=size_y,
                edge=edge,
                drift=None if edge is None or previous is None else abs(edge - previous),
                mae=float(np.abs(values - scene.visible(x, EDGE)).mean()),
            )
        results.append(result)
    return results


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("capture", type=Path, help="LUDUS_DIRECTIONAL_CAPTURE from this SDK run")
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    # First 24 images shared with [.directional-near-world], recorded in
    # docs/development/render-graph-authoring.md, Doorway replay on Metal.
    digest = hashlib.sha256(args.capture.read_bytes()).hexdigest()
    if digest != "88a9d2aa8dd4f913b2ed93362873b6daae3d0e6083143cc19df5a28b598a26b2":
        raise ValueError(
            "Capture differs from the published Raster World replay. Compare both paths before scoring."
        )
    report = replay(measured_route(args.log))
    report["capture"] = digest
    report["pitch"] = pitch_sweep()
    report["contact"] = [contact(rise, gap) for rise in (0.55, 0.6, 0.8) for gap in (0, 0.002, 0.01)]
    report["thin"] = thin_blocker()
    report["static"] = evaluate_static()
    args.output.write_text(json.dumps(report, indent=2, allow_nan=False) + "\n")
