"""Regenerate the neutral human's H3 render surface, texture maps and surface manifest.

The script reads the H0 family and mesh and writes surface-mesh.json, maps/ and surface.json. It uses only the
Python standard library. `--check` compares a fresh run with the committed files; maps may differ by one code value,
because libm may round a texel differently on another platform.

Layout contract: docs/architecture/human-character-generation.md#h3-surfaces. Everything painted here is an original
Ludus work under the repository MIT license. The iris pattern follows characters/open-eye-bust/generate.py.
"""

import argparse
import functools
import hashlib
import json
import math
from pathlib import Path
import struct
import sys
import tempfile

ROOT = Path(__file__).resolve().parent
SKIN_SIZE = 512
EYE_SIZE = 256
UV_REVISION = "skin-atlas-v1"
EYE_UV_REVISION = "eye-front-projection-v1"
# Texels between charts, so bilinear filtering never mixes two charts.
GUTTER_TEXELS = 4
HEAD_METRES_PER_TEXEL = 0.0012
BODY_METRES_PER_TEXEL = 0.0071
RING_SEGMENTS = 12
LIMB_SEGMENTS = 8
LOOP_POINTS = 16
FEATURES = (
    "left-globe", "right-globe", "left-inner-canthus", "left-outer-canthus", "right-inner-canthus",
    "right-outer-canthus", "left-upper-lid", "left-lower-lid", "right-upper-lid", "right-lower-lid",
    "upper-lip", "lower-lip", "left-mouth-corner", "right-mouth-corner", "upper-teeth", "lower-teeth",
)


def add(a, b):
    return tuple(x + y for x, y in zip(a, b))


def subtract(a, b):
    return tuple(x - y for x, y in zip(a, b))


def scale(a, factor):
    return tuple(x * factor for x in a)


def dot(a, b):
    return sum(x * y for x, y in zip(a, b))


def cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def normalize(a):
    length = math.sqrt(dot(a, a))
    return scale(a, 1 / length) if length > 0 else (0.0, 0.0, 1.0)


def distance(a, b):
    return math.sqrt(dot(subtract(a, b), subtract(a, b)))


def mix(a, b, weight):
    return a + (b - a) * weight


def smooth_step(low, high, value):
    t = min(max((value - low) / (high - low), 0.0), 1.0)
    return t * t * (3 - 2 * t)


class Surface:
    """Render vertices bound to family vertices and face features, with one UV pair each."""

    def __init__(self, anchors):
        self.anchors = anchors
        self.vertices = []
        self.triangles = []
        self.tags = []
        self.lookup = {}

    def add_vertex(self, uv, weights, offset=(0, 0, 0), tag=0.0):
        weights = [(index, weight) for index, weight in weights if weight != 0]
        rounded = [[index, round(weight, 9)] for index, weight in weights]
        rounded[0][1] = round(1 - sum(weight for _, weight in rounded[1:]), 9)
        uv = tuple(round(value, 7) for value in uv)
        offset = tuple(round(value, 7) for value in offset)
        key = (uv, offset, tuple(map(tuple, rounded)))
        if key not in self.lookup:
            self.lookup[key] = len(self.vertices)
            self.vertices.append((uv, offset, rounded))
            self.tags.append(tag)
        return self.lookup[key]

    def evaluate(self):
        result = []
        for _, offset, weights in self.vertices:
            point = offset
            for index, weight in weights:
                point = add(point, scale(self.anchors[index], weight))
            result.append(point)
        return result

    def encode(self):
        vertices = []
        for uv, offset, weights in self.vertices:
            record = [*uv, *offset]
            for index, weight in weights:
                record += [index, weight]
            vertices.append([int(value) if value == int(value) else value for value in record])
        return {"vertices": vertices, "triangles": self.triangles}


def arc_lengths(points):
    lengths = [0.0]
    for first, second in zip(points, points[1:]):
        lengths.append(lengths[-1] + distance(first, second))
    return lengths


class Atlas:
    """Per-chart UVs of the family vertices: each family triangle has three UV pairs."""

    def __init__(self, points, triangles):
        self.points = points
        self.triangles = triangles
        self.corner_uv = {}
        self.top = 0.0

    def assign(self, corners, origin):
        for (face, corner), (x, y) in corners.items():
            self.corner_uv.setdefault(face, [None] * 3)[corner] = (
                (origin[0] + x) / SKIN_SIZE, (origin[1] + y) / SKIN_SIZE)

    def tube(self, rows, pole, texel, start, columns):
        """Unwrap stacked vertex loops, cut along column `start`, into a grid of metric rows and columns."""
        rows = [row[start:] + row[:start + 1] for row in rows]
        widths = [arc_lengths([self.points[index] for index in row])[-1] for row in rows]
        width = max(widths) / texel
        heights = [0.0]
        for upper, lower in zip(rows, rows[1:]):
            heights.append(heights[-1] + sum(
                distance(self.points[a], self.points[b]) for a, b in zip(upper, lower)) / len(upper) / texel)
        pole_height = heights[-1] + sum(
            distance(self.points[index], self.points[pole]) for index in rows[-1]) / len(rows[-1]) / texel
        cells = {}
        for level, row in enumerate(rows):
            for column, index in enumerate(row):
                cells.setdefault(index, []).append((level, column))
        corners = {}
        for face, triangle in enumerate(self.triangles):
            members = [index for index in triangle if index != pole]
            if any(index not in cells for index in members) or (len(members) == 3 and not self.in_strip(members, cells)):
                continue
            options = [(cells[index] if index != pole else [None]) for index in triangle]
            placed = self.place(options, columns)
            if placed is None:
                continue
            for corner, cell in enumerate(placed):
                if cell is None:
                    other = [c for c in placed if c is not None]
                    corners[face, corner] = (width * sum(c[1] for c in other) / 2 / columns, pole_height)
                else:
                    corners[face, corner] = (width * cell[1] / columns, heights[cell[0]])
        return corners, width, max(pole_height, heights[-1])

    @staticmethod
    def in_strip(members, cells):
        levels = {cells[index][0][0] for index in members}
        return len(levels) == 2 and max(levels) - min(levels) == 1

    @staticmethod
    def place(options, columns):
        """Choose the copy of each seam vertex that keeps the triangle within neighbouring columns."""
        best = None
        for a in options[0]:
            for b in options[1]:
                for c in options[2]:
                    used = [cell[1] for cell in (a, b, c) if cell is not None]
                    if max(used) - min(used) <= 1:
                        best = (a, b, c)
        return best


