"""Reject each malformed player command line with a message that names the option and its accepted values."""
import argparse
from pathlib import Path
import subprocess
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("player", type=Path)
    parser.add_argument("levels", type=Path)
    arguments = parser.parse_args()
    room = str(arguments.levels / "first-room.world.json")
    cases = [
        (["--sequence", "--follow-camera"], "Run --sequence without --headless or --follow-camera."),
        (["--headless", "--sequence"], "Run --sequence without --headless or --follow-camera."),
        (["--no-such-option"], "Unknown option '--no-such-option'. Use --headless"),
        (["--headless", "--frames"], "--frames is missing its value. Use --frames N."),
        (["--headless", "--frames", "0"], "--frames needs a whole number of at least 1, not '0'."),
        (["--headless", "--frames", "ten"], "--frames needs a whole number of at least 1, not 'ten'."),
        (["--headless", "--frame-rate", "1001"],
         "--frame-rate needs a whole number from 1 to 1000 frames per second, not '1001'."),
        (["--headless", "--trace-output", ""], "--trace-output needs a path of 1 to 4096 bytes; this one has 0."),
        (["--level-pack", "levels.lupak"], "--level-pack is missing its value. Use --level-pack PACK ENTRY."),
        (["--level-pack", "levels.lupak", "../outside.json"],
         "--level-pack needs an entry path inside the pack, such as first-room.world.json, not '../outside.json'."),
        (["--level", room, "--level", room], "--level repeats the level choice. Supply --level or --level-pack once."),
        (["--headless", "--pacing-trace"], "Run a pacing trace in a native window without --headless."),
        (["--pacing-report", "--frames", "18446744073709551615"], "Cannot reserve the pacing trace"),
        (["--headless", "--pacing-report"], "--pacing-report needs --frames N to bound the run."),
    ]
    if sys.platform in ("linux", "darwin"):
        cases.extend([
            (["--gameplay-audio"], "--gameplay-audio is missing its value. Use --gameplay-audio DIRECTORY."),
            (["--gameplay-audio", ""], "Use --gameplay-audio DIRECTORY once"),
            (["--gameplay-audio", "audio", "--room-cues", "scan"], "in a native window without --room-cues"),
        ])
    failures = []
    for options, expected in cases:
        command = [arguments.player, *options]
        result = subprocess.run(command, capture_output=True, text=True, encoding="utf-8",
                                errors="replace", timeout=30)
        output = result.stdout + result.stderr
        if result.returncode == 0 or expected not in output:
            failures.append(f"{options}: exit {result.returncode}, expected '{expected}'\n{output}")
    if failures:
        raise RuntimeError("Malformed command lines were not reported:\n" + "\n".join(failures))
    print(f"Rejected {len(cases)} malformed command lines with option-specific messages.")


if __name__ == "__main__":
    main()
