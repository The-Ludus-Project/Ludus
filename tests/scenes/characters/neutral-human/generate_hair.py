"""Regenerate the neutral human's H4 hair library: card parts, strand maps and the hair manifest.

The script reads the H0 family, the H2 face and the H3 render surface and writes hair/, maps/hair-*.pgm and hair.json.
It uses only the Python standard library. `--check` compares a fresh run with the committed files; coordinates may
differ by two micrometres and map texels by one code value, because libm may round differently on another platform.

Layout contract: docs/architecture/human-character-generation.md#h4-hair-and-facial-parts. Every card and map here is an
original Ludus work under the repository MIT license.
"""

import argparse
import hashlib
import json
import math
from pathlib import Path
import sys
import tempfile

from generate_surfaces import (FEATURES, add, cross, distance, dot, encode_map, hash_unit, mix, normalize, scale, sha,
                               smooth_step, subtract)

ROOT = Path(__file__).resolve().parent
MAP_SIZE = 256
UV_REVISION = "strand-strips-v1"
DECIMALS = 6
# Rays from here meet the head exactly once above the jaw.
HEAD_CENTER = (0.0, 1.655, 0.0)
# Strips of the strand maps, as [first U, last U]. Cards never sample across a strip border.
STRIPS = {"dense": (0.0, 0.375), "loose": (0.375, 0.6875), "fine": (0.6875, 0.875), "lash": (0.875, 1.0)}
STRIP_INSET = 1.5 / MAP_SIZE
SURFACE_FRAME = 0
LID_FRAMES = {"left": 1, "right": 2}


class Head:
    """The neutral render skin with ray queries and the frames card roots are stored in."""

    def __init__(self):
        mesh = json.loads((ROOT / "mesh.json").read_text())
        face = json.loads((ROOT / "face.json").read_text())
        layout = json.loads((ROOT / "surface-mesh.json").read_text())["skin"]
        anchors = [tuple(point) for point in mesh["positions"]]
        self.features = {name: tuple(face["features"][name]["position"]) for name in FEATURES}
        self.family_count = len(anchors)
        anchors += [self.features[name] for name in FEATURES]
        self.points = []
        self.weights = []
        for record in layout["vertices"]:
            point = tuple(record[2:5])
            weights = list(zip(record[5::2], record[6::2]))
            for index, weight in weights:
                point = add(point, scale(anchors[index], weight))
            self.points.append(point)
            self.weights.append(weights)
        self.triangles = layout["triangles"]
        # The head down to the top of the neck, without the lid and lip margins inside the openings.
        self.faces = []
        normals = {}
        for face_index, triangle in enumerate(self.triangles):
            a, b, c = (self.points[index] for index in triangle)
            normal = cross(subtract(b, a), subtract(c, a))
            for index in triangle:
                key = tuple(round(axis, 6) for axis in self.points[index])
                normals[key] = add(normals.get(key, (0, 0, 0)), normal)
            is_margin = any(index >= self.family_count for vertex in triangle for index, _ in self.weights[vertex])
            if min(a[1], b[1], c[1]) > 1.53 and not is_margin:
                center = scale(add(add(a, b), c), 1 / 3)
                direction = subtract(center, HEAD_CENTER)
                reach = max(distance(center, corner) for corner in (a, b, c))
                length = math.sqrt(dot(direction, direction))
                self.faces.append((face_index, scale(direction, 1 / length), math.cos(min(math.asin(
                    min(reach / length, 1.0)) + 0.02, math.pi)), a, subtract(b, a), subtract(c, a)))
        self.bins = {}
        self.slabs = {}
        self.normals = [normalize(normals[tuple(round(axis, 6) for axis in point)]) for point in self.points]

    def cast(self, origin, direction, faces=None):
        """The farthest crossing of the skin along a ray: (distance, triangle, weights), or None."""
        best = None
        for face_index, _, _, a, first, second in self.near(direction) if faces is None else faces:
            p = cross(direction, second)
            determinant = dot(first, p)
            if abs(determinant) < 1e-14:
                continue
            offset = subtract(origin, a)
            u = dot(offset, p) / determinant
            q = cross(offset, first)
            v = dot(direction, q) / determinant
            if u < -1e-9 or v < -1e-9 or u + v > 1 + 1e-9:
                continue
            t = dot(second, q) / determinant
            if t > 0 and (best is None or t > best[0]):
                u, v = max(u, 0.0), max(v, 0.0)
                best = (t, face_index, (1 - u - v, u, v))
        return best

    def near(self, direction):
        """The faces a ray from the head centre can meet, looked up in a grid of directions."""
        key = tuple(math.floor(axis * 12) for axis in direction)
        if key not in self.bins:
            middle = tuple((cell + 0.5) / 12 for cell in key)
            slack = math.sqrt(3) / 24
            self.bins[key] = [face for face in self.faces if dot(middle, face[1]) >= face[2] - slack]
        return self.bins[key]

    def slab(self, y):
        """The faces that reach height `y`."""
        if y not in self.slabs:
            self.slabs[y] = [
                face for face in self.faces
                if min(0, face[4][1], face[5][1]) - 1e-9 <= y - face[3][1] <= max(0, face[4][1], face[5][1]) + 1e-9]
        return self.slabs[y]

    def scalp(self, azimuth, elevation):
        """The skin point in a direction from the head centre; azimuth 0 looks along +Z and 90 toward +X."""
        a, e = math.radians(azimuth), math.radians(elevation)
        return self.toward((math.sin(a) * math.cos(e), math.sin(e), math.cos(a) * math.cos(e)))

    def toward(self, direction):
        hit = self.cast(HEAD_CENTER, normalize(direction))
        if hit is None:
            raise ValueError(f"no skin toward {direction}")
        return Site(self, hit[1], hit[2])

    def front(self, x, y):
        """The foremost skin point at (x, y)."""
        hit = self.cast((x, y, -0.02), (0.0, 0.0, 1.0), self.slab(y))
        if hit is None:
            raise ValueError(f"no front skin at {x}, {y}")
        return Site(self, hit[1], hit[2])

    def push_out(self, point, clearance, is_held=False):
        """Move a point away from the head centre until it clears the skin along its ray; a held point also comes back
        down to that clearance."""
        direction = subtract(point, HEAD_CENTER)
        length = math.sqrt(dot(direction, direction))
        direction = scale(direction, 1 / length)
        hit = self.cast(HEAD_CENTER, direction)
        if hit is None:
            return point
        triangle = self.triangles[hit[1]]
        a, b, c = (self.points[index] for index in triangle)
        normal = normalize(cross(subtract(b, a), subtract(c, a)))
        # The ray meets a slanted triangle at an angle, so the clearance along it grows by the inverse cosine.
        needed = hit[0] + clearance / max(dot(normal, direction), 0.35)
        return point if length >= needed and not is_held else add(HEAD_CENTER, scale(direction, needed))


