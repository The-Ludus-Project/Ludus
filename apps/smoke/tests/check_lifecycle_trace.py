"""Check one smoke attempt's bounded adapter trace outside the running app."""

import argparse
from pathlib import Path
import re
import sys

# Thanks to Vierhauser, Rabiser and Grünbacher, "Monitoring Requirements in Systems
# of Systems", IEEE Software 33(5), pp. 22–24 (https://doi.org/10.1109/MS.2016.112),
# and Havelund and Roșu, "Java PathExplorer: A Runtime Verification Tool",
# ISAIRAS 2001 (https://ntrs.nasa.gov/citations/20020051191). We check an
# independently specified cross-adapter contract over captured events offline.
RECORD = re.compile(r"SMOKE_LIFECYCLE attempt=(\d+) adapter=([\w-]+) event=([\w-]+) proof=([\w-]+)")
PROOF = {
    "vulkan": "vulkan-device-wait-and-release",
    "metal": "metal-command-wait-and-release",
    "d3d12": "d3d12-fence-wait-and-release",
    "webgpu": "webgpu-callback-invalidation-device-release",
    "webgl2": "webgl2-callback-detach-context-release",
}
PENDING = ("renderer", "stop-pending")
RENDERER_RETIRED = ("renderer", "retired")
RHI_BEGIN = ("rhi", "stop-begin")
RHI_RETIRED = ("rhi", "retired")
WINDOW_BEGIN = ("window", "stop-begin")
WINDOW_RELEASED = ("window", "released")
ORDER = (RENDERER_RETIRED, RHI_BEGIN, RHI_RETIRED, WINDOW_BEGIN, WINDOW_RELEASED)


def describe(event):
    return f"{event[0]} {event[1]}"


def check_trace(trace, attempt, backend, *, require_pending=False):
    """Return a verdict and its first violation or missing evidence."""
    observed = [(adapter, event, proof) for generation, adapter, event, proof in RECORD.findall(trace)
                if int(generation) == attempt]
    expected = (PENDING, *ORDER) if require_pending or any(row[:2] == PENDING for row in observed) else ORDER
    missing = [describe(event) for event in expected if not any(row[:2] == event for row in observed)]
    if missing:
        return "inconclusive", f"attempt {attempt} missing {', '.join(missing)}"

    renderer_proof = ("renderer-handles-released" if backend in ("webgpu", "webgl2")
                      else "no-renderer-owned-gpu-handles")
    proofs = {
        PENDING: "controlled-retirement-gate",
        RENDERER_RETIRED: renderer_proof,
        RHI_BEGIN: "none",
        RHI_RETIRED: PROOF[backend],
        WINDOW_BEGIN: "none",
        WINDOW_RELEASED: "window-owner-reset",
    }
    for index, (adapter, event, proof) in enumerate(observed):
        key = (adapter, event)
        if index >= len(expected):
            return "failed", f"attempt {attempt} unexpected extra event {describe(key)}"
        wanted = expected[index]
        if key != wanted:
            return "failed", f"attempt {attempt} observed {describe(key)} before expected {describe(wanted)}"
        if proof != proofs[key]:
            return "failed", f"attempt {attempt} {describe(key)} proof {proof}, expected {proofs[key]}"
    return "passed", f"attempt {attempt} {backend} renderer → RHI → window ({PROOF[backend]})"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace", type=Path, help="native or browser console log, or - for stdin")
    parser.add_argument("--attempt", type=int, default=1)
    parser.add_argument("--backend", required=True, choices=PROOF)
    parser.add_argument("--require-pending", action="store_true")
    args = parser.parse_args()
    trace = sys.stdin.read() if args.trace == Path("-") else args.trace.read_text(encoding="utf-8")
    verdict, detail = check_trace(trace, args.attempt, args.backend, require_pending=args.require_pending)
    print(f"{verdict}: {detail}")
    return {"passed": 0, "failed": 1, "inconclusive": 2}[verdict]


if __name__ == "__main__":
    sys.exit(main())
