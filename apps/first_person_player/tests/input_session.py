"""Collect one consented session after private calibration. Never show delay labels."""
import argparse
import json
from pathlib import Path
import time

from input_fixture import digest, record
from input_pairs import report
from input_response import NARROW, WIDE

INSTRUCTIONS = {
    "route": "Turn to the mark, walk through the doorway and stop on the stripe.",
    "blind": "Center the mark and hold.",
    "wide": f"Center the mark within ±{WIDE} radians and hold.",
    "narrow": f"Center the mark within ±{NARROW} radians and hold.",
}


def schedule(ticks, reverse):
    """Alternate route starts and counterbalance condition order across participants."""
    forward, backward = (0, ticks), (ticks, 0)
    if reverse:
        forward, backward = backward, forward
    yield "route", "left", forward
    yield "route", "right", backward
    yield "blind", "left", forward
    yield "wide", "left", forward
    yield "narrow", "left", backward
    yield "wide", "left", backward
    yield "narrow", "left", forward


def ask(prompt, choices=()):
    while True:
        answer = input(prompt + " ").strip()
        if answer and (not choices or answer in choices):
            return answer


def collect(player, manifest_path, destination, reverse):
    manifest = json.loads(manifest_path.read_text())
    root = manifest_path.parent
    if destination.parent.resolve() != root.resolve() or destination.exists() or manifest.get("players"):
        raise ValueError("Use a calibration-only manifest and a fresh sibling session filename")
    result = report(manifest, root)
    controls = result["controls"]
    if not result["qualification"] or not result["calibration"]["separated"]:
        raise ValueError("Provide qualifying scripts and repeat calibration until the delay is distinct")
    if digest(player) != controls["player_sha256"]:
        raise ValueError("Use the calibrated player executable")
    if ask("Permission to record anonymous input, poses and answers and use a doorway cue? yes/no",
           ("yes", "no")) != "yes":
        return
    participant = dict(id=ask("Anonymous code?"), familiarity=ask("First-person game familiarity?"), pairs=[])
    manifest["players"] = [participant]
    directory = root / destination.stem
    directory.mkdir()
    plan = list(schedule(result["calibration"]["delay_ticks"], reverse))
    (directory / "order.json").write_text(json.dumps(plan, indent=2) + "\n")
    for index, (task, side, delays) in enumerate(plan):
        pair = dict(task=task, runs=[])
        for position, delay in enumerate(delays):
            name = f"{directory.name}/run-{index + 1}-{position + 1}"
            print(INSTRUCTIONS[task])
            input("Press Return to launch. Press Enter in the player, perform the task, hold still for a second and close.")
            record(player, root / name, "route" if task == "route" else "turn", delay,
                   controls["path"], side=side, setup=controls["setup"])
            ended = time.monotonic()
            pair["runs"].append(name)
            if task == "route":
                initial = ask("How responsive did that run feel?")
                elapsed = time.monotonic() - ended
                prompted = ask("From leaving the turn to clearing the doorway, what did you correct, if anything, and why?")
                pair.setdefault("accounts", []).append(dict(initial=initial, format="description",
                                                             elapsed_s=elapsed, prompted=prompted))
        if task == "blind":
            pair["slower"] = ask("Which turn felt slower? first/second/unsure", ("first", "second", "unsure"))
        participant["pairs"].append(pair)
        destination.write_text(json.dumps(manifest, indent=2) + "\n")
    report(manifest, root)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("player", type=Path)
    parser.add_argument("calibration", type=Path)
    parser.add_argument("session", type=Path)
    parser.add_argument("--reverse", action="store_true")
    args = parser.parse_args()
    collect(args.player, args.calibration, args.session, args.reverse)
