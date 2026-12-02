"""Run the shared smoke app through real wasm callbacks with a controlled provider."""
from pathlib import Path
import subprocess
import sys

from check_lifecycle_trace import check_trace


def require_verdict(output, expected, *, require_pending=False):
    actual = check_trace(output, 1, "webgpu", require_pending=require_pending)
    if actual[0] != expected:
        raise RuntimeError(f"expected {expected}, got {actual}\n{output}")
    return actual[1]


def check_trace_controls(output):
    require_verdict(output, "passed", require_pending=True)
    lines = [line for line in output.splitlines() if "SMOKE_LIFECYCLE attempt=1 " in line]
    renderer = next(index for index, line in enumerate(lines) if "adapter=renderer event=retired " in line)
    rhi = next(index for index, line in enumerate(lines) if "adapter=rhi event=stop-begin " in line)
    lines[renderer], lines[rhi] = lines[rhi], lines[renderer]
    reason = require_verdict("\n".join(lines), "failed", require_pending=True)
    if reason != "attempt 1 observed rhi stop-begin before expected renderer retired":
        raise RuntimeError(f"wrong first ordering violation: {reason}")
    # A matching event from another attempt cannot complete this one.
    lines[renderer], lines[rhi] = lines[rhi], lines[renderer]
    lines[-1] = lines[-1].replace("attempt=1 ", "attempt=2 ")
    require_verdict("\n".join(lines), "inconclusive", require_pending=True)


def main():
    node, executable = sys.argv[1:]
    for scenario in ("success", "missing-webgpu", "adapter-failure", "device-failure",
                     "surface-failure", "shader-failure", "acquisition-failure",
                     "cancel-startup", "cancel-pipeline", "resize-hidden",
                     "input-suspend", "device-loss", "validation", "pending-retirement"):
        result = subprocess.run([node, executable, scenario], cwd=Path(executable).parent,
                                capture_output=True, text=True, timeout=10)
        output = result.stdout + result.stderr
        if result.returncode != 0 or "[W6:passed]" not in output:
            raise RuntimeError(scenario + "\n" + output)
        if scenario == "pending-retirement":
            check_trace_controls(output)
        print(output.strip())


if __name__ == "__main__":
    main()
