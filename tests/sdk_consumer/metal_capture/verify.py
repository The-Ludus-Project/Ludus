#!/usr/bin/env python3
"""Run the installed-SDK Metal capture fixture and check its .gputrace documents.

The fixture first runs without MTL_CAPTURE_ENABLED and must refuse to capture, naming the
relaunch. It then runs with capture enabled into a fresh directory and must publish two
verified traces with native manifests. A trace that passes these file checks still has to
be opened in Xcode for acceptance; see docs/architecture/graphics-debugging.md, "Metal on
macOS".
"""

import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[3] / "scripts/python"))
from ludus_tools import graphics_capture
from ludus_tools.errors import ToolingError

RESTART_REQUIRED_EXIT = 3
CAPTURE_COUNT = 2
RUN_TIMEOUT_SECONDS = 200
MANIFEST_SUFFIX = ".manifest.json"
# Text each trace must record, by request order: the first capture draws the LUSL diagnostic
# (its generated MSL entry point, and the authored file its #line directives name, which the
# trace records as a source path), the second clears the named texture and its depth backing in
# the named pass. Apple's trace stores labels, function names and source paths as UTF-8 text.
FRAME_TEXT = (b"Ludus/Frame", b"Fixture/View")
TRACE_TEXT = (
    FRAME_TEXT + (b"FragmentMain", b"/diagnostic.lusl"),
    FRAME_TEXT + (b"Fixture/OffscreenPass", b"Fixture/OffscreenColor", b"Fixture/OffscreenColor/Depth"),
)


class FixtureError(Exception):
    """A required acceptance check failed."""


def require(condition, message):
    if not condition:
        raise FixtureError(message)


def run_fixture(executable, destination, is_capture_enabled):
    environment = {key: value for key, value in os.environ.items() if key != "MTL_CAPTURE_ENABLED"}
    if is_capture_enabled:
        environment["MTL_CAPTURE_ENABLED"] = "1"
    started = time.monotonic()
    completed = subprocess.run(
        [executable, str(destination)], cwd=pathlib.Path(executable).parent,
        env=environment,
        capture_output=True,
        text=True,
        timeout=RUN_TIMEOUT_SECONDS,
        check=False,
    )
    sys.stdout.write(completed.stdout)
    sys.stderr.write(completed.stderr)
    return completed, time.monotonic() - started


def does_trace_contain(bundle, text):
    # Like the rhi test's DoesTraceContain: any file at any depth, as UTF-8 or UTF-16LE.
    needles = (text, text.decode("utf-8").encode("utf-16-le"))
    for entry in bundle.rglob("*"):
        if entry.is_file():
            data = entry.read_bytes()
            if any(needle in data for needle in needles):
                return True
    return False


def load_manifest(manifest_path):
    return json.loads(manifest_path.read_text(encoding="utf-8"))


def check_capture(destination, manifest_path, expected_text):
    manifest = load_manifest(manifest_path)
    require(manifest.get("format") == "ludus-graphics-capture", f"{manifest_path.name}: unexpected format")
    require(manifest.get("version") in (2, 3, 4), f"{manifest_path.name}: expected manifest version 2, 3 or 4")
    if manifest["version"] >= 3:
        # G4: the fixture names itself as a standalone producer.
        require(
            manifest.get("targetRole") == "Standalone" and manifest.get("targetName") == "metal_capture fixture",
            f"{manifest_path.name}: the manifest does not name the standalone fixture as its target",
        )
    require(manifest.get("backend") == "Metal", f"{manifest_path.name}: backend is not Metal")
    require(manifest.get("tool") == "Metal", f"{manifest_path.name}: tool is not Metal")
    require(str(manifest.get("toolVersion", "")).startswith("Metal "), f"{manifest_path.name}: no tool version")
    require(
        str(manifest.get("shaderSource", "")).startswith("generated MSL"),
        f"{manifest_path.name}: shader-source capability is not recorded",
    )
    require(manifest.get("skippedFrames") == 1, f"{manifest_path.name}: the zero-size frame was not skipped")
    require(
        manifest.get("capturedFrame", 0) > manifest.get("requestedFrame", 0),
        f"{manifest_path.name}: the captured frame does not follow the request",
    )
    artifact = str(manifest.get("artifact", ""))
    stem = manifest_path.name[: -len(MANIFEST_SUFFIX)]
    require(artifact == stem + ".gputrace", f"{manifest_path.name}: artifact {artifact!r} does not match its stem")
    bundle = destination / artifact
    require(bundle.is_dir() and any(bundle.iterdir()), f"{artifact}: missing or empty .gputrace bundle")
    for text in expected_text:
        require(does_trace_contain(bundle, text), f"{artifact}: the trace does not record {text.decode()}")
    return bundle


