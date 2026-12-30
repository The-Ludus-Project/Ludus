#!/usr/bin/env python3
"""Author the H5 rig, skin and motions of the neutral mannequin.

Run it to rewrite rig.json, rig-skin.json and motions/*.json, or with --check to compare them. The weights come from the
vertex rings of mesh.json, the distant level removes whole rings, and each motion solves its planted feet or
held hand on the neutral skeleton. Rotations are stored relative to the rest pose, so the engine can cook them
for another build. Contract: docs/architecture/human-character-generation.md#h5-skeleton-and-skinning.
"""

import argparse
import hashlib
import json
import math
import pathlib
import sys

HERE = pathlib.Path(__file__).resolve().parent
ATTRIBUTION = "Original Ludus mannequin rig, Copyright (c) 2026 Alegruz"
LICENSE = "MIT (retain copyright and permission notice from LICENSE)"
FORWARD = (0.0, 0.0, 1.0)
UP = (0.0, 1.0, 0.0)
WEIGHT_DIGITS = 4
TORSO_RING = 12
LIMB_RING = 8

FAMILY = json.loads((HERE / "family.json").read_text(encoding="utf-8"))
MESH = json.loads((HERE / "mesh.json").read_text(encoding="utf-8"))
POSITIONS = [tuple(point) for point in MESH["positions"]]
GUIDES = {name: tuple(guide["position"]) for name, guide in FAMILY["guides"].items()}
PARENTS = {name: guide["parent"] for name, guide in FAMILY["guides"].items()}

# Depth-first order. The numbers are persistent joint IDs: never renumber or reuse one.
JOINTS = {
    "pelvis": (1, "spine", FORWARD, (0, 0, 0)),
    "spine": (2, "chest", FORWARD, (0, 0, 0)),
    "chest": (3, "neck", FORWARD, (0, 0, 0)),
    "neck": (4, "head", FORWARD, (0, 0, 0)),
    "head": (5, "", FORWARD, (0, 0, 0)),
}
for side, base in (("left", 6), ("right", 10)):
    JOINTS[f"{side}-shoulder"] = (base, f"{side}-elbow", FORWARD, (0, 0, 0))
    JOINTS[f"{side}-elbow"] = (base + 1, f"{side}-wrist", FORWARD, (0, 0, 0))
    JOINTS[f"{side}-wrist"] = (base + 2, f"{side}-hand", FORWARD, (0, 0, 0))
    JOINTS[f"{side}-hand"] = (base + 3, "", FORWARD, (0, 0, 0))
for side, base in (("left", 14), ("right", 18)):
    # The knee turns about an axis 6 mm behind the guide at the centre of the leg.
    JOINTS[f"{side}-hip"] = (base, f"{side}-knee", FORWARD, (0, 0, 0))
    JOINTS[f"{side}-knee"] = (base + 1, f"{side}-ankle", FORWARD, (0, 0, -0.006))
    JOINTS[f"{side}-ankle"] = (base + 2, f"{side}-foot", UP, (0, 0, 0))
    JOINTS[f"{side}-foot"] = (base + 3, "", UP, (0, 0, 0))

SOCKETS = {
    "crown": (101, "head", [190], (0, 0, 0)),
    "back": (102, "chest", [66], (0, 0, 0)),
    "belt": (103, "pelvis", [18], (0, 0, 0)),
    "left-grip": (104, "left-hand", [321, 323, 325, 327], (0, 0, 0)),
    "right-grip": (105, "right-hand", [459, 461, 463, 465], (0, 0, 0)),
    "left-sole": (106, "left-foot", [272], (0, 0, 0)),
    "right-sole": (107, "right-foot", [410], (0, 0, 0)),
}


def add(a, b):
    return tuple(x + y for x, y in zip(a, b))


def subtract(a, b):
    return tuple(x - y for x, y in zip(a, b))


def scale(a, factor):
    return tuple(x * factor for x in a)


def dot(a, b):
    # Written out: Python 3.12 made sum() compensated, and the stored bytes must not depend on the interpreter.
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def normalize(a):
    return scale(a, 1 / math.sqrt(dot(a, a)))


def make_frame(direction, pole):
    """Columns X, Y, Z: Y along the bone, Z as close to the pole as possible."""
    y = normalize(direction)
    x = normalize(cross(y, pole))
    return (x, y, cross(x, y))


def apply(frame, vector):
    return tuple(dot((frame[0][r], frame[1][r], frame[2][r]), vector) for r in range(3))


def transpose(frame):
    return tuple(tuple(frame[c][r] for c in range(3)) for r in range(3))


def multiply(a, b):
    return tuple(apply(a, column) for column in b)


def rotate_about(axis, angle):
    """Rotation matrix columns for a turn about a unit axis."""
    c, s = math.cos(angle), math.sin(angle)
    columns = []
    for basis in ((1, 0, 0), (0, 1, 0), (0, 0, 1)):
        columns.append(
            add(add(scale(basis, c), scale(cross(axis, basis), s)), scale(axis, dot(axis, basis) * (1 - c)))
        )
    return tuple(columns)