class Site:
    """A point on the skin: a triangle with barycentric weights."""

    def __init__(self, head, triangle, weights):
        self.triangle = triangle
        # Keep the root strictly inside, so no weight vanishes and rounding cannot leave the triangle.
        weights = [0.02 + 0.94 * weight for weight in weights]
        second, third = round(weights[1], DECIMALS), round(weights[2], DECIMALS)
        self.weights = (round(1 - second - third, DECIMALS), second, third)
        corners = head.triangles[triangle]
        self.point = (0.0, 0.0, 0.0)
        self.normal = (0.0, 0.0, 0.0)
        for index, weight in zip(corners, self.weights):
            self.point = add(self.point, scale(head.points[index], weight))
            self.normal = add(self.normal, scale(head.normals[index], weight))
        self.normal = normalize(self.normal)
        a, b, c = (head.points[index] for index in corners)
        self.axes = make_axes(subtract(b, a), subtract(c, a))


def make_axes(first, second):
    x = normalize(first)
    z = normalize(cross(first, second))
    return x, cross(z, x), z


def lid_axes(features, side):
    """X runs from the globe to the upper lid, so the frame turns with a blink; Z follows the lid sideways."""
    globe = features[f"{side}-globe"]
    return make_axes(subtract(features[f"{side}-upper-lid"], globe), subtract(features[f"{side}-outer-canthus"], globe))


class Part:
    """Cards of one hair part, encoded in their root frames."""

    def __init__(self, name):
        self.name = name
        self.cards = []

    def add_card(self, site, centers, widths, strip, axes=None, frame=SURFACE_FRAME):
        """`widths` are half-width vectors; row 0 is the root and U grows along the width."""
        axes = site.axes if axes is None else axes
        first, last = STRIPS[strip]
        record = [site.triangle, *site.weights, frame, round(first + STRIP_INSET, 7), round(last - STRIP_INSET, 7)]
        rows = []
        for center, width in zip(centers, widths):
            offset = subtract(center, site.point)
            rows.append([round(dot(vector, axis), DECIMALS) + 0.0 for vector in (offset, width) for axis in axes])
        self.cards.append([record, *rows])

    def encode(self):
        records = ",\n".join(
            "    " + json.dumps([[int(v) if v == int(v) else v for v in row] for row in card], separators=(",", ":"))
            for card in self.cards)
        return (f'{{\n  "schema": 1,\n  "part": "{self.name}",\n  "cards": [\n{records}\n  ]\n}}\n').encode()


