"""Open packaged World apps as a player does, and check the message of each one that cannot start.

Needs a macOS desktop session whose terminal may control Finder and System Events and record the screen. Each app
opens twice: from Finder, for its window and a screenshot, and as a launchd job, for its log and exit code.
"""
import argparse
import json
import os
from pathlib import Path
import plistlib
import re
import signal
import subprocess
import time

from packaged_failure_fixture import CASES, NAME, package

HEALTHY = "healthy"
READY = "World ready."
PLAYER_MESSAGE = "[PackagedWorld]"
# The first start also compiles the game's Metal pipelines.
START_SECONDS = 180
WINDOW_SECONDS = 30
EXIT_SECONDS = 30
AUTOMATION_SECONDS = 60
POLL_SECONDS = 0.25
# Lets a window finish its opening animation, and a game that fails late show its message.
SETTLE_SECONDS = 2
HEALTHY_SECONDS = 10

OPEN_IN_FINDER = """
function run(argv) { Application('Finder').open(Path(argv[0])); }
"""
DESCRIBE = """
function run(argv) {
    const found = Application('System Events').applicationProcesses.whose({ unixId: Number(argv[0]) })();
    if (found.length === 0) { return JSON.stringify({ front: false, windows: [] }); }
    return JSON.stringify({ front: found[0].frontmost(), windows: found[0].windows().map(shown => ({
        texts: shown.staticTexts().map(text => text.value()),
        buttons: shown.buttons().map(button => button.name() || button.subrole()) })) });
}
"""
PRESS = """
function run(argv) {
    const player = Application('System Events').applicationProcesses.whose({ unixId: Number(argv[0]) })()[0];
    player.windows()[0].buttons().find(button => (button.name() || button.subrole()) === argv[1]).click();
}
"""


def automate(script, *arguments):
    run = subprocess.run(["/usr/bin/osascript", "-l", "JavaScript", "-e", script, *map(str, arguments)],
                         capture_output=True, text=True, timeout=AUTOMATION_SECONDS)
    if run.returncode != 0:
        raise RuntimeError(f"osascript failed: {run.stderr}")
    return run.stdout


def wait_for(check, seconds, what):
    deadline = time.monotonic() + seconds
    while True:
        value = check()
        if value:
            return value
        if time.monotonic() > deadline:
            raise RuntimeError(f"Waited {seconds} s for {what}")
        time.sleep(POLL_SECONDS)


def find_process(entry):
    """The process id of the app that runs entry, or None."""
    listing = subprocess.run(["/bin/ps", "-axo", "pid=,command="], capture_output=True, text=True, check=True).stdout
    for line in listing.splitlines():
        identifier, _, command = line.strip().partition(" ")
        if command.strip() == str(entry):
            return int(identifier)
    return None


def describe_window(process):
    """What the app shows once it has a window, or None before that."""
    shown = json.loads(automate(DESCRIBE, process))
    return shown if shown["windows"] else None


def require_message(shown, message):
    window = shown["windows"][0]
    if len(shown["windows"]) != 1 or message not in window["texts"] or window["buttons"] != ["Quit"]:
        raise RuntimeError(f"Expected one window with {message!r} and a Quit button, got {shown}")


def require_game(shown):
    if len(shown["windows"]) != 1 or "Quit" in shown["windows"][0]["buttons"]:
        raise RuntimeError(f"Expected only the game window, got {shown}")


def close(process, button, entry):
    automate(PRESS, process, button)
    wait_for(lambda: find_process(entry) is None, EXIT_SECONDS, f"{entry} to exit after {button}")


