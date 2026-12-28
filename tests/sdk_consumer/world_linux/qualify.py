"""Exercise relocated Linux Release packages using only disposable profiles and loopback."""
from __future__ import annotations

import argparse
import http.server
import json
import os
from pathlib import Path
import re
import resource
import shutil
import signal
import subprocess
import sys
import tempfile
import threading

from elftools.dwarf.callframe import FDE
from elftools.elf.elffile import ELFFile

from retain import PLAYER, build_id
from symbols import symbolize, unwind

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "apps/editor/tests"))
sys.path.insert(0, str(ROOT / "scripts/python"))
from crash_receiver import Receiver, parse_multipart, unpack
from ludus_tools.package_native import validate_native

ENTRY = "bin/" + PLAYER
HANDLER = "bin/ludus_crash_handler"


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def check_unresolved(action, identity):
    try:
        action()
    except ValueError as error:
        require(identity in str(error) and "Unresolved" in str(error), f"Unexpected failure: {error}")
        return
    raise RuntimeError(f"Missing or wrong image was accepted for {identity}")


def verify_trace(dump, player, wrong_debug, symbols, libc, kind, manifest):
    identity, frames = unwind(dump, symbols, libc)
    retained = symbols / identity / PLAYER
    require(retained.read_bytes() == player.read_bytes(), "Retained player differs from installed bytes")
    print(kind, identity, [(name, hex(pc)) for name, pc in frames], flush=True)
    # A direct near call is five bytes on x86-64. Check the actual call sites in
    # the stripped executable before opening any line tables.
    chain = []
    for module, pc in frames:
        if module == PLAYER:
            chain.append(pc)
        elif chain:
            break
    # Fatal assertions enter the engine first. Locate the fixture by its
    # four consecutive return addresses before consulting private symbols.
    callers = ("RunWorker",) if kind == "worker" else ("TriggerWorldQualificationCrash", "main")
    first = len(chain) - 4 - len(callers)
    require(first >= 0, "Truncated player chain")
    with retained.open("rb") as image:
        functions = {entry["initial_location"]: entry["address_range"]
                     for entry in ELFFile(image).get_dwarf_info().EH_CFI_entries() if isinstance(entry, FDE)}
    for index in range(first, first + 4):
        # A noreturn call can end exactly at the end of the function's unwind range.
        callee = chain[index] - int(index != 0 or frames[0][0] != PLAYER)
        pc = chain[index + 1]
        listing = subprocess.check_output(
            ["objdump", "-d", f"--start-address={pc - 5}", f"--stop-address={pc}", retained], text=True)
        call = re.search(rf"\b{pc - 5:x}:\s+e8 .*\bcallq?\s+(?:0x)?([0-9a-f]+)", listing)
        require(call, f"No call before {pc:#x}")
        target = int(call[1], 16)
        require(target <= callee < target + functions.get(target, 0), f"Call at {pc - 5:#x} misses {callee:#x}")
    debug = symbols / identity / (PLAYER + ".debug")
    check_unresolved(lambda: symbolize(identity, frames, wrong_debug), identity)
    check_unresolved(lambda: symbolize(identity, frames, debug.with_suffix(".missing")), identity)
    lines = symbolize(identity, frames, debug).splitlines()
    for index, function in enumerate(("TriggerFault", "CallFault", "EnterFault", "RunFault"), first):
        require(function in lines[2 * index] and re.search(r"crash_reporting.cpp:[1-9]", lines[2 * index + 1]),
                f"Unresolved {function}: {lines}")
    for index, function in enumerate(callers, first + 4):
        require(function in lines[2 * index], f"Wrong thread chain, expected {function}")
    if kind == "assert":
        require(f"crash_reporting.cpp:{manifest['assertion']['line']}" in lines[2 * first + 1],
                "Caller differs from the assertion packet")
        require(any(re.search(r"/foundation/base/src/.*cpp:[1-9]", line) for line in lines),
                "Missing engine lines. Rebuild the Release SDK with LUDUS_RELEASE_LINE_TABLES=ON.")
        check_unresolved(lambda: unwind(dump, symbols), build_id(libc))
        check_unresolved(lambda: unwind(dump, symbols, player), build_id(libc))
    print("\n".join(lines))


