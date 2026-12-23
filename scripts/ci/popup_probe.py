"""Throwaway: run the popup cases of batch 51438950024 with Qt's focus and popup logging."""

import json
import os
import pathlib
import subprocess
import sys

preset = sys.argv[1]
out = pathlib.Path("out/windows-msvc-probe/popup-probe")
out.mkdir(parents=True, exist_ok=True)
tests = json.loads(subprocess.check_output(["ctest", "--preset", preset, "--show-only=json-v1"]))["tests"]


def find(name):
    test = next(entry for entry in tests if entry["name"] == name)
    env = dict(os.environ)
    for prop in test.get("properties", []):
        if prop["name"] == "ENVIRONMENT":
            env.update(value.split("=", 1) for value in prop["value"])
    return test["command"], env


LOG = {
    "QT_FORCE_STDERR_LOGGING": "1",
    "QT_MESSAGE_PATTERN": "%{time process} %{category} %{message}",
    "QT_LOGGING_RULES": ";".join(
        f"{name}.debug=true"
        for name in ("qt.gui.popup", "qt.widgets.popup", "qt.widgets.focus", "qt.widgets.showhide",
                     "qt.widgets.window", "qt.qpa.events", "qt.qpa.window")),
}
code, code_env = find("ludus_code_editor_tests")
graph, graph_env = find("ludus_render_graph_configuration_tests_1")
RUNS = [
    ("receiver", [code[0], "The surface receiver fix previews*"], code_env, 2, True),
    ("receiver-plain", [code[0], "The surface receiver fix previews*"], code_env, 3, False),
    ("migrate", [code[0], "Migrating a file previews*"], code_env, 2, True),
    ("migrate-plain", [code[0], "Migrating a file previews*"], code_env, 3, False),
    ("browser", [graph[0], "[lusl-context]"], graph_env, 6, True),
    ("browser-plain", [graph[0], "[lusl-context]"], graph_env, 10, False),
    ("shard", graph, graph_env, 2, True),
]
for name, command, env, count, is_logged in RUNS:
    for index in range(count):
        path = out / f"{name}-{index}.log"
        with path.open("wb") as log:
            code_ = subprocess.run(command, env={**env, **(LOG if is_logged else {})}, stdout=log,
                                   stderr=subprocess.STDOUT, timeout=600).returncode
        print(name, index, "exit", code_, flush=True)
        if code_ != 0:
            text = path.read_text(errors="replace").splitlines()
            print("\n".join(line for line in text if "FAILED" in line), flush=True)