def to_quaternion(frame):
    # Adding zero turns a rounded -0.0 into 0.0.
    x, y, z = frame
    trace = x[0] + y[1] + z[2]
    if trace <= 0:
        # For overhead reaches and half turns, recover the largest vector component
        # first. The scalar component can vanish, so do not divide by it here.
        i = max(range(3), key=lambda axis: frame[axis][axis])
        j, k = (i + 1) % 3, (i + 2) % 3
        s = 2 * math.sqrt(1 + frame[i][i] - frame[j][j] - frame[k][k])
        xyz = [0.0, 0.0, 0.0]
        xyz[i] = s / 4
        xyz[j] = (frame[i][j] + frame[j][i]) / s
        xyz[k] = (frame[i][k] + frame[k][i]) / s
        w = (frame[j][k] - frame[k][j]) / s
        return [round(v, 7) + 0.0 for v in (*xyz, w)]
    s = math.sqrt(trace + 1) * 2
    return [round(v, 7) + 0.0 for v in ((y[2] - z[1]) / s, (z[0] - x[2]) / s, (x[1] - y[0]) / s, s / 4)]


REST = {}
for name, (_, aim, pole, offset) in JOINTS.items():
    direction = subtract(GUIDES[aim], GUIDES[name]) if aim else subtract(GUIDES[name], GUIDES[PARENTS[name]])
    frame = make_frame(direction, pole)
    REST[name] = (frame, add(GUIDES[name], apply(frame, offset)))
LOCAL = {}
for name in JOINTS:
    parent = PARENTS[name]
    if parent:
        inverse = transpose(REST[parent][0])
        LOCAL[name] = (multiply(inverse, REST[name][0]), apply(inverse, subtract(REST[name][1], REST[parent][1])))
    else:
        LOCAL[name] = REST[name]


def length(a, b):
    return math.sqrt(dot(subtract(a, b), subtract(a, b)))


LEG = length(REST["left-hip"][1], REST["left-knee"][1]) + length(REST["left-knee"][1], REST["left-ankle"][1])


def pose(deltas, pelvis_offset):
    """Component frames for rest-relative local rotations; pelvis_offset is in metres."""
    result = {}
    for name in JOINTS:
        rotation, translation = LOCAL[name]
        rotation = multiply(rotation, deltas.get(name, ((1, 0, 0), (0, 1, 0), (0, 0, 1))))
        parent = PARENTS[name]
        if parent:
            frame, origin = result[parent]
            result[name] = (multiply(frame, rotation), add(origin, apply(frame, translation)))
        else:
            result[name] = (rotation, add(translation, pelvis_offset))
    return result


def place(frames, joint, rest_point):
    """A point fixed to a joint at rest, in the posed component space."""
    frame, origin = REST[joint]
    local = apply(transpose(frame), subtract(rest_point, origin))
    return add(frames[joint][1], apply(frames[joint][0], local))


def solve(residual, guess):
    """Newton's method with a numerical Jacobian for three equations in three angles."""
    angles = list(guess)
    step = 1e-6
    for _ in range(60):
        value = residual(angles)
        if max(abs(v) for v in value) < 1e-12:
            return angles
        columns = []
        for i in range(3):
            moved = list(angles)
            moved[i] += step
            columns.append(scale(subtract(residual(moved), value), 1 / step))
        determinant = dot(columns[0], cross(columns[1], columns[2]))
        target = scale(value, -1)
        delta = (
            dot(target, cross(columns[1], columns[2])) / determinant,
            dot(columns[0], cross(target, columns[2])) / determinant,
            dot(columns[0], cross(columns[1], target)) / determinant,
        )
        angles = [a + d for a, d in zip(angles, delta)]
    raise ValueError("the pose has no solution near the guess")


X_AXIS, Y_AXIS, Z_AXIS = (1, 0, 0), (0, 1, 0), (0, 0, 1)

# --- Skin -----------------------------------------------------------------------------------------------------


def ring(first, count):
    return range(first, first + count)