def check_receipt(attachments, local, kind, label):
    route, body, content_type = Receiver.events.get(timeout=30)
    require(route == "/api/42/minidump/?sentry_key=test", "Wrong destination")
    parts = parse_multipart(content_type, body)
    require(parts["upload_file_minidump"] == local, "Report changed during upload")
    for name in ("ludus-crash-diagnostics.json", "__sentry-event"):
        require(0 < len(parts[name]) <= 16384 and attachments[name] == parts[name],
                f"Invalid or changed attachment: {name}")
    manifest = json.loads(parts["ludus-crash-diagnostics.json"])
    event, consumed = unpack(parts["__sentry-event"])
    require(consumed == len(parts["__sentry-event"]) and event["release"] == "ludus-world-demo@" + label,
            "Wrong player release")
    require(manifest["build"]["component"] == "world-demo" and manifest["build"]["flavor"] == "Release"
            and event["tags"]["revision"] == manifest["build"]["revision"] and event["tags"]["sdk_revision"],
            "Missing build identity")
    for payload in (event, json.loads(parts["sentry"])):
        require(payload["environment"] == "qualification" and payload["tags"]["crash_kind"] == "qualification"
                and payload["fingerprint"] == ["{{ default }}", "ludus-qualification"], "Lost qualification identity")
    require(0 < len(manifest["breadcrumbs"]["items"]) <= 32, "Missing bounded breadcrumbs")
    if kind == "assert":
        require(manifest["assertion"]["kind"] == "REQUIRE", "Missing assertion")
    else:
        require(manifest["assertion"]["state"] == "unavailable", "Unexpected assertion")
    return manifest


def exercise(args, root, port):
    def launch(executable, *arguments, expected=0):
        result = subprocess.run([executable, *arguments], cwd=root, env=environment,
                                capture_output=True, timeout=45)
        require(result.returncode == expected, f"{arguments}: {result.returncode}, {result.stderr!r}")
        return result.stdout + result.stderr

    environment = dict(HOME=str(root), LUDUS_WORLD_TEST_PROFILE=str(root), LUDUS_WORLD_TEST_PORT=str(port))
    package = shutil.copytree(args.package, root / "relocated player")
    plain = shutil.copytree(args.control, root / "plain")
    small = shutil.copytree(args.default_stack, root / "default stack")
    player = package / ENTRY
    control = plain / ENTRY
    for directory in (package, plain, small):
        validate_native(directory, ENTRY)
        dynamic = subprocess.check_output(["readelf", "-d", directory / ENTRY])
        require(b"libcurl.so" not in dynamic and b"libz.so" not in dynamic, "Transport linked into player")
    require(not (plain / HANDLER).exists() and b"Crashpad" not in control.read_bytes(), "Reporter in control")
    wrong_debug = root / (PLAYER + ".debug")
    subprocess.run(["objcopy", "--only-keep-debug", control, wrong_debug], check=True)
    launch(control, "--headless")
    require(not list(root.rglob("*.dmp")), "Unexpected control dump")
    # An insecure or redirected database must never receive a report.
    private = root / ".ludus-world-crashes"
    private.symlink_to(root, target_is_directory=True)
    launch(player, "--send-crash-reports", "--headless", expected=1)
    private.unlink()
    private.mkdir(mode=0o700)
    private.chmod(0o755)
    launch(player, "--send-crash-reports", "--headless", expected=1)
    private.chmod(0o700)
    output = launch(small / ENTRY, "--send-crash-reports", "--headless", expected=1)
    require(b"Signal stack below" in output, "Expected a visible stack failure")
    for kind, failure in (("main", signal.SIGSEGV), ("worker", signal.SIGSEGV), ("assert", signal.SIGABRT)):
        profile = root / kind
        profile.mkdir(mode=0o700)
        environment.update(LUDUS_WORLD_TEST_PROFILE=str(profile), LUDUS_WORLD_TEST_FAULT=kind)
        database = profile / ".ludus-world-crashes" / f"loopback-{port}"
        launch(player, "--qualify-world-crash", expected=-failure)
        dumps = list(profile.rglob("*.dmp"))
        require(len(dumps) == 1 and dumps[0].is_relative_to(database), "Expected one loopback-only report")
        for path in (database.parent, database, database / "diagnostics", dumps[0]):
            require(path.stat().st_uid == os.getuid() and path.stat().st_mode & 0o077 == 0, "Exposed report")
        local = dumps[0].read_bytes()
        attachments = {item.name: item.read_bytes() for item in (database / "diagnostics").iterdir()}
        launch(player, "--headless")
        require(not any((database / "diagnostics").iterdir()), "Stale staging attachments")
        require(Receiver.events.empty(), "Upload before consent")
        launch(player, "--send-crash-reports", "--headless")
        manifest = check_receipt(attachments, local, kind, args.label)
        launch(player, "--send-crash-reports", "--headless")
        require(Receiver.events.empty(), "Duplicate upload")
        verify_trace(local, player, wrong_debug, args.symbols, args.libc, kind, manifest)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for argument in ("package", "control", "default_stack", "symbols", "libc"):
        parser.add_argument(argument, type=Path)
    parser.add_argument("label")
    options = parser.parse_args()
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    with tempfile.TemporaryDirectory() as temporary, http.server.ThreadingHTTPServer(("127.0.0.1", 0), Receiver) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            exercise(options, Path(temporary), server.server_port)
        finally:
            server.shutdown()
            thread.join(timeout=5)
    print("Verified three isolated crashes, local retention, consent, upload and offline handoff.")
