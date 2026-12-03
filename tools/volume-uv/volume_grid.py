"""Private cook/load format for the volume-encoded UV experiment."""

from dataclasses import dataclass
from itertools import product
from pathlib import Path
from struct import Struct

import numpy as np


# Thank you Marco Tarini, Cem Yuksel, and Sylvain Lefebvre, Rethinking Texture
# Mapping (SIGGRAPH 2017), §7.3, https://doi.org/10.1145/3084873.3084911.
# We use their object-space lattice and trilinear reconstruction. This control
# compares nearest-surface fitting and explicit chart layers with one continuous
# field, without implementing their fitted cuts or claiming hardware filter cost.
CORNERS = np.array(list(product((0, 1), repeat=3)), dtype=np.int64)
HEADER = Struct("<4s4d5I")
MAGIC = b"VUV1"
RECORD = np.dtype([("key", "<u4"), ("uv", "<f2", (2,))])
MAX_DIMENSION = 256
MAX_CHARTS = 256
MAX_ENTRIES = 250_000
MAX_CORNER_VISITS = 8_000_000
MAX_BYTES = HEADER.size + MAX_ENTRIES * RECORD.itemsize
COOK_BATCH_TRIANGLES = 256


class VolumeLimitError(ValueError):
    """The fixture exceeds a declared cook or storage bound."""


def dot(first, second):
    return np.einsum("...i,...i->...", first, second)


def blend(weights, values):
    return np.einsum("...i,...ij->...j", weights, values)


def plane_weights(points, triangles):
    """Barycentrics of the orthogonal projection onto each triangle's plane."""
    first = triangles[..., 1, :] - triangles[..., 0, :]
    second = triangles[..., 2, :] - triangles[..., 0, :]
    offset = points - triangles[..., 0, :]
    first_squared = dot(first, first)
    mixed = dot(first, second)
    second_squared = dot(second, second)
    determinant = first_squared * second_squared - mixed * mixed
    if np.any(determinant <= 0):
        raise ValueError("degenerate triangle in the experiment")
    u = (second_squared * dot(first, offset) - mixed * dot(second, offset)) / determinant
    v = (first_squared * dot(second, offset) - mixed * dot(first, offset)) / determinant
    return np.stack((1 - u - v, u, v), axis=-1)


def closest_weights(points, triangles, plane):
    """Closest point among the projected interior and the three closed edges."""
    best = plane.copy()
    delta = points - blend(plane, triangles)
    distance = np.where(np.all(plane >= 0, axis=-1), dot(delta, delta), np.inf)
    for start, end in ((0, 1), (1, 2), (2, 0)):
        origin = triangles[..., start, :]
        edge = triangles[..., end, :] - origin
        weight = np.clip(dot(points - origin, edge) / dot(edge, edge), 0, 1)
        delta = points - (origin + weight[..., None] * edge)
        candidate = dot(delta, delta)
        is_closer = candidate < distance
        distance = np.minimum(distance, candidate)
        best[is_closer] = 0
        best[..., start][is_closer] = 1 - weight[is_closer]
        best[..., end][is_closer] = weight[is_closer]
    return best, distance


@dataclass(frozen=True)
class VolumeGrid:
    origin: np.ndarray
    pitch: float
    shape: tuple[int, int, int]
    chart_count: int
    keys: np.ndarray
    coordinates: np.ndarray

    def sample(self, points, charts):
        lattice = (points - self.origin) / self.pitch
        cells = np.floor(lattice).astype(np.int64)
        corners = cells[:, None, :] + CORNERS
        is_inside = (np.all((cells >= 0) & (cells + 1 < self.shape), axis=1)
                     & (charts >= 0) & (charts < self.chart_count))
        keys = linear_keys(corners, charts[:, None], self.shape)
        indices = np.minimum(np.searchsorted(self.keys, keys), len(self.keys) - 1)
        is_covered = is_inside & np.all(self.keys[indices] == keys, axis=1)
        fractions = lattice[:, None, :] - cells[:, None, :]
        weights = np.prod(np.where(CORNERS, fractions, 1 - fractions), axis=2)
        coordinates = blend(weights, self.coordinates[indices])
        return np.where(is_covered[:, None], coordinates, np.nan)

    def write(self, path):
        entries = np.empty(len(self.keys), dtype=RECORD)
        entries["key"] = self.keys
        entries["uv"] = self.coordinates
        if not np.all(np.isfinite(entries["uv"])):
            raise ValueError("UV outside the finite binary16 range")
        path.write_bytes(HEADER.pack(MAGIC, *self.origin, self.pitch, *self.shape,
                                     self.chart_count, len(entries)) + entries.tobytes())


