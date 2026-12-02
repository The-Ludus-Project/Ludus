"""Correlate a physical M1 launcher journey with LudusM1 device diagnostics."""

import argparse
import datetime
import json
from pathlib import Path
import re
import sys

MODELS = {"iPhone17,1": "iOS", "iPad16,3": "iOS", "SM-F731N": "Android"}
STEPS = ("launch", "home", "foreground", "end")
# The observer records when the transition was seen, to the nearest second.
OBSERVATION_SKEW_MS = 5000


def milliseconds(stamp):
    value = datetime.datetime.fromisoformat(stamp.replace("Z", "+00:00"))
    if value.tzinfo is None:
        raise ValueError("Record each observation with a timezone.")
    return round(value.timestamp() * 1000)


def read_events(log):
    events = []
    for line in log.splitlines():
        if "LudusM1" not in line:
            continue
        start = line.find("event=")
        if start < 0:
            continue
        fields = dict(re.findall(r"\b([a-z]+)=([A-Za-z0-9_-]+)", line[start:]))
        for field in ("ms", "pid", "seq", "ticks", "generation"):
            if field in fields:
                fields[field] = int(fields[field])
        events.append(fields)
    return events


def evaluate(observation, events):
    model = observation["model"]
    if model not in MODELS:
        raise ValueError(f"Select a declared physical model: {', '.join(MODELS)}.")
    target = MODELS[model]
    mode = observation["mode"]
    if mode not in ("healthy", "control"):
        raise ValueError("Choose healthy or control.")
    build = observation["revision"]
    if not re.fullmatch(r"[0-9a-f]{12}", build):
        raise ValueError("Use the 12-character revision from the built host.")
    stages = [milliseconds(observation["observed"][step]) for step in STEPS]
    if any(a >= b for a, b in zip(stages, stages[1:])):
        raise ValueError("Record launch, Home, foreground and end in time order.")
    if not observation["osVersion"] or not observation["osBuild"]:
        raise ValueError("Record the device OS version and build.")
    record = {key: observation[key] for key in ("model", "osVersion", "osBuild", "revision", "mode", "observed")}
    record.update(shellLaunch="unverified", engineBoot="unverified", lifecycle="unverified", passed=False)
    selected = [e for e in events if stages[0] - OBSERVATION_SKEW_MS <= e["ms"] <= stages[-1] + OBSERVATION_SKEW_MS]
    shells = [e for e in selected if e["event"] == "shell"]
    if len(shells) != 1 or abs(shells[0]["ms"] - stages[0]) > OBSERVATION_SKEW_MS:
        return record
    pid = shells[0]["pid"]
    record.update(shellLaunch="observed", pid=pid)
    diagnostics = [e for e in selected if e["event"] != "shell"]
    if not diagnostics or any(e["pid"] != pid or e.get("target") != target or e.get("build") != build
                              for e in diagnostics):
        return record
    record["diagnostics"] = diagnostics
    if [e["seq"] for e in diagnostics] != list(range(1, len(diagnostics) + 1)):
        return record
    names = [e["event"] for e in diagnostics]
    if any(x in names for x in ("overflow", "failed", "clock-regression")):
        return record
    marker = "ready" if mode == "healthy" else "control"
    if names[0] != marker or names.count(marker) != 1 or ("ready" if mode == "control" else "control") in names:
        return record
    if mode == "healthy":
        record["engineBoot"] = "verified"
    elif any(e["ticks"] != 0 or e["event"] in ("baseline", "ticking") for e in diagnostics):
        return record
    if "background" not in names or names.count("shutdown") != 1 or names[-1] != "shutdown":
        return record
    background = names.index("background")
    if "active" not in names[:background] or "active" not in names[background + 1:]:
        return record
    resumed = names.index("active", background + 1)
    if any(abs(diagnostics[i]["ms"] - stages[j]) > OBSERVATION_SKEW_MS
           for i, j in ((background, 1), (resumed, 2), (-1, 3))):
        return record
    later_backgrounds = [e for e in diagnostics[background + 1:] if e["event"] == "background"]
    if any(abs(e["ms"] - stages[-1]) > OBSERVATION_SKEW_MS for e in later_backgrounds):
        return record
    paused_ticks = diagnostics[background]["ticks"]
    if any(e["ticks"] != paused_ticks for e in diagnostics[background:resumed + 1]):
        return record
    if mode == "healthy":
        before = names[:background]
        after = names[resumed:]
        if not all("baseline" in part and "ticking" in part and part.index("baseline") < part.index("ticking")
                   for part in (before, after)):
            return record
        first = diagnostics[resumed + after.index("baseline")]
        tick = diagnostics[resumed + after.index("ticking")]
        if paused_ticks == 0 or first["ticks"] != paused_ticks or tick["ticks"] <= paused_ticks:
            return record
    record.update(lifecycle="verified", passed=True)
    return record


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("observation", type=Path)
    parser.add_argument("log", type=Path)
    options = parser.parse_args()
    try:
        record = evaluate(json.loads(options.observation.read_text()), read_events(options.log.read_text()))
    except (ValueError, TypeError, KeyError, OSError) as error:
        parser.exit(2, f"Cannot evaluate M1 evidence ({error}). Check the observation fields and exported log.\n")
    print(json.dumps(record, indent=2))
    return 0 if record["passed"] else 1


if __name__ == "__main__":
    sys.exit(main())
