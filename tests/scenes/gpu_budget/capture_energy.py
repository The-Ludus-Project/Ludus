"""Capture one extracted MetalBudget replay and the meter's raw read brackets."""
import argparse
import gzip
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import time
from zipfile import ZipFile

from analyze import decode, FRAMES, SEGMENTS
from energy import HZ, SECOND, SETTINGS, require
from metal_counter import Meter

HOLD = FRAMES + 300
EVENT = struct.Struct("<4Q")
# Center each counter read between successive accepted submissions.
DELAY = 5_000_000
ACTIVE = (6 * HZ, 16 * HZ)
STOP = 17 * HZ
DURATION = 3 * SECOND


def read_at(meter, deadline):
    remaining = deadline - time.monotonic_ns()
    if remaining > 0:
        time.sleep(remaining / SECOND)
    return meter.snapshot()


def capture(stream, meter):
    events = []
    readings = {}
    for segment in SEGMENTS:
        for local in range(1, HOLD + 1):
            data = stream.read(EVENT.size)
            require(len(data) == EVENT.size, f"Incomplete event at {segment}/{local}. Check the Metal window.")
            event = EVENT.unpack(data)
            timestamp, presented, tick, state = event
            require(presented == tick == len(events) + 1 and state != 0 and
                    (not events or events[-1][0] < timestamp), f"Invalid counter or state at {segment}/{local}: {event}")
            events.append(event)
            if segment in ("authored", "wide") and local in ACTIVE:
                readings.setdefault(segment, []).append(read_at(meter, timestamp + DELAY))
            if segment == "authored" and local == STOP:
                first = read_at(meter, timestamp + DELAY)
                deadline = first[0] + DURATION
                readings["stationary"] = [first]
            if segment == "authored" and local > STOP and len(readings["stationary"]) == 1:
                if timestamp + SECOND // HZ >= deadline:
                    readings["stationary"].append(read_at(meter, deadline))
    return dict(events=events, readings=readings)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("package", type=Path, help="package.py working directory")
    parser.add_argument("destination", type=Path, help="new directory for one run")
    parser.add_argument("setting", choices=SETTINGS)
    parser.add_argument("mode", choices=("replay", "control", "timed"))
    args = parser.parse_args()
    root = args.destination
    root.mkdir(parents=True)
    entry = "MetalBudget.app/Contents/MacOS/MetalBudget"
    app = args.package.resolve() / "extracted" / entry
    archives = list((args.package / "MetalBudget").rglob("game.zip"))
    require(len(archives) == 1, "Select a fresh package directory with exactly one game.zip")
    with ZipFile(archives[0]) as archive:
        require(archive.read(entry) == app.read_bytes(), "Re-extract the verified executable")
    evidence = dict(setting=args.setting, mode=args.mode, package=hashlib.sha256(archives[0].read_bytes()).hexdigest())
    stream = root / "run.bin"
    if args.mode == "replay":
        meter = Meter()
        meter.snapshot()
        idle = meter.snapshot()
        evidence["idle"] = [idle, read_at(meter, idle[0] + 5 * SECOND)]
    with stream.open("wb") as output, subprocess.Popen(
        [app, args.setting, args.mode], stdout=output, stderr=subprocess.PIPE
    ) as game:
        try:
            adapter = game.stderr.readline().decode().strip()
            print(adapter, flush=True)
            require(adapter.startswith("Apple M"), "Select a physical Apple Metal adapter")
            evidence["adapter"] = adapter
            if args.mode == "replay":
                evidence.update(capture(game.stderr, meter))
            errors = game.stderr.read()
            require(game.wait() == 0 and not errors, f"Check the captured game stream: {errors[:256]!r}")
        except BaseException:
            if game.poll() is None:
                game.terminate()
            raise
    (root / "capture.json.gz").write_bytes(gzip.compress(json.dumps(evidence).encode(), mtime=0))
    result = decode(stream, root, args.setting)
    (root / "run.json").write_text(json.dumps(result, indent=2))
    print(evidence["package"], result["verdict"], [s["available"] for s in result["segments"].values()])


if __name__ == "__main__":
    main()
