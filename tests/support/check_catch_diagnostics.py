"""Failure reporting must retain values, context, failure counts and a failing exit."""
import subprocess
import sys

result = subprocess.run([sys.argv[1], "[test-diagnostics-probe]", "--colour-mode", "none"],
                        capture_output=True, text=True, check=False)
output = result.stdout + result.stderr
for expected in ("17 == 23", "observed := 17", "probe context 17", "view context", "probe failure message", "4 failed"):
    if expected not in output:
        raise SystemExit(f"Missing diagnostic {expected!r}:\n{output}")
# Four failed assertions must not exit with 4: CTest's SKIP_RETURN_CODE 4 would report the failure as Skipped.
if result.returncode != 42:
    raise SystemExit(f"Expected the failed-run exit 42 for four failing assertions, got {result.returncode}:\n{output}")

skipped = subprocess.run([sys.argv[1], "[test-diagnostics-skip-probe]", "--colour-mode", "none"],
                         capture_output=True, text=True, check=False)
if skipped.returncode != 4:
    raise SystemExit(f"Expected the all-skipped exit 4, got {skipped.returncode}:\n{skipped.stdout}{skipped.stderr}")
