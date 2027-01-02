"""Run the installed OW3 project through the Editor's generation builder and Play supervisor on Linux."""
from __future__ import annotations

import hashlib
import os
from pathlib import Path
import shutil
import tempfile
import time

import editor_tool
from test_editor_tool import ProtocolClient
from test_play_host_acceptance import Client

ROOT = Path(__file__).resolve().parents[2]
FIRST = "0000000000000001"


def build_generation(descriptor: Path, digest: str) -> Path:
    builder = ProtocolClient(editor_tool._make_context(ROOT))
    try:
        builder.send(dict(protocol=1, job=FIRST, operation="build_generation",
                          project=str(descriptor), expected_sha256=digest))
        events = builder.events(timeout=180)
        if builder.exit_code != 0:
            raise RuntimeError(events[-8:])
        return Path(next(event["path"] for event in events if event["type"] == "generation"))
    finally:
        builder.close_stdin()
        builder.cleanup()


def play(descriptor: Path, digest: str, generation: Path) -> None:
    client = Client(ROOT)
    try:
        client.send(dict(protocol=1, type="start", epoch=FIRST, request=FIRST,
                         project=str(descriptor), expected_sha256=digest, generation_path=str(generation)))
        started = client.wait(lambda event: event["type"] == "result" and event.get("request") == FIRST)
        if started["status"] != "Ok":
            raise RuntimeError(started)
        deadline = time.monotonic() + 60
        request = 2
        while time.monotonic() < deadline:
            response = client.command(request, command="Status")
            if response["status"] != "Ok":
                raise RuntimeError(client.events[-8:])
            request += 1
            output = "".join(event["text"] for event in client.events if event["type"] == "output")
            if "OW3 peak container bytes" in output:
                print(output.strip())
                print("Editor simulation ticks", response["host"]["sim_ticks"])
                if "OW3 routes 100" not in output or "OW3 CPU frame p99" not in output:
                    raise RuntimeError("Incomplete traversal report")
                break
            time.sleep(0.25)
        else:
            raise RuntimeError(client.events[-8:])
        stopped = client.command(request, command="Stop")
        if stopped.get("cleanup_confirmed") is not True:
            raise RuntimeError(stopped)
    finally:
        client.close()


def main() -> None:
    if not os.getenv("LUDUS_SDK_PREFIX"):
        raise SystemExit("Set LUDUS_SDK_PREFIX to the installed Linux Development SDK.")
    with tempfile.TemporaryDirectory(dir=ROOT / "out") as directory:
        project = Path(directory) / "route"
        shutil.copytree(ROOT / "tests/sdk_consumer/world_traversal", project,
                        ignore=shutil.ignore_patterns("out", ".ludus"))
        descriptor = project / "ludus.project.json"
        digest = hashlib.sha256(descriptor.read_bytes()).hexdigest()
        play(descriptor, digest, build_generation(descriptor, digest))


if __name__ == "__main__":
    main()