def make_weights():
    weights = [None] * len(POSITIONS)

    def assign(vertices, **parts):
        for vertex in vertices:
            weights[vertex] = {name.replace("_", "-"): value for name, value in parts.items()}

    def assign_shoulders(vertices, base, share):
        for vertex in vertices:
            x = POSITIONS[vertex][0]
            t = min(max((abs(x) - 0.08) / 0.12, 0), 1)
            shoulder = share * t * t * (3 - 2 * t)
            parts = {name: value * (1 - shoulder) for name, value in base.items()}
            if shoulder > 0:
                parts["left-shoulder" if x > 0 else "right-shoulder"] = shoulder
            weights[vertex] = parts

    # The hips reach into the lowest torso ring; everything above follows the spine.
    for vertex in ring(0, TORSO_RING):
        x = POSITIONS[vertex][0]
        hip = 0.35 * min(abs(x) / 0.12, 1)
        weights[vertex] = {"pelvis": 1 - hip}
        if hip > 0:
            weights[vertex]["left-hip" if x > 0 else "right-hip"] = hip
    assign(ring(12, TORSO_RING), pelvis=1)
    assign(ring(24, TORSO_RING), pelvis=0.6, spine=0.4)
    assign(ring(36, TORSO_RING), pelvis=0.2, spine=0.8)
    assign(ring(48, TORSO_RING), spine=0.8, chest=0.2)
    assign_shoulders(ring(60, TORSO_RING), {"spine": 0.3, "chest": 0.7}, 0.3)
    assign_shoulders(range(72, 94), {"chest": 1}, 0.6)
    assign(ring(94, TORSO_RING), chest=0.6, neck=0.4)
    assign(ring(106, TORSO_RING), neck=1)
    assign(ring(118, TORSO_RING), neck=0.5, head=0.5)
    assign(range(130, 191), head=1)
    weights[191] = {"pelvis": 0.7, "left-hip": 0.15, "right-hip": 0.15}

    for side, leg, arm in (("left", 192, 273), ("right", 330, 411)):
        hip, knee, ankle, foot = (f"{side}-{part}" for part in ("hip", "knee", "ankle", "foot"))
        shoulder, elbow, wrist, hand = (f"{side}-{part}" for part in ("shoulder", "elbow", "wrist", "hand"))
        for index, parts in enumerate(
            (
                {hip: 0.75, "pelvis": 0.25},
                {hip: 1},
                {hip: 0.65, knee: 0.35},
                {hip: 0.25, knee: 0.75},
                {knee: 1},
                {knee: 1},
                {knee: 0.5, ankle: 0.5},
            )
        ):
            for vertex in ring(leg + index * LIMB_RING, LIMB_RING):
                weights[vertex] = dict(parts)
        for vertex in range(leg + 7 * LIMB_RING, leg + 10 * LIMB_RING):
            toe = min(max((POSITIONS[vertex][2] - 0.06) / 0.09, 0), 1)
            weights[vertex] = {ankle: 1 - toe, foot: toe} if toe > 0 else {ankle: 1}
        weights[leg + 10 * LIMB_RING] = {ankle: 1}
        for index, parts in enumerate(
            (
                {shoulder: 0.8, "chest": 0.2},
                {shoulder: 1},
                {shoulder: 0.5, elbow: 0.5},
                {elbow: 1},
                {elbow: 0.5, wrist: 0.5},
                {wrist: 0.8, hand: 0.2},
                {hand: 1},
            )
        ):
            for vertex in ring(arm + index * LIMB_RING, LIMB_RING):
                weights[vertex] = dict(parts)
        weights[arm + 7 * LIMB_RING] = {hand: 1}
    return weights


def round_weights(parts):
    """Round to four digits and give the remainder to the largest influence, so every sum is exactly one."""
    unit = 10**WEIGHT_DIGITS
    counts = {name: round(value * unit) for name, value in parts.items() if round(value * unit) > 0}
    largest = max(counts, key=lambda name: counts[name])
    counts[largest] += unit - sum(counts.values())
    return {name: count / unit for name, count in counts.items()}


# The distant level removes these rings and collapses each vertex onto the same column of a neighbour.
REMOVED_RINGS = [(24, 12, 36), (48, 12, 60), (166, 12, 154)]
for leg, arm in ((192, 273), (330, 411)):
    REMOVED_RINGS += [(leg + 8, 8, leg), (leg + 40, 8, leg + 48), (arm + 8, 8, arm)]
    REMOVED_RINGS += [(arm + 24, 8, arm + 32), (leg + 56, 8, leg + 64)]


def make_level():
    collapse = list(range(len(POSITIONS)))
    for first, count, target in REMOVED_RINGS:
        for column in range(count):
            collapse[first + column] = target + column
    triangles = []
    for face in MESH["triangles"]:
        moved = [collapse[vertex] for vertex in face]
        if len(set(moved)) == 3:
            triangles.append(moved)
    return triangles


# --- Motions ---------------------------------------------------------------------------------------------------


def turn(x=0.0, y=0.0, z=0.0):
    """A rest-relative rotation: twist about the bone, swing about Z, then bend about X.

    Bending last keeps the swing regular for a limb raised towards its pole.
    """
    return multiply(multiply(rotate_about(X_AXIS, x), rotate_about(Z_AXIS, z)), rotate_about(Y_AXIS, y))


def make_track(samples):
    return {name: [to_quaternion(sample[name]) for sample in samples] for name in samples[0]}


def smooth(t):
    t = min(max(t, 0), 1)
    return t * t * (3 - 2 * t)