def card_widths(centers, normals, half_width, root_scale, tip_scale):
    """Half-width vectors across the strand and in the local surface, tapered toward the root and the tip."""
    widths = []
    last = len(centers) - 1
    for row, (center, normal) in enumerate(zip(centers, normals)):
        before, after = centers[max(row - 1, 0)], centers[min(row + 1, last)]
        # Outward normal = tip-to-root x width, so the card's front faces away from the head.
        side = normalize(cross(subtract(after, before), normal))
        t = row / last
        taper = mix(root_scale, 1.0, smooth_step(0.0, 0.3, t)) * mix(1.0, tip_scale, smooth_step(0.55, 1.0, t))
        widths.append(scale(side, half_width * taper))
    return widths


def jitter(*cell):
    return 2 * hash_unit(*cell) - 1


def comb(head, site, start, length, rows, clearance, pull, steer=None, facet=0.5,
         is_held=False):
    """Grow a strand centre line: it leaves along `start`, bends toward gravity and stays outside the skin,
    or at exactly the clearance when held."""
    steps = 3 * rows
    step = length / steps
    point = subtract(site.point, scale(site.normal, 0.0006))
    direction = normalize(start)
    centers = [point]
    # The smoothed normal overlaps neighbouring cards like shingles but sinks one side of a wide root row, so the row
    # turns back into its own facet by the share `facet`.
    normals = [normalize(add(scale(site.normal, 1 - facet), scale(site.axes[2], facet)))]
    for index in range(1, steps + 1):
        t = index / steps
        bend = add(scale(direction, 1 - pull), (0.0, -pull, 0.0))
        if steer is not None:
            bend = add(bend, steer(point, t))
        direction = normalize(bend)
        moved = head.push_out(add(point, scale(direction, step)), clearance(t), is_held)
        direction = normalize(subtract(moved, point))
        point = moved
        if index % 3 == 0:
            centers.append(point)
            normals.append(outward(point))
    return centers, normals


def outward(point):
    """Card normals follow the head above the ears and turn horizontal along the neck."""
    direction = subtract(point, HEAD_CENTER)
    return normalize((direction[0], max(direction[1], 0.0), direction[2]))


def hairline(azimuth):
    """Lowest scalp elevation that grows hair, in degrees, for an azimuth from the face to the nape."""
    a = abs(azimuth)
    knots = ((0, 37), (28, 36), (42, 32), (58, 20), (75, 7), (95, -4), (120, -16), (150, -27), (180, -30))
    for (low, first), (high, second) in zip(knots, knots[1:]):
        if a <= high:
            return mix(first, second, (a - low) / (high - low))
    return knots[-1][1]


def thin_out(candidates, spacing, fixed=()):
    """Add to `fixed` the first of any sites closer than `spacing` metres, so cards cover curved skin evenly."""
    kept = list(fixed)
    limit = spacing * spacing
    for site in candidates:
        x, y, z = site.point
        if all((x - other.point[0]) ** 2 + (y - other.point[1]) ** 2 + (z - other.point[2]) ** 2 >= limit
               for other in kept):
            kept.append(site)
    return kept


def scatter_scalp(head, spacing, seed, lowest):
    """Evenly spaced scalp roots above a hairline, chosen from a finer hashed set of directions."""
    step = math.degrees(spacing / 0.1) / 3
    candidates = []
    for ring in range(int(125 / step)):
        elevation = 89.0 - ring * step
        count = max(int(360 * math.cos(math.radians(elevation)) / step), 5)
        for column in range(count):
            azimuth = (360 * (column + 0.5 * (ring % 2)) / count + 180) % 360 - 180
            if elevation >= lowest(azimuth):
                candidates.append((hash_unit(seed, ring, column), azimuth, elevation))
    sites = []
    for _, azimuth, elevation in sorted(candidates):
        site = head.scalp(azimuth, elevation)
        site.azimuth, site.elevation = azimuth, elevation
        sites.append(site)
    return thin_out(sites, spacing)


WHORL_DEPTHS = (-0.030, 0.004)


