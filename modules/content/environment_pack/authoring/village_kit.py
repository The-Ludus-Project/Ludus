#!/usr/bin/env python3
"""Author the ludus.village construction kit.

Every piece is built from convex solids in piece metres: +Y up, the walking surface at Y = 0 and -Z towards the end of
the piece that rises with a positive grade. The script writes the pack's kit, assemblies and manifest and the tables of
docs/development/village-construction-kit.md, and has ludus-cook import the geometry into the pack's asset store.

    python village_kit.py                 write every generated file
    python village_kit.py --check         fail when a checked-in file differs
    python village_kit.py --cook COOKER   also import the geometry with ludus-cook and replace the asset store

village.assets.json records the resource ID of every mesh and material and the digest of the geometry they were cooked
from, so --check also reports geometry that was changed without cooking it.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

AUTHORING = Path(__file__).resolve().parent
REPOSITORY = AUTHORING.parents[3]
PACK = AUTHORING.parent / "packs" / "ludus.village"
ASSETS = AUTHORING / "village.assets.json"
GUIDE = REPOSITORY / "docs" / "development" / "village-construction-kit.md"
TABLE_BEGIN = "<!-- village_kit.py: begin generated tables -->"
TABLE_END = "<!-- village_kit.py: end generated tables -->"
SOURCE = "https://github.com/The-Ludus-Project/Ludus"

# Depth of the retaining wall below every walking surface, so a piece on a slope or a bank shows no gap below it.
SKIRT = 1.5
# Distance from which a coarser mesh replaces a piece's detailed one.
LOD_METRES = 60.0

CONNECTORS = {
    # id: (clear width, clear height)
    "street": (6.0, 4.5),
    "trail": (2.0, 2.5),
    "entry": (1.2, 2.2),
    "facade": (6.0, 3.0),
    "fence": (0.12, 1.1),
    "stream": (8.0, 2.0),
}

SURFACES = {
    # id: (material name, base colour, roughness)
    "paving": ("Village paving", (0.36, 0.34, 0.31), 0.85),
    "paving-worn": ("Village worn paving", (0.27, 0.26, 0.21), 0.95),
    "stone": ("Village stone", (0.43, 0.41, 0.37), 0.9),
    "stone-worn": ("Village mossy stone", (0.27, 0.30, 0.22), 0.95),
    "earth": ("Village trodden earth", (0.33, 0.24, 0.15), 0.95),
    "earth-worn": ("Village overgrown earth", (0.23, 0.25, 0.12), 0.95),
    "plaster": ("Village plaster", (0.74, 0.69, 0.58), 0.9),
    "plaster-worn": ("Village stained plaster", (0.47, 0.44, 0.36), 0.95),
    "timber": ("Village timber", (0.24, 0.14, 0.08), 0.8),
    "timber-worn": ("Village grey timber", (0.27, 0.25, 0.22), 0.95),
    "roof": ("Village roof tiles", (0.42, 0.16, 0.09), 0.8),
    "roof-worn": ("Village mossy roof tiles", (0.27, 0.18, 0.11), 0.95),
    "grass": ("Village grass", (0.17, 0.27, 0.08), 0.95),
    "soil": ("Village tilled soil", (0.20, 0.13, 0.08), 0.95),
    "crop": ("Village crop", (0.38, 0.40, 0.10), 0.9),
    "water": ("Village stream water", (0.05, 0.13, 0.15), 0.15),
    "bronze": ("Village bronze", (0.45, 0.30, 0.13), 0.5),
}

BOX_FACES = ((0, 1, 2, 3), (4, 5, 6, 7), (0, 1, 5, 4), (1, 2, 6, 5), (2, 3, 7, 6), (3, 0, 4, 7))


def clean(value: float) -> float | int:
    """Round to a tenth of a millimetre and drop the sign of zero, so output is stable."""
    rounded = round(value, 4)
    return int(rounded) if rounded == int(rounded) else rounded


class Part:
    """One mesh: convex solids drawn with one surface."""

    def __init__(self, surface: str, solid: bool) -> None:
        self.surface = surface
        self.solid = solid
        self.solids: list[tuple[list[tuple[float, float, float]], list[tuple[int, ...]], bool]] = []

    def add(self, vertices, faces, detail: bool) -> None:
        centre = [sum(vertex[axis] for vertex in vertices) / len(vertices) for axis in range(3)]
        oriented = []
        for face in faces:
            a, b, c = (vertices[face[i]] for i in range(3))
            u = [b[i] - a[i] for i in range(3)]
            v = [c[i] - a[i] for i in range(3)]
            normal = (u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0])
            outward = sum(normal[i] * (a[i] - centre[i]) for i in range(3))
            oriented.append(tuple(face) if outward > 0 else tuple(reversed(face)))
        self.solids.append((list(vertices), oriented, detail))

    def mesh(self, coarse: bool) -> tuple[list, list]:
        """Positions and polygons. Faces share no vertices, so every edge is hard."""
        positions, polygons = [], []
        for vertices, faces, detail in self.solids:
            if coarse and detail:
                continue
            for face in faces:
                first = len(positions)
                positions.extend([clean(value) for value in vertices[index]] for index in face)
                polygons.append(list(range(first, first + len(face))))
        return positions, polygons


class Piece:
    """One kit piece and the solids of its parts."""

    def __init__(self, identity: str, name: str, role: str, styles: list[str]) -> None:
        self.id = identity
        self.name = name
        self.role = role
        self.styles = styles
        self.grade = 0.0
        self.condition = "intact"
        self.variant_of = ""
        self.access: tuple[float, float, float] | None = None
        self.sockets: list[tuple[str, str, tuple[float, float, float], float]] = []
        self.parts: list[Part] = []

    def part(self, surface: str, solid: bool = True) -> Part:
        for part in self.parts:
            if part.surface == surface and part.solid == solid:
                return part
        self.parts.append(Part(surface, solid))
        return self.parts[-1]

    def socket(self, identity: str, connector: str, position, facing: float) -> None:
        self.sockets.append((identity, connector, position, facing))

    def box(self, surface: str, low, high, detail: bool = False, solid: bool = True) -> None:
        (x0, y0, z0), (x1, y1, z1) = low, high
        vertices = [(x0, y0, z0), (x1, y0, z0), (x1, y0, z1), (x0, y0, z1),
                    (x0, y1, z0), (x1, y1, z0), (x1, y1, z1), (x0, y1, z1)]
        self.part(surface, solid).add(vertices, BOX_FACES, detail)

    def prism(self, surface: str, axis: str, outline, low: float, high: float, detail: bool = False,
              solid: bool = True) -> None:
        """Extrude a convex outline: (x, z) along y, (z, y) along x, or (x, y) along z."""
        place = {"y": lambda a, b, h: (a, h, b), "x": lambda a, b, h: (h, b, a), "z": lambda a, b, h: (a, b, h)}[axis]
        count = len(outline)
        vertices = [place(a, b, low) for a, b in outline] + [place(a, b, high) for a, b in outline]
        faces = [tuple(range(count)), tuple(range(count, 2 * count))]
        faces += [(i, (i + 1) % count, count + (i + 1) % count, count + i) for i in range(count)]
        self.part(surface, solid).add(vertices, faces, detail)

    def slab(self, surface: str, low, high, top: float = 0.0) -> None:
        """A walking surface with its retaining wall; low and high are (x, z)."""
        self.box(surface, (low[0], top - SKIRT, low[1]), (high[0], top, high[1]))

    def bounds(self) -> tuple[list, list]:
        points = [vertex for part in self.parts for vertices, _, _ in part.solids for vertex in vertices]
        return ([clean(min(point[axis] for point in points)) for axis in range(3)],
                [clean(max(point[axis] for point in points)) for axis in range(3)])


def ring_point(centre, radius: float, degrees: float) -> tuple[float, float]:
    angle = math.radians(degrees)
    return centre[0] + radius * math.cos(angle), centre[1] + radius * math.sin(angle)


def tufts(piece: Piece, half_width: float, half_length: float, count: int, top: float = 0.0) -> None:
    """Grass through the joints: small tapered blocks at repeatable places. Characters walk through them."""
    for index in range(count):
        # The golden ratio's fractions spread any number of points evenly.
        x = ((index * 0.6180339887 + 0.13) % 1.0 * 2.0 - 1.0) * half_width
        z = (((index + 0.5) / count) * 2.0 - 1.0) * half_length
        height = 0.14 + 0.05 * (index % 4)
        for turn in range(3):
            a = ring_point((x, z), 0.13, turn * 120.0 + index * 47.0)
            b = ring_point((x, z), 0.13, turn * 120.0 + index * 47.0 + 60.0)
            tip = (x + (a[0] - x) * 1.6, top + height, z + (a[1] - z) * 1.6)
            vertices = [(x, top - 0.02, z), (a[0], top - 0.02, a[1]), (b[0], top - 0.02, b[1]), tip]
            piece.part("grass", False).add(vertices, ((0, 1, 2), (0, 1, 3), (1, 2, 3), (2, 0, 3)), True)


# ---------------------------------------------------------------------------------------------------------------------
# Streets and trails


def surfaces(condition: str) -> dict[str, str]:
    worn = "" if condition == "intact" else "-worn"
    return {name: name + worn for name in ("paving", "stone", "earth", "plaster", "timber", "roof")}


def street_slab(piece: Piece, condition: str, half_length: float) -> None:
    """A paved roadway between raised edging stones; the roadway drains towards the edges only visually."""
    look = surfaces(condition)
    piece.slab(look["paving"], (-2.7, -half_length), (2.7, half_length))
    stones = max(2, round(half_length * 2))
    for side in (-1, 1):
        low, high = sorted((side * 2.7, side * 3.0))
        piece.slab(look["stone"], (low, -half_length), (high, half_length))
        for index in range(stones):
            if condition == "abandoned" and index % 3 == 1:
                continue
            z = -half_length + index * 2 * half_length / stones
            piece.box(look["stone"], (low, 0.0, z + 0.03), (high, 0.05, z + 2 * half_length / stones - 0.03), True)
    if condition != "intact":
        # Lifted slabs mark the wear; both are low enough to walk over.
        for index in range(round(half_length)):
            x = -2.0 + (index * 1.7) % 3.6
            z = -half_length + 0.4 + index * 1.9
            piece.box("stone-worn", (x, 0.0, z), (x + 0.6, 0.04, z + 0.5), True)
    if condition == "abandoned":
        tufts(piece, 2.5, half_length - 0.2, round(half_length * 5))


def street_straight(piece: Piece, condition: str) -> None:
    street_slab(piece, condition, 4.0)
    piece.socket("start", "street", (0, 0, 4), 0)
    piece.socket("end", "street", (0, 0, -4), 180)
    piece.access = (0, 0, 0)
    piece.grade = 12.0


def street_frontage(piece: Piece, condition: str) -> None:
    street_straight(piece, condition)
    piece.grade = 0.0
    piece.socket("left", "entry", (-3, 0, 0), 270)
    piece.socket("right", "entry", (3, 0, 0), 90)


def street_junction(piece: Piece, condition: str) -> None:
    look = surfaces(condition)
    piece.slab(look["paving"], (-4, -4), (4, 4))
    for x in (-1, 1):
        for z in (-1, 1):
            low_x, high_x = sorted((x * 3.0, x * 4.0))
            low_z, high_z = sorted((z * 3.0, z * 4.0))
            piece.box(look["stone"], (low_x, 0, low_z), (high_x, 0.05, high_z), True)
            # A bollard keeps carts off each corner.
            piece.prism(look["stone"], "y", [ring_point((x * 3.5, z * 3.5), 0.16, 60 * i) for i in range(6)], 0.0, 0.8,
                        True)
    if condition == "abandoned":
        tufts(piece, 2.8, 3.8, 24)
    piece.socket("start", "street", (0, 0, 4), 0)
    piece.socket("east", "street", (4, 0, 0), 90)
    piece.socket("end", "street", (0, 0, -4), 180)
    piece.socket("west", "street", (-4, 0, 0), 270)
    piece.access = (0, 0, 0)


def curve(piece: Piece, surface: str, radius: float, half_width: float, segments: int) -> None:
    """A quarter turn from +Z to +X about (radius, radius)."""
    centre = (radius, radius)
    for index in range(segments):
        first, second = 180 + 90 * index / segments, 180 + 90 * (index + 1) / segments
        outline = [ring_point(centre, radius - half_width, first), ring_point(centre, radius + half_width, first),
                   ring_point(centre, radius + half_width, second), ring_point(centre, radius - half_width, second)]
        piece.prism(surface, "y", outline, -SKIRT, 0.0)


def add_curve(piece: Piece, connector: str, radius: float) -> None:
    piece.socket("start", connector, (0, 0, radius), 0)
    piece.socket("end", connector, (radius, 0, 0), 90)
    offset = radius - radius * math.cos(math.radians(45))
    piece.access = (offset, 0, offset)


def street_curve(piece: Piece, condition: str) -> None:
    curve(piece, surfaces(condition)["paving"], 6.0, 3.0, 8)
    add_curve(piece, "street", 6.0)


def street_to_trail(piece: Piece, condition: str) -> None:
    look = surfaces(condition)
    piece.prism(look["paving"], "y", [(-3, 2), (3, 2), (1.6, 0), (-1.6, 0)], -SKIRT, 0.0)
    piece.prism(look["earth"], "y", [(-1.6, 0), (1.6, 0), (1, -2), (-1, -2)], -SKIRT, 0.0)
    if condition == "abandoned":
        tufts(piece, 1.4, 1.8, 10)
    piece.socket("start", "street", (0, 0, 2), 0)
    piece.socket("end", "trail", (0, 0, -2), 180)
    piece.access = (0, 0, 0)


def trail_edges(piece: Piece, condition: str, half_length: float) -> None:
    look = surfaces(condition)
    for index in range(round(half_length * 2)):
        side = 1 if index % 2 == 0 else -1
        z = -half_length + 0.5 + index
        outline = [ring_point((side * 0.9, z), 0.12 + 0.02 * (index % 3), 72 * i + index * 20) for i in range(5)]
        piece.prism(look["stone"], "y", outline, -0.05, 0.08, True)


def trail_straight(piece: Piece, condition: str) -> None:
    piece.slab(surfaces(condition)["earth"], (-1, -2), (1, 2))
    trail_edges(piece, condition, 2.0)
    if condition == "abandoned":
        tufts(piece, 0.8, 1.9, 14)
    piece.socket("start", "trail", (0, 0, 2), 0)
    piece.socket("end", "trail", (0, 0, -2), 180)
    piece.access = (0, 0, 0)
    piece.grade = 15.0


def trail_curve(piece: Piece, condition: str) -> None:
    curve(piece, surfaces(condition)["earth"], 3.0, 1.0, 6)
    add_curve(piece, "trail", 3.0)


def trail_junction(piece: Piece, condition: str) -> None:
    look = surfaces(condition)
    piece.slab(look["earth"], (-2, -2), (2, 2))
    for x in (-1.75, 1.75):
        for z in (-1.75, 1.75):
            piece.prism(look["stone"], "y", [ring_point((x, z), 0.15, 72 * i) for i in range(5)], -0.05, 0.25, True)
    if condition == "abandoned":
        tufts(piece, 1.7, 1.8, 14)
    piece.socket("start", "trail", (0, 0, 2), 0)
    piece.socket("east", "trail", (2, 0, 0), 90)
    piece.socket("end", "trail", (0, 0, -2), 180)
    piece.socket("west", "trail", (-2, 0, 0), 270)
    piece.access = (0, 0, 0)


def trail_steps(piece: Piece, condition: str) -> None:
    look = surfaces(condition)
    for index in range(6):
        near, top = 1.8 - 0.6 * index, 0.2 * (index + 1)
        piece.box(look["stone"], (-1, -SKIRT, near - 0.6), (1, top, near))
    for side in (-1, 1):
        low, high = sorted((side * 1.0, side * 1.2))
        piece.prism(look["stone"], "x", [(1.8, -SKIRT), (1.8, 0.3), (-1.8, 1.5), (-1.8, -SKIRT)], low, high)
    piece.socket("start", "trail", (0, 0, 1.8), 0)
    piece.socket("end", "trail", (0, 1.2, -1.8), 180)
    piece.access = (0, 0.6, 0.3)


# ---------------------------------------------------------------------------------------------------------------------
# Crossings


def crossing_abutment(piece: Piece, condition: str) -> None:
    look = surfaces(condition)
    piece.box(look["paving"], (-2.7, -2.4, -1), (2.7, 0, 1))
    for side in (-1, 1):
        low, high = sorted((side * 2.7, side * 3.0))
        piece.box(look["stone"], (low, -2.4, -1), (high, 0.9, 1))
        cap_low, cap_high = sorted((side * 2.65, side * 3.05))
        piece.box(look["stone"], (cap_low, 0.9, -1), (cap_high, 1.0, 1), True)
    piece.socket("start", "street", (0, 0, 1), 0)
    piece.socket("end", "street", (0, 0, -1), 180)
    piece.access = (0, 0, 0)


def crossing_bridge(piece: Piece, condition: str) -> None:
    """A 12 m stone arch. The abandoned one has lost its middle four metres."""
    look = surfaces(condition)
    segments = 12
    broken = condition == "abandoned"
    for index in range(segments):
        first, second = 6 - index, 5 - index
        if broken and index in (4, 5, 6, 7):
            continue

        def underside(z: float) -> float:
            # A segmental arch that springs 2 m below the roadway, 5 m from the middle.
            return -2.4 if abs(z) >= 5 else -0.45 - 1.95 * (1 - math.sqrt(1 - (z / 5) ** 2))

        outline = [(first, 0), (second, 0), (second, underside(second)), (first, underside(first))]
        piece.prism(look["paving"], "x", outline, -2.7, 2.7)
        for side in (-1, 1):
            low, high = sorted((side * 2.7, side * 3.0))
            piece.prism(look["stone"], "x", [(first, 0.9), (second, 0.9), (second, underside(second)),
                                             (first, underside(first))], low, high)
            cap_low, cap_high = sorted((side * 2.65, side * 3.05))
            piece.box(look["stone"], (cap_low, 0.9, second), (cap_high, 1.0, first), True)
    if broken:
        for x, z, size in ((-1.6, 0.9, 0.7), (0.3, -0.6, 0.9), (1.7, 0.4, 0.6), (-0.4, 1.5, 0.5)):
            piece.box(look["stone"], (x - size / 2, -2.4, z - size / 2), (x + size / 2, -2.4 + size, z + size / 2))
    piece.socket("start", "street", (0, 0, 6), 0)
    piece.socket("end", "street", (0, 0, -6), 180)
    piece.access = None if broken else (0, 0, 0)


def crossing_stones(piece: Piece, condition: str) -> None:
    """Ten metres of stepping stones with a landing at each end. Gaps are narrower than a character."""
    look = surfaces(condition)
    for low, high in ((3.8, 5.0), (-5.0, -3.8)):
        piece.box(look["earth"], (-1, -2.4, low), (1, 0, high))
    for index in range(6):
        z = 3.1 - index * 1.24
        centre = (0.0, z)
        outline = [(centre[0] + 0.95 * math.cos(math.radians(45 * i + 22.5)) / math.cos(math.radians(22.5)) * 0.95,
                    z + 0.54 * math.sin(math.radians(45 * i + 22.5)) / math.cos(math.radians(22.5)))
                   for i in range(8)]
        piece.prism(look["stone"], "y", outline, -2.4, 0.0)
    piece.socket("start", "trail", (0, 0, 5), 0)
    piece.socket("end", "trail", (0, 0, -5), 180)
    piece.access = (0, 0, 0)


def stream_channel(piece: Piece, condition: str) -> None:
    """Ten metres of stream between grass banks: 8 m from bank to bank and 2 m deep."""
    piece.prism("grass", "z", [(-4, 0), (-3, -2), (-3, -2.4), (-4, -2.4)], -5, 5)
    piece.prism("grass", "z", [(4, 0), (3, -2), (3, -2.4), (4, -2.4)], -5, 5)
    piece.box("soil", (-3, -2.4, -5), (3, -2, 5))
    piece.prism("water", "z", [(-3.35, -1.3), (3.35, -1.3), (3, -2), (-3, -2)], -5, 5, solid=False)
    piece.socket("start", "stream", (0, 0, 5), 0)
    piece.socket("end", "stream", (0, 0, -5), 180)


def ground_plot(piece: Piece, condition: str) -> None:
    piece.slab("grass", (-10, -10), (10, 10))


# ---------------------------------------------------------------------------------------------------------------------
# Buildings


def cottage_shell(piece: Piece, condition: str) -> None:
    """One room of 6 x 6 m behind an open front that a facade closes."""
    look = surfaces(condition)
    ruined = condition == "abandoned"
    piece.slab(look["stone"], (-3, -3), (3, 3))
    back = 2.0 if ruined else 3.0
    piece.box(look["plaster"], (-3, 0, -3), (3, back, -2.75))
    for side in (-1, 1):
        low, high = sorted((side * 3.0, side * 2.75))
        piece.box(look["plaster"], (low, 0, -2.75), (high, 3.0, 3))
        piece.prism(look["plaster"], "x", [(3, 3.0), (0, 5.0), (-3, 3.0)] if not ruined
                    else [(3, 3.0), (0.6, 4.6), (-1.2, 3.0)], low, high)
    for front in (1, -1):
        if ruined and front < 0:
            continue
        # The slope runs from the ridge to an overhanging eave.
        outline = [(0, 5.0), (0, 5.2), (front * 3.75, 2.7), (front * 3.75, 2.5)]
        piece.prism(look["roof"], "x", outline, -3.3, 3.3)
        for row in range(1, 6):
            z = front * row * 0.7
            y = 5.2 - abs(z) * 2.5 / 3.75
            piece.prism(look["roof"], "x", [(z, y - 0.02), (z, y + 0.05), (z + front * 0.12, y - 0.03)], -3.3, 3.3, True)
    if ruined:
        for x in (-2.0, 0.0, 2.0):
            piece.prism(look["timber"], "x", [(0, 4.85), (0, 5.0), (-3.0, 3.1), (-3.0, 2.95)], x - 0.08, x + 0.08)
        for x, z in ((-1.9, -1.9), (1.8, -2.1)):
            piece.box(look["stone"], (x - 0.4, 0, z - 0.3), (x + 0.4, 0.45, z + 0.3))
    else:
        piece.box(look["stone"], (1.4, 3.6, -1.9), (2.1, 6.0, -1.2))
        piece.box(look["stone"], (1.3, 6.0, -2.0), (2.2, 6.15, -1.1), True)
    piece.box(look["timber"], (-2.75, 2.75, -0.1), (2.75, 3.0, 0.1), True)
    piece.socket("front", "facade", (0, 0, 3), 0)
    piece.access = (0, 0, 0)


def facade_sockets(piece: Piece) -> None:
    piece.socket("mount", "facade", (0, 0, 0), 180)
    piece.socket("door", "entry", (0, 0, 0.3), 0)
    piece.access = (0, 0, 0.15)


def facade_wall(piece: Piece, surface: str, sill: float) -> None:
    """A wall of 6 x 3 m with a 1.2 x 2.2 m doorway in the middle and a window on each side.

    A default character (1.75 m) that steps up 0.35 m under the doorway needs more than 2.1 m.
    """
    piece.box(surface, (-0.6, 2.2, 0), (0.6, 3.0, 0.3))
    for side in (-1, 1):
        def span(a: float, b: float) -> tuple[float, float]:
            return tuple(sorted((side * a, side * b)))
        for inner, outer in ((0.6, 1.3), (2.3, 3.0)):
            low, high = span(inner, outer)
            piece.box(surface, (low, 0, 0), (high, 3.0, 0.3))
        low, high = span(1.3, 2.3)
        piece.box(surface, (low, 0, 0), (high, sill, 0.3))
        piece.box(surface, (low, 2.2, 0), (high, 3.0, 0.3))


def facade_stone_step(piece: Piece, surface: str) -> None:
    piece.slab(surface, (-3, 0), (3, 0.3))


def cottage_facade(piece: Piece, condition: str) -> None:
    look = surfaces(condition)
    facade_stone_step(piece, look["stone"])
    facade_wall(piece, look["plaster"], 1.0)
    for side in (-1, 1):
        low, high = sorted((side * 0.6, side * 0.75))
        piece.box(look["timber"], (low, 0, 0.3), (high, 2.35, 0.36), True)
        window = side * 1.8
        piece.box(look["timber"], (window - 0.6, 0.9, 0.3), (window + 0.6, 1.0, 0.42), True)
        if condition == "abandoned":
            # Boards close the windows.
            for row in range(3):
                piece.box(look["timber"], (window - 0.6, 1.12 + 0.32 * row, 0.3), (window + 0.6, 1.3 + 0.32 * row, 0.34))
        else:
            piece.box(look["timber"], (window - 0.03, 1.0, 0.12), (window + 0.03, 2.2, 0.18), True)
            piece.box(look["timber"], (window - 0.5, 1.52, 0.12), (window + 0.5, 1.58, 0.18), True)
            for shutter in (-1, 1):
                s_low, s_high = sorted((window + shutter * 0.5, window + shutter * 0.85))
                piece.box(look["timber"], (s_low, 1.0, 0.3), (s_high, 2.2, 0.35), True)
    piece.box(look["timber"], (-0.75, 2.2, 0.3), (0.75, 2.35, 0.36), True)
    facade_sockets(piece)


def cottage_facade_timber(piece: Piece, condition: str) -> None:
    """The half-timbered alternative with the same sockets."""
    look = surfaces(condition)
    facade_stone_step(piece, look["stone"])
    facade_wall(piece, look["plaster"], 1.2)
    for x in (-2.92, -1.38, -0.68, 0.68, 1.38, 2.92):
        piece.box(look["timber"], (x - 0.08, 0, 0.3), (x + 0.08, 3.0, 0.38))
    piece.box(look["timber"], (-3, 2.2, 0.3), (3, 2.36, 0.38))
    piece.box(look["timber"], (-3, 2.86, 0.3), (3, 3.0, 0.38))
    for side in (-1, 1):
        low, high = sorted((side * 0.76, side * 3.0))
        piece.box(look["timber"], (low, 1.04, 0.3), (high, 1.2, 0.38))
        # A diagonal brace below each window.
        outline = [(side * 1.46, 0.0), (side * 1.62, 0.0), (side * 2.84, 1.04), (side * 2.68, 1.04)]
        piece.prism(look["timber"], "z", outline, 0.3, 0.37, True)
    facade_sockets(piece)


# ---------------------------------------------------------------------------------------------------------------------
# Farm


def farm_barn(piece: Piece, condition: str) -> None:
    """An 8 x 8 m barn with a doorway for the trail connector at its +Z side."""
    look = surfaces(condition)
    ruined = condition == "abandoned"
    piece.slab(look["earth"], (-4, -4), (4, 4))
    for side in (-1, 1):
        low, high = sorted((side * 4.0, side * 3.8))
        piece.box(look["timber"], (low, 0, -4), (high, 3.0, 4))
        front_low, front_high = sorted((side * 1.0, side * 3.8))
        piece.box(look["timber"], (front_low, 0, 3.8), (front_high, 3.0, 4))
        for index in range(5):
            z = -3.6 + index * 1.8
            batten_low, batten_high = sorted((side * 4.0, side * 4.05))
            piece.box(look["timber"], (batten_low, 0, z - 0.06), (batten_high, 3.0, z + 0.06), True)
    piece.box(look["timber"], (-1, 2.5, 3.8), (1, 3.0, 4))
    piece.box(look["timber"], (-3.8, 0, -4), (3.8, 1.8 if ruined else 3.0, -3.8))
    for z in (-4.0, 3.8):
        if ruined and z < 0:
            continue
        piece.prism(look["timber"], "z", [(-4, 3.0), (4, 3.0), (0, 5.6)], z, z + 0.2)
    for side in (-1, 1):
        outline = [(0, 5.6), (0, 5.8), (side * 4.5, 2.875), (side * 4.5, 2.675)]
        for low, high in ((-4.4, -0.4), (0.4, 4.4)):
            if ruined and low < 0 and side > 0:
                continue
            piece.prism(look["roof"], "z", outline, low, high)
        if not ruined:
            piece.prism(look["roof"], "z", outline, -0.4, 0.4)
    for z in (-2.0, 0.0, 2.0):
        piece.box(look["timber"], (-3.8, 2.8, z - 0.1), (3.8, 3.0, z + 0.1), True)
    piece.socket("door", "trail", (0, 0, 4), 0)
    piece.access = (0, 0, 0)


def fence_post(piece: Piece, surface: str, x: float, z: float, top: float = 1.1) -> None:
    piece.box(surface, (x - 0.06, -SKIRT, z - 0.06), (x + 0.06, top, z + 0.06))


def farm_fence(piece: Piece, condition: str) -> None:
    look = surfaces(condition)
    broken = condition == "abandoned"
    for z in (-0.75, 0.75):
        fence_post(piece, look["timber"], 0.0, z, 0.7 if broken and z < 0 else 1.1)
    for y in (0.45, 0.85):
        if broken and y > 0.8:
            piece.prism(look["timber"], "x", [(1.5, 0.8), (1.5, 0.9), (-0.6, 0.1), (-0.6, 0.0)], -0.03, 0.03)
        else:
            piece.box(look["timber"], (-0.03, y - 0.05, -1.5), (0.03, y + 0.05, 1.5))
    piece.socket("start", "fence", (0, 0, 1.5), 0)
    piece.socket("end", "fence", (0, 0, -1.5), 180)
    piece.grade = 20.0


def farm_fence_corner(piece: Piece, condition: str) -> None:
    fence_post(piece, surfaces(condition)["timber"], 0.0, 0.0, 1.2)
    piece.socket("start", "fence", (0, 0, 0), 0)
    piece.socket("end", "fence", (0, 0, 0), 90)


def farm_gate(piece: Piece, condition: str) -> None:
    """An open field gate: 2.4 m clear between posts, on one metre of trail."""
    look = surfaces(condition)
    piece.slab(look["earth"], (-1.2, -0.5), (1.2, 0.5))
    for side in (-1, 1):
        fence_post(piece, look["timber"], side * 1.32, 0.0, 1.4)
        low, high = sorted((side * 1.38, side * 1.5))
        for y in (0.45, 0.85):
            piece.box(look["timber"], (low, y - 0.05, -0.03), (high, y + 0.05, 0.03))
    if condition == "abandoned":
        piece.box(look["timber"], (-1.26, 0.0, -2.3), (-1.2, 0.12, -0.1), True)
    else:
        # The gate leaf stands open along the field.
        for y in (0.3, 0.65, 1.0):
            piece.box(look["timber"], (-1.29, y - 0.05, -2.3), (-1.23, y + 0.05, -0.06), True)
        piece.box(look["timber"], (-1.3, 0.2, -2.35), (-1.22, 1.1, -2.25), True)
    piece.socket("start", "trail", (0, 0, 0.5), 0)
    piece.socket("end", "trail", (0, 0, -0.5), 180)
    piece.socket("left", "fence", (-1.5, 0, 0), 270)
    piece.socket("right", "fence", (1.5, 0, 0), 90)
    piece.access = (0, 0, 0)


def farm_field(piece: Piece, condition: str) -> None:
    look = surfaces(condition)
    fallow = condition == "abandoned"
    piece.slab("grass" if fallow else "soil", (-4, -5.5), (4, 5.5))
    for row in range(8):
        x = -3.5 + row
        piece.prism("soil", "z", [(x - 0.3, 0), (x + 0.3, 0), (x, 0.1)], -5.4, 5.4, True, solid=False)
        if fallow:
            continue
        for index in range(12):
            z = -5.1 + index * 0.9
            if abs(x) < 1.0 and z > -0.5:
                continue  # Keep the way in clear.
            piece.prism("crop", "y", [ring_point((x, z), 0.16, 90 * i + 30 * index) for i in range(4)], 0.05,
                        0.45 + 0.05 * (index % 3), True, solid=False)
    if fallow:
        tufts(piece, 3.7, 5.2, 60)
    piece.box(look["stone"], (3.6, 0, -5.4), (3.95, 0.4, -4.9))
    piece.socket("start", "trail", (0, 0, 5.5), 0)
    piece.access = (0, 0, 0)


def farm_trough(piece: Piece, condition: str) -> None:
    look = surfaces(condition)
    piece.box(look["stone"], (-1, 0, -0.35), (1, 0.15, 0.35))
    for side in (-1, 1):
        low, high = sorted((side * 0.35, side * 0.25))
        piece.box(look["stone"], (-1, 0.15, low), (1, 0.55, high))
        end_low, end_high = sorted((side * 1.0, side * 0.9))
        piece.box(look["stone"], (end_low, 0.15, -0.25), (end_high, 0.55, 0.25))
    if condition == "intact":
        piece.box("water", (-0.9, 0.15, -0.25), (0.9, 0.45, 0.25), solid=False)


# ---------------------------------------------------------------------------------------------------------------------
# Landmarks


def landmark_well(piece: Piece, condition: str) -> None:
    """A paved court of 8 x 8 m around a roofed well."""
    look = surfaces(condition)
    piece.slab(look["paving"], (-4, -4), (4, 4))
    centre = (0.0, -1.5)
    for index in range(8):
        first, second = 45 * index, 45 * (index + 1)
        outline = [ring_point(centre, 0.7, first), ring_point(centre, 1.0, first), ring_point(centre, 1.0, second),
                   ring_point(centre, 0.7, second)]
        piece.prism(look["stone"], "y", outline, 0, 0.8)
    piece.prism("water", "y", [ring_point(centre, 0.7, 45 * i) for i in range(8)], 0.02, 0.4, solid=False)
    for side in (-1, 1):
        if condition == "abandoned" and side > 0:
            continue
        piece.box(look["timber"], (side * 1.1 - 0.08, 0, -1.58), (side * 1.1 + 0.08, 2.4, -1.42))
    if condition == "abandoned":
        tufts(piece, 3.6, 3.8, 26)
    else:
        for side in (-1, 1):
            piece.prism(look["roof"], "x", [(-1.5, 3.0), (-1.5, 3.12), (-1.5 + side * 1.1, 2.42), (-1.5 + side * 1.1, 2.3)],
                        -1.4, 1.4)
        piece.box(look["timber"], (-1.1, 1.6, -1.55), (1.1, 1.7, -1.45), True)
    for x in (-3.0, 3.0):
        piece.box(look["stone"], (x - 0.25, 0, -1), (x + 0.25, 0.45, 1))
    piece.socket("start", "street", (0, 0, 4), 0)
    piece.access = (0, 0, 1.5)


def landmark_tower(piece: Piece, condition: str) -> None:
    """A bell tower over an open passage, on a 6 x 6 m court."""
    look = surfaces(condition)
    ruined = condition == "abandoned"
    piece.slab(look["paving"], (-3, -3), (3, 3))
    for x in (-1, 1):
        for z in (-1, 1):
            low_x, high_x = sorted((x * 1.2, x * 2.0))
            low_z, high_z = sorted((z * 1.2, z * 2.0))
            piece.box(look["stone"], (low_x, 0, low_z), (high_x, 3.2, high_z))
    top = 6.4 if ruined else 8.0
    for side in (-1, 1):
        low, high = sorted((side * 2.0, side * 1.7))
        piece.box(look["stone"], (low, 3.2, -2), (high, top if side < 0 else min(top, 7.2 if not ruined else 5.0), 2))
        piece.box(look["stone"], (-1.7, 3.2, low), (1.7, min(top, 7.2 if not ruined else 5.6), high))
    piece.box(look["stone"], (-2.1, 3.1, -2.1), (2.1, 3.3, 2.1))
    if not ruined:
        for x in (-1, 1):
            for z in (-1, 1):
                low_x, high_x = sorted((x * 1.4, x * 2.0))
                low_z, high_z = sorted((z * 1.4, z * 2.0))
                piece.box(look["stone"], (low_x, 7.2, low_z), (high_x, 9.4, high_z))
        piece.prism("bronze", "y", [ring_point((0, 0), 0.6, 45 * i) for i in range(8)], 7.9, 8.8)
        piece.box(look["timber"], (-1.6, 8.8, -0.1), (1.6, 9.0, 0.1))
        apex = (0.0, 12.0, 0.0)
        base = [(-2.3, 9.4, -2.3), (2.3, 9.4, -2.3), (2.3, 9.4, 2.3), (-2.3, 9.4, 2.3)]
        piece.part(look["roof"]).add([*base, apex], ((0, 1, 2, 3), (0, 1, 4), (1, 2, 4), (2, 3, 4), (3, 0, 4)), False)
    else:
        for x, z, size in ((-2.5, 1.6, 0.6), (2.4, -2.3, 0.8), (2.5, 0.9, 0.5)):
            piece.box(look["stone"], (x - size / 2, 0, z - size / 2), (x + size / 2, size * 0.7, z + size / 2))
        tufts(piece, 2.8, 2.8, 14)
    piece.socket("start", "trail", (0, 0, 3), 0)
    piece.access = (0, 0, 0)


# ---------------------------------------------------------------------------------------------------------------------
# The kit

CATALOG = [
    # builder, id, name, role, further style tags, variants
    (street_straight, "street.straight", "Straight street", "street", ["stone"], ["worn", "abandoned"]),
    (street_curve, "street.curve", "Street curve", "street", ["stone"], []),
    (street_junction, "street.junction", "Street junction", "street", ["stone"], ["abandoned"]),
    (street_frontage, "street.frontage", "Street with entrances", "street", ["stone"], ["worn", "abandoned"]),
    (street_to_trail, "street.to-trail", "Street to trail", "street", ["stone", "earth"], ["abandoned"]),
    (trail_straight, "trail.straight", "Straight trail", "trail", ["earth"], ["abandoned"]),
    (trail_curve, "trail.curve", "Trail curve", "trail", ["earth"], []),
    (trail_junction, "trail.junction", "Trail junction", "trail", ["earth"], ["abandoned"]),
    (trail_steps, "trail.steps", "Trail steps", "trail", ["stone"], ["worn"]),
    (crossing_abutment, "crossing.abutment", "Bridge abutment", "crossing", ["stone"], ["worn"]),
    (crossing_bridge, "crossing.bridge", "Arch bridge", "crossing", ["stone"], ["worn", "abandoned"]),
    (crossing_stones, "crossing.stones", "Stepping stones", "crossing", ["stone"], []),
    (stream_channel, "ground.stream", "Stream channel", "ground", ["grass"], []),
    (ground_plot, "ground.plot", "Ground plot", "ground", ["grass"], []),
    (cottage_shell, "cottage.shell", "Cottage", "building", ["plaster"], ["worn", "abandoned"]),
    (cottage_facade, "cottage.facade", "Plaster facade", "facade", ["plaster"], ["worn", "abandoned"]),
    (cottage_facade_timber, "cottage.facade.timber", "Half-timbered facade", "facade", ["plaster", "timber"], ["worn"]),
    (farm_barn, "farm.barn", "Barn", "farm", ["timber"], ["abandoned"]),
    (farm_fence, "farm.fence", "Fence", "farm", ["timber"], ["abandoned"]),
    (farm_fence_corner, "farm.fence.corner", "Fence corner", "farm", ["timber"], ["abandoned"]),
    (farm_gate, "farm.gate", "Field gate", "farm", ["timber"], ["abandoned"]),
    (farm_field, "farm.field", "Field", "farm", ["earth"], ["abandoned"]),
    (farm_trough, "farm.trough", "Water trough", "farm", ["stone"], ["abandoned"]),
    (landmark_well, "landmark.well", "Well court", "landmark", ["stone"], ["abandoned"]),
    (landmark_tower, "landmark.tower", "Bell tower", "landmark", ["stone"], ["abandoned"]),
]


def build_pieces() -> list[Piece]:
    pieces = []
    for builder, identity, name, role, styles, variants in CATALOG:
        for condition in ("intact", *variants):
            suffix = "" if condition == "intact" else "." + condition
            title = name if condition == "intact" else f"{name}, {condition}"
            piece = Piece(identity + suffix, title, role, ["valley", *styles])
            piece.condition = condition
            piece.variant_of = "" if condition == "intact" else identity
            builder(piece, condition)
            pieces.append(piece)
    return pieces


def mesh_names(piece: Piece) -> list[tuple[Part, str, str | None]]:
    """Each part with the scene object names of its mesh and, when leaving out detail helps, its coarser level."""
    named = []
    for part in piece.parts:
        name = f"{piece.id} {part.surface}" + ("" if part.solid else " open")
        kept = [solid for solid in part.solids if not solid[2]]
        has_level = 0 < len(kept) < len(part.solids)
        named.append((part, name, name + " far" if has_level else None))
    return named


# ---------------------------------------------------------------------------------------------------------------------
# Assemblies


def at(identity: str, piece: str, position, yaw: float = 0.0, **options) -> dict:
    return {"id": identity, "piece": piece, "position": list(position), "yaw_degrees": yaw, **options}


def join(identity: str, piece: str, socket: str, target: str, target_socket: str, **options) -> dict:
    return {"id": identity, "piece": piece, "socket": socket, "to": {"placement": target, "socket": target_socket},
            **options}


def joint(first: str, first_socket: str, second: str, second_socket: str) -> dict:
    return {"from": {"placement": first, "socket": first_socket}, "to": {"placement": second, "socket": second_socket}}


def cottage(name: str, facade: str, street: str, side: str) -> list[dict]:
    return [join(f"{name}-facade", facade, "door", street, side),
            join(f"{name}-shell", "cottage.shell", "front", f"{name}-facade", "mount")]


def valley_placements() -> list[dict]:
    """A street over a stream to a farm and a bell tower, with a trail that fords the stream beside the bridge."""
    placements = [
        at("crossroads", "street.junction", (0, 0, 0)),
        join("south-street", "street.frontage", "end", "crossroads", "start"),
        *cottage("south-east", "cottage.facade", "south-street", "right"),
        *cottage("south-west", "cottage.facade.timber", "south-street", "left"),
        join("east-street", "street.straight", "start", "crossroads", "east"),
        join("well", "landmark.well", "start", "east-street", "end"),
        join("north-street", "street.frontage", "start", "crossroads", "end"),
        *cottage("north-east", "cottage.facade.timber", "north-street", "right"),
        *cottage("north-west", "cottage.facade", "north-street", "left"),
        join("south-abutment", "crossing.abutment", "start", "north-street", "end"),
        join("bridge", "crossing.bridge", "start", "south-abutment", "end"),
        # The far bank is placed on its own, so the joint below proves that the crossing fits.
        at("far-crossroads", "street.junction", (0, 0, -32)),
        join("north-abutment", "crossing.abutment", "start", "far-crossroads", "start"),
        join("ford-start", "street.to-trail", "start", "crossroads", "west"),
        join("ford-turn", "trail.curve", "start", "ford-start", "end"),
        join("ford-near-1", "trail.straight", "start", "ford-turn", "end"),
        join("ford-near-2", "trail.straight", "start", "ford-near-1", "end"),
        join("ford-near-3", "trail.straight", "start", "ford-near-2", "end"),
        join("ford", "crossing.stones", "start", "ford-near-3", "end"),
        join("ford-far", "trail.straight", "start", "ford", "end"),
        join("ford-return", "trail.curve", "start", "ford-far", "end"),
        join("ford-end", "street.to-trail", "end", "ford-return", "end"),
        join("rise", "street.straight", "start", "far-crossroads", "end", grade_percent=10),
        join("farm-start", "street.to-trail", "start", "rise", "end"),
        join("farm-crossing", "trail.junction", "start", "farm-start", "end"),
        join("barn", "farm.barn", "door", "farm-crossing", "east"),
        join("gate", "farm.gate", "start", "farm-crossing", "west"),
        join("field", "farm.field", "start", "gate", "end"),
        join("steps", "trail.steps", "start", "farm-crossing", "end"),
        join("tower", "landmark.tower", "start", "steps", "end"),
        at("trough", "farm.trough", (6, -0.06, -43.0), 0),
    ]
    # The fence runs around the field from one side of the gate to the other.
    previous, socket = "gate", "right"
    runs = (1, 4, 3, 4, 1)
    for run, count in enumerate(runs):
        for index in range(count):
            name = f"fence-{run + 1}-{index + 1}"
            placements.append(join(name, "farm.fence", "end", previous, socket))
            previous, socket = name, "start"
        if run + 1 < len(runs):
            name = f"fence-corner-{run + 1}"
            placements.append(join(name, "farm.fence.corner", "end", previous, socket))
            previous, socket = name, "start"
    for index in range(4):
        x = -15 + index * 10
        if index == 0:
            placements.append(at("stream-1", "ground.stream", (x, 0, -20), 90))
        else:
            placements.append(join(f"stream-{index + 1}", "ground.stream", "end", f"stream-{index}", "start"))
    for column, x in enumerate((-10, 10)):
        for row, (y, z) in enumerate(((-0.06, 14), (-0.06, -6), (-0.06, -34), (0.74, -54))):
            placements.append(at(f"ground-{column + 1}-{row + 1}", "ground.plot", (x, y, z)))
    return placements


VALLEY_JOINTS = [
    joint("bridge", "end", "north-abutment", "end"),
    joint("ford-end", "start", "far-crossroads", "west"),
    joint("fence-5-1", "start", "gate", "left"),
]

FAR_ROUTE = ["far-crossroads", "rise", "farm-start", "farm-crossing", "gate", "field", "gate", "farm-crossing", "barn",
             "farm-crossing", "steps", "tower"]


def build_assemblies() -> dict[str, dict]:
    placements = valley_placements()
    inhabited = {
        "schema": 1,
        "id": "valley",
        "name": "Inhabited valley",
        "condition": "intact",
        "placements": placements,
        "joints": VALLEY_JOINTS,
        "route": ["well", "east-street", "crossroads", "south-street", "south-east-facade", "south-east-shell",
                  "south-east-facade", "south-street", "crossroads", "north-street", "south-abutment", "bridge",
                  "north-abutment", *FAR_ROUTE],
    }
    # Some houses are still kept: their condition overrides the assembly's.
    kept = {"south-east-facade": "worn", "south-east-shell": "worn", "south-street": "worn"}
    abandoned = {
        "schema": 1,
        "id": "valley.abandoned",
        "name": "Abandoned valley",
        "condition": "abandoned",
        "placements": [{**placement, "condition": kept[placement["id"]]} if placement["id"] in kept else placement
                       for placement in placements],
        "joints": VALLEY_JOINTS,
        "route": ["well", "east-street", "crossroads", "south-street", "south-east-facade", "south-east-shell",
                  "south-east-facade", "south-street", "crossroads", "ford-start", "ford-turn", "ford-near-1",
                  "ford-near-2", "ford-near-3", "ford", "ford-far", "ford-return", "ford-end", *FAR_ROUTE],
    }
    return {"valley": inhabited, "valley.abandoned": abandoned}


# ---------------------------------------------------------------------------------------------------------------------
# Output


def dump(value, indent: int = 0) -> str:
    """JSON with two-space indentation that keeps short objects and arrays of numbers on one line."""
    flat = json.dumps(value, ensure_ascii=False)
    if not isinstance(value, (dict, list)) or (len(flat) + indent <= 118 and not has_objects(value)):
        return flat
    inner = " " * (indent + 2)
    if isinstance(value, dict):
        lines = [f"{inner}{json.dumps(key)}: {dump(item, indent + 2)}" for key, item in value.items()]
        return "{\n" + ",\n".join(lines) + "\n" + " " * indent + "}"
    if all(isinstance(item, (int, float, str)) for item in value):
        return "[" + ", ".join(json.dumps(item) for item in value) + "]"
    if all(isinstance(item, list) and all(isinstance(number, (int, float)) for number in item) for item in value):
        # Positions and polygons fill their lines.
        lines, line = [], ""
        for item in value:
            text = json.dumps(item)
            if line and len(line) + len(text) + 2 > 116 - indent:
                lines.append(line)
                line = ""
            line += (", " if line else "") + text
        return "[\n" + ",\n".join(inner + text for text in [*lines, line]) + "\n" + " " * indent + "]"
    return "[\n" + ",\n".join(inner + dump(item, indent + 2) for item in value) + "\n" + " " * indent + "]"


def has_objects(value) -> bool:
    if isinstance(value, dict):
        return any(isinstance(item, dict) or (isinstance(item, list) and has_objects(item)) for item in value.values())
    return any(isinstance(item, dict) for item in value)


def scene_document(pieces: list[Piece]) -> dict:
    """The geometry as a scene source. The importer joins the objects of one material, so each mesh has its own."""
    materials, objects = [], []

    def add(name: str, surface: str, positions: list, polygons: list) -> None:
        _, colour, roughness = SURFACES[surface]
        materials.append({"name": name, "model": "metallic_roughness", "base_color": list(colour), "metallic": 0.0,
                          "roughness": roughness})
        objects.append({"name": name, "material": name, "positions": positions, "polygons": polygons})

    for surface in used_surfaces(pieces):
        # A swatch for the surface's material; its mesh is not kept.
        add(SURFACES[surface][0], surface, [[0, 0, 0], [0, 0, 1], [1, 0, 1], [1, 0, 0]], [[0, 1, 2, 3]])
    for piece in pieces:
        for part, name, far in mesh_names(piece):
            add(name, part.surface, *part.mesh(False))
            if far is not None:
                add(far, part.surface, *part.mesh(True))
    return {"format": "ludus.scene", "version": 1, "name": "Village construction kit", "materials": materials,
            "objects": objects}


def used_surfaces(pieces: list[Piece]) -> list[str]:
    used = {part.surface for piece in pieces for part in piece.parts}
    return [surface for surface in SURFACES if surface in used]


def scene_text(pieces: list[Piece]) -> str:
    return json.dumps(scene_document(pieces)) + "\n"


def digest(text: str) -> str:
    return hashlib.sha256(text.encode("utf-8")).hexdigest()


def kit_document(pieces: list[Piece], assets: dict) -> dict:
    documents = []
    for piece in pieces:
        low, high = piece.bounds()
        document = {"id": piece.id, "name": piece.name, "role": piece.role, "bounds": {"minimum": low, "maximum": high}}
        if piece.grade:
            document["grade_percent"] = {"minimum": -clean(piece.grade), "maximum": clean(piece.grade)}
        document["styles"] = piece.styles
        if piece.variant_of:
            document["condition"] = piece.condition
            document["variant_of"] = piece.variant_of
        if piece.access is not None:
            document["access"] = [clean(value) for value in piece.access]
        if piece.sockets:
            document["sockets"] = [{"id": identity, "connector": connector,
                                    "position": [clean(value) for value in position], "facing_degrees": facing}
                                   for identity, connector, position, facing in piece.sockets]
        document["parts"] = [{"mesh": assets["meshes"].get(name, ""), "surface": part.surface,
                              "collision": "solid" if part.solid else "none"}
                             for part, name, _ in mesh_names(piece)]
        documents.append(document)
    return {
        "schema": 1,
        "id": "village",
        "connectors": [{"id": identity, "width_metres": width, "clear_height_metres": height}
                       for identity, (width, height) in CONNECTORS.items()],
        "surfaces": [{"id": surface, "material": assets["materials"].get(name, "")}
                     for surface, (name, _, _) in SURFACES.items() if surface in used_surfaces(pieces)],
        "pieces": documents,
    }


def manifest_document(pieces: list[Piece], assets: dict, assemblies: dict) -> dict:
    lods = [{"mesh": assets["meshes"].get(name, ""),
             "levels": [{"mesh": assets["meshes"].get(far, ""), "distance_metres": LOD_METRES}]}
            for piece in pieces for _, name, far in mesh_names(piece) if far is not None]
    return {
        "schema": 1,
        "id": "ludus.village",
        "version": "1.0.0",
        "name": "Ludus village and route kit",
        "profiles": ["native-desktop-1080p60"],
        "dependencies": [],
        "kits": ["village.kit.json"],
        "assemblies": [f"assemblies/{identity}.kitassembly.json" for identity in assemblies],
        "lods": lods,
        "credits": [{"id": "ludus", "title": "Village and route construction kit", "attribution": "The Ludus Project",
                     "source": SOURCE, "license": "MIT", "redistribution": "with_notice",
                     "notice": "notices/LICENSE.txt"}],
    }


def number(value: float) -> str:
    return f"{clean(value):g}"


def triangles(part: Part, coarse: bool) -> int:
    return sum(len(polygon) - 2 for polygon in part.mesh(coarse)[1])


def guide_tables(pieces: list[Piece]) -> str:
    lines = ["| Connector | Clear width | Clear height | Pieces that have it |", "| --- | --- | --- | --- |"]
    for identity, (width, height) in CONNECTORS.items():
        users = [f"`{piece.id}`" for piece in pieces if not piece.variant_of
                 and any(socket[1] == identity for socket in piece.sockets)]
        lines.append(f"| `{identity}` | {number(width)} m | {number(height)} m | {', '.join(users)} |")
    lines += ["", "| Piece | Bounds X × Y × Z (m) | Grade | Sockets | Walkable | Styles | Variants | Triangles, near / far |",
              "| --- | --- | --- | --- | --- | --- | --- | --- |"]
    for piece in pieces:
        if piece.variant_of:
            continue
        low, high = piece.bounds()
        size = " × ".join(number(high[axis] - low[axis]) for axis in range(3))
        grade = f"±{number(piece.grade)} %" if piece.grade else "level"
        sockets = ", ".join(f"`{identity}` ({connector})" for identity, connector, _, _ in piece.sockets) or "none"
        family = [other for other in pieces if other.variant_of == piece.id]
        closed = [other.condition for other in family if piece.access is not None and other.access is None]
        walkable = "no" if piece.access is None else "yes" + "".join(f"; {condition}: no" for condition in closed)
        near = sum(triangles(part, False) for part in piece.parts)
        far = sum(triangles(part, level is not None) for part, _, level in mesh_names(piece))
        lines.append(f"| `{piece.id}` | {size} | {grade} | {sockets} | {walkable} | {', '.join(piece.styles)} | "
                     f"{', '.join(other.condition for other in family) or 'none'} | {near} / {far} |")
    lines += ["", "| Surface | Material | Used by |", "| --- | --- | --- |"]
    for surface, (name, _, _) in SURFACES.items():
        roles = sorted({piece.role for piece in pieces for part in piece.parts if part.surface == surface})
        if roles:
            lines.append(f"| `{surface}` | {name} | {', '.join(roles)} |")
    return "\n".join(lines)


def outputs(assets: dict) -> dict[Path, str]:
    pieces = build_pieces()
    assemblies = build_assemblies()
    files = {
        PACK / "village.kit.json": dump(kit_document(pieces, assets)) + "\n",
        PACK / "environment.pack.json": dump(manifest_document(pieces, assets, assemblies)) + "\n",
    }
    for identity, assembly in assemblies.items():
        files[PACK / "assemblies" / f"{identity}.kitassembly.json"] = dump(assembly) + "\n"
    if GUIDE.is_file():
        text = GUIDE.read_text(encoding="utf-8")
        before, _, rest = text.partition(TABLE_BEGIN)
        _, _, after = rest.partition(TABLE_END)
        files[GUIDE] = f"{before}{TABLE_BEGIN}\n\n{guide_tables(pieces)}\n\n{TABLE_END}{after}"
    return files


def read_assets() -> dict:
    return json.loads(ASSETS.read_text(encoding="utf-8")) if ASSETS.is_file() else {"materials": {}, "meshes": {}}


def write(files: dict[Path, str]) -> None:
    for path, text in files.items():
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(text.encode("utf-8"))


def check(files: dict[Path, str]) -> int:
    stale = [path for path, text in files.items() if not path.is_file() or path.read_text(encoding="utf-8") != text]
    for path in stale:
        print(f"{path.relative_to(REPOSITORY).as_posix()} differs from village_kit.py; build ludus_generate_village_kit",
              file=sys.stderr)
    if read_assets().get("geometry_sha256") != digest(scene_text(build_pieces())):
        print("The geometry changed after it was cooked; run village_kit.py --cook LUDUS_COOK", file=sys.stderr)
        return 1
    return 1 if stale else 0


def cook(cooker: Path) -> None:
    """Import the geometry into an empty project and keep its meshes, the surface materials and their dependencies."""
    pieces = build_pieces()
    text = scene_text(pieces)
    level = "scenes/village.lulevel"
    with tempfile.TemporaryDirectory() as folder:
        project, source = Path(folder, "project"), Path(folder, "source")
        project.mkdir()
        source.mkdir()
        (source / "village.luscene.json").write_bytes(text.encode("utf-8"))
        for arguments in (["new", project, level], ["import", project, level, source, "--entry", "village.luscene.json"]):
            subprocess.run([cooker, "scene", *arguments], check=True, stdout=subprocess.DEVNULL)
        objects = json.loads((project / level).read_text(encoding="utf-8"))["objects"]
        catalog = json.loads((project / "assets" / "catalog.json").read_text(encoding="utf-8"))
        names = {SURFACES[surface][0] for surface in used_surfaces(pieces)}
        assets = {"geometry_sha256": digest(text),
                  "materials": {item["name"]: item["material"] for item in sorted(objects, key=lambda item: item["name"])
                                if item["name"] in names},
                  "meshes": {item["name"]: item["mesh"] for item in sorted(objects, key=lambda item: item["name"])
                             if item["name"] not in names}}
        keep_assets(project, catalog, [*assets["materials"].values(), *assets["meshes"].values()])
    write({ASSETS: json.dumps(assets, indent=2) + "\n"})


def keep_assets(project: Path, catalog: dict, roots: list[str]) -> None:
    """Replace the pack's store with the roots and everything they depend on."""
    kept, pending = {}, list(roots)
    while pending:
        resource = pending.pop()
        if resource not in kept:
            kept[resource] = catalog["resources"][resource]
            pending.extend(kept[resource]["dependencies"])
    store = PACK / "assets"
    if store.is_dir():
        shutil.rmtree(store)
    (store / "objects").mkdir(parents=True)
    for record in kept.values():
        shutil.copyfile(project / record["path"], PACK / record["path"])
    text = json.dumps({"resources": kept, "version": catalog["version"]}, indent=2, sort_keys=True)
    write({store / "catalog.json": text + "\n"})


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--check", action="store_true", help="compare the checked-in files")
    group.add_argument("--cook", type=Path, metavar="COOKER", help="path of ludus-cook")
    arguments = parser.parse_args()
    if arguments.check:
        return check(outputs(read_assets()))
    if arguments.cook is not None:
        cook(arguments.cook.resolve())
    write(outputs(read_assets()))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