def wrap_rows(rows, indent, limit=116):
    lines, line = [], ""
    for row in rows:
        item = json.dumps(row, separators=(", ", ": ")) + ", "
        if line and len(line) + len(item) > limit - indent:
            lines.append(line.rstrip())
            line = ""
        line += item
    lines.append(line.rstrip().rstrip(","))
    return ("\n" + " " * indent).join(lines)


WALK_RATE, WALK_SAMPLES = 32, 32
WALK_TRAVEL = 1.1  # leg lengths per cycle
WALK_DROP = -0.075  # leg lengths; keeps the planted leg bent
STANCE = 0.5625  # fraction of the cycle a foot stays planted


def make_walk():
    travel = WALK_TRAVEL * LEG
    samples, pelvis = [], []
    for index in range(WALK_SAMPLES):
        phase = index / WALK_SAMPLES
        offset = (0.0, WALK_DROP + 0.012 * math.cos(4 * math.pi * phase), 0.0)
        pelvis.append([round(v, 7) for v in offset])
        sample = {
            "pelvis": turn(y=0.06 * math.sin(2 * math.pi * phase)),
            "spine": turn(x=0.04, y=-0.05 * math.sin(2 * math.pi * phase)),
            "chest": turn(y=-0.07 * math.sin(2 * math.pi * phase)),
        }
        for side, start, sign in (("left", 0.0, 1), ("right", 0.5, -1)):
            swing = math.sin(2 * math.pi * phase) * sign
            # A positive X turn carries a bone towards its pole: an arm or leg forward, the lower leg from behind.
            sample[f"{side}-shoulder"] = turn(x=-0.38 * swing)
            sample[f"{side}-elbow"] = turn(x=0.30 - 0.14 * swing)
            local = (phase - start) % 1
            rest_ankle = REST[f"{side}-ankle"][1]
            if local <= STANCE:
                along, lift = travel * (STANCE / 2 - local), 0.0
            else:
                t = (local - STANCE) / (1 - STANCE)
                along = travel * (-STANCE / 2 + STANCE * smooth(t))
                lift = 0.07 * math.sin(math.pi * t) ** 2
            goal = add(rest_ankle, (0.0, lift, along))
            shift = scale(offset, LEG)

            def residual(angles, side=side, goal=goal, shift=shift, sample=sample):
                trial = dict(sample)
                trial[f"{side}-hip"] = turn(x=angles[0], z=angles[1])
                trial[f"{side}-knee"] = turn(x=angles[2])
                return subtract(pose(trial, shift)[f"{side}-ankle"][1], goal)

            hip_x, hip_z, knee_x = solve(residual, (0.4, 0.0, -0.7))
            sample[f"{side}-hip"] = turn(x=hip_x, z=hip_z)
            sample[f"{side}-knee"] = turn(x=knee_x)
            # Keep the sole level: the ankle undoes every rotation above it.
            frames = pose(sample, shift)
            wanted = multiply(transpose(frames[f"{side}-knee"][0]), REST[f"{side}-ankle"][0])
            sample[f"{side}-ankle"] = multiply(transpose(LOCAL[f"{side}-ankle"][0]), wanted)
        samples.append(sample)
    # The right foot is planted across the loop boundary, so its contact is stored in two parts.
    contacts = [
        {"socket": "left-sole", "beginSeconds": 0, "endSeconds": STANCE, "ground": True},
        {"socket": "right-sole", "beginSeconds": 0.5, "endSeconds": 1, "ground": True},
        {"socket": "right-sole", "beginSeconds": 0, "endSeconds": STANCE - 0.5, "ground": True},
    ]
    return {
        "schema": 1,
        "motion": "ludus/neutral-adult/walk",
        "revision": 1,
        "clipId": 201,
        "rig": "ludus/neutral-adult/rig",
        "rigRevision": 1,
        "attribution": ATTRIBUTION,
        "license": LICENSE,
        "wrap": "loop",
        "durationSeconds": 1,
        "sampleRateHertz": WALK_RATE,
        "travel": [0, WALK_TRAVEL],
        "contacts": contacts,
        "rootOffsets": pelvis,
        "trackOrder": list(samples[0]),
        "tracks": make_track(samples),
    }


REACH_RATE, REACH_SECONDS = 32, 2
HOLD = (1.0, 1.5)


