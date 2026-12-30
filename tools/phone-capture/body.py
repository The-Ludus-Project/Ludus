"""Fit one fixed, weak-perspective camera's body observations to the H5 neutral rig."""

import bisect
import hashlib
import importlib.util
import json
import math
from statistics import median
from pathlib import Path

# Reuse the authoring rig's rest frames, local offsets, sole markers and pose evaluator.
RIG = Path(__file__).resolve().parents[2] / "tests/scenes/characters/neutral-human"
_spec = importlib.util.spec_from_file_location("neutral_rig", RIG / "generate_rig.py")
rig = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(rig)
SIDES = ("left", "right")
LIMBS = ("hip", "knee", "ankle", "shoulder", "elbow", "wrist")
LANDMARKS = tuple(f"{side}-{joint}" for side in SIDES for joint in LIMBS)
IDENTITY = rig.turn()
MAX_SAMPLES = 256
MAX_BYTES = 256 * 1024
MAX_GAP = 0.25
MIN_CONFIDENCE = 0.5
add, sub, mul = rig.add, rig.subtract, rig.scale
compose, inverse = rig.multiply, rig.transpose


def vector(values, size, label):
    if (
        not isinstance(values, (tuple, list))
        or len(values) != size
        or any(type(x) not in (int, float) or not math.isfinite(x) or abs(x) > 1e6 for x in values)
    ):
        raise ValueError(f"Supply {size} finite numbers for {label}")
    return values


def unit(v):
    if rig.dot(v, v) < 1e-12:
        raise ValueError("Coincident landmarks. Separate the joints or choose another reference pose")
    return rig.normalize(v)


def mix(a, b, t):
    return add(mul(a, 1 - t), mul(b, t))


def sample(keys, time, gap=None):
    i = bisect.bisect_left(keys, time, key=lambda key: key[0])
    if i < len(keys) and abs(keys[i][0] - time) < 1e-9:
        return keys[i][1]
    if i == 0 or i == len(keys):
        if gap and abs(keys[0 if not i else -1][0] - time) > gap:
            raise ValueError(f"Missing endpoint at {time:.3f} s. Add a key or trim the take")
        return keys[0 if not i else -1][1]
    start, a = keys[i - 1]
    end, b = keys[i]
    if gap and end - start > gap + 1e-9:
        raise ValueError(f"Gap from {start:.3f} to {end:.3f} s. Supply a manual key or split the take")
    return mix(a, b, (time - start) / (end - start))


class Camera:
    """The two floor marks specify the image origin and the positive X axis."""

    def __init__(self, calibration):
        self.origin = vector(calibration["originPixel"], 2, "floor origin")
        axis = sub(vector(calibration["rightPixel"], 2, "second floor mark"), self.origin)
        (distance,) = vector([calibration["distanceMetres"]], 1, "floor distance")
        if distance < 0.001 or math.hypot(*axis) < 1:
            raise ValueError("Separate the two floor marks and enter a positive distance")
        self.scale = math.hypot(*axis) / distance
        self.right = mul(axis, 1 / math.hypot(*axis))
        self.up = self.right[1], -self.right[0]

    def unproject(self, point):
        x, y = mul(sub(point[:2], self.origin), 1 / self.scale)
        return (x * self.right[0] + y * self.right[1], x * self.up[0] + y * self.up[1], point[2])

    def project(self, point):
        return add(self.origin, mul(add(mul(self.right, point[0]), mul(self.up, point[1])), self.scale))