def open_from_finder(name, app, entry, message, output):
    automate(OPEN_IN_FINDER, app)
    process = wait_for(lambda: find_process(entry), WINDOW_SECONDS, f"{name} to start")
    wait_for(lambda: describe_window(process), WINDOW_SECONDS, f"the window of {name}")
    time.sleep(SETTLE_SECONDS if message is not None else HEALTHY_SECONDS)
    subprocess.run(["/usr/sbin/screencapture", "-x", str(output / f"{name}.png")], check=True,
                   timeout=AUTOMATION_SECONDS)
    shown = describe_window(process)
    if shown is None or shown["front"] is not True:
        raise RuntimeError(f"{name} is not in front: {shown}")
    if message is None:
        require_game(shown)
        close(process, "AXCloseButton", entry)
    else:
        require_message(shown, message)
        close(process, "Quit", entry)
    print(f"{name} from Finder: {shown}", flush=True)


def run_as_launchd_job(name, entry, message, output):
    """Repeat the start under launchd, which reports the exit code that Finder does not."""
    log = output / f"{name}.log"
    label = f"ludus.packaged-failure.{os.getpid()}.{name}"
    domain = f"gui/{os.getuid()}"
    job = output / f"{name}.plist"
    job.write_bytes(plistlib.dumps({"Label": label, "ProgramArguments": [str(entry)], "RunAtLoad": True,
                                    "ProcessType": "Interactive", "StandardOutPath": str(log),
                                    "StandardErrorPath": str(log)}))
    subprocess.run(["/bin/launchctl", "bootstrap", domain, str(job)], check=True)
    try:
        process = wait_for(lambda: find_process(entry), WINDOW_SECONDS, f"{name} to start")
        expected = READY if message is None else message
        wait_for(lambda: log.exists() and expected in log.read_text(errors="replace"), START_SECONDS,
                 f"{expected!r} in {log}")
        shown = wait_for(lambda: describe_window(process), WINDOW_SECONDS, f"the window of {name}")
        if message is None:
            require_game(shown)
            close(process, "AXCloseButton", entry)
        else:
            require_message(shown, message)
            close(process, "Quit", entry)
        state = subprocess.run(["/bin/launchctl", "print", f"{domain}/{label}"], capture_output=True, text=True,
                               check=True).stdout
    finally:
        subprocess.run(["/bin/launchctl", "bootout", f"{domain}/{label}"], capture_output=True)
    code = re.search(r"last exit code = (\d+)", state)
    wanted = 0 if message is None else 1
    if code is None or int(code.group(1)) != wanted:
        raise RuntimeError(f"{name}: expected exit {wanted}, launchd reports {state}")
    if message is None and PLAYER_MESSAGE in log.read_text(errors="replace"):
        raise RuntimeError(f"{name}: a normal quit reported a failure, see {log}")
    print(f"{name} as a launchd job: exit {wanted}", flush=True)


def check(name, message, player, output):
    entry, snapshot = package(output / name, player)
    if name in CASES:
        CASES[name][0](snapshot)
    app = entry.parents[2]
    try:
        run_as_launchd_job(name, entry, message, output)
        open_from_finder(name, app, entry, message, output)
    except Exception:
        subprocess.run(["/usr/sbin/screencapture", "-x", str(output / f"{name}-failed.png")])
        log = output / f"{name}.log"
        if log.exists():
            print(log.read_text(errors="replace")[-3000:], flush=True)
        process = find_process(entry)
        if process is not None:
            os.kill(process, signal.SIGKILL)
        raise


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("player", type=lambda value: Path(value).resolve())
    parser.add_argument("output", type=lambda value: Path(value).resolve(),
                        help="new folder for the apps, screenshots and logs")
    args = parser.parse_args()
    args.output.mkdir()
    failures = []
    for name, message in [(HEALTHY, None), *((name, case[1]) for name, case in CASES.items())]:
        try:
            check(name, message, args.player, args.output)
        except Exception as error:  # Report every case: one macOS run is slow to repeat.
            failures.append(f"{name}: {error}")
    if failures:
        raise SystemExit("\n".join(failures))
    print(f"{NAME}: every message matched. Screenshots are in {args.output}.")


if __name__ == "__main__":
    main()