def make_reach():
    """The left hand bends up beside the ribs, reaches forward and holds a point while the torso keeps leaning."""
    grip = "left-hand"
    ready = {"x": -0.15, "elbow": 1.75}
    samples, pelvis = [], []
    count = REACH_RATE * REACH_SECONDS + 1

    def torso(t):
        lean = 0.10 * smooth(t / 1.6)
        twist = -0.12 * smooth(t / 1.3)
        return {"spine": turn(x=lean), "chest": turn(x=lean, y=twist)}

    held = None
    guess = (1.25, -0.1, 0.55)
    solved = {}
    # Solve the hold first: the wrist stays at the point it reaches when the hold begins.
    for index in range(count):
        t = index / REACH_RATE
        if not HOLD[0] <= t <= HOLD[1]:
            continue
        sample = torso(t)
        if held is None:
            sample["left-shoulder"] = turn(x=1.25, z=-0.1)
            sample["left-elbow"] = turn(x=0.55)
            frames = pose(sample, (0, 0, 0))
            held = frames["left-wrist"][1]
            held_frame = frames[grip][0]

        def residual(angles, sample=sample):
            trial = dict(sample)
            trial["left-shoulder"] = turn(x=angles[0], z=angles[1])
            trial["left-elbow"] = turn(x=angles[2])
            return subtract(pose(trial, (0, 0, 0))["left-wrist"][1], held)

        guess = solve(residual, guess)
        solved[index] = tuple(guess)
    first, last = min(solved), max(solved)
    for index in range(count):
        t = index / REACH_RATE
        sample = torso(t)
        if index in solved:
            shoulder_x, shoulder_z, elbow_x = solved[index]
        elif index < first:
            bend = smooth(t / 0.4)
            extend = smooth((t - 0.4) / (HOLD[0] - 0.4))
            target = solved[first]
            shoulder_x = ready["x"] * bend * (1 - extend) + target[0] * extend
            shoulder_z = target[1] * extend
            elbow_x = ready["elbow"] * bend * (1 - extend) + target[2] * extend
        else:
            release = 1 - smooth((t - HOLD[1]) / (REACH_SECONDS - HOLD[1]))
            shoulder_x, shoulder_z, elbow_x = (value * release for value in solved[last])
        sample["left-shoulder"] = turn(x=shoulder_x, z=shoulder_z)
        sample["left-elbow"] = turn(x=elbow_x)
        if index in solved:
            frames = pose(sample, (0, 0, 0))
            rest = multiply(transpose(REST["left-wrist"][0]), REST[grip][0])
            wanted = multiply(held_frame, transpose(rest))
            sample["left-wrist"] = multiply(
                transpose(LOCAL["left-wrist"][0]), multiply(transpose(frames["left-elbow"][0]), wanted)
            )
        else:
            sample["left-wrist"] = None
        samples.append(sample)
        pelvis.append([0, 0, 0])
    identity = ((1, 0, 0), (0, 1, 0), (0, 0, 1))
    hold_end = samples[last]["left-wrist"]
    angle_axis = to_quaternion(hold_end)
    for index, sample in enumerate(samples):
        if sample["left-wrist"] is None:
            t = index / REACH_RATE
            release = 0 if index < first else 1 - smooth((t - HOLD[1]) / (REACH_SECONDS - HOLD[1]))
            if release == 0:
                sample["left-wrist"] = identity
            else:
                half = math.acos(min(angle_axis[3], 1))
                axis = normalize(angle_axis[:3]) if half > 0 else X_AXIS
                sample["left-wrist"] = rotate_about(axis, 2 * half * release)
    return {
        "schema": 1,
        "motion": "ludus/neutral-adult/reach",
        "revision": 1,
        "clipId": 202,
        "rig": "ludus/neutral-adult/rig",
        "rigRevision": 1,
        "attribution": ATTRIBUTION,
        "license": LICENSE,
        "wrap": "clamp",
        "durationSeconds": REACH_SECONDS,
        "sampleRateHertz": REACH_RATE,
        "travel": [0, 0],
        "contacts": [
            {"socket": "left-grip", "beginSeconds": HOLD[0], "endSeconds": HOLD[1], "ground": False},
            {"socket": "left-sole", "beginSeconds": 0, "endSeconds": REACH_SECONDS, "ground": True},
            {"socket": "right-sole", "beginSeconds": 0, "endSeconds": REACH_SECONDS, "ground": True},
        ],
        "rootOffsets": pelvis,
        "trackOrder": list(samples[0]),
        "tracks": make_track(samples),
    }


IDLE_RATE, IDLE_SAMPLES = 16, 32
IDLE_DROP = -0.02  # leg lengths; keeps the knees off their straight limit


def level_feet(sample, shift, goals, pitches=None):
    """Bend each leg so its ankle reaches a component-space goal, then turn the foot to its rest attitude."""
    for side, guess in (("left", (0.4, 0.0, -0.7)), ("right", (0.4, 0.0, -0.7))):

        def residual(angles, side=side):
            trial = dict(sample)
            trial[f"{side}-hip"] = turn(x=angles[0], z=angles[1])
            trial[f"{side}-knee"] = turn(x=angles[2])
            return subtract(pose(trial, shift)[f"{side}-ankle"][1], goals[side])

        hip_x, hip_z, knee_x = solve(residual, guess)
        sample[f"{side}-hip"] = turn(x=hip_x, z=hip_z)
        sample[f"{side}-knee"] = turn(x=knee_x)
        frames = pose(sample, shift)
        attitude = rotate_about(X_AXIS, pitches[side] if pitches else 0.0)
        wanted = multiply(transpose(frames[f"{side}-knee"][0]), multiply(attitude, REST[f"{side}-ankle"][0]))
        sample[f"{side}-ankle"] = multiply(transpose(LOCAL[f"{side}-ankle"][0]), wanted)