def build_cropped(head):
    """A short crop combed away from the crown and forward over the forehead. It leaves the temple corners bare."""
    part = Part("cropped")

    def lowest(azimuth):
        return hairline(azimuth) + 5 * math.exp(-(((abs(azimuth) - 46) / 16) ** 2))

    for layer, (spacing, strip, lift) in enumerate(((0.0108, "dense", 0.0035), (0.0125, "dense", 0.0065))):
        for index, site in enumerate(scatter_scalp(head, spacing, 11 + layer, lowest)):
            azimuth, elevation = site.azimuth, site.elevation
            if site.triangle not in part_faces(head, ("front", "crown", "sides", "back")):
                continue
            a = math.radians(azimuth)
            # Hair falls away from a whorl behind the crown. The upper layer's cards cross the lower layer's whorl.
            away = subtract(site.point, (0.0, site.point[1], WHORL_DEPTHS[layer]))
            flow = normalize((away[0], 0.0, away[2] - 0.004))
            tangent = normalize(subtract(flow, scale(site.normal, dot(flow, site.normal))))
            if site.normal[1] < 0.75:
                down = normalize(subtract((0, -1, 0), scale(site.normal, dot((0, -1, 0), site.normal))))
                tangent = normalize(add(scale(tangent, 0.35), down))
            turn = 0.22 * jitter(21 + layer, index)
            tangent = normalize(add(tangent, scale(cross(site.normal, tangent), turn)))
            length = (0.030 if elevation > 25 else 0.024) * (1 + 0.15 * jitter(31 + layer, index))
            edge = smooth_step(0, 10, elevation - lowest(azimuth))
            reach = lift * mix(0.6, 1.0, edge)

            def clearance(t):
                # Strands lie on each other, so tips cover the bodies of the cards below without flaring.
                return 0.0005 + reach * min(2.5 * t, 1.0) * (1 + 0.25 * t)

            centers, normals = comb(head, site, add(tangent, scale(site.normal, 0.25)), length, 4, clearance,
                                    0.05 if math.cos(a) < 0.3 else 0.02, is_held=True)
            part.add_card(site, centers, card_widths(centers, normals, spacing * 0.95, 0.95, 0.85), strip)
    return part


def part_line(head, spacing, lowest):
    """Roots on both sides of a centre parting, from the front hairline over the crown."""
    for side in (1, -1):
        for step in range(int(0.150 / spacing)):
            z = 0.070 - spacing * (step + 0.5)
            direction = normalize(subtract((side * 0.0016, 1.752, z), HEAD_CENTER))
            site = head.toward(direction)
            if math.degrees(math.asin(direction[1])) >= lowest(math.degrees(math.atan2(direction[0], direction[2]))):
                yield site


def build_bob(head):
    """A centre-parted bob that covers the temples and ears and ends between jaw and shoulder."""
    part = Part("bob")
    ends = 1.548
    for layer, (spacing, strip, lift) in enumerate(((0.0135, "dense", 0.0045), (0.0170, "dense", 0.0070),
                                                    (0.0230, "loose", 0.0095))):
        parting = list(part_line(head, spacing * 0.8, hairline))
        others = [site for site in scatter_scalp(head, spacing, 41 + layer, hairline)
                  if layer < 2 or site.elevation > 20]
        for index, site in enumerate(thin_out(others, spacing * 0.79, parting)):
            side = 1.0 if site.point[0] >= 0 else -1.0
            # Hair leaves the parting sideways; behind the crown it falls straight and the front sweeps back.
            is_back = smooth_step(-0.045, -0.075, site.point[2])
            is_top = smooth_step(0.65, 0.95, site.normal[1])
            sweep = (side * mix(1.0, 0.05, is_back), -0.6 * (1 - is_top), mix(-0.22, -0.5, is_back))
            tangent = normalize(subtract(sweep, scale(site.normal, dot(sweep, site.normal))))

            def steer(point, t):
                # Keep the curtain off the cheek until it is behind the outer canthus.
                front = smooth_step(0.030, 0.062, point[2]) * smooth_step(1.735, 1.700, point[1])
                return (0.10 * side * front, 0.0, -0.42 * front)

            drop = max(site.point[1] - ends, 0.02)
            arc = 0.040 * is_top
            length = (drop + arc) * (1 + 0.04 * jitter(61 + layer, index))
            rows = 4 if length < 0.06 else 6 if length < 0.13 else 8
            centers, normals = comb(head, site, add(tangent, scale(site.normal, 0.15)), length, rows,
                                    lambda t: 0.0006 + (lift + 0.0050 * smooth_step(0.35, 0.8, t)) * min(4 * t, 1.0),
                                    0.30, steer)
            part.add_card(site, centers, card_widths(centers, normals, spacing * 0.86, 0.9, 0.75), strip)
    return part


