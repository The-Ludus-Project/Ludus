"""Replay the Game API fixture through standalone players and the Editor Play supervisor."""
import argparse
from contextlib import closing
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time


def check_trace(output, terminal):
    trace = [line for line in output.splitlines() if line.startswith("frame-contract ")]
    expected = ["frame-contract ok"] * 3 + [f"frame-contract {terminal}", "frame-contract destroy"]
    if trace != expected:
        raise RuntimeError(f"Expected {expected!r}; received {trace!r}.")
    return [line for line in output.splitlines() if line.startswith("layout ")]


def fixture_environment(*, fatal):
    environment = os.environ.copy()
    environment.pop("LUDUS_GAME_FRAME_TRACE", None)
    environment.pop("LUDUS_GAME_FRAME_FATAL", None)
    if fatal:
        environment["LUDUS_GAME_FRAME_FATAL"] = "1"
    return environment


def check_standalone(player, *, fatal, paused_exit_code):
    result = subprocess.run([player, "--headless", "--max-frames", "8"],
                            env=fixture_environment(fatal=fatal), capture_output=True, text=True, timeout=10)
    exit_code = 7 if fatal else paused_exit_code
    if result.returncode != exit_code:
        raise RuntimeError(f"{player} exited {result.returncode}; expected {exit_code}.\n"
                           f"{result.stdout}\n{result.stderr}")
    return check_trace(result.stdout, "fatal" if fatal else "script paused")


def check_supervised(root, host, module, *, fatal):
    sys.path[:0] = [str(root / "scripts/python"), str(root / "modules/runtime/game_host/tests")]
    from configuration_acceptance import prepare_project
    from play_build import project_identity, source_inputs
    from play_documents import digest, read_play_descriptor
    from test_play_host_acceptance import Client, fixture_publisher

    with tempfile.TemporaryDirectory(prefix="ludus-frame-play-") as directory:
        project = Path(directory).resolve()
        prepare_project(project, with_startup=False)
        (project / "src/fixture.cpp").write_bytes(Path(__file__).with_name("game.cpp").read_bytes())
        descriptor = project / "ludus.project.json"
        preset = json.loads(descriptor.read_bytes())["preset"]
        inputs = source_inputs(project, project, read_play_descriptor(project), project / "out/build" / preset)
        generation = fixture_publisher(project)(
            generations_root=project / ".ludus/generations" / preset, module_artifact=module, host_artifact=host,
            symbol_artifact=None, declared_source_inputs=inputs, authored_payload=None,
            manifest_fields=dict(project_id=project_identity(descriptor), game_id="0000000000000001",
                                 host_target="host", module_target="game", build_request_revision="game-frame"))
        trace = project / "frame-trace.txt"
        environment = fixture_environment(fatal=fatal)
        environment["LUDUS_GAME_FRAME_TRACE"] = str(trace)
        try:
            with closing(Client(root, env=environment)) as client:
                start = dict(protocol=1, type="start", epoch="0000000000000001", request="0000000000000001",
                             project=str(descriptor), expected_sha256=digest(descriptor.read_bytes()),
                             generation_path=str(generation))
                client.send(start)
                result = client.wait(lambda event: event["type"] == "result" and event.get("request") == start["request"])
                if result["status"] != "Ok":
                    raise RuntimeError(f"Editor Play rejected the fixture: {result}")
                if not fatal:
                    deadline = time.monotonic() + 5
                    request = 2
                    while True:
                        status = client.command(request, command="Status")["host"]
                        if status["script_paused"]:
                            break
                        if time.monotonic() >= deadline:
                            raise RuntimeError(f"Editor Play did not retain the script pause: {status}")
                        time.sleep(0.025)
                        request += 1
                    time.sleep(0.15)
                    retained = client.command(request + 1, command="Status")["host"]
                    for snapshot in (status, retained):
                        if not snapshot["script_paused"] or snapshot["frame_index"] != 3 or snapshot["sim_ticks"] != 3:
                            raise RuntimeError(f"Unexpected pause state: {snapshot}")
                    client.command(request + 2, command="Stop")
                ended = next((event for event in client.events if event["type"] == "ended"), None)
                if ended is None:
                    ended = client.wait(lambda event: event["type"] == "ended")
                if ended["exit_code"] != (7 if fatal else 0) or not ended["cleanup_confirmed"]:
                    raise RuntimeError(f"Editor Play did not retire the fixture: {ended}")
            return check_trace(trace.read_text(encoding="utf-8"), "fatal" if fatal else "script paused")
        finally:
            generation.chmod(0o700)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", required=True, type=Path)
    parser.add_argument("--module", required=True, type=Path)
    parser.add_argument("--shipping", required=True, type=Path)
    parser.add_argument("--root", required=True, type=Path)
    parser.add_argument("--before-consolidation", action="store_true")
    options = parser.parse_args()
    static = check_standalone(options.shipping, fatal=False,
                              paused_exit_code=7 if options.before_consolidation else 0)
    check_standalone(options.shipping, fatal=True, paused_exit_code=0)
    dynamic = check_supervised(options.root.resolve(), options.host, options.module, fatal=False)
    check_supervised(options.root.resolve(), options.host, options.module, fatal=True)
    print("Native static ABI layout\n" + "\n".join(static))
    print("Native hosted ABI layout\n" + "\n".join(dynamic))


if __name__ == "__main__":
    main()
