"""Compare what two runs of one walk accepted for a World's ambience zones.

Give it the ambience.json of `--verify-walk` in Editor Play and in an exported app. Decisions (cue identities, events,
gains and voice counts) must agree. What the audio devices did with them is reported apart and never hides or causes
a decision difference. The contract is
docs/architecture/world-building.md#spatial-ambience-zones-wb10-implemented.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import sys

VERSION = 1
MAXIMUM_BYTES = 64 * 1024 * 1024
MAXIMUM_LISTED = 10
# Columns of one sample before its gains: tick, x, y, z and voices.
SAMPLE_COLUMNS = 5
VOICES_COLUMN = 4
DEFAULT_GAIN_TOLERANCE = 0.02
DEFAULT_POSITION_TOLERANCE_METRES = 0.05
DEFAULT_TICK_TOLERANCE = 2
DISCONTINUITIES = {"starvations": "times the device ran out of decoded sound",
                   "endedStreams": "loops that ended", "clippedFrames": "clipped frames", "errors": "device errors"}


class TraceError(ValueError):
    """A trace that cannot be compared, with its repair."""


def read_trace(path: Path) -> dict:
    """Read one ambience.json, or name what to repair."""
    repair = "Run --verify-walk again with this version of Ludus and use its result/ambience.json."
    try:
        if path.stat().st_size > MAXIMUM_BYTES:
            raise TraceError(f"{path} is larger than {MAXIMUM_BYTES} bytes. {repair}")
        trace = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as error:
        if isinstance(error, TraceError):
            raise
        raise TraceError(f"{path} cannot be read ({error}). {repair}") from error
    try:
        width = SAMPLE_COLUMNS + len(trace["cues"])
        is_valid = (trace["version"] == VERSION and len(trace["samples"]) > 0
                    and all(len(sample) == width for sample in trace["samples"])
                    and all(len(event) == 3 and 0 <= event[2] < len(trace["cues"]) for event in trace["events"])
                    and all(isinstance(trace["audio"][name], int) for name in DISCONTINUITIES)
                    and isinstance(trace["maximumVoices"], int))
    except (KeyError, TypeError) as error:
        raise TraceError(f"{path} is not an ambience trace. {repair}") from error
    if not is_valid:
        raise TraceError(f"{path} is not a version {VERSION} ambience trace with samples. {repair}")
    if trace["truncated"] or trace["droppedEvents"]:
        raise TraceError(f"{path} is incomplete. Walk a shorter plan.")
    return trace


def compare_decisions(first: dict, second: dict, gain_tolerance: float = DEFAULT_GAIN_TOLERANCE,
                      position_tolerance: float = DEFAULT_POSITION_TOLERANCE_METRES,
                      tick_tolerance: int = DEFAULT_TICK_TOLERANCE) -> list[str]:
    """Differences between the accepted cues, events, gains and voices, in that order."""
    if first["cues"] != second["cues"]:
        return [f"cues differ: {first['cues']} and {second['cues']}. Prepare both from the same saved World."]
    differences = []
    if first["maximumVoices"] != second["maximumVoices"]:
        differences.append(f"most voices differ: {first['maximumVoices']} and {second['maximumVoices']}")
    names = [[(event[1], event[2]) for event in trace["events"]] for trace in (first, second)]
    if names[0] != names[1]:
        index = next((i for i, pair in enumerate(zip(*names)) if pair[0] != pair[1]), min(map(len, names)))
        differences.append(f"events differ from event {index}: {len(names[0])} and {len(names[1])} events")
    else:
        for left, right in zip(first["events"], second["events"]):
            if abs(left[0] - right[0]) > tick_tolerance:
                differences.append(f"{left[1]} of {first['cues'][left[2]]} at tick {left[0]} and {right[0]}")
    others = {sample[0]: sample for sample in second["samples"]}
    shared = [(sample, others[sample[0]]) for sample in first["samples"] if sample[0] in others]
    if len(shared) != max(len(first["samples"]), len(second["samples"])):
        differences.append(f"walks differ in length: {len(first['samples'])} and {len(second['samples'])} samples")
    for left, right in shared:
        if any(abs(a - b) > position_tolerance for a, b in zip(left[1:VOICES_COLUMN], right[1:VOICES_COLUMN])):
            differences.append(f"tick {left[0]}: listeners are apart, so the walks cannot be compared from here")
            break
        if left[VOICES_COLUMN] != right[VOICES_COLUMN]:
            differences.append(f"tick {left[0]}: {left[VOICES_COLUMN]} and {right[VOICES_COLUMN]} voices")
        for cue, a, b in zip(first["cues"], left[SAMPLE_COLUMNS:], right[SAMPLE_COLUMNS:]):
            if abs(a - b) > gain_tolerance:
                differences.append(f"tick {left[0]}: {cue} at gain {a:.3f} and {b:.3f}")
    return differences


def describe_discontinuities(trace: dict) -> list[str]:
    """What the audio device did to the sound of one run."""
    return [f"{trace['audio'][name]} {text}" for name, text in DISCONTINUITIES.items() if trace["audio"][name] > 0]


def main(arguments: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Compare the ambience of one walk in Editor Play and an exported app.")
    parser.add_argument("play", type=Path, help="ambience.json from Editor Play")
    parser.add_argument("exported", type=Path, help="ambience.json from the exported app")
    parser.add_argument("--gain-tolerance", type=float, default=DEFAULT_GAIN_TOLERANCE)
    options = parser.parse_args(arguments)
    try:
        traces = {"Play": read_trace(options.play), "Exported app": read_trace(options.exported)}
    except TraceError as error:
        print(error, file=sys.stderr)
        return 2
    play, exported = traces.values()
    differences = compare_decisions(play, exported, options.gain_tolerance)
    print(f"Decisions: {'differ' if differences else 'agree'} "
          f"({len(play['cues'])} cues, {len(play['events'])} events, at most {play['maximumVoices']} voices)")
    for difference in differences[:MAXIMUM_LISTED]:
        print(f"  {difference}")
    if len(differences) > MAXIMUM_LISTED:
        print(f"  and {len(differences) - MAXIMUM_LISTED} more")
    for name, trace in traces.items():
        print(f"Audio device, {name}: {', '.join(describe_discontinuities(trace)) or 'no discontinuity reported'}")
    return 1 if differences else 0


if __name__ == "__main__":
    sys.exit(main())