def build_brows(head, name, thickness, rise):
    """Three overlapping rows of short cards along each brow, swept outward."""
    part = Part(name)
    for side in (1, -1):
        for row in range(3):
            count = 13
            for column in range(count):
                s = (column + 0.5 * (row % 2)) / count
                x = mix(0.0135, 0.0495, s)
                arch = rise * math.sin(math.pi * min(s / 0.68, 1.0) / 2) - 0.0045 * smooth_step(0.62, 1.0, s)
                band = thickness * mix(1.0, 0.35, smooth_step(0.55, 1.0, s))
                y = 1.6690 + arch + (row - 1) * band * 0.5
                site = head.front(side * x, y)
                upward = mix(1.1, -0.25, smooth_step(0.0, 0.45, s)) + 0.25 * jitter(71, row, column)
                flow = (side * 1.0, upward - 0.25 * (row - 1), 0.0)
                tangent = normalize(subtract(flow, scale(site.normal, dot(flow, site.normal))))
                length = 0.0082 * (1 + 0.15 * jitter(73, row, column))
                centers = [add(site.point, add(scale(tangent, length * t), scale(site.normal, height)))
                           for t, height in ((0.0, -0.0003), (0.5, 0.0009), (1.0, 0.0010))]
                centers = [centers[0]] + [lift_front(head, center, 0.0007) for center in centers[1:]]
                part.add_card(site, centers, card_widths(centers, [site.normal] * 3, band * 0.42, 0.9, 0.6), "fine")
    return part


def lift_front(head, point, clearance):
    """Keep a point in front of the face."""
    site = head.front(point[0], point[1])
    gap = dot(subtract(point, site.point), site.normal)
    return point if gap >= clearance else add(point, scale(site.normal, clearance - gap))


# Innermost lash root, in half widths of the eye from its centre; the corner beside the nose stays bare.
INNER_LASH = -0.7


def build_lashes(head, name, length, curl):
    """One fan of cards per upper lid, stored in the lid frame so it follows a blink."""
    part = Part(name)
    for side in ("left", "right"):
        lid = head.family_count + FEATURES.index(f"{side}-upper-lid")
        globe = head.family_count + FEATURES.index(f"{side}-globe")
        margin = {index for index, weights in enumerate(head.weights)
                  if any(anchor == lid for anchor, _ in weights) and all(anchor != globe for anchor, _ in weights)}
        axes = lid_axes(head.features, side)
        # Triangles between the skin opening and the margin ring have two corners on the margin's edge.
        edges = []
        for face, triangle in enumerate(head.triangles):
            on_edge = [corner for corner in range(3) if triangle[corner] in margin]
            others = [index for index in triangle if index not in margin]
            if len(on_edge) == 2 and all(anchor < head.family_count for index in others
                                         for anchor, _ in head.weights[index]):
                edges.append((face, on_edge))
        center = head.features[f"{side}-globe"]
        edges.sort(key=lambda entry: sum(head.points[head.triangles[entry[0]][corner]][0] for corner in entry[1]))
        outer = 1 if side == "left" else -1
        for column, (face, on_edge) in enumerate(edges):
            for part_index, share in enumerate((0.25, 0.75)):
                weights = [0.0, 0.0, 0.0]
                weights[on_edge[0]], weights[on_edge[1]] = 1 - share, share
                site = Site(head, face, weights)
                aim = subtract(site.point, center)
                sideways = aim[0] / 0.0115
                is_inner = sideways * outer < 0
                if sideways * outer < INNER_LASH:
                    continue
                # Lashes shorten toward both corners and barely turn toward the bridge of the nose.
                reach = length * (1 + 0.12 * jitter(81, column, part_index)) * (
                    1 - (0.45 if is_inner else 0.25) * sideways ** 2)
                forward = normalize(((0.2 if is_inner else 0.62) * sideways, 0.10, 1.0))
                up = (0.0, 1.0, 0.0)
                centers = [add(site.point, add(scale(forward, reach * t), scale(up, reach * curl * t * t)))
                           for t in (0.0, 0.35, 0.7, 1.0)]
                normals = [normalize(cross(cross(forward, up), subtract(b, a)))
                           for a, b in zip(centers, centers[1:])]
                normals = [scale(normal, -1) if normal[1] < 0 else normal for normal in normals + normals[-1:]]
                part.add_card(site, centers, card_widths(centers, normals, 0.0021, 0.55, 1.0), "lash", axes,
                              LID_FRAMES[side])
    return part


def is_beard(x, y, z, is_full):
    """The beard's area on the neutral face, in family metres."""
    a = abs(x)
    if z < (0.004 if is_full else 0.038):
        return False
    mouth = math.hypot(x / 0.0325, (y - 1.580) / 0.0135)
    if mouth < 1:
        return False
    if y < 1.549:
        return False
    if is_full and z < 0.045:
        # Sideburns climb in front of the ears and meet the scalp hairline.
        return a > 0.05 and y < 1.668
    top = mix(1.590, 1.612, smooth_step(0.045, 0.075, a))
    if a < 0.034:
        # The moustache stops below the nose.
        top = 1.6005 - 0.10 * max(a - 0.018, 0)
    return y < top


