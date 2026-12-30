"""Resample a single close-up onto the version 1 neutral-adult dialogue rig."""

from bisect import bisect_left
from fractions import Fraction
import hashlib
import json
import math
from pathlib import Path
import shutil
import subprocess
import tempfile

from body import RIG
from recording import MAX_FRAMES, elapsed

RATE = 30
SEGMENT = 60
FILES = ("family.json", "mesh.json", "face.json", "face-targets.json", "faces/a.json")
CHANNELS = (
    "yaw-degrees",
    "aim-x",
    "aim-y",
    "left-lid",
    "right-lid",
    "left-brow",
    "right-brow",
    "left-corner",
    "right-corner",
    "lip-seal",
    "round",
    "jaw-open",
)
SIGNED = {"aim-x", "aim-y", "left-brow", "right-brow", "left-corner", "right-corner"}


def rig_digest():
    digest = hashlib.sha256()
    for name in FILES:
        digest.update((RIG / name).read_bytes())
    return digest.hexdigest()


def number(value):
    if type(value) not in (int, float) or not math.isfinite(value):
        raise ValueError("Use finite numeric controls, timestamps and costs")
    return value


def clamp(name, value):
    if name == "yaw-degrees":
        return min(10, max(-10, value))
    return min(1, max(-1 if name in SIGNED else 0, value))


def index(value, count):
    if type(value) is not int or not 0 <= value < count:
        raise ValueError(f"Choose an integer frame in [0, {count - 1}]")
    return value


def calibrate(take):
    frames = take["frames"]
    if not 2 <= len(frames) <= MAX_FRAMES:
        raise ValueError("Select 2 to 1800 source frames")
    clock = Fraction(*take["timeBase"])
    times = []
    previous = None
    for frame in frames:
        times.append(elapsed(frame["pts"], frames[0]["pts"], previous, clock))
        previous = frame["pts"]
        values = frame["values"]
        if values is not None and set(values) != set(CHANNELS):
            raise ValueError("Re-track the incomplete face observation or mark it missing")
    neutral = frames[index(take["settings"]["neutral"], len(frames))]["values"]
    if neutral is None:
        raise ValueError("Choose a visible neutral source frame")
    gains = take["settings"].get("gains", {})
    if any(name not in CHANNELS or not 0 <= number(gain) <= 10 for name, gain in gains.items()):
        raise ValueError("Select dialogue channel gains from 0 to 10")
    samples = []
    for frame in frames:
        values = frame["values"]
        samples.append(
            None
            if values is None
            else {
                name: clamp(name, (number(values[name]) - number(neutral[name])) * gains.get(name, 1))
                for name in CHANNELS
            }
        )
    return times, samples


def resample(take):
    times, samples = calibrate(take)
    count = round(times[-1] * RATE) + 1
    if count < 2:
        raise ValueError("Choose a clip at least one output frame long")
    curves = {name: [] for name in CHANNELS}
    flags = []
    visible = [i for i, value in enumerate(samples) if value is not None]
    for frame in range(count):
        t = min(Fraction(frame, RATE), times[-1])
        pos = bisect_left(visible, t, key=times.__getitem__)
        a = visible[max(0, pos - 1)]
        b = visible[min(pos, len(visible) - 1)]
        if times[b] == t:
            a = b
        missing = b - a > 1 or t < times[a] or t > times[b] or times[b] - times[a] > Fraction(1, 4)
        if missing:
            flags.append(frame)
        # Never create a neutral expression in a gap. Hold the preceding
        # observation (first visible pose at a missing start) until recovery.
        weight = 0 if a == b or missing else float((t - times[a]) / (times[b] - times[a]))
        for name in CHANNELS:
            value = samples[a][name] + (samples[b][name] - samples[a][name]) * weight
            curves[name].append(round(value, 5))
    # A single missing high-rate sample can fall between output ticks.
    flagged = set(flags)
    flagged.update(round(t * RATE) for t, sample in zip(times, samples) if sample is None)
    return curves, sorted(flagged)


def correct(curves, edits):
    result = {key: values.copy() for key, values in curves.items()}
    for edit in edits:
        name = edit["channel"]
        keys = edit["keys"]
        if name not in CHANNELS or not keys:
            raise ValueError("Choose a dialogue channel and at least one correction key")
        previous = None
        start = 0
        for frame, value in keys:
            index(frame, len(result[name]))
            if clamp(name, number(value)) != value or (previous is not None and frame <= previous):
                raise ValueError(f"Order {name} keys by frame and stay within its rig range")
            if previous is not None:
                for sample in range(previous + 1, frame):
                    weight = (sample - previous) / (frame - previous)
                    result[name][sample] = round(start + (value - start) * weight, 5)
            result[name][frame] = round(value, 5)
            previous, start = frame, value
    return result


