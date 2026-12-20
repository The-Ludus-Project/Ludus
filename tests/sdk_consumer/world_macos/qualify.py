"""Exercise the installed, relocated Apple silicon packages against a private loopback receiver."""
from __future__ import annotations

import argparse
import hashlib
import http.server
import json
import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "apps/editor/tests"))
sys.path.insert(0, str(ROOT / "scripts/python"))
from crash_receiver import Receiver, parse_multipart, unpack
from macos_world_symbols import read_crash, resolve

APP = "ludus_world_demo.app"
PLAYER = Path("Contents/MacOS/ludus_world_demo")


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def verify_handoff(package, control, evidence):
    """Reuse the retained dump for all three symbol checks. Keep the receipt beside the report."""
    dump = evidence / "report.dmp"
    identifier, _, _ = read_crash(dump.read_bytes())
    event = json.loads((evidence / "event.json").read_bytes())
    manifest = json.loads((evidence / "manifest.json").read_bytes())
    caller = resolve(dump, package, package / f"{APP}.dSYM")
    require(f"crash_reporting.mm:{manifest['assertion']['line']})" in caller,
            "Recovered source line differs from the fatal packet")
    record = {
        "release": event["release"],
        "package": str(package.resolve()),
        "report_sha256": hashlib.sha256(dump.read_bytes()).hexdigest(),
        "player_uuid": str(identifier),
        "caller": caller,
        "destination": "loopback",
    }
    with tempfile.TemporaryDirectory(dir=evidence) as directory:
        other = Path(directory) / f"{APP}.dSYM"
        subprocess.run(["xcrun", "dsymutil", control / APP / PLAYER, "-o", other], check=True)
        for name, candidate in (("different_build", other), ("missing", Path(directory) / "missing.dSYM")):
            try:
                resolve(dump, package, candidate)
            except ValueError as error:
                require("Unresolved" in str(error) and str(identifier) in str(error),
                        f"{name} must report the required UUID")
                record[name] = str(error)
            else:
                raise RuntimeError(f"Unexpected match for {name}")
    (evidence / "qualification.json").write_text(json.dumps(record, indent=2) + "\n")
    print("Verified the caller line and rejected wrong and missing symbols.")


def exercise(package, control, build_id, evidence):
    evidence.mkdir(mode=0o700, parents=True, exist_ok=False)
    with tempfile.TemporaryDirectory(dir=evidence) as directory:
        root = Path(directory)
        plain = shutil.copytree(control / APP, root / "Control.app") / PLAYER
        player = shutil.copytree(package / APP, root / APP) / PLAYER
        environment = {key: os.environ[key] for key in ("PATH", "TMPDIR") if key in os.environ}
        environment.update(HOME=str(root), CFFIXED_USER_HOME=str(root))
        require(not plain.with_name("ludus_crash_handler").exists(), "Unexpected control handler")
        for command in (["otool", "-L"], ["nm"]):
            # otool echoes its input path. A checkout named after Sentry must not count as a linked library.
            symbols = subprocess.check_output([*command, plain.name], cwd=plain.parent).lower()
            require(b"crashpad" not in symbols and b"sentry" not in symbols, "Control links a reporter")
        for mode in (["--headless"], ["--frames", "3"]):
            subprocess.run([plain, *mode], cwd=root, env=environment, check=True, timeout=60)
        require(os.access(player.with_name("ludus_crash_handler"), os.X_OK), "Missing executable handler")
        require(not any(root.rglob("*.dmp")), "Unexpected control report")

        with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Receiver) as server:
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                profile = root / "clean-profile"
                environment.update(LUDUS_WORLD_TEST_PROFILE=str(profile), LUDUS_WORLD_TEST_PORT=str(server.server_port))
                subprocess.run([player, "--frames", "3"], cwd=root, env=environment, check=True, timeout=60)
                result = subprocess.run([player, "--qualify-world-crash"], cwd=root, env=environment, timeout=30)
                require(result.returncode == -signal.SIGABRT, "Expected an isolated qualification assertion")
                deadline = time.monotonic() + 20
                while not list(profile.rglob("*.dmp")) and time.monotonic() < deadline:
                    time.sleep(0.1)
                dumps = list(profile.rglob("*.dmp"))
                require(len(dumps) == 1, "Expected one retained report")
                local = dumps[0].read_bytes()
                require(local.startswith(b"MDMP"), "Invalid local minidump")
                require(Receiver.events.empty(), "Unexpected request before opt-in")
                # Only the loopback build creates this destination. Never opt a configured live build in.
                require(dumps[0].is_relative_to(profile / f"loopback-{server.server_port}"),
                        "Refusing to send a non-loopback report")
                child = subprocess.Popen([player, "--send-crash-reports", "--frames", "600"],
                                         cwd=root, env=environment)
                try:
                    path, body, content_type = Receiver.events.get(timeout=30)
                    require(path == "/api/42/minidump/?sentry_key=test", "Unexpected upload route")
                    require(child.wait(timeout=120) == 0, "Opted-in player failed")
                finally:
                    if child.poll() is None:
                        child.terminate()
                        child.wait(timeout=10)
            finally:
                server.shutdown()
                thread.join(timeout=5)

        parts = parse_multipart(content_type, body)
        require(parts["upload_file_minidump"] == local, "Uploaded dump differs from the consent-off report")
        manifest_bytes = parts["ludus-crash-diagnostics.json"]
        event_bytes = parts["__sentry-event"]
        require(max(len(manifest_bytes), len(event_bytes)) <= 16384, "Diagnostics exceeded the v1 limits")
        manifest = json.loads(manifest_bytes)
        event, size = unpack(event_bytes)
        require(size == len(event_bytes) and event["release"] == f"ludus-world-demo@{build_id}",
                "Wrong player release")
        # A normal relaunch must submit the classification frozen at capture, including the fallback annotation.
        for payload in (event, json.loads(parts["sentry"])):
            require(payload["environment"] == "qualification" and payload["tags"]["crash_kind"] == "qualification"
                    and payload["fingerprint"] == ["{{ default }}", "ludus-qualification"],
                    "Controlled World crash lost its qualification metadata")
        build = manifest["build"]
        require(build["state"] == "available" and build["component"] == event["tags"]["component"] == "world-demo"
                and build["revision"] == event["tags"]["revision"] and event["tags"]["sdk_revision"],
                "Missing or inconsistent app and SDK identity")
        assertion = manifest["assertion"]
        require(assertion["state"] == "available" and assertion["kind"] == "REQUIRE"
                and assertion["file"].endswith("crash_reporting.mm") and assertion["line"] > 0,
                "Missing controlled failure site")
        require(event["contexts"]["ludus_assertion"]["kind"] == "REQUIRE"
                and 0 < len(manifest["breadcrumbs"]["items"]) <= 32 and event["breadcrumbs"]["values"],
                "Missing bounded breadcrumbs or assertion context")
        (evidence / "report.dmp").write_bytes(local)
        (evidence / "manifest.json").write_bytes(manifest_bytes)
        (evidence / "event.json").write_text(json.dumps(event, indent=2))
        print(f"Verified {event['release']} local capture, consented loopback delivery and diagnostics.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("package", type=Path)
    parser.add_argument("control", type=Path)
    parser.add_argument("build_id")
    parser.add_argument("evidence", type=Path)
    arguments = parser.parse_args()
    exercise(arguments.package, arguments.control, arguments.build_id, arguments.evidence.resolve())
    verify_handoff(arguments.package, arguments.control, arguments.evidence.resolve())