def build_beard(head, name, is_full, length, spacing):
    part = Part(name)
    allowed = part_faces(head, ("lip", "cheeks", "jaw", "sideburns", "sides") if is_full else ("lip", "cheeks", "jaw"))
    layers = ((spacing, "dense", 0.0010), (spacing * 1.15, "dense", 0.0022))
    for layer, (step, strip, lift) in enumerate(layers):
        candidates = []
        fine = step / 3
        columns = int(math.radians(236) * 0.085 / fine)
        for row in range(int((1.675 - 1.545) / fine)):
            for column in range(columns):
                angle = math.radians(-118 + 236 * (column + 0.5 * (row % 2)) / columns)
                candidates.append((hash_unit(91 + layer, row, column), 1.546 + fine * (row + 0.5), angle))
        sites = []
        for _, y, angle in sorted(candidates):
            hit = head.cast((0.0, y, 0.0), (math.sin(angle), 0.0, math.cos(angle)), head.slab(y))
            if hit is not None:
                site = Site(head, hit[1], hit[2])
                if site.triangle in allowed and is_beard(*site.point, is_full):
                    sites.append(site)
        for index, site in enumerate(thin_out(sites, step)):
            side = 1.0 if site.point[0] >= 0 else -1.0
            is_moustache = site.point[1] > 1.594 and abs(site.point[0]) < 0.034
            flow = (side * (1.0 if is_moustache else 0.12), -0.5 if is_moustache else -1.0, 0.12)
            tangent = normalize(subtract(flow, scale(site.normal, dot(flow, site.normal))))
            tangent = normalize(add(tangent, scale(cross(site.normal, tangent),
                                                  0.2 * jitter(95 + layer, index))))
            reach = length * (0.62 if is_moustache else 1.0) * (1 + 0.15 * jitter(97 + layer, index))
            centers, normals = comb(head, site, add(tangent, scale(site.normal, 0.3)), reach, 3,
                                    lambda t: 0.0006 + lift * min(2.5 * t, 1.0), 0.04, facet=1.0)
            normals = normals[:1] + [normalize(add(site.normal, scale(normal, 0.4))) for normal in normals[1:]]
            part.add_card(site, centers, card_widths(centers, normals, step * 0.92, 0.95, 0.8), strip)
    return part


REGION_ORDER = ("crown", "front", "temples", "sides", "back", "brows", "upper-lids", "lip", "cheeks", "jaw",
                "sideburns")


def build_regions(head):
    """Name every skin triangle hair may root in after the part of the head its centre lies on."""
    regions = {name: [] for name in REGION_ORDER}
    for face, triangle in enumerate(head.triangles):
        x, y, z = scale(add(add(*(head.points[index] for index in triangle[:2])), head.points[triangle[2]]), 1 / 3)
        if y < 1.545:
            continue
        anchors = {index for vertex in triangle for index, _ in head.weights[vertex]}
        lids = {head.family_count + FEATURES.index(f"{side}-upper-lid") for side in LID_FRAMES}
        azimuth = abs(math.degrees(math.atan2(x, z)))
        if anchors & lids:
            regions["upper-lids"].append(face)
        elif max(anchors) >= head.family_count:
            continue
        elif y >= 1.735:
            regions["crown"].append(face)
        elif y >= 1.69:
            # The temples are the lower corner triangles; the upper ones still belong to the forelock.
            regions["front" if azimuth < 30 or (azimuth < 60 and y > 1.712) else "temples" if azimuth < 60 else
                    "sides" if azimuth < 120 else "back"].append(face)
        elif azimuth >= 120:
            regions["back"].append(face)
        elif y >= 1.65:
            regions["brows" if azimuth < 60 else "sideburns" if azimuth < 90 else "sides"].append(face)
        elif y >= 1.6:
            regions["cheeks" if azimuth < 60 else "sideburns" if azimuth < 90 else "sides"].append(face)
        else:
            regions["lip" if azimuth < 30 and y > 1.575 else "jaw"].append(face)
    return regions


_REGIONS = {}


def part_faces(head, names):
    if not _REGIONS:
        _REGIONS.update(build_regions(head))
    return {face for name in names for face in _REGIONS[name]}


