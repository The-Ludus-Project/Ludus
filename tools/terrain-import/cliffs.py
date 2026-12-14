"""Offline operations on welded, Y-up regional terrain. Coordinates are local metres."""
import math

import numpy as np


MAX_EXTRA_FACES = 1_000_000
MAX_PASSES = 8
BATCH_FACES = 65536


def _edges(faces):
    end = np.roll(faces, -1, axis=1)
    return (np.minimum(faces, end).astype(np.uint64) << 32) | np.maximum(faces, end).astype(np.uint64)


def _split(faces, mids, positions):
    """Split every incident triangle, including neighbors outside the selection."""
    marked = mids >= 0
    count = marked.sum(axis=1)
    groups = [faces[count == 0]]
    for number in (1, 2, 3):
        rows = count == number
        if not rows.any():
            continue
        # Rotate cyclically so the marked edges are AB, then BC, then CA.
        start = marked[rows].argmax(axis=1) if number == 1 else (marked[rows].argmin(axis=1) + 1) % 3
        order = (start[:, None] + np.arange(3)) % 3
        a, b, c = np.take_along_axis(faces[rows], order, axis=1).T
        x, y, z = np.take_along_axis(mids[rows], order, axis=1).T
        if number == 1:
            pieces = [(a, x, c), (x, b, c)]
        elif number == 2:
            # Triangulate the remaining trapezoid across its shorter diagonal.
            use_first = (np.sum((positions[a] - positions[y])**2, axis=1)
                         <= np.sum((positions[x] - positions[c])**2, axis=1))
            pieces = [(x, b, y), (a, x, np.where(use_first, y, c)), (np.where(use_first, a, x), y, c)]
        else:
            pieces = [(a, x, z), (x, b, y), (z, y, c), (x, y, z)]
        groups.extend(np.column_stack(piece).astype('<u4') for piece in pieces)
    return np.concatenate(groups)


def refine_cliffs(positions, normals, faces, max_rise, radius):
    """Bisect steep edges above max_rise without moving the surface or introducing T-junctions.

    Inputs are the validated float32 XYZ, unit normal, uint32 triangle arrays and fine radius
    of a terrain export. Return new arrays for the three streams. Never mutate the authoritative grid.
    """
    if type(max_rise) not in (int, float) or not math.isfinite(max_rise) or max_rise <= 0:
        raise ValueError("Choose a positive finite cliff edge rise in metres")
    limit = len(faces) + MAX_EXTRA_FACES
    for step in range(MAX_PASSES + 1):
        marked = []
        for begin in range(0, len(faces), BATCH_FACES):
            batch = faces[begin:begin+BATCH_FACES]
            vertex = positions[batch]
            delta = vertex - np.roll(vertex, -1, axis=1)
            rise = np.abs(delta[:, :, 1])
            select = (rise > max_rise) & (rise > np.hypot(delta[:, :, 0], delta[:, :, 2]))
            # Hold the fine perimeter fixed. Its existing edges also occur in the transition strip.
            interior = np.maximum(np.abs(vertex[:, :, 0]), np.abs(vertex[:, :, 2])) < radius
            select &= interior & np.roll(interior, -1, axis=1)
            if select.any():
                marked.append(_edges(batch)[select])
        if not marked:
            return positions, normals, faces
        if step == MAX_PASSES:
            raise ValueError("Increase cliff edge rise or reduce the crop to stay within eight passes")
        edges, counts = np.unique(np.concatenate(marked), return_counts=True)
        if len(faces) + counts.sum() > limit:
            raise ValueError("Increase cliff edge rise or reduce the crop to add at most one million triangles")
        a = edges >> 32
        b = edges & 0xffffffff
        first = len(positions)
        midpoint = (positions[a] + positions[b]) * 0.5
        positions = np.concatenate((positions, midpoint))
        middle = normals[a] + normals[b]
        length = np.linalg.norm(middle, axis=1, keepdims=True)
        if not (length > 0).all():
            raise ValueError("Resolve opposite endpoint normals before refining cliff edges")
        normals = np.concatenate((normals, middle / length))
        refined = []
        for begin in range(0, len(faces), BATCH_FACES):
            batch = faces[begin:begin+BATCH_FACES]
            keys = _edges(batch)
            slot = np.minimum(np.searchsorted(edges, keys), len(edges)-1)
            refined.append(_split(batch, np.where(edges[slot] == keys, first+slot, -1), positions))
        faces = np.concatenate(refined)
        for begin in range(0, len(faces), BATCH_FACES):
            a, b, c = positions[faces[begin:begin+BATCH_FACES]].transpose(1, 0, 2)
            if not (np.cross(b-a, c-a)[:, 1] > 0).all():
                raise ValueError("Increase cliff edge rise to keep distinct upward triangles at float32 precision")
    raise RuntimeError("Unreachable refinement state")