def flip_vertical(corners, height):
    return {key: (x, height - y) for key, (x, y) in corners.items()}


def flip_horizontal(corners, width):
    return {key: (width - x, y) for key, (x, y) in corners.items()}


def is_mirrored(corners, faces):
    """UV v points down, so an unmirrored counter-clockwise triangle has a negative signed area."""
    total = 0.0
    for face in faces:
        a, b, c = (corners[face, corner] for corner in range(3))
        total += (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])
    return total > 0


def build_atlas(points, triangles):
    atlas = Atlas(points, triangles)
    ring = lambda first, count: list(range(first, first + count))
    # Head and neck: the seam runs down the back of the head (ring index 6), the crown pole is split per triangle.
    rows = [ring(first, RING_SEGMENTS) for first in range(178, 93, -12)]
    corners, width, height = atlas.tube(list(reversed(rows)), 190, HEAD_METRES_PER_TEXEL, 6, RING_SEGMENTS)
    corners = flip_vertical(corners, height)
    faces = {face for face, _ in corners}
    if is_mirrored(corners, faces):
        corners = flip_horizontal(corners, width)
    atlas.assign(corners, ((SKIN_SIZE - width) / 2, GUTTER_TEXELS))
    shelf = 2 * GUTTER_TEXELS + height
    cursor = GUTTER_TEXELS

    def pack(chart, chart_width):
        nonlocal cursor
        atlas.assign(chart, (cursor, shelf))
        cursor += chart_width + GUTTER_TEXELS

    # Torso: front and back charts share the side seams (ring indices 3 and 9).
    torso_rows = [ring(first, RING_SEGMENTS) for first in range(0, 72, 12)]
    torso_rows += [[72, 73, 74, None, 75, 76, 77, 78, 79, None, 80, 81], ring(82, 12), ring(94, 12)]
    used = set(range(192, 330)) | set(range(330, 468)) | {191} | set(range(106, 191))
    for half in (list(range(-3, 4)), list(range(3, 10))):
        positions = {}
        level = 0.0
        previous = None
        for row in torso_rows:
            present = [(column, row[column % 12]) for column in half if row[column % 12] is not None]
            lengths = arc_lengths([points[index] for _, index in present])
            middle_column = half[3]
            middle = lengths[[column for column, _ in present].index(middle_column)]
            middle_index = row[middle_column % 12]
            if previous is not None:
                level += distance(points[previous], points[middle_index])
            previous = middle_index
            for (_, index), length in zip(present, lengths):
                positions[index] = ((length - middle) / BODY_METRES_PER_TEXEL, -level / BODY_METRES_PER_TEXEL)
        chart = {}
        for face, triangle in enumerate(triangles):
            if all(index in positions and index not in used for index in triangle):
                for corner, index in enumerate(triangle):
                    chart[face, corner] = positions[index]
        left = min(x for x, _ in chart.values())
        top = min(y for _, y in chart.values())
        chart = {key: (x - left, y - top) for key, (x, y) in chart.items()}
        chart_width = max(x for x, _ in chart.values())
        if is_mirrored(chart, {face for face, _ in chart}):
            chart = flip_horizontal(chart, chart_width)
        pack(chart, chart_width)

    # Arms and legs: eight-sided tubes from the torso rim to the fingertip or sole pole.
    arm_left = [[74, 84, 85, 86, 75, 64, 63, 62]] + [ring(first, 8) for first in range(273, 322, 8)]
    arm_right = [None] + [ring(first, 8) for first in range(411, 460, 8)]
    leg_left = [[0, 1, 2, 3, 4, 5, 6, 191]] + [ring(first, 8) for first in range(192, 265, 8)]
    leg_right = [[0, 191, 6, 7, 8, 9, 10, 11]] + [ring(first, 8) for first in range(330, 403, 8)]
    rim = {}
    for triangle in triangles:
        inside = [index for index in triangle if 411 <= index < 419]
        outside = [index for index in triangle if index < 106]
        if len(inside) == 2 and len(outside) == 1:
            rim.setdefault(outside[0], set()).update(inside)
    # Rim vertex i touches ring vertices i and i + 1, as on the left arm.
    arm_right[0] = [next(index for index, pair in rim.items() if pair == {411 + i, 411 + (i + 1) % 8})
                    for i in range(8)]
    for rows, pole in ((leg_left, 272), (leg_right, 410), (arm_left, 329), (arm_right, 467)):
        back = min(range(LIMB_SEGMENTS), key=lambda column: points[rows[2][column]][2])
        chart, chart_width, chart_height = atlas.tube(rows, pole, BODY_METRES_PER_TEXEL, back, LIMB_SEGMENTS)
        if is_mirrored(chart, {face for face, _ in chart}):
            chart = flip_horizontal(chart, chart_width)
        pack(chart, chart_width)
    if cursor > SKIN_SIZE or len(atlas.corner_uv) != len(triangles):
        raise ValueError(f"atlas uses {cursor:.1f} texels and covers {len(atlas.corner_uv)} triangles")
    if max(v for face in atlas.corner_uv.values() for _, v in face) * SKIN_SIZE > SKIN_SIZE - GUTTER_TEXELS:
        raise ValueError("atlas rows exceed the map height")
    return atlas