def observations(take, camera):
    width, height = take["size"]
    if any(type(v) is not int or not 1 <= v <= 4096 for v in (width, height)):
        raise ValueError("Use upright images up to 4096 pixels per side")
    num, den = take["timeBase"]
    if any(type(v) is not int or not 0 < v <= 10**9 for v in (num, den)):
        raise ValueError("Use positive integer time base components")
    frames = take["frames"]
    if not 2 <= len(frames) <= 1800:
        raise ValueError("Trim to 2–1800 frames")
    keys = {name: [] for name in LANDMARKS}
    flags = []
    previous = -1
    for frame in frames:
        pts = frame["pts"]
        if type(pts) is not int or abs(pts) >= 2**63:
            raise ValueError("Use signed 64-bit integer presentation timestamps")
        t = (pts - frames[0]["pts"]) * num / den
        if not previous < t <= 30:
            raise ValueError("Split at timestamp discontinuities and trim to 30 seconds")
        previous = t
        for name in LANDMARKS:
            point = frame["joints"].get(name)
            if point is None:
                flags.append(
                    [pts, name, "cropped or occluded foot" if name.endswith("ankle") else "occluded"]
                )
                continue
            x, y, depth, confidence = vector(point, 4, f"{name} at PTS {pts}")
            if not 0 <= confidence <= 1:
                raise ValueError(f"Set confidence for {name} at PTS {pts} between zero and one")
            if not (0 <= x < width and 0 <= y < height):
                flags.append([pts, name, "cropped foot" if name.endswith("ankle") else "cropped"])
            elif confidence < MIN_CONFIDENCE:
                flags.append([pts, name, "occluded"])
            else:
                keys[name].append((t, camera.unproject((x, y, depth))))
    if any(not values or values[0][0] != 0 for values in keys.values()):
        raise ValueError("Start with a fully visible reference pose including both feet")
    for name, values in keys.items():
        if any(b[0] - a[0] > MAX_GAP + 1e-9 for a, b in zip(values, values[1:])):
            raise ValueError(f"Gap over {MAX_GAP} s in {name}. Add manual keys or split the take")
    return keys, previous, flags


def swing(start, end):
    a, b = unit(start), unit(end)
    axis = rig.cross(a, b)
    cosine = rig.dot(a, b)
    if rig.dot(axis, axis) < 1e-12:
        if cosine < 0:
            raise ValueError("Ambiguous half turn. Check the limb depth and left/right labels")
        return IDENTITY
    return rig.rotate_about(unit(axis), math.atan2(math.hypot(*axis), cosine))


def yaw(points, joint):
    x, _, z = sub(points["left-" + joint], points["right-" + joint])
    if math.hypot(x, z) < 0.02:
        raise ValueError(f"Add depth hints to separate the two {joint} landmarks")
    return math.atan2(-z, x)


def pin_knee(hip, knee, ankle, side):
    """Intersect two fixed-length bones in the observed bend plane."""
    a, b, c = [rig.REST[side + "-" + joint][1] for joint in ("hip", "knee", "ankle")]
    upper, lower = math.dist(a, b), math.dist(b, c)
    length = math.dist(ankle, hip)
    if not abs(upper - lower) < length <= upper + lower + 1e-6:
        raise ValueError(f"Unreachable {side} plant. Move the path, lower the hips or release the contact")
    along = unit(sub(ankle, hip))
    bend = sub(knee, hip)
    normal = unit(sub(bend, mul(along, rig.dot(along, bend))))
    x = (upper**2 - lower**2 + length**2) / (2 * length)
    return add(hip, add(mul(along, x), mul(normal, math.sqrt(max(0, upper**2 - x**2)))))


def fit(points, offset, reference, plants):
    pelvis = rig.turn(y=yaw(points, "hip") - yaw(reference, "hip"))
    shoulders = rig.turn(y=yaw(points, "shoulder") - yaw(reference, "shoulder"))
    rotations = {"pelvis": pelvis, "chest": compose(inverse(pelvis), shoulders)}
    frames = rig.pose(rotations, offset)
    for side in SIDES:
        for chain in (("hip", "knee", "ankle"), ("shoulder", "elbow", "wrist")):
            top, middle, tip = (side + "-" + joint for joint in chain)
            targets = [points[top], points[middle], points[tip]]
            if top.endswith("hip") and side in plants:
                targets[0] = frames[top][1]
                targets[2] = plants[side]
                targets[1] = pin_knee(*targets, side)
            parent = frames[rig.PARENTS[top]][0]
            for i, joint in enumerate((top, middle)):
                child = (middle, tip)[i]
                base = compose(parent, rig.LOCAL[joint][0])
                goal = rig.apply(inverse(base), sub(targets[i + 1], targets[i]))
                rotations[joint] = swing(rig.LOCAL[child][1], goal)
                parent = compose(base, rotations[joint])
            if tip.endswith("ankle"):
                rotations[tip] = compose(inverse(compose(parent, rig.LOCAL[tip][0])), rig.REST[tip][0])
    return rotations


def smooth_path(keys):
    """Damp single-frame tracking noise without changing the trim or the time grid."""
    for name, channel in keys.items():
        filtered = channel.copy()
        for i in range(1, len(channel) - 1):
            start, a = channel[i - 1]
            t, point = channel[i]
            end, b = channel[i + 1]
            if end - start <= MAX_GAP:
                predicted = mix(a, b, (t - start) / (end - start))
                filtered[i] = (t, mix(point, predicted, 0.5))
        keys[name] = filtered


