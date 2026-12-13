"""Isolate comparison bias, missed caster coverage and split loss on a sloping receiver."""

import math

import numpy as np

from shadow_maps import DEPTH_MAX, END, STEP, blend, compare


def contact(rise, gap):
    # Section through a wall perpendicular to X, above z = 0.5 x. Move it
    # through one light texel. Both Y taps on each side give the same depth.
    slope = 0.5
    length = math.hypot(1, rise)
    scale = (rise - slope) / length
    ground_gradient = -(1 + slope * rise) / (rise - slope)
    phase = np.arange(64)[:, None] / 64
    wall_x = phase * STEP / scale
    distance = np.linspace(-0.2, 2, 2201)
    x = wall_x - distance
    u = scale * x
    receiver = ground_gradient * u
    # Intersect each receiver ray with the independent vertical segment.
    hit = (rise - slope) * distance
    blocked = (hit >= gap) & (hit <= 1) & (distance > 0)
    # Fixed conservative light-depth window for the local inclined patch.
    span = 128
    start = -span / 2
    coverage = np.zeros_like(receiver)
    visible = {name: np.zeros_like(receiver) for name in ("caster", "plane")}
    acne = {name: np.zeros_like(receiver) for name in visible}
    for i in (0, 1):
        center = (np.floor(u / STEP - 0.5) + 0.5 + i) * STEP
        offset = (u - center) / STEP
        weight = 1 - np.abs(offset)
        ground = ground_gradient * center
        wall = rise * center - length * wall_x
        covered = (center <= wall_x * scale - gap / length) & (center >= wall_x * scale - 1 / length)
        coverage += weight * covered
        # Thanks to Dou et al., Adaptive Depth Bias for Shadow Maps, JCGT
        # https://jcgt.org/published/0003/04/08/paper-lowres.pdf
        # 3(4), §§2–3. Estimate the receiver plane at the sampled centre.
        # Use a fixed two-code epsilon to isolate the change of plane.
        for has_wall in (False, True):
            front = covered & has_wall
            depth = np.where(front, wall, ground)
            gradient = np.where(front, rise, ground_gradient)
            caster = compare(depth, gradient * STEP, offset, receiver, start, span)
            stored = np.rint((depth - start) * DEPTH_MAX / span)
            estimate = receiver - ground_gradient * STEP * offset
            plane = (estimate - start) * DEPTH_MAX / span - 2 <= stored
            for name, passed in (("caster", caster), ("plane", plane)):
                if has_wall:
                    visible[name] += weight * passed
                else:
                    acne[name] += weight * ~passed

    result = dict(rise=rise, gap=gap, missed=float(np.mean(coverage[:, blocked] < 0.5)))
    for name, values in visible.items():
        shadow = values[:, blocked] < 0.5
        present = shadow.any(axis=1)
        # Missing contours are failures, never zero-distance contacts.
        inset = distance[blocked][shadow[present].argmax(axis=1)] - gap / (rise - slope)
        result[name] = dict(
            false_shadow=float(acne[name].mean()),
            lost=int((~present).sum()),
            detach=float(inset.max()) if inset.size else None,
            mae=float(np.abs(values - (~blocked)).mean()),
            overlap=[
                float((values[:, blocked] * (1 - t) + t).mean()) for t in blend(np.array([9, 10, 11, 12]), END)
            ],
        )
    return result


def thin_blocker():
    # Thanks to Lecocq, Marvie, Sourimant and Gautron, Sub Pixel Shadow
    # Mapping (I3D 2014). https://jmarvie.com/publication/2014_03_i3d/sub-pixel-shadow-mapping/
    # Bound this control to one interval per texel.
    # Move a wall segment narrower than a texel across a fixed receiver
    # stencil that follows its true shadow, so the oracle never changes.
    left = np.arange(256)[:, None] * STEP / 256
    right = left + STEP * 0.2
    offset = np.linspace(-0.25, 0.45, 141)
    truth = (offset >= 0) & (offset <= 0.2)
    probes = left + offset * STEP
    result = {}
    for name, step in (("centre", STEP), ("interval", STEP), ("equal_bytes", STEP * 2)):
        origin = np.floor(probes / step) * step
        if name == "centre":
            # Same two bilinear taps as contact(), with comparison bias removed.
            lower = (np.floor(probes / step - 0.5) + 0.5) * step
            fraction = (probes - lower) / step
            blocked = ((lower >= left) & (lower <= right)) * (1 - fraction)
            blocked += ((lower + step >= left) & (lower + step <= right)) * fraction
        else:
            intersects = (origin <= right) & (origin + step >= left)
            low = np.floor(np.clip((left - origin) / step, 0, 1) * 255)
            high = np.ceil(np.clip((right - origin) / step, 0, 1) * 255)
            local = (probes - origin) / step * 255
            blocked = (intersects & (low <= local) & (local <= high)).astype(float)
        result[name] = dict(
            mae=float(np.abs(blocked - truth).mean()),
            missed=int((blocked[:, truth].max(axis=1) < 0.5).sum()),
            flicker=float(np.abs(np.diff(blocked, axis=0)).mean()),
        )
    return result