def barycentric(point, a, b, c):
    area = (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])
    if abs(area) < 1e-12:
        return None
    second = ((point[0] - a[0]) * (c[1] - a[1]) - (point[1] - a[1]) * (c[0] - a[0])) / area
    third = ((b[0] - a[0]) * (point[1] - a[1]) - (b[1] - a[1]) * (point[0] - a[0])) / area
    return 1 - second - third, second, third


def stitch(outline, loop, outline_indices, loop_indices):
    """Triangulate the ring between two counter-clockwise loops, maximizing the smallest corner angle."""

    def quality(a, b, c):
        if (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]) <= 0:
            return -1.0
        corners = [(*a, 0.0), (*b, 0.0), (*c, 0.0)]
        return min(corner_angle(corners, (0, 1, 2), corner) for corner in range(3))

    best = (-2.0, None)
    outer_count, inner_count = len(outline), len(loop)
    for shift in range(outer_count):
        outer = lambda i: outline[(shift + i) % outer_count]
        inner = lambda j: loop[j % inner_count]
        table = {(0, 0): (math.pi, None)}
        for i in range(outer_count + 1):
            for j in range(inner_count + 1):
                options = []
                if i > 0:
                    options.append((min(table[i - 1, j][0], quality(outer(i - 1), outer(i), inner(j))), "outer"))
                if j > 0:
                    options.append((min(table[i, j - 1][0], quality(outer(i), inner(j), inner(j - 1))), "inner"))
                if options:
                    table[i, j] = max(options)
        if table[outer_count, inner_count][0] > best[0]:
            best = (table[outer_count, inner_count][0], (shift, table))
    if best[0] <= 0:
        raise ValueError("the opening cannot be stitched without folding the surface")
    shift, table = best[1]
    triangles = []
    i, j = outer_count, inner_count
    while (i, j) != (0, 0):
        near_outer = outline_indices[(shift + i) % outer_count]
        near_inner = loop_indices[j % inner_count]
        if table[i, j][1] == "outer":
            i -= 1
            triangles.append([outline_indices[(shift + i) % outer_count], near_outer, near_inner])
        else:
            j -= 1
            triangles.append([near_outer, near_inner, loop_indices[j]])
    return triangles[::-1]


