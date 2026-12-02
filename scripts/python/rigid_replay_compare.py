#!/usr/bin/env python3
"""Compare two runs of the installed rigid-body replay scene, for example native and Wasm.

Both runs print ``rigid-replay sample`` lines (tests/sdk_consumer/rigid_replay.cpp). Each sample of the first run is
paired with the same tick and body of the second; a missing sample is reported as unavailable. Bodies in free flight
must agree to rounding. Bodies resting in contact are compared as settling evidence with wider tolerances, because the
order a contact patch's points are solved in can follow rounding-level depth ties across platforms. The tolerances
are documented in docs/architecture/physics-rigid.md ("Native and browser replay"); bitwise equality is reported but
not required, because the engine does not claim cross-platform lockstep.

Usage: rigid_replay_compare.py FIRST.log SECOND.log
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

FREE_POSITION_TOLERANCE_METERS = 1.0e-9
FREE_VELOCITY_TOLERANCE_METERS_PER_SECOND = 1.0e-9
CONTACT_POSITION_TOLERANCE_METERS = 5.0e-3
CONTACT_VELOCITY_TOLERANCE_METERS_PER_SECOND = 5.0e-2
CONTACT_BODIES = frozenset({"stack-bottom", "stack-middle", "stack-top"})
MAX_LISTED_UNAVAILABLE = 5
POSITION_KEYS = ("px", "py", "pz")
VELOCITY_KEYS = ("vx", "vy", "vz")


def parse_fields(line: str) -> dict[str, str]:
    fields = {}
    for token in line.split()[2:]:
        key, separator, value = token.partition("=")
        if separator:
            fields[key] = value
    return fields


def read_run(text: str) -> tuple[dict[tuple[int, str], dict[str, float]], dict[str, str]]:
    samples: dict[tuple[int, str], dict[str, float]] = {}
    summary: dict[str, str] = {}
    for line in text.splitlines():
        if line.startswith("rigid-replay sample "):
            fields = parse_fields(line)
            key = (int(fields["tick"]), fields["body"])
            samples[key] = {name: float(fields[name]) for name in POSITION_KEYS + VELOCITY_KEYS}
        elif line.startswith("rigid-replay summary "):
            summary = parse_fields(line)
    return samples, summary


def compare(first_text: str, second_text: str) -> tuple[bool, list[str]]:
    first, first_summary = read_run(first_text)
    second, second_summary = read_run(second_text)
    lines = []
    is_passing = bool(first) and bool(second)
    worst = {False: (0.0, 0.0, ""), True: (0.0, 0.0, "")}
    bitwise = True
    unavailable = 0
    for key in sorted(set(first) | set(second)):
        if key not in first or key not in second:
            unavailable += 1
            if unavailable <= MAX_LISTED_UNAVAILABLE:
                lines.append(f"unavailable tick={key[0]} body={key[1]} in {'first' if key not in first else 'second'}")
            is_passing = False
            continue
        a = first[key]
        b = second[key]
        bitwise = bitwise and a == b
        position = max(abs(a[name] - b[name]) for name in POSITION_KEYS)
        velocity = max(abs(a[name] - b[name]) for name in VELOCITY_KEYS)
        is_contact = key[1] in CONTACT_BODIES
        max_position, max_velocity, where = worst[is_contact]
        if position > max_position or velocity > max_velocity:
            where = f"tick={key[0]} body={key[1]}"
        worst[is_contact] = (max(max_position, position), max(max_velocity, velocity), where)
    if unavailable > MAX_LISTED_UNAVAILABLE:
        lines.append(f"unavailable samples={unavailable}")
    for is_contact, position_tolerance, velocity_tolerance in (
            (False, FREE_POSITION_TOLERANCE_METERS, FREE_VELOCITY_TOLERANCE_METERS_PER_SECOND),
            (True, CONTACT_POSITION_TOLERANCE_METERS, CONTACT_VELOCITY_TOLERANCE_METERS_PER_SECOND)):
        max_position, max_velocity, where = worst[is_contact]
        is_within = max_position <= position_tolerance and max_velocity <= velocity_tolerance
        is_passing = is_passing and is_within
        lines.append(f"{'contact' if is_contact else 'free-flight'} max-position-difference={max_position:.3e} m "
                     f"max-velocity-difference={max_velocity:.3e} m/s worst={where or 'none'} "
                     f"tolerance={position_tolerance:g} m,{velocity_tolerance:g} m/s within={is_within}")
    for summary, name in ((first_summary, "first"), (second_summary, "second")):
        if summary.get("result") != "pass":
            lines.append(f"{name} run did not pass its own checks")
            is_passing = False
    lines.append(
        f"samples={len(set(first) & set(second))} bitwise-equal={bitwise} "
        f"state-hash={first_summary.get('state-hash')},{second_summary.get('state-hash')} "
        f"step-microseconds={first_summary.get('step-microseconds')},{second_summary.get('step-microseconds')} "
        f"result={'pass' if is_passing else 'FAIL'}")
    return is_passing, lines


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("first", type=Path)
    parser.add_argument("second", type=Path)
    args = parser.parse_args(argv)
    is_passing, lines = compare(args.first.read_text(), args.second.read_text())
    for line in lines:
        print(f"rigid-replay-compare {line}")
    return 0 if is_passing else 1


if __name__ == "__main__":
    sys.exit(main())
