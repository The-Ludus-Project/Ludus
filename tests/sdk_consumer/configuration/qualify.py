"""Cook the Editor fixture's startup matrix and qualify an installed SDK consumer."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "modules/runtime/game_host/tests"))
from configuration_acceptance import STARTUP_MATRIX, author_startup_case, prepare_project, run, write

sys.path.insert(0, str(ROOT / "scripts/python"))
from ludus_tools.project_configuration import STARTUP


def cook(project, validator):
    return subprocess.run(
        [sys.executable, "-B", "-m", "ludus_tools.project_configuration", str(project), "cook",
         "--validator", str(validator), "--profile", "default"],
        cwd=ROOT / "scripts/python", capture_output=True, text=True, timeout=30)


def check_expected(name, expected, observed):
    if name == "out-of-range":
        checks = {"status": "InvalidValue", "rank": "project", "key": "host.max_frames"}
    else:
        checks = {
            "frames": expected["frames"], "headless": True,
            "frame_origin": {"rank": expected["rank"], "source": expected["source"]},
            "headless_origin": {"rank": "project", "source": "game.toml"},
        }
    for key, value in checks.items():
        if observed.get(key) != value:
            raise RuntimeError(f"{name}: expected {key}={value!r}; observed {observed!r}")


def qualify(args, project):
    prepare_project(project)
    startup = project / STARTUP
    counter = project / ".ludus/frame-count"
    rejected_startup = project / ".ludus/rejected-startup.json"
    env = dict(os.environ, LUDUS_FIXTURE_FRAME_COUNTER=str(counter))
    cases = []
    observations = {}
    for name, expected in STARTUP_MATRIX.items():
        author_startup_case(project, name)
        accepted = startup.read_bytes() if startup.exists() else None
        result = cook(project, args.validator)
        counter.unlink(missing_ok=True)
        if "errors" in expected:
            if result.returncode == 0 or any(error not in result.stderr for error in expected["errors"]):
                raise RuntimeError(f"{name}: expected rejection reporting {expected['errors']!r}: {result.stderr}")
            if accepted is None or startup.read_bytes() != accepted:
                raise RuntimeError(f"{name}: rejected cook replaced the accepted startup")
            observations[name] = {"cook_error": result.stderr.strip(), "preserved_output": True}
            if name == "duplicate":
                continue

            # Inject the same invalid Project value into the previously accepted Both bundle
            # to prove the runtime validates all supplied ranks even if cooking is bypassed.
            invalid = json.loads(accepted)
            project_values = invalid["layers"]["project"]["values"]
            next(value for value in project_values if value["key"] == "host.max_frames")["value"] = "-1"
            write(rejected_startup, invalid)
            document = rejected_startup.read_text(encoding="utf-8")
            if args.host is not None:
                run(args.host, args.module, ["--startup-config", str(rejected_startup)],
                    rejection=b"recook the project layer", env=env)
                if counter.exists():
                    raise RuntimeError("Out-of-range startup executed a gameplay update")
                observations[name]["updates"] = 0
        else:
            if result.returncode != 0:
                raise RuntimeError(f"{name}: cook failed: {result.stderr}")
            document = startup.read_text(encoding="utf-8")
            observations[name] = {}
            if args.host is not None:
                run(args.host, args.module, ["--startup-config", str(startup)], env=env)
                updates = counter.read_bytes()
                if updates != b"F" * expected["frames"]:
                    raise RuntimeError(f"{name}: expected {expected['frames']} updates; observed {updates!r}")
                observations[name]["updates"] = len(updates)
        cases.append((name, document))

    if args.node is not None:
        execution = subprocess.run(
            [args.node, str(Path(__file__).with_name("browser.mjs")), str(args.consumer)],
            input=json.dumps(cases), capture_output=True, text=True, timeout=60)
        if execution.returncode != 0:
            raise RuntimeError(f"Browser SDK consumer failed: {execution.stderr}")
        results = json.loads(execution.stdout)
    else:
        results = {}
        for name, document in cases:
            execution = subprocess.run([args.consumer, document], capture_output=True, text=True, timeout=5)
            if execution.returncode != 0:
                raise RuntimeError(f"{name}: native SDK consumer failed: {execution.stderr}")
            results[name] = json.loads(execution.stdout)

    for name, _ in cases:
        check_expected(name, STARTUP_MATRIX[name], results[name])
        observations[name]["startup"] = results[name]
    return observations


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--validator", type=Path, required=True)
    parser.add_argument("--consumer", type=Path, required=True)
    parser.add_argument("--host", type=Path)
    parser.add_argument("--module", type=Path)
    parser.add_argument("--node", type=Path, help="Run the Wasm SDK consumer in Playwright Chromium.")
    args = parser.parse_args()
    if args.node is None and (args.host is None or args.module is None):
        parser.error("native qualification requires both --host and --module")
    if args.node is not None and (args.host is not None or args.module is not None):
        parser.error("the browser SDK has no GameHost or dynamically loaded gameplay module")
    args.validator = args.validator.resolve()
    args.consumer = args.consumer.resolve()
    if args.host is not None:
        args.host = args.host.resolve()
        args.module = args.module.resolve()
    with tempfile.TemporaryDirectory(prefix="ludus-configuration-sdk-") as directory:
        print(json.dumps(qualify(args, Path(directory)), indent=2))


if __name__ == "__main__":
    main()