def make_document(name, clip, samples, pelvis, rate, count, wrap="loop", travel=0, contacts=()):
    return {
        "schema": 1,
        "motion": f"ludus/neutral-adult/{name}",
        "revision": 1,
        "clipId": clip,
        "rig": "ludus/neutral-adult/rig",
        "rigRevision": 1,
        "attribution": ATTRIBUTION,
        "license": LICENSE,
        "wrap": wrap,
        "durationSeconds": count / rate,
        "sampleRateHertz": rate,
        "travel": [0, travel],
        "contacts": list(contacts),
        "rootOffsets": pelvis,
        "trackOrder": list(samples[0]),
        "tracks": make_track(samples),
    }


def make_idle():
    """Quiet standing with one breath per loop and both soles planted."""
    samples, pelvis = [], []
    for index in range(IDLE_SAMPLES):
        breath = math.sin(2 * math.pi * index / IDLE_SAMPLES)
        offset = (0.0, IDLE_DROP + 0.003 * breath, 0.0)
        pelvis.append([round(v, 7) for v in offset])
        sample = {
            "spine": turn(x=0.01 + 0.008 * breath),
            "left-shoulder": turn(z=0.03),
            "left-elbow": turn(x=0.2),
            "right-shoulder": turn(z=-0.03),
            "right-elbow": turn(x=0.2),
        }
        level_feet(sample, scale(offset, LEG), {side: REST[f"{side}-ankle"][1] for side in ("left", "right")})
        samples.append(sample)
    seconds = IDLE_SAMPLES / IDLE_RATE
    contacts = [
        {"socket": f"{side}-sole", "beginSeconds": 0, "endSeconds": seconds, "ground": True}
        for side in ("left", "right")
    ]
    return make_document("idle", 203, samples, pelvis, IDLE_RATE, IDLE_SAMPLES, contacts=contacts)


RUN_RATE, RUN_SAMPLES = 64, 40
RUN_TRAVEL = 1.9  # leg lengths per cycle
RUN_DROP = -0.1  # leg lengths; the planted leg stays bent at the ends of its stance
RUN_STANCE = 0.35  # below one half, so both feet leave the ground between steps


def make_run():
    """A run whose stance and swing follow the walk's construction, with a flight phase and a toe-down recovery."""
    travel = RUN_TRAVEL * LEG
    samples, pelvis = [], []
    for index in range(RUN_SAMPLES):
        phase = index / RUN_SAMPLES
        # Lowest in the middle of each stance and highest in flight.
        bounce = -0.025 * math.cos(4 * math.pi * (phase - RUN_STANCE / 2))
        offset = (0.0, RUN_DROP + bounce, 0.0)
        pelvis.append([round(v, 7) for v in offset])
        twist = math.sin(2 * math.pi * (phase + 0.08))
        sample = {
            "pelvis": turn(x=0.05, y=0.10 * twist),
            "spine": turn(x=0.12, y=-0.09 * twist),
            "chest": turn(x=0.03, y=-0.13 * twist),
        }
        goals, pitches = {}, {}
        for side, start, sign in (("left", 0.0, 1), ("right", 0.5, -1)):
            sample[f"{side}-shoulder"] = turn(x=-0.7 * twist * sign)
            sample[f"{side}-elbow"] = turn(x=1.35 - 0.25 * twist * sign)
            local = (phase - start) % 1
            if local <= RUN_STANCE:
                along, lift, pitch = travel * (RUN_STANCE / 2 - local), 0.0, 0.0
            else:
                t = (local - RUN_STANCE) / (1 - RUN_STANCE)
                along = travel * (-RUN_STANCE / 2 + RUN_STANCE * smooth(t))
                rise = math.sin(math.pi * t) ** 2
                lift = 0.24 * rise * (1.25 - 0.5 * t)
                pitch = rise * (1.1 - 1.5 * t)
            goals[side] = add(REST[f"{side}-ankle"][1], (0.0, lift, along))
            pitches[side] = pitch
        level_feet(sample, scale(offset, LEG), goals, pitches)
        samples.append(sample)
    seconds = RUN_SAMPLES / RUN_RATE
    contacts = [
        {"socket": f"{side}-sole", "beginSeconds": start * seconds, "endSeconds": (start + RUN_STANCE) * seconds, "ground": True}
        for side, start in (("left", 0.0), ("right", 0.5))
    ]
    return make_document("run", 204, samples, pelvis, RUN_RATE, RUN_SAMPLES, travel=RUN_TRAVEL, contacts=contacts)


