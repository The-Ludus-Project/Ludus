"""Classify one packaged M5 driver-check launch per process log."""

import argparse
import json
from pathlib import Path
import re

CASES = ("original", "variant", "integer")
CASE_BYTES = 4 * 4 * 4
FIELD = re.compile(r"\b(event|pid|build|first|second|status|detail)=([^\s]+)")


def classify(lines):
    records = [dict(FIELD.findall(line)) for line in lines if "LudusM2" in line and "event=" in line]
    if any("event" not in row for row in records):
        raise ValueError("Malformed driver record. Capture the complete device log.")
    launches = {(row.get("pid"), row.get("build")) for row in records}
    if len(launches) != 1 or None in next(iter(launches)):
        raise ValueError("Capture one cold launch with its PID and revision in each file.")
    pid, build = launches.pop()
    results = {}
    for case in CASES:
        case_rows = [row for row in records if row.get("detail") == case]
        outcomes = [row for row in case_rows if row["event"] not in ("driver-case", "driver-word")]
        if len(outcomes) > 1:
            raise ValueError(f"Repeated result for {case}. Capture one surface initialization per file.")
        if not outcomes:
            results[case] = "incomplete"
            continue
        row = outcomes[0]
        if row["event"] == "driver-match":
            if (row.get("first"), row.get("second"), row.get("status")) != (str(CASE_BYTES), "0", "0"):
                raise ValueError(f"Invalid byte count or status for {case}. Rebuild the driver fixture.")
            results[case] = "matching"
        elif row["event"] == "driver-mismatch":
            results[case] = "wrong-output"
        elif row["event"] == "driver-pipeline-error":
            results[case] = "pipeline-failure"
        elif row["event"] == "driver-execution-error":
            results[case] = "execution-failure"
        else:
            results[case] = "setup-failure"
    presented = any(row["event"] == "first-present" and row.get("detail") == "play" for row in records)
    return {"pid": pid, "revision": build, "cases": results, "presented": presented,
            "passed": presented and all(value == "matching" for value in results.values())}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("logs", type=Path, nargs="+")
    options = parser.parse_args()
    reports = []
    for path in options.logs:
        try:
            with path.open(encoding="utf-8") as source:
                reports.append({"log": path.name, **classify(source)})
        except (OSError, ValueError) as error:
            parser.error(f"{path}: {error}")
    print(json.dumps(reports, indent=2))
    if any(not report["passed"] for report in reports):
        parser.exit(1, "Inspect driver-word records and device crash logs, then repeat the affected cold launch.\n")


if __name__ == "__main__":
    main()
