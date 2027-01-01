"""Local, single-person marker provider. Colour identities are fixed across the take."""

import math

from recording import decode
from body import Camera, LANDMARKS, SIDES, rig, vector

# All colours have a saturated channel, distinct from the neutral wardrobe and set.
PALETTE = dict(
    zip(
        LANDMARKS,
        (
            (255, 0, 0),
            (255, 96, 0),
            (255, 190, 0),
            (255, 255, 0),
            (160, 255, 0),
            (0, 255, 0),
            (0, 255, 180),
            (0, 255, 255),
            (0, 135, 255),
            (0, 0, 255),
            (150, 0, 255),
            (255, 0, 255),
        ),
    )
)


def locate(image):
    import numpy as np

    pixels = image.astype(np.int16)
    y, x = np.nonzero((pixels.max(axis=2) > 211) & (pixels.min(axis=2) < 44))
    if len(x) > 50000:
        raise ValueError("Too many marker-coloured pixels. Use a neutral backdrop and smaller markers")
    candidates = pixels[y, x]
    points = {}
    for name, rgb in PALETTE.items():
        match = np.max(np.abs(candidates - rgb), axis=1) <= 40
        if match.sum() < 8:
            continue
        xs, ys = x[match], y[match]
        if np.ptp(xs) > 48 or np.ptp(ys) > 48:
            raise ValueError(f"Ambiguous {name} marker. Remove competing colours or annotate manually")
        clipped = (
            xs.min() == 0 or ys.min() == 0 or xs.max() == image.shape[1] - 1 or ys.max() == image.shape[0] - 1
        )
        points[name] = [float(xs.mean()), float(ys.mean()), 0.0, 0.0 if clipped else 1.0]
    return points


def depth_hints(points, camera, directions):
    """Resolve the two possible depths with authored bend directions, never truth coordinates."""

    def depth(a, b):
        length = math.dist(rig.REST[a][1], rig.REST[b][1])
        projected = math.dist(points[a][:2], points[b][:2]) / camera.scale
        return math.sqrt(max(0, length**2 - projected**2))

    for joint in ("hip", "shoulder"):
        a, b = "left-" + joint, "right-" + joint
        if a in points and b in points:
            half = depth(a, b) * directions[joint] / 2
            points[a][2], points[b][2] = -half, half
        else:
            points.pop(a, None)
            points.pop(b, None)
    for side in SIDES:
        for parent, child in (("hip", "knee"), ("shoulder", "elbow"), ("elbow", "wrist")):
            a, b = side + "-" + parent, side + "-" + child
            if a in points and b in points:
                points[b][2] = points[a][2] + directions[b] * depth(a, b)
            else:
                points.pop(b, None)


def track(path, settings):
    for name, keys in settings["directions"].items():
        if not 1 <= len(keys) <= 256 or keys[0][0] != 0:
            raise ValueError(f"Start {name} depth directions at zero with at most 256 keys")
        previous = -1
        for key in keys:
            start, sign = vector(key, 2, "depth branch")
            if not previous < start <= 30 or sign not in (-1, 1):
                raise ValueError("Order signed depth keys by time and use +1 or -1")
            previous = start
    camera = Camera(settings["calibration"])
    frames = []
    info = {}
    for pts, t, image in decode(path, info, upright_only=True):
        points = locate(image)
        directions = {}
        for name, keys in settings["directions"].items():
            for start, sign in keys:
                if start <= t:
                    directions[name] = sign
        depth_hints(points, camera, directions)
        # A vanished ankle near the image edge is ambiguous. Flag both cases for review.
        for side in SIDES:
            name = side + "-ankle"
            if name not in points or points[name][3] == 0:
                points[name] = None
        frames.append(dict(pts=pts, joints=points))
    return dict(settings, **info, provider="h5-colours-v1", frames=frames)