def paint_strands():
    """Coverage and shade of every strip. V runs from root to tip; strands thin out and end at different lengths."""
    size = MAP_SIZE
    coverage = [0.0] * (size * size)
    shade = [0.72] * (size * size)
    # strip: strands, half width in texels, shortest strand, sway in texels, how soon the strand tapers
    looks = {"dense": (46, 2.05, 0.74, 1.6, 0.80), "loose": (22, 1.55, 0.62, 2.6, 0.70),
             "fine": (11, 1.45, 0.60, 1.8, 0.55), "lash": (5, 1.75, 0.80, 0.9, 0.25)}
    for number, (name, (first, last)) in enumerate(STRIPS.items()):
        strands, half_width, shortest, sway, taper = looks[name]
        low, high = first * size, last * size
        for strand in range(strands):
            draw = lambda field: hash_unit(number, strand, field)
            base = low + 3 + (high - low - 6) * (strand + 0.2 + 0.6 * draw(1)) / strands
            end = mix(shortest, 0.985, draw(2))
            tone = mix(0.56, 1.0, draw(3))
            phase, turns = math.tau * draw(4), mix(0.6, 1.5, draw(5))
            for row in range(size):
                v = (row + 0.5) / size
                if v > end:
                    break
                center = base + sway * math.sin(phase + math.tau * turns * v) * v
                width = half_width * mix(1.0, 0.2, smooth_step(taper * end, end, v))
                for column in range(max(int(center - width - 2), int(low) + 1),
                                    min(int(center + width + 2), int(high) - 2) + 1):
                    value = min(max(width + 0.5 - abs(column + 0.5 - center), 0.0), 1.0)
                    cell = row * size + column
                    if value > 0 and value >= coverage[cell]:
                        coverage[cell] = value
                        rounding = 1 - 0.28 * min(abs(column + 0.5 - center) / max(width, 0.5), 1.0) ** 2
                        # Roots sit in the shadow of the hair above them.
                        shade[cell] = tone * rounding * mix(0.62, 1.0, smooth_step(0.0, 0.35, v))
    return ([round(min(max(value, 0.0), 1.0) * 255) for value in coverage],
            [round(min(max(value, 0.0), 1.0) * 255) for value in shade])


def generate(output):
    family = json.loads((ROOT / "family.json").read_text())
    face = json.loads((ROOT / "face.json").read_text())
    surface = json.loads((ROOT / "surface.json").read_text())
    head = Head()
    part_faces(head, ())
    parts = [
        ("cropped", "scalp", 1, ("front", "crown", "sides", "back"), build_cropped(head), []),
        ("bob", "scalp", 1, ("front", "temples", "crown", "sides", "back", "brows", "sideburns"), build_bob(head),
         ["full-beard"]),
        ("natural-brows", "brows", 1, ("brows",), build_brows(head, "natural-brows", 0.0068, 0.0050), []),
        ("fine-brows", "brows", 1, ("brows",), build_brows(head, "fine-brows", 0.0042, 0.0062), []),
        ("short-lashes", "lashes", 1, ("upper-lids",), build_lashes(head, "short-lashes", 0.0062, 0.35), []),
        ("long-lashes", "lashes", 1, ("upper-lids",), build_lashes(head, "long-lashes", 0.0088, 0.55), []),
        ("short-beard", "facial-hair", 1, ("lip", "cheeks", "jaw"),
         build_beard(head, "short-beard", False, 0.0100, 0.0074), []),
        ("full-beard", "facial-hair", 1, ("lip", "cheeks", "jaw", "sideburns", "sides"),
         build_beard(head, "full-beard", True, 0.0135, 0.0080), ["bob"]),
    ]
    (output / "hair").mkdir(exist_ok=True)
    catalog = {}
    for name, region, revision, coverage, part, conflicts in parts:
        allowed = part_faces(head, coverage)
        strays = {card[0][0] for card in part.cards if card[0][0] not in allowed}
        if strays:
            names = [region_name for region_name, faces in _REGIONS.items() if strays & set(faces)]
            raise ValueError(f"{name} roots outside its coverage: {sorted(strays)} in {names}")
        data = part.encode()
        file = f"hair/{name}.json"
        (output / file).write_bytes(data)
        catalog[name] = {"file": file, "region": region, "revision": revision, "coverage": list(coverage),
                         "conflicts": conflicts, "sha256": sha(data)}
        print(name, len(part.cards), "cards", len(data), "bytes")

    (output / "maps").mkdir(exist_ok=True)
    maps = {}
    for name, texels, encoding in zip(("hair-coverage", "hair-shade"), paint_strands(), ("linear", "srgb")):
        data, channels = encode_map(texels, MAP_SIZE)
        file = f"maps/{name}.pgm"
        (output / file).write_bytes(data)
        maps[name] = {"file": file, "uvRevision": UV_REVISION, "encoding": encoding, "size": MAP_SIZE,
                      "channels": channels, "sha256": sha(data)}
    manifest = make_manifest(family, face, surface, catalog, maps)
    lines = []
    for key, value in manifest:
        if isinstance(value, dict) and all(isinstance(entry, (dict, list)) for entry in value.values()):
            records = ",\n".join(f'    "{name}": {json.dumps(record)}' for name, record in value.items())
            lines.append(f'  "{key}": {{\n{records}\n  }}')
        else:
            lines.append(f'  "{key}": {json.dumps(value)}')
    (output / "hair.json").write_text("{\n" + ",\n".join(lines) + "\n}\n", encoding="utf-8")


