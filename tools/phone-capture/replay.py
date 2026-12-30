"""Inspect H5 clamp motion without needing the source media or tracker."""

import json
import math

from body import Camera, LANDMARKS, add, mix, mul, rig, sub, vector


def rotation(q):
    x, y, z, w = mul(q, 1 / math.hypot(*q))
    return (
        (1 - 2 * (y * y + z * z), 2 * (x * y + w * z), 2 * (x * z - w * y)),
        (2 * (x * y - w * z), 1 - 2 * (x * x + z * z), 2 * (y * z + w * x)),
        (2 * (x * z + w * y), 2 * (y * z - w * x), 1 - 2 * (x * x + y * y)),
    )


def seek(motion, seconds):
    """Absolute sampling, including end clamp, independent of any previous cursor."""
    t = min(max(seconds, 0), motion["durationSeconds"])
    index = t * motion["sampleRateHertz"]
    last = len(motion["rootOffsets"]) - 1
    a = min(int(index), last)
    b = min(a + 1, last)
    weight = index - a
    rotations = {}
    for name, track in motion["tracks"].items():
        first, second = track[a], track[b]
        if sum(x * y for x, y in zip(first, second)) < 0:
            second = mul(second, -1)
        rotations[name] = rotation(mix(first, second, weight))
    x, z = motion["travel"]
    travel = mul((x, 0, z), t / motion["durationSeconds"])
    offsets = motion["rootOffsets"]
    return rig.pose(rotations, mul(add(travel, mix(offsets[a], offsets[b], weight)), rig.LEG))


def sole(pose, side):
    marker = rig.SOCKETS[side + "-sole"][2][0]
    return rig.place(pose, side + "-foot", rig.POSITIONS[marker])


def measure(payload, truth):
    motion = json.loads(payload)
    camera = Camera(truth["calibration"])
    errors, displacement, plant_errors, drift, jitter = [], [], [], [], []
    origin = seek(motion, 0)["pelvis"][1]
    duration = motion["durationSeconds"]
    if not 2 <= len(truth["poses"]) <= 1800 or not 1 <= len(truth["marks"]) <= 3600:
        raise ValueError("Supply 2–1800 annotated poses and 1–3600 floor marks")
    start = vector(truth["poses"][0]["pelvis"], 3, "first pelvis")
    if truth["poses"][0]["seconds"] != 0:
        raise ValueError("Annotate the first pose at time zero")
    previous = -1
    for annotation in truth["poses"]:
        (t,) = vector([annotation["seconds"]], 1, "pose time")
        if not previous < t <= duration:
            raise ValueError("Order annotated poses by time inside the take")
        previous = t
        vector(annotation["pelvis"], 3, "pelvis position")
        pose = seek(motion, t)
        for joint, pixel in annotation["pixels"].items():
            if joint not in LANDMARKS:
                raise ValueError(f"Unknown evaluation joint {joint}")
            vector(pixel, 2, "joint pixel")
            errors.append(math.dist(camera.project(pose[joint][1]), pixel))
        displacement.append(math.dist(sub(pose["pelvis"][1], origin), sub(annotation["pelvis"], start)))
    for contact in motion["contacts"]:
        side = contact["socket"].split("-")[0]
        begin, end = contact["beginSeconds"], contact["endSeconds"]
        # Include interpolated samples between keys, where foot slides can be hidden.
        count = math.ceil((end - begin) * 2 * motion["sampleRateHertz"])
        planted = [sole(seek(motion, begin + (end - begin) * i / count), side) for i in range(count + 1)]
        drift.extend(math.dist(point, planted[0]) for point in planted)
    for mark in truth["marks"]:
        (t,) = vector([mark["seconds"]], 1, "mark time")
        if not 0 <= t <= duration:
            raise ValueError("Place each floor mark inside the take")
        vector(mark["metres"], 3, "floor mark")
        plant_errors.append(math.dist(sole(seek(motion, mark["seconds"]), mark["side"]), mark["metres"]))
    # RMS second difference over a declared still hold. No penalty for intentional motion.
    begin, end = vector(truth["hold"], 2, "still interval")
    if not 0 <= begin < end <= duration:
        raise ValueError("Place the still interval inside the take")
    times = [i / motion["sampleRateHertz"] for i in range(len(motion["rootOffsets"]))]
    hold = [seek(motion, t) for t in times if begin <= t <= end]
    for a, b, c in zip(hold, hold[1:], hold[2:]):
        for joint in LANDMARKS:
            jitter.append(math.dist(add(a[joint][1], c[joint][1]), mul(b[joint][1], 2)))
    if not all((errors, displacement, plant_errors, drift, jitter)):
        raise ValueError("Supply pose labels, supports, floor marks and a still hold of at least three keys")
    metrics = dict(
        jointRmsPixels=math.sqrt(sum(e * e for e in errors) / len(errors)),
        rootPeakMm=max(displacement) * 1000,
        plantDriftMm=max(drift) * 1000,
        floorMarkMm=max(plant_errors) * 1000,
        holdJitterMm=math.sqrt(sum(e * e for e in jitter) / len(jitter)) * 1000,
    )
    return {key: round(value, 4) for key, value in metrics.items()}