def build_skin(points, triangles, atlas, features):
    """Copy the family surface, open the eyes and mouth and add lid and lip margins."""
    vertex_count = len(points)
    surface = Surface(points + [features[name] for name in FEATURES])
    feature = {name: vertex_count + index for index, name in enumerate(FEATURES)}
    front = [face for face, triangle in enumerate(triangles) if all(points[index][2] > 0.02 for index in triangle)
             and all(118 <= index < 178 for index in triangle)]
    removed = set()

    def locate(x, y):
        for face in front:
            corners = [points[index] for index in triangles[face]]
            weights = barycentric((x, y), *corners)
            if weights is not None and min(weights) >= -1e-9:
                weights = tuple(max(weight, 0) for weight in weights)
                return face, weights
        raise ValueError(f"no front triangle at {x}, {y}")

    def surface_vertex(x, y):
        face, weights = locate(x, y)
        uv = tuple(sum(weight * corner[axis] for weight, corner in zip(weights, atlas.corner_uv[face]))
                   for axis in range(2))
        return face, uv, list(zip(triangles[face], weights))

    def open_hole(center, radii, corners, upper, lower, inner_rings):
        """Cut an elliptical opening. The loop starts at the corner on the +X side and runs counter-clockwise."""
        loop = []
        crossed = set()
        for step in range(LOOP_POINTS):
            angle = 2 * math.pi * step / LOOP_POINTS
            x, y = center[0] + radii[0] * math.cos(angle), center[1] + radii[1] * math.sin(angle)
            face, uv, weights = surface_vertex(x, y)
            crossed.add(face)
            # The mannequin's quad diagonals are not mirrored; raise the lower side so both openings match.
            depth, opposite = (sum(weight * points[index][2] for index, weight in surface_vertex(side * x, y)[2])
                               for side in (1, -1))
            loop.append((x, y, uv, weights, (0, 0, max(opposite - depth, 0))))
        for step in range(256):
            for fraction in (0.25, 0.5, 0.75, 1.0):
                angle = 2 * math.pi * step / 256
                crossed.add(locate(center[0] + radii[0] * fraction * math.cos(angle),
                                   center[1] + radii[1] * fraction * math.sin(angle))[0])
        removed.update(crossed)
        edges = {}
        corner_uv = {}
        for face in crossed:
            for corner in range(3):
                edges[triangles[face][corner], triangles[face][(corner + 1) % 3]] = face
                corner_uv[triangles[face][corner]] = atlas.corner_uv[face][corner]
        border = {a: b for a, b in edges if (b, a) not in edges}
        start = min(border, key=lambda i: abs(math.atan2(points[i][1] - center[1], points[i][0] - center[0])))
        outline = [start]
        while border[outline[-1]] != start:
            outline.append(border[outline[-1]])
        if len(outline) != len(border):
            raise ValueError("the opening's outline is not one loop")
        outer = [surface.add_vertex(corner_uv[index], [(index, 1)]) for index in outline]
        inner = [surface.add_vertex(uv, weights, offset) for _, _, uv, weights, offset in loop]
        surface.triangles.extend(
            stitch([points[index][:2] for index in outline], [entry[:2] for entry in loop], outer, inner))
        # Margin and inner rings follow the features: corner to corner through the upper or lower midpoint.
        uv_center = tuple(sum(entry[2][axis] for entry in loop) / LOOP_POINTS for axis in range(2))
        previous = inner
        for shrink, make_weights, offsets, tag in inner_rings:
            current = []
            for step in range(LOOP_POINTS):
                s = (1 - math.cos(2 * math.pi * step / LOOP_POINTS)) / 2
                bulge = (4 * s * (1 - s)) ** 0.75
                middle = upper if step < LOOP_POINTS / 2 else lower
                if step in (0, LOOP_POINTS // 2):
                    bulge = 0
                weights = {}
                for name, weight in ((corners[0], 1 - s - bulge / 2), (corners[1], s - bulge / 2), (middle, bulge)):
                    weights[feature[name]] = weights.get(feature[name], 0) + weight
                weights, offset = make_weights(weights, bulge, step < LOOP_POINTS / 2, offsets)
                uv = tuple(mix(uv_center[axis], loop[step][2][axis], shrink) for axis in range(2))
                current.append(surface.add_vertex(uv, list(weights.items()), offset, tag))
            for step in range(LOOP_POINTS):
                following = (step + 1) % LOOP_POINTS
                surface.triangles.append([previous[step], previous[following], current[step]])
                surface.triangles.append([previous[following], current[following], current[step]])
            previous = current

    def at_margin(weights, bulge, is_upper, offsets):
        side = 1 if is_upper else -1
        return weights, (0, side * bulge * offsets[1], offsets[2])

    def toward_globe(name, share):
        def make(weights, bulge, is_upper, offsets):
            pulled = {index: weight * (1 - share) for index, weight in weights.items()}
            pulled[feature[name]] = pulled.get(feature[name], 0) + share
            return pulled, (0, 0, 0)
        return make

    for side, x in (("left", 0.033), ("right", -0.033)):
        outward = [f"{side}-outer-canthus", f"{side}-inner-canthus"]
        corners = outward if side == "left" else outward[::-1]
        open_hole((x, 1.65), (0.0155, 0.011), corners, f"{side}-upper-lid", f"{side}-lower-lid",
                  [(0.75, at_margin, (0, 0, 0), 0.0), (0.5, toward_globe(f"{side}-globe", 0.35), (0, 0, 0), 0.0)])
    open_hole((0.0, 1.58), (0.030, 0.0115), ["left-mouth-corner", "right-mouth-corner"], "upper-lip", "lower-lip",
              [(0.7, at_margin, (0, 0, 0), 1.0), (0.4, at_margin, (0, 0.002, -0.007), 1.0)])
    for face, triangle in enumerate(triangles):
        if face not in removed:
            surface.triangles.append([
                surface.add_vertex(atlas.corner_uv[face][corner], [(index, 1)])
                for corner, index in enumerate(triangle)])
    return surface


def build_dentition(points, features):
    """Eight teeth per arch and, in a second slot, the gums and the lining of the mouth."""
    vertex_count = len(points)
    anchors = points + [features[name] for name in FEATURES]
    teeth, gums = Surface(anchors), Surface(anchors)
    half_widths = (0.0042, 0.0033, 0.0034, 0.0032)
    edges = [0.0]
    for width in half_widths:
        edges.append(edges[-1] + 2 * width * 0.72)
    span = edges[-1]
    # The tooth features sit just behind the lips; the arches hang further back, inside the closed face.
    arch = lambda x: (-0.005 if is_upper else -0.006) - 18.0 * x * x
    for is_upper in (True, False):
        anchor = vertex_count + FEATURES.index("upper-teeth" if is_upper else "lower-teeth")
        side = 1 if is_upper else -1
        biting = -0.0035 if is_upper else 0.0034
        root = biting + side * 0.0095
        for mirror in (-1, 1):
            for first, second in zip(edges, edges[1:]):
                low, high = sorted((mirror * first, mirror * second))
                gap = 0.00012
                low, high = low + gap, high - gap
                grid = []
                # Biting edge behind, biting edge in front, bulged face and root: four rows of three points.
                for y, depth in ((biting, -0.0035), (biting, -0.0006), (mix(biting, root, 0.45), 0.0004), (root, -0.001)):
                    row = []
                    for part in range(3):
                        x = mix(low, high, part / 2)
                        inset = -0.0007 if part != 1 else 0.0
                        uv = (0.5 + x / (2 * span), 0.25 + 0.5 * (not is_upper) + side * 0.2 * (y - biting) / 0.0095)
                        row.append(teeth.add_vertex(uv, [(anchor, 1)], (x, y, arch(x) + depth + inset)))
                    grid.append(row)
                for lower_row, upper_row in zip(grid, grid[1:]):
                    for part in range(2):
                        quad = (lower_row[part], lower_row[part + 1], upper_row[part + 1], upper_row[part])
                        if not is_upper:
                            quad = quad[::-1]
                        teeth.triangles += [[quad[0], quad[1], quad[2]], [quad[0], quad[2], quad[3]]]
        columns = 9
        rows = []
        for y, depth in ((biting + side * 0.0070, -0.0012), (biting + side * 0.0085, 0.0006), (root + side * 0.0035, 0.0)):
            row = []
            for column in range(columns):
                x = mix(-span * 1.04, span * 1.04, column / (columns - 1))
                uv = (0.5 + x / (2.2 * span), 0.12 + 0.25 * (not is_upper) + side * 0.1 * (y - biting) / 0.013)
                row.append(gums.add_vertex(uv, [(anchor, 1)], (x, y, arch(x) + depth)))
            rows.append(row)
        for lower_row, upper_row in zip(rows, rows[1:]):
            for column in range(columns - 1):
                quad = (lower_row[column], lower_row[column + 1], upper_row[column + 1], upper_row[column])
                if not is_upper:
                    quad = quad[::-1]
                gums.triangles += [[quad[0], quad[1], quad[2]], [quad[0], quad[2], quad[3]]]
    # The lining starts at the inner lip ring, opens behind it and closes at the back of the mouth.
    feature = {name: vertex_count + index for index, name in enumerate(FEATURES)}
    previous = None
    for level, (rise, depth, shrink) in enumerate(((0.002, -0.007, 1.0), (0.007, -0.0125, 0.8), (0.013, -0.03, 0.55))):
        current = []
        for step in range(LOOP_POINTS):
            s = (1 - math.cos(2 * math.pi * step / LOOP_POINTS)) / 2
            bulge = 0 if step in (0, LOOP_POINTS // 2) else (4 * s * (1 - s)) ** 0.75
            is_top = step < LOOP_POINTS / 2
            weights = [(feature["upper-lip" if is_top else "lower-lip"], bulge),
                       (feature["left-mouth-corner"], 1 - s - bulge / 2),
                       (feature["right-mouth-corner"], s - bulge / 2)]
            angle = 2 * math.pi * step / LOOP_POINTS
            uv = (0.5 + 0.45 * shrink * math.cos(angle), 0.77 - 0.2 * shrink * math.sin(angle))
            weights = [entry for entry in weights if entry[1] != 0]
            vertical = bulge if level == 0 else bulge ** 0.5
            current.append(gums.add_vertex(uv, weights, (0, (1 if is_top else -1) * vertical * rise, depth)))
        if previous is not None:
            for step in range(LOOP_POINTS):
                following = (step + 1) % LOOP_POINTS
                gums.triangles.append([previous[step], previous[following], current[step]])
                gums.triangles.append([previous[following], current[following], current[step]])
        previous = current
    back = gums.add_vertex((0.5, 0.77), [(feature["left-mouth-corner"], 0.5), (feature["right-mouth-corner"], 0.5)],
                           (0, 0, -0.045))
    for step in range(LOOP_POINTS):
        gums.triangles.append([previous[step], previous[(step + 1) % LOOP_POINTS], back])
    return teeth, gums


def smooth_normals(points, triangles, groups):
    """Area-weighted normals shared by every vertex bound to the same surface point."""
    totals = {}
    for triangle in triangles:
        a, b, c = (points[index] for index in triangle)
        area = cross(subtract(b, a), subtract(c, a))
        for index in triangle:
            totals[groups[index]] = add(totals.get(groups[index], (0, 0, 0)), area)
    return [normalize(totals.get(group, (0, 0, 1))) for group in groups]


def surface_groups(surface):
    groups = {}
    return [groups.setdefault((offset, tuple(map(tuple, weights))), len(groups))
            for _, offset, weights in surface.vertices]


@functools.lru_cache(maxsize=None)
def hash_unit(*cell):
    """A platform-independent hash of integers to [0, 1)."""
    value = 0x9E3779B9
    for part in cell:
        value = ((value ^ (part & 0xFFFFFFFF)) * 0x85EBCA6B) & 0xFFFFFFFF
        value ^= value >> 13
        value = (value * 0xC2B2AE35) & 0xFFFFFFFF
        value ^= value >> 16
    return value / 4294967296


def value_noise(point, cell):
    x, y, z = (axis / cell for axis in point)
    ix, iy, iz = math.floor(x), math.floor(y), math.floor(z)
    fx, fy, fz = (t * t * (3 - 2 * t) for t in (x - ix, y - iy, z - iz))
    total = 0.0
    for dx, wx in ((0, 1 - fx), (1, fx)):
        for dy, wy in ((0, 1 - fy), (1, fy)):
            for dz, wz in ((0, 1 - fz), (1, fz)):
                total += wx * wy * wz * hash_unit(ix + dx, iy + dy, iz + dz)
    return total


def blob(point, center, radius):
    offset = subtract(point, center)
    return math.exp(-dot(offset, offset) / (radius * radius))


FRECKLE_CELL = 0.0075


def paint_freckles(point):
    x, y, z = point
    region = max(blob((abs(x), y, z), (0.042, 1.622, 0.098), 0.026), blob(point, (0, 1.622, 0.12), 0.026))
    region = smooth_step(0.18, 0.7, region)
    if region <= 0:
        return 0.0
    cell = tuple(math.floor(axis / FRECKLE_CELL) for axis in point)
    strongest = 0.0
    for dx in (-1, 0, 1):
        for dy in (-1, 0, 1):
            for dz in (-1, 0, 1):
                key = (cell[0] + dx, cell[1] + dy, cell[2] + dz)
                if hash_unit(*key, 1) > 0.55:
                    continue
                center = tuple((part + hash_unit(*key, 2 + axis)) * FRECKLE_CELL for axis, part in enumerate(key))
                radius = 0.0011 + 0.0011 * hash_unit(*key, 5)
                strongest = max(strongest, 1 - smooth_step(radius * 0.6, radius * 1.5, distance(point, center)))
    return region * strongest


NAPE_MARK = (0.004, 1.600, -0.090)
CHEEK_MOLE = (0.0545, 1.607, 0.0862)


def nape_radius(point):
    """Elliptical distance from the nape mark; its uneven outline crosses the seam plane x = 0 behind the head."""
    x, y, z = subtract(point, NAPE_MARK)
    if z > 0.03:
        return 9.0
    return math.sqrt((x / 0.021) ** 2 + (y / 0.013) ** 2) + 0.35 * (value_noise(point, 0.009) - 0.5)


def paint_birthmarks(point):
    mole = 1 - smooth_step(0.0022, 0.0040, distance(point, CHEEK_MOLE))
    return max(mole, 0.85 * (1 - smooth_step(0.86, 1.10, nape_radius(point))))


def paint_flush(point, lip):
    x, y, z = point
    face = max(0.55 * blob((abs(x), y, z), (0.055, 1.612, 0.088), 0.021), 0.45 * blob(point, (0, 1.602, 0.134), 0.013),
               0.25 * blob(point, (0, 1.560, 0.105), 0.014))
    limbs = max(0.35 * blob((abs(x), y, z), (0.112, 0.478, 0.072), 0.05),
                0.35 * blob((abs(x), y, z), (0.450, 0.790, 0.060), 0.045))
    return min(max(face, limbs, 0.95 * lip), 1.0)


def paint_roughness(point, lip):
    x, y, z = point
    oil = max(blob(point, (0, 1.70, 0.105), 0.035), blob(point, (0, 1.605, 0.134), 0.016))
    value = 0.55 - 0.13 * oil + 0.05 * (value_noise(point, 0.006) - 0.5)
    return mix(value, 0.36, lip)


def detail_height(point):
    """Relief in metres: shallow pores on the head and a raised rim around the nape mark."""
    if point[1] < 1.49:
        return 0.0
    pores = 0.00009 * smooth_step(1.49, 1.52, point[1]) * value_noise(point, 0.0055)
    return pores + 0.0006 * math.exp(-(((nape_radius(point) - 0.95) / 0.16) ** 2))


def corner_angle(points, triangle, corner):
    origin = points[triangle[corner]]
    first = normalize(subtract(points[triangle[(corner + 1) % 3]], origin))
    second = normalize(subtract(points[triangle[(corner + 2) % 3]], origin))
    return math.acos(max(-1.0, min(1.0, dot(first, second))))


def paint_skin(surface):
    points = surface.evaluate()
    triangles = surface.triangles
    normals = smooth_normals(points, triangles, surface_groups(surface))
    tangents = [(0.0, 0.0, 0.0)] * len(points)
    for triangle in triangles:
        a, b, c = (points[index] for index in triangle)
        uv = [surface.vertices[index][0] for index in triangle]
        du1, dv1 = uv[1][0] - uv[0][0], uv[1][1] - uv[0][1]
        du2, dv2 = uv[2][0] - uv[0][0], uv[2][1] - uv[0][1]
        determinant = du1 * dv2 - du2 * dv1
        if determinant == 0:
            continue
        tangent = scale(subtract(scale(subtract(b, a), dv2), scale(subtract(c, a), dv1)), 1 / determinant)
        for corner, index in enumerate(triangle):
            normal = normals[index]
            projected = normalize(subtract(tangent, scale(normal, dot(tangent, normal))))
            tangents[index] = add(tangents[index], scale(projected, corner_angle(points, triangle, corner)))
    tangents = [normalize(tangent) for tangent in tangents]

    size = SKIN_SIZE
    owner = [None] * (size * size)
    # Cover texel centres first, then grow every chart outwards so filtering and mips stay inside its colours.
    for index, triangle in enumerate(triangles):
        corners = [tuple(axis * size - 0.5 for axis in surface.vertices[vertex][0]) for vertex in triangle]
        low_x, high_x = (f(corner[0] for corner in corners) for f in (min, max))
        low_y, high_y = (f(corner[1] for corner in corners) for f in (min, max))
        for y in range(max(math.ceil(low_y), 0), min(math.floor(high_y), size - 1) + 1):
            for x in range(max(math.ceil(low_x), 0), min(math.floor(high_x), size - 1) + 1):
                weights = barycentric((x, y), *corners)
                if weights is not None and min(weights) >= -1e-6 and owner[y * size + x] is None:
                    owner[y * size + x] = (index, weights)
    frontier = [cell for cell, value in enumerate(owner) if value is not None]
    for _ in range(3 * GUTTER_TEXELS):
        grown = []
        for cell in frontier:
            x, y = cell % size, cell // size
            index = owner[cell][0]
            for near_x, near_y in ((x + 1, y), (x - 1, y), (x, y + 1), (x, y - 1)):
                near = near_y * size + near_x
                if 0 <= near_x < size and 0 <= near_y < size and owner[near] is None:
                    corners = [tuple(axis * size - 0.5 for axis in surface.vertices[v][0]) for v in triangles[index]]
                    # Extrapolate the triangle's plane: the texel then continues the surface past the seam.
                    owner[near] = (index, barycentric((near_x, near_y), *corners))
                    grown.append(near)
        frontier = grown

    maps = {name: bytearray(size * size) for name in ("skin-freckles", "skin-birthmarks", "skin-flush")}
    maps["skin-roughness"] = bytearray([round(0.55 * 255)]) * (size * size)
    normal_map = bytearray((128, 128, 255)) * (size * size)
    step = 0.0004
    for cell, value in enumerate(owner):
        if value is None:
            continue
        index, weights = value
        triangle = triangles[index]
        blend = lambda values: tuple(sum(w * values[v][axis] for w, v in zip(weights, triangle)) for axis in range(3))
        point = blend(points)
        lip = min(max(sum(w * surface.tags[v] for w, v in zip(weights, triangle)), 0.0), 1.0)
        lip = smooth_step(0.15, 0.75, lip)
        for name, painted in (("skin-freckles", paint_freckles(point)), ("skin-birthmarks", paint_birthmarks(point)),
                              ("skin-flush", paint_flush(point, lip)), ("skin-roughness", paint_roughness(point, lip))):
            maps[name][cell] = round(min(max(painted, 0.0), 1.0) * 255)
        if point[1] < 1.48:
            continue
        normal = normalize(blend(normals))
        tangent = blend(tangents)
        tangent = normalize(subtract(tangent, scale(normal, dot(tangent, normal))))
        # The atlas is unmirrored with V down, so normal x tangent points to -V, glTF's +Y.
        bitangent = cross(normal, tangent)
        slope = [
            (detail_height(add(point, scale(axis, step))) - detail_height(subtract(point, scale(axis, step)))) / (2 * step)
            for axis in (tangent, bitangent)]
        detail = normalize((-slope[0], -slope[1], 1.0))
        normal_map[cell * 3:cell * 3 + 3] = bytes(round((axis * 0.5 + 0.5) * 255) for axis in detail)
    maps["skin-normal"] = normal_map
    return maps


def paint_iris(base, amber, fleck):
    """A front-projected iris and sclera, encoded as sRGB. The fleck marks the texture's lower right."""
    size = EYE_SIZE
    image = bytearray()
    for row in range(size):
        y = 1 - 2 * (row + 0.5) / size
        for column in range(size):
            x = 2 * (column + 0.5) / size - 1
            radius = math.hypot(x, y)
            angle = math.atan2(y, x)
            strands = 7 * math.sin(43 * angle + 32 * radius) + 11 * math.cos(81 * angle + 49 * radius)
            glow = math.exp(-(((radius - 0.22) / 0.11) ** 2))
            pupil = min(max((radius - 0.155) / 0.021, 0.0), 1.0)
            limbus = min(max((radius - 0.43) / 0.09, 0.0), 1.0)
            sclera = (236 + 8 * radius, 229 - 19 * radius, 217 - 12 * radius)
            mark = math.exp(-(((x - 0.26) / 0.055) ** 2) - ((y + 0.20) / 0.055) ** 2) if fleck is not None else 0.0
            for channel in range(3):
                color = base[channel] + strands + glow * amber[channel]
                color = mix(12, color, pupil)
                color = mix(color, sclera[channel], limbus)
                if fleck is not None:
                    color = mix(color, fleck[channel], mark)
                image.append(round(min(max(color, 0.0), 255.0)))
    return image


def encode_map(texels, size):
    channels = len(texels) // (size * size)
    return f"P{6 if channels == 3 else 5}\n{size} {size}\n255\n".encode() + bytes(texels), channels


def sha(data):
    return hashlib.sha256(data).hexdigest()


def format_records(records):
    return ",\n".join("      " + json.dumps(record, separators=(",", ":")) for record in records)


def generate(output):
    family = json.loads((ROOT / "family.json").read_text())
    face = json.loads((ROOT / "face.json").read_text())
    mesh = json.loads((ROOT / "mesh.json").read_text())
    points = [tuple(point) for point in mesh["positions"]]
    triangles = mesh["triangles"]
    features = {name: tuple(face["features"][name]["position"]) for name in FEATURES}
    atlas = build_atlas(points, triangles)
    skin = build_skin(points, triangles, atlas, features)
    teeth, gums = build_dentition(points, features)

    parts = []
    for name, surface in (("skin", skin), ("teeth", teeth), ("gums", gums)):
        encoded = surface.encode()
        parts.append(f'  "{name}": {{\n    "vertices": [\n{format_records(encoded["vertices"])}\n    ],\n'
                     f'    "triangles": [\n{format_records(encoded["triangles"])}\n    ]\n  }}')
    layout = ("{\n  \"schema\": 1,\n" + ",\n".join(parts) + "\n}\n").encode()
    (output / "surface-mesh.json").write_bytes(layout)
    uv_digest = sha(b"".join(struct.pack("<dd", *uv) for uv, _, _ in skin.vertices))

    painted = {name: (texels, SKIN_SIZE, UV_REVISION, "linear") for name, texels in paint_skin(skin).items()}
    irises = {
        "iris-blue-marked": ((46, 101, 124), (23, 23, 0), (196, 112, 36)),
        "iris-hazel": ((92, 84, 48), (58, 26, -6), None),
        "iris-brown": ((74, 44, 26), (34, 16, 4), None),
    }
    for name, colors in irises.items():
        painted[name] = (paint_iris(*colors), EYE_SIZE, EYE_UV_REVISION, "srgb")
    (output / "maps").mkdir(exist_ok=True)
    catalog = {}
    for name in sorted(painted):
        texels, size, revision, encoding = painted[name]
        data, channels = encode_map(texels, size)
        file = f"maps/{name}.{'ppm' if channels == 3 else 'pgm'}"
        (output / file).write_bytes(data)
        catalog[name] = {"file": file, "uvRevision": revision, "encoding": encoding, "size": size,
                         "channels": channels, "sha256": sha(data)}

    def tone(color, distance_scale):
        return {"baseColor": color,
                "scatteringDistanceMetres": [round(value * distance_scale, 6) for value in (0.0015, 0.00094, 0.00057)]}

    tones = {
        "tone-1": tone([0.72, 0.51, 0.41], 1.0),
        "tone-2": tone([0.60, 0.38, 0.27], 0.95),
        "tone-3": tone([0.46, 0.27, 0.17], 0.85),
        "tone-4": tone([0.31, 0.165, 0.095], 0.75),
        "tone-5": tone([0.17, 0.085, 0.048], 0.65),
        "tone-6": tone([0.085, 0.045, 0.029], 0.55),
    }
    details = {
        "flush": {"map": "skin-flush", "tint": [0.92, 0.52, 0.50], "maximum": 1},
        "freckles": {"map": "skin-freckles", "tint": [0.62, 0.42, 0.30], "maximum": 1},
        "birthmarks": {"map": "skin-birthmarks", "tint": [0.46, 0.27, 0.21], "maximum": 1},
    }
    iris_choices = {"blue-marked": {"map": "iris-blue-marked"}, "hazel": {"map": "iris-hazel"},
                    "brown": {"map": "iris-brown"}}
    teeth_choices = {"natural": {"baseColor": [0.78, 0.71, 0.58], "roughness": 0.28},
                     "bright": {"baseColor": [0.86, 0.83, 0.76], "roughness": 0.24}}
    gum_choices = {"rose": {"baseColor": [0.52, 0.16, 0.14], "roughness": 0.38},
                   "brown": {"baseColor": [0.24, 0.10, 0.085], "roughness": 0.4}}
    manifest = [
        ("schema", 1),
        ("surface", "ludus/neutral-adult/surface"),
        ("revision", 1),
        ("family", family["family"]),
        ("familyRevision", family["revision"]),
        ("face", face["face"]),
        ("faceRevision", face["revision"]),
        ("trianglesSha256", family["trianglesSha256"]),
        ("meshSha256", sha(layout)),
        ("uvRevision", UV_REVISION),
        ("uvSha256", uv_digest),
        ("attribution", "Original Ludus mannequin surfaces and maps, Copyright (c) 2026 Alegruz"),
        ("license", "MIT (retain copyright and permission notice from LICENSE)"),
        ("maps", catalog),
        ("skin", {"roughnessMap": "skin-roughness", "normalMap": "skin-normal"}),
        ("toneOrder", list(tones)),
        ("tones", tones),
        ("detailOrder", list(details)),
        ("details", details),
        ("eye", {"uvRevision": EYE_UV_REVISION, "roughness": 0.36, "corneaIndex": 1.376, "irisRadius": 0.43,
                 "limbusRadius": 0.52, "irisDepth": 0.24, "wetness": 0.65}),
        ("irisOrder", list(iris_choices)),
        ("irises", iris_choices),
        ("teethOrder", list(teeth_choices)),
        ("teeth", teeth_choices),
        ("gumOrder", list(gum_choices)),
        ("gums", gum_choices),
        ("tolerances", TOLERANCES),
    ]
    lines = []
    for key, value in manifest:
        if isinstance(value, dict) and all(isinstance(entry, dict) for entry in value.values()):
            records = ",\n".join(f'    "{name}": {json.dumps(record)}' for name, record in value.items())
            lines.append(f'  "{key}": {{\n{records}\n  }}')
        else:
            lines.append(f'  "{key}": {json.dumps(value)}')
    (output / "surface.json").write_text("{\n" + ",\n".join(lines) + "\n}\n", encoding="utf-8")


TOLERANCES = {
    "minimumMetresPerUv": 0.15,
    "maximumMetresPerUv": 7,
    "maximumColorSeam": 0.01,
    "maximumRoughnessSeam": 0.03,
    "maximumNormalSeamDegrees": 2,
    "minimumNormalAlignment": 0,
}


def check(directory):
    generate(directory)
    failures = []
    for path in sorted(path for path in directory.rglob("*") if path.is_file()):
        name = path.relative_to(directory)
        committed = ROOT / name
        if not committed.is_file():
            failures.append(f"{name} is missing")
            continue
        fresh, stored = path.read_bytes(), committed.read_bytes()
        if name.parts[0] == "maps":
            is_equal = len(fresh) == len(stored) and all(abs(a - b) <= 1 for a, b in zip(fresh, stored))
        elif name.name == "surface.json":
            # Map digests cover the committed maps; the cook checks them against the files.
            strip = lambda text: {**json.loads(text), "maps": None}
            is_equal = strip(fresh) == strip(stored)
        else:
            is_equal = fresh == stored
        if not is_equal:
            failures.append(f"{name} is stale")
    return failures


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="compare with the committed files instead of writing")
    if parser.parse_args().check:
        with tempfile.TemporaryDirectory() as directory:
            problems = check(Path(directory))
        for problem in problems:
            print(f"{problem}; build the ludus_generate_human_surfaces target, then review the maps", file=sys.stderr)
        sys.exit(1 if problems else 0)
    generate(ROOT)
