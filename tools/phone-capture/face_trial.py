"""Private facilitator sheet for independent, muted two-delivery comparisons."""

import argparse
import json
from pathlib import Path
import random

from capture import read

GROUPS = ("source", "authored", "jaw", "raw", "corrected")
VIEWERS = 5
MIN_CORRECT = 4


def schedule():
    rng = random.SystemRandom()
    rows = []
    for group in GROUPS:
        for _ in range(VIEWERS):
            order = ["hesitation", "relief"]
            rng.shuffle(order)
            rows.append(
                dict(group=group, order=order, viewer="", unseen=None, sincere=None, beats="", mismatches="")
            )
    rng.shuffle(rows)
    return rows


def evaluate(rows):
    seen = set()
    results = {}
    for group in GROUPS:
        answers = [row for row in rows if row["group"] == group]
        if len(answers) != VIEWERS or len(rows) != VIEWERS * len(GROUPS):
            raise ValueError("Complete five sessions per group before scoring")
        correct = 0
        for row in answers:
            viewer = row["viewer"].strip()
            if not viewer or viewer in seen or row["unseen"] is not True:
                raise ValueError(
                    "Use a distinct anonymous viewer who has not seen the recordings for each row"
                )
            seen.add(viewer)
            if (
                sorted(row["order"]) != ["hesitation", "relief"]
                or row["sincere"] not in ("A", "B", "unsure")
                or not row["beats"].strip()
                or not row["mismatches"].strip()
            ):
                raise ValueError(
                    "Record A, B or unsure and both observations, writing 'none' where appropriate"
                )
            expected = "AB"[row["order"].index("relief")]
            correct += row["sincere"] == expected
        results[group] = correct
    if results["source"] < MIN_CORRECT:
        decision = "Reshoot the ambiguous source"
    elif results["authored"] < MIN_CORRECT:
        decision = "Revise the authored control or rig"
    elif results["corrected"] < MIN_CORRECT or results["corrected"] <= results["jaw"]:
        decision = "Revise the solve and inspect the missed beats"
    else:
        decision = "Recognition passed. Review mismatches and artist minutes before continuing"
    return dict(viewersPerGroup=VIEWERS, correct=results, decision=decision)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    command = parser.add_mutually_exclusive_group(required=True)
    command.add_argument("--prepare", type=Path)
    command.add_argument("--score", type=Path)
    options = parser.parse_args()
    try:
        if options.prepare:
            with options.prepare.open("x", encoding="utf-8") as output:
                json.dump(schedule(), output, indent=2)
        else:
            print(json.dumps(evaluate(read(options.score)), indent=2))
    except (KeyError, TypeError, ValueError, OSError, AttributeError) as error:
        parser.error(f"{error}. Check the private facilitator sheet")
