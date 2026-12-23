#!/usr/bin/env python3
"""Qualify project C++ render callbacks (RV4) from a clean project and an installed SDK.

It uses the operations behind the Editor's Logic window: declare the worked example, Build & Apply through
editor_tool.py, rebuild unchanged and edited sources, keep the generation after a compile error and a cancel,
and compare the preview build with the same callbacks registered statically in the player. The Editor's own
process client and state retention are covered by ludus_editor_render_callback_tests."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
PYTHON_TOOLS = ROOT / "scripts/python"
WORLD = "main.world.json"
SELECTION = {"kind": "world", "path": WORLD, "graph": "main", "configuration": "Default"}
CALLBACK = "render/callbacks/meter.cpp"
HEADER_BYTES = 28
PLAYER = '''#include <ludus_render/callbacks.hpp>

int main()
{
    return ludus::runtime::render_callbacks::RunStaticReplay(ludus_render::GetRegistry(), ludus_render::GetPlan());
}
'''
STEP_TIMEOUT_SECONDS = 900


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


class Project:
    def __init__(self, root, tools):
        self.root = root
        self.tools = tools
        self.environment = {**os.environ, "PYTHONPATH": str(PYTHON_TOOLS), "PYTHONDONTWRITEBYTECODE": "1"}

    def cli(self, *arguments, data=None):
        result = subprocess.run([sys.executable, "-m", "ludus_tools", "--json", *map(str, arguments)], input=data,
                                cwd=self.root.parent, env=self.environment, capture_output=True,
                                timeout=STEP_TIMEOUT_SECONDS)
        require(result.returncode == 0, f"{arguments}: {result.stdout.decode()}{result.stderr.decode()}")
        # Project creation prints its verification log instead of one document.
        return json.loads(result.stdout) if arguments[0] == "render-graph" else None

    def edit(self, **request):
        return self.cli("render-graph", "edit-callbacks", f"--project={self.root}", "--apply",
                        data=json.dumps(request).encode())["callbacks"]

    def build(self, *, cancel_at=None):
        """Run one Build & Apply request. Returns its result, its publication and its output."""
        descriptor = self.root / "ludus.project.json"
        request = {"protocol": 1, "job": "0" * 15 + "1", "operation": "build_render_callbacks",
                   "project": str(descriptor), "expected_sha256": hashlib.sha256(descriptor.read_bytes()).hexdigest(),
                   "target": SELECTION["path"], **{key: SELECTION[key] for key in ("kind", "graph", "configuration")}}
        process = subprocess.Popen([sys.executable, str(PYTHON_TOOLS / "editor_tool.py"), "--stdio", "--tooling-root",
                                    str(self.tools)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True,
                                   env=self.environment)
        published, output = None, []

        def send(message):
            process.stdin.write(json.dumps(message) + "\n")
            process.stdin.flush()
        try:
            for line in process.stdout:
                event = json.loads(line)
                if event["type"] == "ready":
                    send(request)
                elif event["type"] == "phase" and event["stage"] == cancel_at:
                    send({"protocol": 1, "job": request["job"], "type": "cancel"})
                elif event["type"] == "output":
                    output.append(event["text"])
                elif event["type"] == "render_callbacks":
                    published = event
                elif event["type"] == "result":
                    return event, published, "".join(output)
        finally:
            process.stdin.close()
            process.wait(timeout=60)
            process.stdout.close()
        raise RuntimeError("the build ended without a result")

    def publish(self):
        result, published, output = self.build()
        require(result["outcome"] == "success" and published is not None, f"{result}\n{output}")
        return published


def replay(program):
    result = subprocess.run([str(program)], capture_output=True, timeout=60)
    require(result.returncode == 0, f"{program}: exit {result.returncode}: {result.stderr.decode()}")
    return json.loads(result.stdout.splitlines()[-1])


def check_worker(directory):
    """The built worker announces the plan of its manifest and ends with its input."""
    manifest = json.loads((directory / "manifest.json").read_text())
    worker = subprocess.run([str(directory / "worker")], input=b"", capture_output=True, timeout=60)
    announcement = manifest["digest"].encode() + struct.pack("<I", len(manifest["operations"]))
    require(worker.returncode == 0 and worker.stdout[HEADER_BYTES:] == announcement, "the worker announces another plan")
    return manifest


def read_average(directory):
    manifest = json.loads((directory / "manifest.json").read_text())
    values = dict(zip((slot["id"] for slot in manifest["slots"]), replay(directory / "replay")["values"]))
    return struct.unpack("<f", bytes.fromhex(values["meter_average"]))[0]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", type=Path, required=True)
    parser.add_argument("--profile", default="linux-clang-development")
    parser.add_argument("--tools", type=Path, default=ROOT, help="prepared tooling checkout")
    parser.add_argument("--output", type=Path, required=True)
    options = parser.parse_args()
    output = options.output.resolve()
    require(not output.exists(), "the acceptance output must be a new directory")
    output.mkdir(parents=True)
    project = Project(output / "project", options.tools.resolve())
    root = project.root
    project.cli("project", "create", root, "--name", "CallbackProject", "--sdk", options.sdk.resolve(), "--profile",
                options.profile, "--tools", options.tools.resolve())
    # The World and graph come from the Editor's own New World and New Render Graph operations.
    shutil.copyfile(ROOT / "tests/fixtures/first_play/first-play.world.json", root / WORLD)
    (root / "graphs").mkdir()
    project.cli("render-graph", "new", root / "graphs/main")
    configuration = next(iter(json.loads((root / "graphs/main/main.lurender.json").read_text())["configurations"]))
    SELECTION["configuration"] = configuration["id"] if isinstance(configuration, dict) else configuration
    project.cli("render-graph", "save-bindings", f"--project={root}", data=json.dumps({
        "version": 1, "graphs": {"main": "graphs/main/main.lurender.json"}, "targets": [],
        "shared": {"allowed": ["main"], "default": {"graph": "main", "configuration": SELECTION["configuration"]}},
    }).encode())

    created = project.edit(action="create-callback", id="meter", example=True, **SELECTION)
    require(CALLBACK in created["files"], f"unexpected files {created['files']}")
    cold = project.publish()
    require(cold["cold"] and not cold["reused"], "the first build is not cold")
    first = Path(cold["path"])
    manifest = check_worker(first)
    require([operation["id"] for operation in manifest["operations"]] == ["meter_sampler", "meter"],
            "the dependency order changed")
    require(read_average(first) == 4.5, "the worked example returned another average")

    unchanged = project.publish()
    require(unchanged["reused"] and not unchanged["cold"] and unchanged["path"] == cold["path"],
            "an unchanged build was not reused")
    source = root / CALLBACK
    original = source.read_text()
    source.write_text(original.replace("static_cast<ludus::foundation::float32>(result)",
                                       "static_cast<ludus::foundation::float32>(result * 2.0)"))
    require(source.read_text() != original, "the starter source changed; update this edit")
    incremental = project.publish()
    second = Path(incremental["path"])
    require(not incremental["cold"] and second != first and read_average(second) == 9.0, "the edit was not applied")

    generations = sorted(path.name for path in first.parent.iterdir())
    source.write_text(original.replace("return Succeed();", "return Succed();"))
    result, published, text = project.build()
    require(result["code"] == "BuildFailed" and published is None, f"a compile error published: {result}")
    require(f"{source}:" in text and "Succed" in text, f"the error does not name the project source:\n{text}")
    source.write_text(original.replace("result", "result ").replace("return", "return "))
    result, published, _ = project.build(cancel_at="building")
    require(result["outcome"] == "cancelled" and published is None, f"a cancelled build published: {result}")
    require(generations == sorted(path.name for path in first.parent.iterdir()), "a failed build changed generations")
    source.write_text(original)
    repaired = project.publish()
    require(repaired["path"] == cold["path"] and repaired["reused"], "equal sources built another generation")

    # The player registers the same callbacks statically. It has no worker and loads nothing at run time.
    (root / "src/main.cpp").write_text(PLAYER)
    with (root / "CMakeLists.txt").open("a") as stream:
        stream.write(f"ludus_add_render_callbacks(project_callbacks WORLD {WORLD} GRAPH main CONFIGURATION "
                     f"{SELECTION['configuration']})\ntarget_link_libraries(CallbackProject PRIVATE project_callbacks)\n")
    cmake = options.tools.resolve() / "out/host-tools/venv/bin/cmake"
    preset = "ludus-local-" + options.profile
    for command in ([cmake, "--preset", preset], [cmake, "--build", "--preset", preset]):
        step = subprocess.run(list(map(str, command)), cwd=root, env=project.environment, text=True, capture_output=True,
                              timeout=STEP_TIMEOUT_SECONDS)
        require(step.returncode == 0, step.stdout + step.stderr)
    player = next(path for path in (root / "out/build" / options.profile).rglob("CallbackProject") if path.is_file())
    require(replay(player) == replay(first / "replay"), "the player and the preview disagree")
    names = ("generate_ms", "configure_ms", "build_ms")
    print(json.dumps({"profile": options.profile, "cold": {name: cold[name] for name in names},
                      "unchanged": {name: unchanged[name] for name in names},
                      "incremental": {name: incremental[name] for name in names}, "player_matches_preview": True}))
    return 0


if __name__ == "__main__":
    sys.exit(main())
