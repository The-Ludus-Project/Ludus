"""Launch one cooked input-response trial in a native window and retain its raw evidence."""
import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import subprocess
import sys
import time

from native_fixture import make_fixture

SOURCES = {"script": "local", "walk": "local", "turn": "participant", "route": "participant",
           "agent-aim": "agent", "agent-route": "agent"}
ROOT = Path(__file__).resolve().parents[3]
START = "Trial sequence started."


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def launch(player, world, output, mode, delay, location, path, pause):
    arguments = [str(world), "start", "--input-trial", mode, str(delay), location, str(output)]
    env = os.environ.copy()
    env.pop("LUDUS_HOSTED_WINDOW", None)
    env.pop("LUDUS_HOSTED_CAPTURE_DIRECTORY", None)
    log = ""
    pauses = []

    def observe(text):
        nonlocal log
        log += text
        if pause and not pauses and START in log:
            # Stall only this external launcher. The sequence lives entirely in the child.
            before = time.monotonic_ns()
            time.sleep(.8)
            pauses.append((before, time.monotonic_ns()))

    if path == "native":
        with subprocess.Popen([player, *arguments], cwd=output, env=env, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, text=True) as child:
            for line in child.stdout:
                observe(line)
            success = child.wait() == 0 and "World ready." in log
    else:
        # Enter the Editor Play operation at its already-cooked native-window runtime stage.
        sys.path.insert(0, str(ROOT / "scripts/python"))
        import editor_tool

        ready = False

        def receive(line):
            nonlocal ready
            event = json.loads(line)
            if event["type"] == "runtime_ready":
                ready = True
            if event["type"] == "output":
                observe(event["text"])

        control, parent = os.pipe()
        try:
            os.set_blocking(control, False)
            writer = editor_tool.ProtocolWriter("response", receive)
            context = editor_tool.ToolContext(ROOT, None, None, builtin_player=player)
            operation = editor_tool.Operation(context, writer, "response", "play", world, "", control)
            result = operation._run_runtime(player, output, arguments, env, is_builtin=True)
            success = ready and result.outcome == "success" and result.cleanup_confirmed
            log += result.message
        finally:
            os.close(control)
            os.close(parent)
    (output / "player.log").write_text(log)
    if not success or START not in log or bool(pauses) != pause:
        raise RuntimeError(f"Trial did not complete. Check {output / 'player.log'}\n{log[-1500:]}")
    return pauses


def record(player, output, mode, delay, path, location="upper", pause=False, side="left", setup=None):
    if pause and mode != "script":
        raise ValueError("Use the launcher pause only for scripted fixed turns")
    if SOURCES[mode] == "participant":
        required = ("device", "connection", "report_hz", "display", "display_mode", "instrument", "precision_ns")
        if not setup or any(not setup.get(key) for key in required) or setup["precision_ns"] <= 0:
            raise ValueError(f"Record {required} in --setup before participant trials")
    output = output.resolve()
    player = player.resolve(strict=True)
    output.mkdir(parents=True)
    world = output / "doorway.luplay"
    angle = .5 if side == "left" else -.5
    if side != "left" and mode not in ("route", "agent-route"):
        raise ValueError("Use the same left start for all fixed turns and qualification walks")
    make_fixture(world, (0, math.sin(angle / 2), 0, math.cos(angle / 2)),
                 response_route=True, world="response-doorway")
    identity = dict(path=path, player_sha256=digest(player), world_sha256=digest(world),
                    side=side, setup=setup, source=SOURCES[mode])
    pauses = launch(player, world, output, mode, delay, location, path, pause)
    trace = output / "frames.json"
    identity.update(trace_sha256=digest(trace), launcher_pause_ns=pauses)
    (output / "identity.json").write_text(json.dumps(identity, indent=2) + "\n")
    return output


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("player", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("mode", choices=tuple(SOURCES))
    parser.add_argument("--path", choices=["native", "supervised"], required=True)
    parser.add_argument("--delay", type=int, default=0, help="whole gameplay ticks, 0 to 30")
    parser.add_argument("--location", choices=["upper", "lower"], default="upper")
    parser.add_argument("--side", choices=["left", "right"], default="left")
    parser.add_argument("--pause", action="store_true")
    parser.add_argument("--setup", type=Path)
    args = parser.parse_args()
    record(args.player, args.output, args.mode, args.delay, args.path, args.location, args.pause,
           args.side, json.loads(args.setup.read_text()) if args.setup else None)