def measure(curves, marks):
    count = len(curves["aim-x"])
    first, last = (index(i, count) for i in marks.get("hold", [0, count - 1]))
    if last < first:
        raise ValueError("Order the hold interval by frame")
    jitter = {}
    for name, values in curves.items():
        delta = [values[i - 1] - 2 * values[i] + values[i + 1] for i in range(first + 1, last)]
        jitter[name] = math.sqrt(sum(x * x for x in delta) / len(delta)) if delta else None
    errors = []
    for beat in marks.get("beats", []):
        values = curves[beat["channel"]]
        begin, end = (index(i, count) for i in beat["window"])
        threshold = number(beat["threshold"])
        sign = {"up": 1, "down": -1}[beat["direction"]]
        found = next(
            (
                i
                for i in range(max(1, begin), end + 1)
                if sign * (values[i - 1] - threshold) < 0 <= sign * (values[i] - threshold)
            ),
            None,
        )
        expected = number(beat["seconds"])
        if not begin <= expected * RATE <= end:
            raise ValueError("Put the annotated event inside its search window")
        errors.append(None if found is None else round(1000 * (found / RATE - expected), 3))
    return dict(
        jitterRms=jitter,
        beatErrorsMs=errors,
        worstMs=max((abs(e) for e in errors if e is not None), default=None),
    )


def segments(curves):
    last = len(curves["aim-x"]) - 1
    for start in range(0, last, SEGMENT):
        length = min(SEGMENT, last - start)
        clip = dict(
            mapping=1,
            lastFrame=length,
            curves={
                name: list(enumerate(values[start : start + length + 1])) for name, values in curves.items()
            },
        )
        payload = json.dumps(clip, separators=(",", ":"), allow_nan=False).encode()
        if len(payload) > 16384:
            raise ValueError("Round the edit values to five decimals to fit the H2 clip")
        yield start, payload


def poses(curves, inspector, parent, check):
    """Run the same native geometry checks as Take 0. Keep one short export in memory."""
    with tempfile.TemporaryDirectory(dir=parent) as directory:
        stage = Path(directory).resolve()
        (stage / "faces").mkdir()
        for name in FILES:
            shutil.copyfile(RIG / name, stage / name)
        previous = None
        for start, payload in segments(curves):
            check()
            (stage / "clip.json").write_bytes(payload)
            output = stage / f"poses-{start}.json"
            subprocess.run(
                [
                    str(inspector.resolve()),
                    str(stage),
                    "--dialogue",
                    "faces/a.json",
                    "clip.json",
                    output.name,
                ],
                cwd=stage,
                check=True,
                timeout=120,
                stdout=subprocess.DEVNULL,
            )
            data = json.loads(output.read_bytes())
            output.unlink()
            frames = data["frames"]
            if (
                data["rate"] != RATE
                or len(frames) != json.loads(payload)["lastFrame"] + 1
                or (previous is not None and frames[0] != previous)
            ):
                raise ValueError("Check the inspector revision and shared pose at the clip boundary")
            previous = frames[-1]
            yield from frames[1 if start else 0 :]


def solve(take, marks):
    raw, flags = resample(take)
    corrected = correct(raw, marks["edits"])
    neutral = {name: [0] * len(values) for name, values in raw.items()}
    jaw = dict(neutral, **{"jaw-open": raw["jaw-open"]})
    variants = dict(neutral=neutral, jaw=jaw, raw=raw, corrected=corrected)
    if "authored" in marks:
        variants["authored"] = correct(neutral, marks["authored"])
    metrics = {key: measure(value, marks) for key, value in variants.items()}
    minutes = marks.get("artistMinutes")
    if minutes is not None and number(minutes) < 0:
        raise ValueError("Record nonnegative artist minutes or omit the unmeasured field")
    return dict(
        rig="ludus/neutral-adult/face",
        identity="faces/a.json",
        mapping=1,
        rigSha256=rig_digest(),
        rate=RATE,
        flaggedFrames=flags,
        marks=marks,
        variants=variants,
        metrics=metrics,
    )