def make_manifest(family, face, surface, catalog, maps):
    regions = {name: _REGIONS[name] for name in REGION_ORDER}
    dyes = {
        "black": {"baseColor": [0.018, 0.014, 0.012], "roughness": 0.34},
        "brown": {"baseColor": [0.105, 0.052, 0.028], "roughness": 0.38},
        "auburn": {"baseColor": [0.26, 0.075, 0.028], "roughness": 0.38},
        "blonde": {"baseColor": [0.52, 0.34, 0.15], "roughness": 0.42},
        "grey": {"baseColor": [0.38, 0.37, 0.355], "roughness": 0.46},
    }
    return [
        ("schema", 1),
        ("hair", "ludus/neutral-adult/hair"),
        ("revision", 1),
        ("family", family["family"]),
        ("familyRevision", family["revision"]),
        ("face", face["face"]),
        ("faceRevision", face["revision"]),
        ("surface", surface["surface"]),
        ("surfaceRevision", surface["revision"]),
        ("surfaceMeshSha256", surface["meshSha256"]),
        ("attribution", "Original Ludus mannequin hair and strand maps, Copyright (c) 2026 Alegruz"),
        ("license", "MIT (retain copyright and permission notice from LICENSE)"),
        ("maps", maps),
        ("strands", {"coverageMap": "hair-coverage", "shadeMap": "hair-shade", "uvRevision": UV_REVISION,
                     "alphaCutoff": 0.5}),
        ("coverageOrder", list(REGION_ORDER)),
        ("coverage", regions),
        ("hairlineOrder", ["full", "receding"]),
        ("hairlines", {"full": {"excludes": []}, "receding": {"excludes": ["temples"]}}),
        ("partOrder", list(catalog)),
        ("parts", catalog),
        ("dyeOrder", list(dyes)),
        ("dyes", dyes),
        ("tolerances", TOLERANCES),
    ]


# Set from the four fixture faces in every declared pose, with headroom for other faces; a sunk root edge is hidden.
TOLERANCES = {
    "scalp": {"maximumRootGapMetres": 0.001, "maximumRootPenetrationMetres": 0.002,
              "maximumCardPenetrationMetres": 0.002, "maximumEyePenetrationMetres": 0.0,
              "maximumSilhouetteMetres": 0.03},
    "brows": {"maximumRootGapMetres": 0.0005, "maximumRootPenetrationMetres": 0.001,
              "maximumCardPenetrationMetres": 0.001, "maximumEyePenetrationMetres": 0.0,
              "maximumSilhouetteMetres": 0.006},
    "lashes": {"maximumRootGapMetres": 0.0005, "maximumRootPenetrationMetres": 0.00075,
               "maximumCardPenetrationMetres": 0.001, "maximumEyePenetrationMetres": 0.0005,
               "maximumSilhouetteMetres": 0.015},
    "facial-hair": {"maximumRootGapMetres": 0.001, "maximumRootPenetrationMetres": 0.002,
                    "maximumCardPenetrationMetres": 0.002, "maximumEyePenetrationMetres": 0.0,
                    "maximumSilhouetteMetres": 0.02},
}


def is_close(fresh, stored):
    if isinstance(fresh, list) and isinstance(stored, list):
        return len(fresh) == len(stored) and all(is_close(a, b) for a, b in zip(fresh, stored))
    if isinstance(fresh, dict) and isinstance(stored, dict):
        return fresh.keys() == stored.keys() and all(is_close(fresh[key], stored[key]) for key in fresh)
    if isinstance(fresh, float) or isinstance(stored, float):
        return abs(fresh - stored) <= 2.5e-6
    return fresh == stored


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
        else:
            is_equal = is_close(without_digests(json.loads(fresh)), without_digests(json.loads(stored)))
        if name.name == "hair.json":
            catalogs = json.loads(stored)
            for record in [*catalogs["parts"].values(), *catalogs["maps"].values()]:
                if hashlib.sha256((ROOT / record["file"]).read_bytes()).hexdigest() != record["sha256"]:
                    failures.append(f"{record['file']} does not match its digest in hair.json")
        if not is_equal:
            failures.append(f"{name} is stale")
    return failures


def without_digests(document):
    """Part and map digests cover the committed files, which may differ from a fresh run by the tolerances above."""
    if isinstance(document, dict):
        return {key: without_digests(value) for key, value in document.items() if key != "sha256"}
    return document


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="compare with the committed files instead of writing")
    if parser.parse_args().check:
        with tempfile.TemporaryDirectory() as directory:
            problems = check(Path(directory))
        for problem in problems:
            print(f"{problem}; build the ludus_generate_human_hair target, then review the cards", file=sys.stderr)
        sys.exit(1 if problems else 0)
    generate(ROOT)