HOLD_RATE, HOLD_SAMPLES = 16, 32
# The main grip and the pointing direction of a two-handed tool, in component metres and radians.
CARRY_GRIP, CARRY_YAW, CARRY_PITCH = (-0.16, 1.12, 0.20), 0.62, -0.62
AIM_GRIP = (-0.13, 1.29, 0.27)
FORE_GRIP = 0.23  # metres from the main grip along the tool
HAND_ARMS = {"right": {"twist": -0.7, "guess": (0.4, -0.3, 1.9)}, "left": {"twist": 0.2, "guess": (0.7, -0.35, 1.2)}}


def rest_socket(name):
    joint, vertices, offset = SOCKETS[name][1:]
    centre = scale([sum(POSITIONS[vertex][axis] for vertex in vertices) for axis in range(3)], 1 / len(vertices))
    return joint, add(centre, offset)


def hold_tool(sample, grip, rotation, hands):
    """Place both hands on a tool. Without hand frames the wrists stay straight and define them."""
    reached = {}
    for side in ("right", "left"):
        joint, socket = rest_socket(f"{side}-grip")
        goal = grip if side == "right" else add(grip, apply(rotation, (0.0, 0.0, FORE_GRIP)))
        arm = HAND_ARMS[side]

        def place_arm(angles, side=side, arm=arm):
            trial = dict(sample)
            trial[f"{side}-shoulder"] = turn(x=angles[0], y=arm["twist"], z=angles[1])
            trial[f"{side}-elbow"] = turn(x=angles[2])
            if hands:
                elbow = pose(trial, (0, 0, 0))[f"{side}-elbow"][0]
                trial[f"{side}-wrist"] = multiply(
                    transpose(LOCAL[f"{side}-wrist"][0]), multiply(transpose(elbow), multiply(rotation, hands[side]))
                )
            return trial

        angles = solve(
            lambda angles: subtract(place(pose(place_arm(angles), (0, 0, 0)), joint, socket), goal), arm["guess"]
        )
        sample.update(place_arm(angles))
        reached[side] = pose(sample, (0, 0, 0))[f"{side}-wrist"][0]
    return reached


def make_holds():
    """The two-handed carry and aim. Both keep the hands' frames fixed to the tool."""
    aim, carry = [], []
    hands = None
    for index in range(HOLD_SAMPLES):
        breath = math.sin(2 * math.pi * index / HOLD_SAMPLES)
        sample = {"chest": turn(x=0.05 + 0.006 * breath, y=-0.30), "neck": turn(x=-0.03, y=0.28)}
        straight = hold_tool(sample, AIM_GRIP, rotate_about(X_AXIS, 0.0), hands)
        if hands is None:
            hands = straight
            sample = {"chest": sample["chest"], "neck": sample["neck"]}
            hold_tool(sample, AIM_GRIP, rotate_about(X_AXIS, 0.0), hands)
        aim.append(sample)
        sample = {"chest": turn(x=0.02 + 0.012 * breath, y=-0.12), "neck": turn(y=0.10)}
        direction = multiply(rotate_about(Y_AXIS, CARRY_YAW), rotate_about(X_AXIS, CARRY_PITCH))
        hold_tool(sample, add(CARRY_GRIP, (0.0, 0.003 * breath, 0.0)), direction, hands)
        carry.append(sample)
    pelvis = [[0, 0, 0]] * HOLD_SAMPLES
    return (
        make_document("carry", 205, carry, pelvis, HOLD_RATE, HOLD_SAMPLES),
        make_document("aim", 206, aim, pelvis, HOLD_RATE, HOLD_SAMPLES),
    )


def format_motion(motion):
    rows = {name: motion["tracks"][name] for name in motion["trackOrder"]}
    head = {key: value for key, value in motion.items() if key not in ("tracks", "rootOffsets")}
    text = json.dumps(head, indent=2)
    for key in ("trackOrder", "travel", "contacts"):
        marker = f'"{key}": '
        begin = text.index(marker) + len(marker)
        value, end = json.JSONDecoder().raw_decode(text, begin)
        compact = (
            "[\n    " + ",\n    ".join(json.dumps(item) for item in value) + "\n  ]"
            if key == "contacts" and value
            else json.dumps(value)
        )
        text = text[:begin] + compact + text[end:]
    text = text[: text.rindex("\n}")]
    text += ',\n  "rootOffsets": [\n    ' + wrap_rows(motion["rootOffsets"], 4) + "\n  ],\n"
    blocks = [f'    "{name}": [\n      ' + wrap_rows(values, 6) + "\n    ]" for name, values in rows.items()]
    text += '  "tracks": {\n' + ",\n".join(blocks) + "\n  }\n}\n"
    json.loads(text)
    return text


