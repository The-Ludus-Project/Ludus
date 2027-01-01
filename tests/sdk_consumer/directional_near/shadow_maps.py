"""Analytical rasterization of the shared World / SDK doorway at shadow texel centres."""

from dataclasses import dataclass
import math
from pathlib import Path
import re

import numpy as np


def constant(path, name):
    match = re.search(rf"\b{name} = ([\d.]+)F?;", path.read_text())
    if not match:
        raise ValueError(f"Check {name} in {path} before replaying")
    return float(match[1])


FIXTURE = Path(__file__).with_name("doorway.hpp")
RENDERER = FIXTURE.parents[3] / "modules/graphics/renderer"
WIDTH = int(constant(FIXTURE, "WIDTH"))
HEIGHT = int(constant(FIXTURE, "HEIGHT"))
FOV = constant(FIXTURE, "VERTICAL_FOV_RADIANS")
HALF = constant(FIXTURE, "LANDSCAPE_HALF_METRES")
OPENING = constant(FIXTURE, "OPENING_HALF_WIDTH")
WALL = constant(FIXTURE, "WALL_X")
TOP = constant(FIXTURE, "WALL_TOP")
STEP = constant(RENDERER / "src/directional_near_cascade.cpp", "METRES_PER_TEXEL")
# The split in metres of forward depth that the replayed logs measured. The engine now selects the near tile by the
# distance from the eye (deferred_layout.h), so these are the study's baseline, not the engine's current split.
END = 12.0
BLEND = 2.0
WHOLE = int(constant(RENDERER / "src/internal/raster_mesh_light_shadows.h", "DIRECTIONAL_SHADOW_TEXELS"))
NEAR = WHOLE // 2
INTERIOR = NEAR - 2
DEPTH_MAX = 65535


@dataclass(frozen=True)
class Doorway:
    side: int = 1  # Sun +X, Moon -X
    rise: float = 1
    wall: float = WALL
    base: float = 0
    opening: float = OPENING
    opaque: bool = True

    @property
    def length(self):
        return math.hypot(self.rise, 1)

    def visible(self, x, y, z=0):
        # Independent world rays, as in directional_near_render_tests.cpp.
        height = z + self.side * (self.wall - x) * self.rise
        wall = (height > z) & (height >= self.base) & (height <= self.base + TOP)
        roof_x = x + self.side * (self.base + TOP - z) / self.rise
        roof = np.abs(roof_x - self.wall) <= 0.25
        return 1.0 - (self.opaque & (np.abs(y) <= 4) & (roof | (wall & (np.abs(y) > self.opening))))

    def raster(self, u, v):
        # u=(rise*x-side*z)/length, v=y. Evaluate the projected rectangles,
        # retaining minimum light depth and its d(depth)/du, including the ground.
        s, r, length = self.side, self.rise, self.length
        ground = -s * u / r
        inside = self.opaque & (np.abs(v) <= 4)
        z = s * (r * self.wall - length * u)
        wall = inside & (np.abs(v) > self.opening) & (z >= self.base) & (z <= self.base + TOP)
        roof_x = (length * u + s * (self.base + TOP)) / r
        roof = inside & (np.abs(roof_x - self.wall) <= 0.25)
        depth = ground - np.where(roof, (self.base + TOP) * length / r, 0)
        wall_depth = s * r * u - s * length * self.wall
        front = wall & (wall_depth < depth)
        return np.minimum(depth, np.where(wall, wall_depth, np.inf)), np.where(front, s * r, -s / r)


def compare(depth, slope, offset, receiver, start, span, near=True):
    """renderer_shadow_depth.slang and ProjectShadowCaster, exact receiver positions."""
    stored = np.rint(np.clip((depth - start) / span, 0, 1) * DEPTH_MAX) / DEPTH_MAX
    root = np.rint(126 * np.sqrt(np.minimum(1, np.abs(slope / span)))) / 126
    decoded = np.sign(slope) * root**2
    tolerance = 2 / DEPTH_MAX + np.abs(offset) * (2 * root + 0.5 / 126) * (0.5 / 126) if near else 0.001
    return (receiver - start) / span - tolerance <= stored + decoded * offset


def snap(value, step):
    return math.floor(value / step + 0.5) * step


@dataclass(frozen=True)
class Tile:
    u: float
    v: float
    du: float
    dv: float
    start: float
    span: float
    width: int = INTERIOR
    height: int = INTERIOR
    near: bool = True

    def sample(self, scene, x, y, z=0, warp=0.0):
        # Projective allocation on the same square. The near side retains the
        # full width, the far side uses a narrower strip. Invert at each tap.
        u = (x * scene.rise - scene.side * z) / scene.length
        radius = self.du * self.width / 2
        a = (u - self.u + radius) / (2 * radius)
        divisor = 1 + warp * a
        tx = self.width * a * (1 + warp) / divisor - 0.5
        ty = (y - self.v) / (self.dv * divisor) + (self.height - 1) / 2
        fx, fy = tx - np.floor(tx), ty - np.floor(ty)
        visible = np.zeros_like(tx, dtype=float)
        for i, j in ((0, 0), (1, 0), (0, 1), (1, 1)):
            ix = np.clip(np.floor(tx) + i, 0, self.width - 1)
            iy = np.clip(np.floor(ty) + j, 0, self.height - 1)
            fraction = (ix + 0.5) / self.width
            local = fraction / (1 + warp * (1 - fraction))
            tap_u = self.u + radius * (2 * local - 1)
            tap_v = self.v + (iy - (self.height - 1) / 2) * self.dv * (1 + warp * local)
            depth, slope = scene.raster(tap_u, tap_v)
            # All caster planes are invariant along Y. Convert the exact U
            # separation to units of the local derivative before quantization.
            step = self.du * (1 + warp * local) ** 2 / (1 + warp)
            passed = compare(
                depth,
                slope * step,
                (u - tap_u) / step,
                -(scene.side * x + scene.rise * z) / scene.length,
                self.start,
                self.span,
                self.near,
            )
            visible += passed * (fx if i else 1 - fx) * (fy if j else 1 - fy)
        return visible

    def fits(self, depth, fov):
        corner = math.hypot(1, math.tan(fov / 2) * math.hypot(1, WIDTH / HEIGHT))
        return depth * corner <= (self.width / 2 - 16 - 2) * self.du


def whole(scene, width=WHOLE):
    # BuildDirectionalShadowMatrix with one gutter on each side.
    r, length, top = scene.rise, scene.length, scene.base + TOP
    step = 2 * HALF / (min(width, WHOLE) - 4)
    du = ((2 * HALF * r + top) / length + 2 * step) / (width - 2)
    dv = (2 * HALF + 2 * step) / (WHOLE - 2)
    return Tile(
        snap(-scene.side * top / (2 * length), step),
        0,
        du,
        dv,
        -(HALF + r * top) / length - step,
        (2 * HALF + r * top) / length + 2 * step,
        width - 2,
        WHOLE - 2,
        False,
    )


def stabilized(scene, eye, step=STEP):
    x, y, z = eye
    u = snap((scene.rise * x - scene.side * z) / scene.length, 32 * step)
    radius = INTERIOR * step / 2
    # The Z slab limits the near depth interval for these flat worlds.
    end = (-scene.side * u + radius) / scene.rise + step
    span = (2 * radius + (scene.base + TOP) * scene.length) / scene.rise + 2 * step
    return Tile(u, snap(y, 32 * step), step, step, end - span, span)


def blend(depth, end):
    t = np.clip((depth - end + BLEND) / BLEND, 0, 1)
    return t * t * (3 - 2 * t)