def linear_keys(indices, charts, shape):
    x, y, z = np.moveaxis(indices, -1, 0)
    return ((charts * shape[0] + x) * shape[1] + y) * shape[2] + z


def load_volume(path: Path) -> VolumeGrid:
    with path.open("rb") as stream:
        encoded = stream.read(MAX_BYTES + 1)
    if not HEADER.size <= len(encoded) <= MAX_BYTES:
        raise ValueError("volume payload outside byte limit")
    magic, x, y, z, pitch, width, height, depth, charts, count = HEADER.unpack_from(encoded)
    shape = (width, height, depth)
    if (magic != MAGIC or not all(2 <= size <= MAX_DIMENSION for size in shape)
            or not 1 <= charts <= MAX_CHARTS or not 1 <= count <= MAX_ENTRIES
            or not np.all(np.isfinite((x, y, z, pitch))) or pitch <= 0
            or len(encoded) != HEADER.size + count * RECORD.itemsize):
        raise ValueError("invalid volume header or payload length")
    entries = np.frombuffer(encoded, dtype=RECORD, offset=HEADER.size)
    keys = entries["key"]
    if (np.any(keys[1:] <= keys[:-1]) or keys[-1] >= charts * width * height * depth
            or not np.all(np.isfinite(entries["uv"]))):
        raise ValueError("invalid volume entries")
    return VolumeGrid(np.array((x, y, z)), pitch, shape, charts, keys, entries["uv"])


def cook_volume(triangles, texture_triangles, charts, pitch, geometry_tolerance):
    # Extend each triangle's domain by the declared tessellation tolerance and
    # include the lattice corners of every intersecting AABB cell.
    origin = np.floor((triangles.min(axis=(0, 1)) - geometry_tolerance) / pitch) * pitch
    lower = np.floor((triangles.min(axis=1) - geometry_tolerance - origin) / pitch).astype(np.int64)
    upper = np.floor((triangles.max(axis=1) + geometry_tolerance - origin) / pitch).astype(np.int64) + 1
    shape = tuple(int(size) for size in upper.max(axis=0) + 1)
    chart_count = int(charts.max()) + 1
    if min(shape) < 2 or max(shape) > MAX_DIMENSION or chart_count > MAX_CHARTS:
        raise VolumeLimitError(f"lattice {shape}, {chart_count} layers exceed format bounds")
    spans = upper - lower + 1
    visits = np.prod(spans, axis=1)
    if visits.sum() > MAX_CORNER_VISITS:
        raise VolumeLimitError(f"{visits.sum():,} corner visits exceed {MAX_CORNER_VISITS:,}")

    keys_by_batch = []
    distances_by_batch = []
    coordinates_by_batch = []
    for start in range(0, len(triangles), COOK_BATCH_TRIANGLES):
        stop = min(start + COOK_BATCH_TRIANGLES, len(triangles))
        counts = visits[start:stop]
        faces = np.repeat(np.arange(start, stop), counts)
        offsets = np.arange(len(faces)) - np.repeat(np.cumsum(counts) - counts, counts)
        span_y, span_z = spans[faces, 1], spans[faces, 2]
        lattice = lower[faces] + np.stack((offsets // (span_y * span_z),
                                          offsets // span_z % span_y, offsets % span_z), axis=1)
        points = origin + lattice * pitch
        candidates = triangles[faces]
        plane = plane_weights(points, candidates)
        _, distances = closest_weights(points, candidates, plane)
        # Select by closest point on the closed triangle. Evaluate the winning
        # affine map in its plane so clamping near a chart edge does not flatten UVs.
        keys_by_batch.append(linear_keys(lattice, charts[faces], shape))
        distances_by_batch.append(distances)
        coordinates_by_batch.append(blend(plane, texture_triangles[faces]))

    keys = np.concatenate(keys_by_batch)
    distances = np.concatenate(distances_by_batch)
    coordinates = np.concatenate(coordinates_by_batch)
    # lexsort is stable, so earlier source triangles own exact ties.
    order = np.lexsort((distances, keys))
    ordered_keys = keys[order]
    winners = order[np.r_[True, ordered_keys[1:] != ordered_keys[:-1]]]
    if len(winners) > MAX_ENTRIES:
        raise VolumeLimitError(f"{len(winners):,} cooked corners exceed {MAX_ENTRIES:,}")
    return VolumeGrid(origin, pitch, shape, chart_count, keys[winners], coordinates[winners])