def format_skin():
    names = list(JOINTS)
    influences = []
    for parts in make_weights():
        row = []
        for name, value in sorted(round_weights(parts).items(), key=lambda item: names.index(item[0])):
            row += [names.index(name), value]
        influences.append(row)
    text = '{\n  "schema": 1,\n  "joints": [\n    ' + wrap_rows(names, 4) + "\n  ],\n"
    text += '  "influences": [\n    ' + wrap_rows(influences, 4) + "\n  ],\n"
    text += '  "levels": [\n    {\n      "id": "distant",\n      "triangles": [\n        '
    text += wrap_rows(make_level(), 8) + "\n      ]\n    }\n  ]\n}\n"
    json.loads(text)
    return text


def make_rig(skin_digest):
    return {
        "schema": 1,
        "rig": "ludus/neutral-adult/rig",
        "revision": 1,
        "skeletonId": 100,
        "family": FAMILY["family"],
        "familyRevision": FAMILY["revision"],
        "trianglesSha256": FAMILY["trianglesSha256"],
        "skinSha256": skin_digest,
        "attribution": ATTRIBUTION,
        "license": LICENSE,
        "jointOrder": list(JOINTS),
        "joints": {
            name: {"id": identity, "aim": aim, "pole": [round(v) for v in pole], "offsetMetres": list(offset)}
            for name, (identity, aim, pole, offset) in JOINTS.items()
        },
        "socketOrder": list(SOCKETS),
        "sockets": {
            name: {"id": identity, "joint": joint, "vertices": vertices, "offsetMetres": list(offset)}
            for name, (identity, joint, vertices, offset) in SOCKETS.items()
        },
        # The ring blend lets the arms pull the ribs under them; give half of that back to the chest.
        "corrections": [
            {"id": "left-ribs", "from": "left-shoulder", "to": "chest", "fraction": 0.5, "vertices": [62, 63, 64]},
            {"id": "right-ribs", "from": "right-shoulder", "to": "chest", "fraction": 0.5, "vertices": [68, 69, 70]},
        ],
        "loopOrder": ["left-elbow", "right-elbow", "left-knee", "right-knee"],
        "loops": {
            "left-elbow": {"joint": "left-elbow", "vertices": list(ring(289, LIMB_RING))},
            "right-elbow": {"joint": "right-elbow", "vertices": list(ring(427, LIMB_RING))},
            "left-knee": {"joint": "left-knee", "vertices": list(ring(208, LIMB_RING))},
            "right-knee": {"joint": "right-knee", "vertices": list(ring(346, LIMB_RING))},
        },
        "tolerances": {
            "bindReconstructionMetres": 0.00001,
            "contactSlipMetres": 0.01,
            "groundGapMetres": 0.01,
            "socketDriftMetres": 0.02,
            "minimumLoopRatio": 0.6,
            "maximumLoopRatio": 1.5,
            "levelDistanceMetres": 0.04,
        },
    }


def format_rig(rig):
    lines = []
    for key, value in rig.items():
        if key in ("joints", "sockets", "loops"):
            body = ",\n".join(f'    "{name}": {json.dumps(record)}' for name, record in value.items())
            lines.append(f'  "{key}": {{\n{body}\n  }}')
        elif key == "corrections":
            body = ",\n".join(f"    {json.dumps(record)}" for record in value)
            lines.append(f'  "{key}": [\n{body}\n  ]')
        elif key == "tolerances":
            body = ",\n".join(f'    "{name}": {json.dumps(limit)}' for name, limit in value.items())
            lines.append(f'  "{key}": {{\n{body}\n  }}')
        elif isinstance(value, list):
            lines.append(f'  "{key}": [\n    {wrap_rows(value, 4)}\n  ]')
        else:
            lines.append(f'  "{key}": {json.dumps(value)}')
    text = "{\n" + ",\n".join(lines) + "\n}\n"
    if json.loads(text) != rig:
        raise ValueError("the formatted rig differs from the authored rig")
    return text


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--check", action="store_true", help="fail when a stored document is stale; write nothing")
    arguments = parser.parse_args()
    skin = format_skin()
    carry, aim = make_holds()
    documents = {
        "rig-skin.json": skin,
        "rig.json": format_rig(make_rig(hashlib.sha256(skin.encode("utf-8")).hexdigest())),
        "motions/walk.json": format_motion(make_walk()),
        "motions/reach.json": format_motion(make_reach()),
        "motions/idle.json": format_motion(make_idle()),
        "motions/run.json": format_motion(make_run()),
        "motions/carry.json": format_motion(carry),
        "motions/aim.json": format_motion(aim),
    }
    if arguments.check:
        stale = [name for name, text in documents.items() if (HERE / name).read_bytes() != text.encode("utf-8")]
        if stale:
            print(f"Stale: {', '.join(stale)}. Build the ludus_generate_human_rig target or run {HERE / 'generate_rig.py'}.")
        return 1 if stale else 0
    for name, text in documents.items():
        (HERE / name).write_bytes(text.encode("utf-8"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