# One triangle per padded chart. Chart zero stays white for the untextured surface.
CHART_SIDE = 16
CHART_PADDING = 2
MAX_ATLAS_SIDE = 4096
MAX_CHARTS = (MAX_ATLAS_SIDE // CHART_SIDE)**2
CHART_BATCH = 256


def sample_triplanar(points, directions, tile, repeat):
    """Blend three repeating local-metre projections of a linear RGB tile."""
    weights = directions**4
    weights /= weights.sum(axis=-1, keepdims=True)
    result = np.zeros_like(points)
    for axis, pair in enumerate(((2, 1), (0, 2), (0, 1))):
        pixels = (points[..., pair] / repeat % 1) * len(tile) - 0.5
        low = np.floor(pixels).astype(np.int32)
        fraction = pixels - low
        u, v = low[..., 0], low[..., 1]
        right, below = (u + 1) % len(tile), (v + 1) % len(tile)
        x, y = fraction[..., :1], fraction[..., 1:]
        top = tile[v, u] * (1-x) + tile[v, right] * x
        bottom = tile[below, u] * (1-x) + tile[below, right] * x
        result += ((1-y)*top + y*bottom) * weights[..., axis:axis+1]
    return result


def bake_cliffs(positions, normals, faces, tile, repeat, radius):
    """Bake steep faces in the fine patch. Only render vertices at chart seams are duplicated."""
    steep = np.clip(1 - np.abs(normals[:, 1]) * math.sqrt(2), 0, 1)
    # Fade out over the last repeat to avoid a hard border at the transition strip.
    distance = radius - np.maximum(np.abs(positions[:, 0]), np.abs(positions[:, 2]))
    steep *= np.clip(distance / repeat, 0, 1)
    selected = np.flatnonzero(steep[faces].max(axis=1) > 0)
    if len(selected) == 0 or len(selected) >= MAX_CHARTS:
        raise ValueError(f"Found {len(selected)} cliff faces. Crop to 1–{MAX_CHARTS-1} faces above 45 degrees "
                         "or omit cliffTexture")
    count = math.ceil(math.sqrt(len(selected)+1))
    side = count * CHART_SIDE
    atlas = np.full((side, side, 3), 255, dtype=np.uint8)
    charts = np.arange(1, len(selected)+1)
    origin = np.column_stack((charts % count, charts // count)) * CHART_SIDE
    span = CHART_SIDE - 1 - 2*CHART_PADDING
    y, x = np.indices((CHART_SIDE, CHART_SIDE)).reshape(2, -1)
    # Extend edge colours into the filter gutter by clamping barycentric weights.
    b = np.maximum(0, (x-CHART_PADDING)/span)
    c = np.maximum(0, (y-CHART_PADDING)/span)
    blend = np.column_stack((np.maximum(0, 1-b-c), b, c)).astype('<f4')
    blend /= blend.sum(axis=1, keepdims=True)
    colour = tile.astype(np.float32) / 255
    linear = np.where(colour <= 0.04045, colour / 12.92, ((colour+0.055)/1.055)**2.4)
    corners = faces[selected]
    for start in range(0, len(selected), CHART_BATCH):
        batch = corners[start:start+CHART_BATCH]
        points = blend @ positions[batch]
        directions = blend @ normals[batch]
        strength = blend @ steep[batch, None]
        rgb = 1 + strength * (sample_triplanar(points, directions, linear, repeat)-1)
        rgb = np.clip(rgb, 0, 1)
        encoded = np.where(rgb <= 0.0031308, 12.92*rgb, 1.055*rgb**(1/2.4)-0.055)
        left, top = origin[start:start+CHART_BATCH].T
        atlas[top[:, None]+y, left[:, None]+x] = np.rint(encoded*255).astype(np.uint8)

    indices = faces.copy()
    indices[selected] = len(positions) + np.arange(corners.size, dtype='<u4').reshape(-1, 3)
    offsets = np.array([[0, 0], [span, 0], [0, span]]) + CHART_PADDING + 0.5
    uv = np.full((len(positions)+corners.size, 2), CHART_SIDE*0.5/side, dtype='<f4')
    uv[len(positions):] = (origin[:, None]+offsets).reshape(-1, 2)/side
    return (np.concatenate((positions, positions[corners.ravel()])),
            np.concatenate((normals, normals[corners.ravel()])), indices, uv, atlas)