def bake(take, clean):
    if (
        type(take["schema"]) is not int
        or take["schema"] != 1
        or not isinstance(take["subject"], str)
        or not take["subject"].strip()
    ):
        raise ValueError("Choose one subject and version 1 observations")
    camera = Camera(take["calibration"])
    keys, duration, flags = observations(take, camera)
    rate = take["rate"]
    if type(rate) is not int or not 1 <= rate <= 120:
        raise ValueError("Choose an integer rate from 1 to 120 Hz")
    count = round(duration * rate)
    if not 1 <= count < MAX_SAMPLES or abs(count / rate - duration) > 1e-7:
        raise ValueError("Trim to 1–255 whole output intervals or change the sample rate")
    reference = {joint: values[0][1] for joint, values in keys.items()}
    edits = take["edits"] if clean else {}
    if type(edits.get("smooth", False)) is not bool:
        raise ValueError("Use true or false for smoothing")
    if edits.get("smooth", False):
        smooth_path(keys)
    (floor,) = vector([edits.get("floorMetres", 0)], 1, "floor correction")
    path = [
        (t, (x, y, z)) for t, x, y, z in (vector(key, 4, "path correction") for key in edits.get("path", []))
    ]
    if any(not 0 <= t <= duration or (i and t <= path[i - 1][0]) for i, (t, _) in enumerate(path)):
        raise ValueError("Order unique path keys in take seconds inside the trim")
    supports = []
    contacts = []
    for side, start, end in take["supports"]:
        vector([start, end], 2, "support times")
        if (
            side not in SIDES
            or not 0 <= start < end <= duration
            or len(contacts) >= 16
            or any(s == side and start <= b and end >= a for s, a, b, _ in supports)
        ):
            raise ValueError("Specify up to 16 disjoint left/right foot supports inside the trim")
        name = side + "-ankle"
        # The first support instant may lie between a swinging foot and a planted sample.
        # Estimate the anchor from actual visible keys inside the contact only.
        visible = [point for t, point in keys[name] if start <= t <= end]
        if not visible:
            raise ValueError(f"Add a visible {name} key during support at {start:.3f}–{end:.3f} s")
        x, _, z = (median(axis) for axis in zip(*visible))
        supports.append((side, start, end, (x, rig.REST[name][1][1], z)))
        contacts.append(dict(socket=side + "-sole", beginSeconds=start, endSeconds=end, ground=True))
    offsets, rotations = [], []
    for i in range(count + 1):
        t = i / rate
        points = {}
        for name, channel in keys.items():
            try:
                points[name] = sample(channel, t, MAX_GAP)
            except ValueError as error:
                raise ValueError(f"{name}: {error}") from error
        # Hip midpoint is below the H5 pelvis. Keep absolute travel separate from pose.
        hips = mix(points["left-hip"], points["right-hip"], 0.5)
        offset = sub(hips, mix(rig.REST["left-hip"][1], rig.REST["right-hip"][1], 0.5))
        offset = add(offset, (0, -floor, 0))
        if path:
            offset = add(offset, sample(path, t))
        plants = {side: goal for side, a, b, goal in supports if clean and a <= t <= b}
        try:
            rotations.append(fit(points, offset, reference, plants))
        except ValueError as error:
            raise ValueError(f"At {t:.3f} s: {error}") from error
        offsets.append(mul(offset, 1 / rig.LEG))
    travel = sub(offsets[-1], offsets[0])
    travel = (travel[0], 0, travel[2])
    residual = [sub(offset, mul(travel, i / count)) for i, offset in enumerate(offsets)]
    if max(math.hypot(*v) for v in [travel, *residual]) > 10:
        raise ValueError("Recenter the floor origin or shorten the path to ten leg lengths")
    motion = rig.make_document(
        "body-take", 4555, rotations, residual, rate, count, "clamp", contacts=contacts
    )
    # The H5 clip identity must change even when the same take is edited in place.
    motion["travel"] = [travel[0], travel[2]]
    revision = hashlib.sha256(json.dumps(motion, allow_nan=False, sort_keys=True).encode()).digest()
    motion.update(
        revision=int.from_bytes(revision[:6], "big") or 1,
        attribution="Local body take",
        license="Permission required",
    )
    payload = json.dumps(motion, allow_nan=False, separators=(",", ":")).encode()
    if len(payload) > MAX_BYTES:
        raise ValueError("Lower the bake rate to fit the H5 motion byte limit")
    return payload, flags