def export_shader_capture(manifest_path, receipt_path, shader_path, compiled, sdk, report, durations, destination):
    sdk_data = sdk.read_bytes()
    sdk_identity = json.loads(sdk_data)
    compiler = json.loads((compiled / "manifest.json").read_text(encoding="utf-8"))
    receipt_path.parent.mkdir()
    files = []

    def record(kind, name, data, expected=None):
        checksum = graphics_capture.digest(data)
        if expected is not None:
            require(checksum == expected, f"{name}: bytes differ from the captured producer revision")
        (receipt_path.parent / name).write_bytes(data)
        files.append({"kind": kind, "path": name, "sha256": checksum})
        return name

    source = record("source", shader_path.name, shader_path.read_bytes(), report["authoredSha256"])
    record("recipe", "sdk-identity.json", sdk_data)
    record("diagnostic", "capture-measurements.json", graphics_capture.encode({
        "processWallSeconds": durations, "compiler": compiler["compiler"],
        "sourceDisplay": "pending viewer inspection", "sourceStepping": "pending viewer inspection",
    }))
    shaders = []
    for stage in ("vertex", "fragment"):
        name = f"diagnostic.{stage}.metal"
        data = (compiled / name).read_bytes()
        require(b'/diagnostic.lusl"' in data or b'"diagnostic.lusl"' in data,
                f"{name}: the generated MSL has no authored source path")
        artifact = record("artifact", name, data, report[stage + "Sha256"])
        shaders.append({"program": "diagnostic", "stage": stage, "entry": compiler["metal_entries"][stage],
                        "artifact": artifact, "debug": None, "source": source})
    receipt_path.write_bytes(graphics_capture.encode({
        "format": graphics_capture.RECEIPT_FORMAT, "version": graphics_capture.VERSION,
        "capture": graphics_capture.capture_binding(manifest_path),
        "producer": {"role": "Standalone", "revision": sdk_identity["source_revision"]},
        "files": files, "shaders": shaders,
    }))
    return graphics_capture.pack(manifest_path, destination, receipt_path=receipt_path)


def main():
    if len(sys.argv) != 6:
        raise FixtureError("usage: verify.py <executable> <artifacts-directory> <source> <shader-output> <sdk-manifest>")
    executable, root, shader_path, compiled, sdk = (pathlib.Path(argument).resolve() for argument in sys.argv[1:])
    root.mkdir(parents=True, exist_ok=True)

    # Fresh directories per run: earlier captures are never overwritten.
    disabled = pathlib.Path(tempfile.mkdtemp(prefix="disabled-", dir=root))
    completed, _ = run_fixture(executable, disabled, False)
    require(completed.returncode == RESTART_REQUIRED_EXIT, "capture without enablement did not report a restart")
    require("capabilities=RestartRequired" in completed.stdout, "capabilities did not report RestartRequired")
    require("MTL_CAPTURE_ENABLED=1" in completed.stdout, "the restart report does not name its fix")
    require(not any(disabled.iterdir()), "a disabled run wrote into its destination")

    # A second filesystem location stages only the application. This process has
    # no build-tree working directory, shader compiler or debugger dependency.
    with tempfile.TemporaryDirectory(prefix="ludus-metal-producer-") as directory:
        stage = pathlib.Path(directory)
        staged = stage / executable.name
        shutil.copy2(executable, staged)
        baseline, baseline_seconds = run_fixture(staged, "--no-capture", True)
        require(baseline.returncode == 0, "the same frame sequence failed with capture disabled")
        enabled = stage / "native"
        enabled.mkdir()
        completed, capture_seconds = run_fixture(staged, enabled, True)
        require(completed.returncode == 0, f"capture run failed with exit status {completed.returncode}")
        manifests = sorted(enabled.glob("*" + MANIFEST_SUFFIX), key=lambda path: load_manifest(path).get("request", 0))
        require(len(manifests) == CAPTURE_COUNT, f"expected {CAPTURE_COUNT} manifests, found {len(manifests)}")
        require(len(list(enabled.iterdir())) == 2 * CAPTURE_COUNT, "unexpected producer output")
        for manifest, expected in zip(manifests, TRACE_TEXT):
            check_capture(enabled, manifest, expected)
        report = dict(line.split("=", 1) for line in completed.stdout.splitlines() if "=" in line)
        detached = pathlib.Path(tempfile.mkdtemp(prefix="detached-", dir=root))
        first = export_shader_capture(manifests[0], stage / "receipt" / "producer.json", shader_path, compiled, sdk,
                                      report, {"baseline": baseline_seconds, "capture": capture_seconds},
                                      detached / "shader")
        second = graphics_capture.pack(manifests[1], detached / "raster")
    # The producer executable, RHI manifests and trace directories have been removed.
    for folder, expected in (("shader", first), ("raster", second)):
        bundle = detached / folder
        require(graphics_capture.verify(bundle) == expected, "detached bundle changed after producer removal")
        print(f"Metal capture verified ({expected['fileBytes']} bytes): open -a Xcode '{bundle / expected['viewerArtifact']}'")


if __name__ == "__main__":
    try:
        main()
    except (FixtureError, OSError, ValueError, subprocess.TimeoutExpired, ToolingError) as error:
        print(f"error: {error}", file=sys.stderr)
        sys.exit(1)
