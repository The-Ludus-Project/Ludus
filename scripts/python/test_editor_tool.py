"""Editor tooling adapter tests: descriptor contract, shared File API logic,
protocol framing/credit, and REAL process-tree ownership/cancellation.

These tests use real OS pipes and real child processes (not mocked Popen) to
prove argument integrity, descendant cleanup and cancellation on this host. They
synchronize with fixtures through readiness pipes and deadlines, never arbitrary
sleeps tuned to compiler timing. See .kiro/specs/editor-workspace/tasks.md E0.3.
"""
from __future__ import annotations

import json
import os
import shutil
import signal
import sys
import tempfile
import threading
import time
import unittest
import urllib.error
from pathlib import Path
from unittest.mock import Mock, patch

import cmake_targets
import editor_project
import editor_tool
import engine


# --------------------------------------------------------------------------- #
# Shared descriptor fixtures (consumed by both C++ and Python validation).
# The fixtures live under apps/editor/tests/fixtures; this test loads them and
# asserts the Python validator's verdict matches the recorded expectation.
# --------------------------------------------------------------------------- #
FIXTURE_DIR = engine.repo_root() / "apps" / "editor" / "tests" / "fixtures"


class DescriptorFixtureTests(unittest.TestCase):
    def test_duplicate_field_names_the_key_to_repair(self) -> None:
        with self.assertRaisesRegex(editor_project.ProjectError, "Duplicate descriptor field 'target'"):
            editor_project.parse_descriptor_bytes(b'{"target":"demo","target":"preview"}')

    def test_shared_fixtures_match_expected_verdicts(self) -> None:
        manifest_path = FIXTURE_DIR / "cases.json"
        self.assertTrue(manifest_path.is_file(), f"missing shared fixture manifest: {manifest_path}")
        cases = json.loads(manifest_path.read_text(encoding="utf-8"))
        self.assertTrue(cases, "fixture manifest is empty")
        for case in cases:
            with self.subTest(case=case["file"]):
                data = (FIXTURE_DIR / case["file"]).read_bytes()
                if case["valid"]:
                    descriptor = editor_project.parse_descriptor_bytes(data)
                    self.assertEqual(descriptor.name, case["name"])
                    self.assertEqual(descriptor.provider, case["provider"])
                    self.assertEqual(descriptor.run_args, case["run_args"])
                else:
                    with self.assertRaises(editor_project.ProjectError) as ctx:
                        editor_project.parse_descriptor_bytes(data)
                    self.assertEqual(ctx.exception.code, case["code"])

    def test_empty_and_unicode_and_shell_looking_args_are_valid(self) -> None:
        descriptor = {
            "version": 1, "name": "args", "provider": "cmake", "source_dir": ".",
            "preset": "linux-clang-debug", "target": "app",
            "run": {"cwd": ".", "args": ["", "a b", "日本語", "$(echo hi)", '"quoted"', "--flag"]},
        }
        parsed = editor_project.parse_descriptor_bytes(json.dumps(descriptor).encode("utf-8"))
        self.assertEqual(parsed.run_args, ["", "a b", "日本語", "$(echo hi)", '"quoted"', "--flag"])

    def test_unknown_fields_and_bad_version_rejected(self) -> None:
        for payload, code in [
            ({"version": 2, "name": "n", "provider": "ludus", "source_dir": ".",
              "preset": "linux-clang-debug", "target": "t", "run": {"cwd": ".", "args": []}},
             "UnsupportedVersion"),
            ({"version": True, "name": "n", "provider": "ludus", "source_dir": ".",
              "preset": "linux-clang-debug", "target": "t", "run": {"cwd": ".", "args": []}},
             "UnsupportedVersion"),
            ({"version": 1, "name": "n", "provider": "ludus", "source_dir": ".",
              "preset": "linux-clang-debug", "target": "t", "run": {"cwd": ".", "args": []}, "extra": 1},
             "InvalidProject"),
            ({"version": 1, "name": "n", "provider": "x", "source_dir": ".",
              "preset": "linux-clang-debug", "target": "t", "run": {"cwd": ".", "args": []}},
             "InvalidProject"),
            ({"version": 1, "name": "n", "provider": "ludus", "source_dir": "/abs",
              "preset": "linux-clang-debug", "target": "t", "run": {"cwd": ".", "args": []}},
             "InvalidProject"),
        ]:
            with self.subTest(code=code):
                with self.assertRaises(editor_project.ProjectError) as ctx:
                    editor_project.parse_descriptor_bytes(json.dumps(payload).encode("utf-8"))
                self.assertEqual(ctx.exception.code, code)

    def test_invalid_utf8_and_nul_rejected(self) -> None:
        with self.assertRaises(editor_project.ProjectError):
            editor_project.parse_descriptor_bytes(b"\xff\xfe not utf8")
        payload = json.dumps({"version": 1, "name": "n\u0000", "provider": "ludus", "source_dir": ".",
                              "preset": "linux-clang-debug", "target": "t",
                              "run": {"cwd": ".", "args": []}}).encode("utf-8")
        with self.assertRaises(editor_project.ProjectError):
            editor_project.parse_descriptor_bytes(payload)

    def test_arg_bounds(self) -> None:
        too_many = {"version": 1, "name": "n", "provider": "cmake", "source_dir": ".",
                    "preset": "linux-clang-debug", "target": "t",
                    "run": {"cwd": ".", "args": ["x"] * 65}}
        with self.assertRaises(editor_project.ProjectError):
            editor_project.parse_descriptor_bytes(json.dumps(too_many).encode("utf-8"))



# --------------------------------------------------------------------------- #
# Shared File API logic tests (cmake_targets), exercised directly.
# --------------------------------------------------------------------------- #
class FileApiTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory(prefix="ludus editor fileapi ")
        self.addCleanup(self.temp.cleanup)
        self.build = Path(self.temp.name) / "build"
        self.source = Path(self.temp.name) / "source"
        self.source.mkdir(parents=True)
        self.reply = self.build / ".cmake" / "api" / "v1" / "reply"
        self.reply.mkdir(parents=True)

    def write_reply(self, targets: list[dict], *, major: int = 2, configs: int = 1) -> None:
        documents = {
            "index-1.json": {"reply": {"client-ludus-editor": {"codemodel-v2": {"jsonFile": "model.json"}}}},
            "model.json": {
                "version": {"major": major},
                "paths": {"source": str(self.source.resolve()), "build": str(self.build.resolve())},
                "configurations": [{"targets": [{"name": t["name"], "jsonFile": f"{t['name']}.json"}
                                                 for t in targets]} for _ in range(configs)],
            },
        }
        for target in targets:
            documents[f"{target['name']}.json"] = {
                "type": target.get("type", "EXECUTABLE"),
                "artifacts": target.get("artifacts", [{"path": f"bin/{target['name']}"}]),
            }
            if "nameOnDisk" in target:
                documents[f"{target['name']}.json"]["nameOnDisk"] = target["nameOnDisk"]
        for name, content in documents.items():
            (self.reply / name).write_text(json.dumps(content))

    def test_lists_only_executables_and_resolves_custom_artifact(self) -> None:
        self.write_reply([
            {"name": "app_main"},
            {"name": "libfoo", "type": "STATIC_LIBRARY", "artifacts": []},
            {"name": "tool.v2", "artifacts": [{"path": "custom/out/tool.v2"}]},
        ])
        names = cmake_targets.list_executable_targets(self.build, engine, client="ludus-editor")
        self.assertEqual(names, ["app_main", "tool.v2"])
        resolved = cmake_targets.target_executable(self.build, "tool.v2", engine, client="ludus-editor")
        self.assertEqual(resolved, (self.build / "custom/out/tool.v2").resolve())

    def test_resolves_primary_executable_with_separate_debug_symbols(self) -> None:
        self.write_reply([{
            "name": "app",
            "nameOnDisk": "custom-app.exe",
            "artifacts": [{"path": "debug/app.pdb"}, {"path": "custom/bin/custom-app.exe"}],
        }])
        resolved = cmake_targets.target_executable(self.build, "app", engine)
        self.assertEqual(resolved, (self.build / "custom/bin/custom-app.exe").resolve())

    def test_library_and_ambiguous_and_missing_rejected(self) -> None:
        self.write_reply([{"name": "libfoo", "type": "STATIC_LIBRARY", "artifacts": []}])
        with self.assertRaisesRegex(engine.EngineError, "not an executable"):
            cmake_targets.target_executable(self.build, "libfoo", engine, client="ludus-editor")
        with self.assertRaisesRegex(engine.EngineError, "exactly one"):
            cmake_targets.target_executable(self.build, "missing", engine, client="ludus-editor")

    def test_wrong_codemodel_version_rejected(self) -> None:
        self.write_reply([{"name": "app"}], major=3)
        with self.assertRaisesRegex(engine.EngineError, "codemodel version"):
            cmake_targets.list_executable_targets(self.build, engine, client="ludus-editor")

    def test_multi_config_rejected(self) -> None:
        self.write_reply([{"name": "app"}], configs=2)
        with self.assertRaisesRegex(engine.EngineError, "single-config"):
            cmake_targets.list_executable_targets(self.build, engine, client="ludus-editor")

    def test_resolves_the_named_configuration(self) -> None:
        self.write_reply([{"name": "app"}])
        model_path = self.reply / "model.json"
        model = json.loads(model_path.read_text())
        model["configurations"] = []
        for name in ("Debug", "Development", "Profile", "Release"):
            detail = name + ".json"
            model["configurations"].append({"name": name, "targets": [{"name": "app", "jsonFile": detail}]})
            (self.reply / detail).write_text(json.dumps({
                "type": "EXECUTABLE",
                "nameOnDisk": "custom.exe",
                "artifacts": [{"path": f"symbols/{name}.pdb"}, {"path": f"bin/{name}/custom.exe"}],
            }))
        model_path.write_text(json.dumps(model))
        for name in ("Debug", "Development", "Profile", "Release"):
            with self.subTest(configuration=name):
                executable = cmake_targets.target_executable(self.build, "app", engine, configuration=name)
                self.assertEqual(executable, (self.build / f"bin/{name}/custom.exe").resolve())
        with self.assertRaisesRegex(engine.EngineError, "single-config"):
            cmake_targets.target_executable(self.build, "app", engine)
        with self.assertRaisesRegex(engine.EngineError, "configuration 'RelWithDebInfo'"):
            cmake_targets.target_executable(self.build, "app", engine, configuration="RelWithDebInfo")
        model["configurations"].append(model["configurations"][0])
        model_path.write_text(json.dumps(model))
        with self.assertRaisesRegex(engine.EngineError, "match exactly one"):
            cmake_targets.target_executable(self.build, "app", engine, configuration="Debug")

    def test_identity_mismatch_rejected(self) -> None:
        self.write_reply([{"name": "app"}])
        other = Path(self.temp.name) / "elsewhere"
        other.mkdir()
        with self.assertRaisesRegex(engine.EngineError, "source root"):
            cmake_targets.verify_identity(self.build, other, engine, client="ludus-editor")

    def test_reference_traversal_rejected(self) -> None:
        outside = Path(self.temp.name) / "secret.json"
        outside.write_text(json.dumps({"type": "EXECUTABLE", "artifacts": [{"path": "x"}]}))
        (self.reply / "index-1.json").write_text(json.dumps(
            {"reply": {"client-ludus-editor": {"codemodel-v2": {"jsonFile": "../../../../secret.json"}}}}))
        with self.assertRaisesRegex(engine.EngineError, "escapes the reply directory"):
            cmake_targets.list_executable_targets(self.build, engine, client="ludus-editor")

    def test_oversized_file_rejected(self) -> None:
        self.write_reply([{"name": "app"}])
        (self.reply / "model.json").write_text("x" * (cmake_targets.MAX_JSON_FILE_BYTES + 1))
        with self.assertRaisesRegex(engine.EngineError, "1 MiB bound"):
            cmake_targets.list_executable_targets(self.build, engine, client="ludus-editor")


# --------------------------------------------------------------------------- #
# End-to-end protocol harness driving run_stdio over real OS pipes with a fake
# `cmake` that is itself a real child process, and real runtime fixtures.
# --------------------------------------------------------------------------- #
class StubEngineError(RuntimeError):
    pass


class StubEngine:
    """Minimal `engine`-like module for build_plan, backed by a fake cmake."""

    EngineError = StubEngineError

    def __init__(self, cmake_path: Path, build_dir: Path) -> None:
        self._cmake = cmake_path
        self._build_dir = build_dir
        self._ninja = Path(shutil.which("ninja") or "/missing/ninja")

    def cmake(self, _root: Path) -> Path:
        return self._cmake

    def ninja(self, _root: Path) -> Path:
        return self._ninja

    def ensure_bootstrap_for_preset(self, _root: Path, _preset: str) -> None:
        return None

    def build_dir_for_preset(self, _root: Path, _preset: str) -> Path:
        return self._build_dir

    def tool_env(self, _root: Path) -> dict:
        env = os.environ.copy()
        env["LUDUS_EDITOR_TEST"] = "1"
        return env


class ProtocolClient:
    """Drives run_stdio in a thread; sends control, collects events."""

    def __init__(self, context) -> None:
        self._context = context
        self._in_read, self._in_write = os.pipe()   # we write requests here
        self._out_read, self._out_write = os.pipe()  # we read events here
        self.exit_code = None
        self._thread = threading.Thread(target=self._run, daemon=True)
        self._thread.start()

    def _run(self) -> None:
        try:
            self.exit_code = editor_tool.run_stdio(self._context, self._in_read, self._out_write)
        finally:
            os.close(self._out_write)

    def send(self, obj: dict) -> None:
        try:
            os.write(self._in_write, (json.dumps(obj) + "\n").encode("utf-8"))
        except (BrokenPipeError, OSError):
            # The adapter may have already finished and closed its stdin read
            # end; a late control write racing a fast operation is harmless.
            pass

    def close_stdin(self) -> None:
        os.close(self._in_write)

    def events(self, timeout: float = 20.0) -> list[dict]:
        """Read all events until the stream closes (adapter finished)."""
        os.set_blocking(self._out_read, False)
        buf = b""
        events: list[dict] = []
        deadline = time.monotonic() + timeout
        import selectors as _sel
        sel = _sel.DefaultSelector()
        sel.register(self._out_read, _sel.EVENT_READ)
        try:
            while time.monotonic() < deadline:
                ready = sel.select(timeout=0.1)
                if not ready and self._thread.is_alive():
                    continue
                # Thread completion does not prove that its output pipe is empty.
                # Drain buffered frames through EOF even if readiness arrives late.
                try:
                    chunk = os.read(self._out_read, 65536)
                except (BlockingIOError, InterruptedError):
                    continue
                if not chunk:
                    break
                buf += chunk
                while b"\n" in buf:
                    line, buf = buf.split(b"\n", 1)
                    if line.strip():
                        events.append(json.loads(line.decode("utf-8")))
        finally:
            sel.close()
        self._thread.join(timeout=5.0)
        return events

    def cleanup(self) -> None:
        for fd in (self._in_read, self._out_read):
            try:
                os.close(fd)
            except OSError:
                pass


class ProtocolClientTests(unittest.TestCase):
    def test_finished_writer_is_drained_without_readiness_notification(self) -> None:
        read_fd, write_fd = os.pipe()
        self.addCleanup(os.close, read_fd)
        expected = [{"type": "runtime_started", "pid": 123},
                    {"type": "result", "cleanup_confirmed": True}]
        try:
            os.write(write_fd, b"".join((json.dumps(event) + "\n").encode() for event in expected))
        finally:
            os.close(write_fd)
        client = ProtocolClient.__new__(ProtocolClient)
        client._out_read = read_fd
        client._thread = Mock()
        client._thread.is_alive.return_value = False
        selector = Mock()
        selector.select.return_value = []
        with patch("selectors.DefaultSelector", return_value=selector):
            self.assertEqual(client.events(), expected)
        client._thread.join.assert_called_once()


FAKE_CMAKE = r'''#!/usr/bin/env python3
import json, os, sys, time
# A controllable stand-in for the managed cmake. Behavior is driven by files in
# the build dir written by the test (mode markers), so no real toolchain is used.
args = sys.argv[1:]
def build_dir_from(argv):
    if "-B" in argv:
        return argv[argv.index("-B") + 1]
    if "--build" in argv:
        return argv[argv.index("--build") + 1]
    return None
bd = build_dir_from(args)
control = os.environ.get("FAKE_CMAKE_CONTROL", "")
if any(arg.startswith("--list-presets=") for arg in args):
    print('Available presets:\n\n  "linux-clang-debug"\n  "linux-clang-development"\n  "linux-clang-release"')
    sys.exit(0)
if "--preset" in args and "--build" not in args:
    if control == "configure_slow":
        # A readiness flag lets the test synchronize then cancel mid-configure.
        flag = os.environ.get("FAKE_CONFIGURE_READY")
        if flag:
            open(flag, "w").write("configuring")
        time.sleep(10)
    # configure: write a File API reply for client-ludus-editor
    reply = os.path.join(bd, ".cmake", "api", "v1", "reply")
    os.makedirs(reply, exist_ok=True)
    source = os.environ["FAKE_SOURCE"]
    target = os.environ["FAKE_TARGET"]
    artifact = os.environ["FAKE_ARTIFACT"]
    print("configuring with fake cmake", flush=True)
    json.dump({"reply": {"client-ludus-editor": {"codemodel-v2": {"jsonFile": "model.json"}}}},
              open(os.path.join(reply, "index-1.json"), "w"))
    json.dump({"version": {"major": 2}, "paths": {"source": os.path.realpath(source),
              "build": os.path.realpath(bd)},
              "configurations": [{"targets": [{"name": target, "jsonFile": "t.json"}]}]},
              open(os.path.join(reply, "model.json"), "w"))
    json.dump({"type": "EXECUTABLE", "artifacts": [{"path": artifact}]},
              open(os.path.join(reply, "t.json"), "w"))
    if control == "bad_reply":
        # Corrupt the codemodel version so File API reads fail after configure.
        json.dump({"version": {"major": 99}, "paths": {}, "configurations": []},
                  open(os.path.join(reply, "model.json"), "w"))
    sys.exit(0)
elif "--build" in args:
    print("building with fake cmake", flush=True)
    if control == "build_fail":
        sys.stderr.write("fake compile error\n")
        sys.exit(1)
    # Produce the artifact where the codemodel says it is: relative to the build
    # dir (bd), matching cmake_targets.target_executable's resolution.
    artifact = os.path.join(bd, os.environ["FAKE_ARTIFACT"])
    os.makedirs(os.path.dirname(artifact), exist_ok=True)
    import shutil
    shutil.copy(os.environ["FAKE_RUNTIME"], artifact)
    # build_nonexec produces a non-executable artifact so the pre-spawn
    # validation (or the spawn itself) fails; otherwise mark it runnable.
    os.chmod(artifact, 0o644 if control == "build_nonexec" else 0o755)
    sys.exit(0)
sys.exit(0)
'''


class RealProcessTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory(prefix="ludus editor e2e ")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.source = self.root / "source"
        self.source.mkdir()
        (self.source / "CMakeLists.txt").write_text("")
        (self.source / "CMakePresets.json").write_text("{}")
        self.build = self.source / "out" / "build" / "linux-clang-debug"
        self.build.mkdir(parents=True)
        self.project = self.source / "ludus.project.json"
        self.cmake = self.root / "fake-cmake"
        self.cmake.write_text(FAKE_CMAKE)
        self.cmake.chmod(0o755)
        self.artifact_rel = "bin/app"
        self.clients: list[ProtocolClient] = []

    def tearDown(self) -> None:
        for client in self.clients:
            client.cleanup()

    def write_project(self, args: list[str] | None = None) -> str:
        import hashlib
        payload = {
            "version": 1, "name": "e2e", "provider": "cmake", "source_dir": ".",
            "preset": "linux-clang-debug", "target": "app",
            "run": {"cwd": ".", "args": args if args is not None else []},
        }
        data = (json.dumps(payload, indent=2) + "\n").encode("utf-8")
        self.project.write_bytes(data)
        return hashlib.sha256(data).hexdigest()

    def make_runtime(self, body: str) -> Path:
        path = self.root / "runtime.py"
        path.write_text("#!/usr/bin/env python3\n" + body)
        path.chmod(0o755)
        return path

    def context(self, runtime: Path, *, control: str = "", target: str = "app",
                configure_ready: Path | None = None) -> editor_tool.ToolContext:
        os.environ["FAKE_SOURCE"] = str(self.source)
        os.environ["FAKE_TARGET"] = target
        os.environ["FAKE_ARTIFACT"] = self.artifact_rel
        os.environ["FAKE_RUNTIME"] = str(runtime)
        os.environ["FAKE_CMAKE_CONTROL"] = control
        os.environ["FAKE_CONFIGURE_READY"] = str(configure_ready) if configure_ready else ""
        stub = StubEngine(self.cmake, self.build)
        return editor_tool.ToolContext(tooling_root=self.root, engine=stub, cmake_targets=cmake_targets)

    def client(self, context) -> ProtocolClient:
        c = ProtocolClient(context)
        self.clients.append(c)
        return c

    def request(self, operation: str, digest: str, job: str = "0000000000000001") -> dict:
        return {"protocol": 1, "job": job, "operation": operation,
                "project": str(self.project), "expected_sha256": digest}

    @unittest.skipUnless(sys.platform == "darwin", "Built-in World Play uses Metal")
    def test_builtin_world_launch_reports_child_failure_and_drains_stop(self) -> None:
        digest = self.write_project()
        editor = self.root / "prepare.py"
        editor.write_text("#!/usr/bin/env python3\n"
                          "import os, sys\n"
                          "from pathlib import Path\n"
                          "assert sys.argv[1] == '--prepare-world' and sys.argv[3] == 'room.world.json'\n"
                          "assert 'LUDUS_HOSTED_WINDOW' not in os.environ\n"
                          "Path(sys.argv[5]).write_bytes(b'cooked world')\n")
        editor.chmod(0o755)
        for should_stop in (False, True):
            with self.subTest(should_stop=should_stop):
                ready = self.root / "ready"
                runtime = self.make_runtime(
                    "import os, signal, sys, time\n"
                    "from pathlib import Path\n"
                    "assert Path(sys.argv[1]).read_bytes() == b'cooked world'\n"
                    "assert sys.argv[2] == 'start'\n"
                    "assert os.environ['LUDUS_HOSTED_WINDOW'].endswith('/tmp/fixture-window')\n"
                    + ("def stop(*unused): sys.exit(0)\n"
                       "signal.signal(signal.SIGTERM, stop)\n"
                       # The first-frame line arrives in two reads, as a busy pipe can split it.
                       "sys.stdout.write('[Player] World'); sys.stdout.flush(); time.sleep(.1)\n"
                       "print(' ready. WASD moves and Space jumps.', flush=True)\n"
                       f"Path({str(ready)!r}).touch()\n"
                       "while True: time.sleep(.02)\n" if should_stop else "sys.exit(7)\n"))
                context = self.context(runtime)
                context.editor_executable = editor
                context.builtin_player = runtime
                client = self.client(context)
                request = {**self.request("play_world", digest), "world": "room.world.json", "spawn": "start",
                           "hosted_window": "1:" + "0f" * 32 + ":/tmp/fixture-window"}
                client.send(request)
                if should_stop:
                    deadline = time.monotonic() + 10
                    while not ready.exists() and time.monotonic() < deadline:
                        time.sleep(.02)
                    self.assertTrue(ready.exists())
                    client.send({"protocol": 1, "job": request["job"], "type": "cancel"})
                events = client.events()
                types = [event["type"] for event in events]
                self.assertIn("runtime_started", types)
                # Only a player that showed its first frame is reported controllable, once, after it started.
                self.assertEqual(types.count("runtime_ready"), 1 if should_stop else 0)
                if should_stop:
                    self.assertLess(types.index("runtime_started"), types.index("runtime_ready"))
                result = events[-1]
                self.assertTrue(result["cleanup_confirmed"], result)
                self.assertEqual(result["code"], "Cancelled" if should_stop else "RuntimeFailed")
                self.assertEqual(result["exit_code"], 0 if should_stop else 7)

    @unittest.skipUnless(sys.platform == "darwin", "Built-in World Play uses Metal")
    def test_builtin_world_cooks_project_behavior_before_preparing_play(self) -> None:
        digest = self.write_project()
        (self.source / "CMakeLists.txt").unlink(missing_ok=True)
        (self.source / "CMakePresets.json").unlink(missing_ok=True)
        (self.source / "room.world.json").write_text(json.dumps({
            "entities": [{"components": {"interactBehavior": {}}}],
        }))
        (self.source / "ludus.scripts.json").write_text(json.dumps({
            "version": 1, "name": "world", "contract": "contract.json", "package": "package.json",
        }))
        for metadata in ("contract.json", "package.json"):
            (self.source / metadata).write_text("{}")
        resources = self.root / "out/install/linux-clang-debug/share/Ludus/behavior"
        (resources / "bin").mkdir(parents=True)
        for tool in ("profile.json", "bin/luau-compile", "bin/luau-analyze", "behavior_graph.py"):
            (resources / tool).touch()
        (resources / "behavior_cook.py").write_text(
            "import json, sys\n"
            "from pathlib import Path\n"
            "output = Path(sys.argv[sys.argv.index('--output') + 1])\n"
            "key = 'a' * 64\n"
            "(output / key).mkdir(parents=True)\n"
            "(output / key / 'behavior.lupack').write_bytes(b'paired cook')\n"
            "(output / 'current.json').write_text(json.dumps({'key': key}))\n")
        editor = self.make_runtime(
            "import sys\nfrom pathlib import Path\n"
            "if len(sys.argv) != 7 or Path(sys.argv[6]).read_bytes() != b'paired cook': sys.exit(7)\n"
            "Path(sys.argv[5]).write_bytes(b'prepared World')\n")
        editor = editor.rename(self.root / "prepare.py")
        player = self.make_runtime(
            "import sys\nfrom pathlib import Path\n"
            "if Path(sys.argv[1]).read_bytes() != b'prepared World' or sys.argv[3] != '--project-behavior': sys.exit(8)\n"
            "print('World ready.', flush=True)\n")
        context = self.context(player)
        context.editor_executable = editor
        context.builtin_player = player
        client = self.client(context)
        client.send({**self.request("play_world", digest), "world": "room.world.json", "spawn": "start"})
        events = client.events()
        self.assertIn("runtime_ready", [event["type"] for event in events])
        self.assertEqual(events[-1]["code"], "Ok", events[-1])

    @unittest.skipUnless(sys.platform == "darwin", "Built-in World Play uses Metal")
    def test_builtin_world_standalone_capture_gives_the_player_its_request(self) -> None:
        digest = self.write_project()
        editor = self.make_runtime(
            "import sys\nfrom pathlib import Path\nPath(sys.argv[5]).write_bytes(b'prepared World')\n")
        editor = editor.rename(self.root / "prepare.py")
        captures = self.root / "captures" / "request"
        captures.mkdir(parents=True)
        observed = self.root / "standalone.json"
        player = self.make_runtime(
            "import json, os, sys\n"
            f"open({str(observed)!r}, 'w').write(json.dumps([sys.argv[3:], os.environ.get('MTL_CAPTURE_ENABLED'), "
            "os.environ.get('LUDUS_HOSTED_WINDOW')]))\n"
            "print('World ready.', flush=True)\n")
        context = self.context(player)
        context.editor_executable = editor
        context.builtin_player = player
        client = self.client(context)
        with patch.dict(os.environ, {"LUDUS_HOSTED_WINDOW": "1:" + "cd" * 32 + ":/tmp/stale"}):
            client.send({**self.request("play_world", digest), "world": "room.world.json", "spawn": "start",
                         "capture_next_frame": str(captures)})
            events = client.events()
        self.assertEqual(events[-1]["code"], "Ok", events[-1])
        arguments, layer, hosted = json.loads(observed.read_text())
        # The request follows the player's own arguments, in its own window with Metal's capture layer.
        self.assertEqual(arguments, ["--capture-next-frame", str(captures)])
        self.assertEqual(layer, "1")
        self.assertIsNone(hosted)

    @unittest.skipUnless(sys.platform == "darwin", "Built-in World Play uses Metal")
    def test_builtin_world_plays_its_bound_graph_after_a_preflight(self) -> None:
        """WB5: the World's admitted choice is cooked alone and checked by the player before launch."""
        from ludus_tools import render_graph_bindings as bindings
        from test_render_graph_bindings import FIXTURE, stage_project

        digest = self.write_project()
        fixture = json.loads(FIXTURE.read_text())
        stage_project(self.source, fixture)
        bindings.save(self.source, json.dumps(fixture["bindings"]).encode())
        editor = self.make_runtime(
            "import sys\nfrom pathlib import Path\nPath(sys.argv[5]).write_bytes(b'prepared World')\n")
        editor = editor.rename(self.root / "prepare.py")
        cooked = self.root / "cook.json"
        package = self.root / "out/play/generations/" / ("c" * 64)
        # The Play job runs the cook from its tooling root's scripts; this fake records the request.
        fake = self.root / "scripts/python/ludus_tools"
        fake.mkdir(parents=True)
        (fake / "__init__.py").write_text("")
        (fake / "__main__.py").write_text(
            "import json, sys\n"
            f"open({str(cooked)!r}, 'w').write(json.dumps(sys.argv[1:]))\n"
            "print(json.dumps({'bound_graphs': {'package': %r, 'binding': {'source': 'file', 'sha256': 'ab' * 32}}}))\n"
            % str(package))
        calls = self.root / "player.jsonl"
        player = self.make_runtime(
            "import json, os, sys\n"
            f"open({str(calls)!r}, 'a').write(json.dumps(sys.argv[1:]) + '\\n')\n"
            "if '--check-bound-graph' in sys.argv: sys.exit(int(os.environ.get('FAKE_CHECK_EXIT', '0')))\n"
            "print('World ready.', flush=True)\n")
        # As in an SDK install, so that its paired tools stay inside this test's folder.
        (self.root / "share/players").mkdir(parents=True)
        player = player.rename(self.root / "share/players/player.py")
        context = self.context(player)
        context.editor_executable = editor
        context.builtin_player = player
        play = {"world": "title.world.json", "spawn": "start"}

        client = self.client(context)
        client.send({**self.request("play_world", digest), **play})
        events = client.events()
        self.assertEqual(events[-1]["code"], "Ok", events[-1])
        cook = json.loads(cooked.read_text())
        self.assertEqual(cook[:4], ["--json", "render-graph", "cook-bindings", str(self.source / "out/play/bound-graphs")])
        self.assertIn("--world=title.world.json", cook)
        self.assertIn("--graph=menu", cook)
        self.assertIn("--configuration=Night", cook)
        self.assertIn("--profile=metal", cook)
        # RS6: Play keeps Development scripts. This player has no paired Luau tools, so the cook finds the SDK's.
        self.assertNotIn("--shipping", cook)
        self.assertFalse([item for item in cook if item.startswith("--script-tools")])
        check, launch = [json.loads(line) for line in calls.read_text().splitlines()]
        graph = ["--bound-graphs", str(package), "--graph", "menu", "--configuration", "Night",
                 "--binding-revision", "ab" * 32]
        self.assertEqual(check[1:], ["start", *graph, "--check-bound-graph"])
        self.assertEqual(launch[1:], ["start", *graph])

        # Tools installed beside the player compile its render scripts.
        paired = player.parent.parent / "behavior"
        (paired / "bin").mkdir(parents=True)
        (paired / "profile.json").write_text("{}")
        calls.unlink()
        client = self.client(context)
        client.send({**self.request("play_world", digest, job="0000000000000006"), **play})
        self.assertEqual(client.events()[-1]["code"], "Ok")
        self.assertIn(f"--script-tools={paired}", json.loads(cooked.read_text()))

        # A graph that another World allows is denied for this one before anything is cooked or launched.
        calls.unlink()
        cooked.unlink()
        client = self.client(context)
        client.send({**self.request("play_world", digest, job="0000000000000002"), **play, "graph": "study"})
        events = client.events()
        self.assertEqual(events[-1]["code"], "GraphUnavailable", events[-1])
        self.assertIn("World > Render Graphs", events[-1]["message"])
        self.assertFalse(cooked.exists())
        self.assertFalse(calls.exists())

        # A choice the player cannot draw is explained before the window opens.
        with patch.dict(os.environ, {"FAKE_CHECK_EXIT": "3"}):
            client = self.client(context)
            client.send({**self.request("play_world", digest, job="0000000000000003"), **play})
            events = client.events()
        self.assertEqual(events[-1]["code"], "GraphUnavailable", events[-1])
        self.assertEqual(len(calls.read_text().splitlines()), 1)

        # Engine Raster is denied where the World does not allow it. Without ludus.rendering.json it plays
        # with no cook and no graph arguments, as before bindings existed.
        cooked.unlink()
        calls.unlink()
        client = self.client(context)
        client.send({**self.request("play_world", digest, job="0000000000000004"), **play, "graph": "engine:raster"})
        events = client.events()
        self.assertEqual(events[-1]["code"], "GraphUnavailable", events[-1])
        (self.source / bindings.FILE_NAME).unlink()
        client = self.client(context)
        client.send({**self.request("play_world", digest, job="0000000000000005"), **play})
        events = client.events()
        self.assertEqual(events[-1]["code"], "Ok", events[-1])
        self.assertFalse(cooked.exists())
        self.assertEqual([json.loads(line)[1:] for line in calls.read_text().splitlines()], [["start"]])

    def test_migration_preserves_launch_and_selects_host_without_building(self):
        (self.root / "CMakeLists.txt").write_text("project(Ludus VERSION 0.1.0)")
        digest = self.write_project(["two words", "--demo"])
        client = self.client(self.context(self.make_runtime("")))
        with patch("platform.system", return_value="Darwin"):
            client.send(self.request("project_migrate", digest))
            events = client.events()
        self.assertEqual(events[-1]["outcome"], "success", events)
        self.assertNotIn("command", [event["type"] for event in events])
        updated = json.loads(self.project.read_bytes())
        self.assertEqual(updated["version"], 2)
        self.assertEqual(updated["preset"], "macos-clang-debug")
        self.assertEqual(updated["engine"]["version"], "0.1.0")
        self.assertEqual(updated["target"], "app")
        self.assertEqual(updated["run"], {"cwd": ".", "args": ["two words", "--demo"]})
        self.assertTrue((self.source / "ludus.lock.json").is_file())

    def test_migration_refuses_stale_confirmation_or_existing_lock(self):
        (self.root / "CMakeLists.txt").write_text("project(Ludus VERSION 0.1.0)")
        digest = self.write_project()
        original = self.project.read_bytes()
        lock = self.source / "ludus.lock.json"
        client = self.client(self.context(self.make_runtime("")))
        client.send(self.request("project_migrate", "0" * 64))
        self.assertEqual(client.events()[-1]["code"], "Conflict")
        self.assertFalse(lock.exists())
        lock.write_text("keep")
        client = self.client(self.context(self.make_runtime("")))
        client.send(self.request("project_migrate", digest))
        self.assertEqual(client.events()[-1]["code"], "Conflict")
        self.assertEqual(lock.read_text(), "keep")
        self.assertEqual(self.project.read_bytes(), original)

    # --- configure --------------------------------------------------------- #
    def test_configure_discovers_targets_and_succeeds(self) -> None:
        digest = self.write_project()
        runtime = self.make_runtime("import sys; sys.exit(0)\n")
        client = self.client(self.context(runtime))
        client.send(self.request("configure", digest))
        events = client.events()
        types = [e.get("type") for e in events]
        self.assertEqual(types[0], "ready")
        self.assertIn("targets", types)
        targets = next(e for e in events if e.get("type") == "targets")
        self.assertEqual(targets["targets"], ["app"])
        result = events[-1]
        self.assertEqual(result["type"], "result")
        self.assertEqual(result["outcome"], "success")
        self.assertEqual(client.exit_code, 0)

    def test_digest_conflict_fails(self) -> None:
        self.write_project()
        runtime = self.make_runtime("import sys; sys.exit(0)\n")
        client = self.client(self.context(runtime))
        client.send(self.request("configure", "0" * 64))
        events = client.events()
        result = events[-1]
        self.assertEqual(result["code"], "Conflict")
        self.assertEqual(client.exit_code, 1)

    # --- build_run argument integrity -------------------------------------- #
    @unittest.skipIf(sys.version_info < (3, 11), "TOML cooking requires Python 3.11+")
    def test_build_run_recooks_only_the_recorded_selection_before_launch(self) -> None:
        from ludus_tools import project_configuration as configuration

        digest = self.write_project()
        config = self.source / "config"
        config.mkdir()
        (config / "startup.toml").write_text(
            'version = 1\n[profiles.preview]\nfiles = []\ndevices = ["desktop"]\nqualities = ["low"]\n'
            '[devices]\ndesktop = []\n[qualities]\nlow = ["low.toml"]\nhigh = ["unused.toml"]\n')
        source = config / "low.toml"
        source.write_text("host.max_frames = 2\n")
        validator = self.root / "ludus-config"
        validator.write_text(
            '#!/usr/bin/env python3\nimport json, sys\n'
            'if "--schema" in sys.argv:\n'
            '    print(json.dumps({"schema":"ludus.host.v1","settings":[{"key":"host.max_frames","type":"uint64"}]}))\n'
            'else:\n    print(sys.stdin.read())\n')
        validator.chmod(0o755)
        configuration.cook_project(self.source.resolve(), validator, "preview", "desktop", "low")
        startup = self.source / configuration.STARTUP
        original = startup.read_bytes()
        observed = self.root / "launched.json"
        runtime = self.make_runtime(
            "import sys\nfrom pathlib import Path\n"
            f"Path({str(observed)!r}).write_bytes(Path(sys.argv[sys.argv.index('--startup-config') + 1]).read_bytes())\n")

        def launch():
            client = self.client(self.context(runtime))
            client.send({**self.request("build_run", digest), "configuration_validator": str(validator)})
            return client.events()

        source.write_text("host.max_frames = 7\n")
        with self.assertRaisesRegex(ValueError, "changed since cooking"):
            configuration.launch_arguments(self.source, [])
        self.assertEqual(startup.read_bytes(), original)
        with patch.object(sys, "version_info", (3, 10)):
            with self.assertRaisesRegex(ValueError, "Python 3.11"):
                configuration.prepare_editor_launch(self.source, [], str(validator))
        self.assertEqual(startup.read_bytes(), original)
        events = launch()
        self.assertEqual(events[-1]["outcome"], "success", events)
        self.assertEqual(sum(event["type"] == "startup_recooked" for event in events), 1)
        accepted = observed.read_bytes()
        self.assertEqual(startup.read_bytes(), accepted)
        record = json.loads(accepted)["layers"]["quality"]["values"][0]
        self.assertEqual((record["value"], record["source"]), ("7", "low.toml"))
        observed.unlink()
        _, recooked = configuration.prepare_editor_launch(self.source, [], "")
        self.assertFalse(recooked)
        source.write_text('host.max_frames = "invalid"\n')
        events = launch()
        self.assertEqual(events[-1]["code"], "InvalidProject", events)
        self.assertIn("low.toml", events[-1]["message"])
        self.assertIn("host.max_frames", events[-1]["message"])
        self.assertFalse(observed.exists())
        self.assertEqual(startup.read_bytes(), accepted)
        validator.unlink()
        events = launch()
        self.assertIn("ludus-config", events[-1]["message"])
        self.assertFalse(observed.exists())
        self.assertEqual(startup.read_bytes(), accepted)

    def test_build_run_preserves_exact_arguments_and_cwd(self) -> None:
        observed = self.root / "observed.json"
        args = ["", "a b", "日本語", "$(echo hi)", '"quoted"', "--flag"]
        digest = self.write_project(args)
        runtime = self.make_runtime(
            "import json,os,sys\n"
            f"open({str(observed)!r},'w').write(json.dumps([sys.argv[1:], os.getcwd()]))\n"
            "sys.exit(0)\n"
        )
        client = self.client(self.context(runtime))
        client.send(self.request("build_run", digest))
        events = client.events()
        result = events[-1]
        self.assertEqual(result["outcome"], "success", msg=str(events))
        self.assertTrue(result["cleanup_confirmed"])
        self.assertEqual(client.exit_code, 0)
        argv, cwd = json.loads(observed.read_text())
        self.assertEqual(argv, args)  # empty/quoted/Unicode/shell-looking preserved
        self.assertEqual(os.path.realpath(cwd), os.path.realpath(str(self.source)))
        started = next(e for e in events if e.get("type") == "runtime_started")
        self.assertEqual(started["args"], args)

    def test_window_launch_stops_a_target_that_keeps_running_without_a_window(self) -> None:
        digest = self.write_project()
        runtime = self.make_runtime("import time; print('ambience started', flush=True); time.sleep(120)\n")
        probe = Mock(return_value=False)
        with (patch.object(editor_tool, "_make_game_window_probe", return_value=probe),
              patch.object(editor_tool, "GAME_WINDOW_STARTUP_SECONDS", 2.0)):
            client = self.client(self.context(runtime))
            client.send({**self.request("build_run", digest), "wait_for_game_window": True})
            events = client.events()
        started = next(event for event in events if event["type"] == "runtime_started")
        probe.assert_called_with(started["pid"])
        self.assertNotIn("runtime_ready", [event["type"] for event in events])
        self.assertIn("ambience started", "".join(e["text"] for e in events if e["type"] == "output"))
        self.assertEqual(events[-1]["code"], "GameWindowMissing")
        self.assertIn("Project Settings", events[-1]["message"])
        self.assertTrue(events[-1]["cleanup_confirmed"])
        self._assert_dead_within(started["pid"], 5.0)

    def test_window_launch_reports_a_clean_exit_before_the_window_as_failure(self) -> None:
        digest = self.write_project()
        runtime = self.make_runtime("raise SystemExit(0)\n")
        with patch.object(editor_tool, "_make_game_window_probe", return_value=Mock(return_value=False)):
            client = self.client(self.context(runtime))
            client.send({**self.request("build_run", digest), "wait_for_game_window": True})
            events = client.events()
        self.assertEqual(events[-1]["code"], "GameWindowMissing")
        self.assertIn("exited before opening a window", events[-1]["message"])
        self.assertEqual(events[-1]["exit_code"], 0)

    def test_window_launch_reports_readiness_and_accepts_stop(self) -> None:
        digest = self.write_project()
        runtime = self.make_runtime("import time; time.sleep(120)\n")
        request = {**self.request("build_run", digest), "wait_for_game_window": True}
        probe_called = threading.Event()

        def observe_window(_pid: int) -> bool:
            probe_called.set()
            return True

        with patch.object(editor_tool, "_make_game_window_probe", return_value=observe_window):
            client = self.client(self.context(runtime))
            client.send(request)
            self.assertTrue(probe_called.wait(10))
            client.send({"protocol": 1, "job": request["job"], "type": "cancel"})
            events = client.events()
        types = [event["type"] for event in events]
        self.assertEqual(types.count("runtime_ready"), 1)
        self.assertLess(types.index("runtime_started"), types.index("runtime_ready"))
        self.assertEqual(events[-1]["outcome"], "cancelled")
        self.assertTrue(events[-1]["cleanup_confirmed"])

    # --- Play in the editor viewport: hosted-window address ---------------- #
    def test_build_run_gives_only_the_game_its_hosted_window(self) -> None:
        observed = self.root / "hosted.json"
        digest = self.write_project()
        runtime = self.make_runtime(
            "import json,os,sys\n"
            f"open({str(observed)!r},'w').write(json.dumps(os.environ.get('LUDUS_HOSTED_WINDOW')))\n"
            "sys.exit(0)\n"
        )
        address = "1:" + "ab" * 32 + ":/tmp/ludus-hosted-test/window"
        client = self.client(self.context(runtime))
        client.send({**self.request("build_run", digest), "hosted_window": address})
        events = client.events()
        self.assertEqual(events[-1]["outcome"], "success", msg=str(events))
        self.assertEqual(json.loads(observed.read_text()), address)
        # The address is a session secret: no event echoes it.
        self.assertNotIn(address, json.dumps(events))

    def test_build_run_never_inherits_a_stale_hosted_window(self) -> None:
        observed = self.root / "stale.json"
        digest = self.write_project()
        runtime = self.make_runtime(
            "import json,os,sys\n"
            f"open({str(observed)!r},'w').write(json.dumps(os.environ.get('LUDUS_HOSTED_WINDOW')))\n"
            "sys.exit(0)\n"
        )
        stale = "1:" + "cd" * 32 + ":/tmp/ludus-hosted-stale/window"
        with patch.dict(os.environ, {"LUDUS_HOSTED_WINDOW": stale}):
            client = self.client(self.context(runtime))
            client.send(self.request("build_run", digest))
            events = client.events()
        self.assertEqual(events[-1]["outcome"], "success", msg=str(events))
        # Without a request field the game opens its own window.
        self.assertIsNone(json.loads(observed.read_text()))

    def test_hosted_game_gets_the_project_capture_directory_and_requested_layer(self) -> None:
        observed = self.root / "capture.json"
        digest = self.write_project()
        runtime = self.make_runtime(
            "import json,os,sys\n"
            f"open({str(observed)!r},'w').write(json.dumps([os.environ.get('LUDUS_HOSTED_CAPTURE_DIRECTORY'),"
            "os.environ.get('MTL_CAPTURE_ENABLED')]))\n"
            "sys.exit(0)\n"
        )
        address = "1:" + "ab" * 32 + ":/tmp/ludus-hosted-test/window"
        with patch.dict(os.environ, {"MTL_CAPTURE_ENABLED": ""}):
            os.environ.pop("MTL_CAPTURE_ENABLED")
            client = self.client(self.context(runtime))
            client.send({**self.request("build_run", digest), "hosted_window": address, "hosted_capture_layer": True})
            events = client.events()
        self.assertEqual(events[-1]["outcome"], "success", msg=str(events))
        directory, layer = json.loads(observed.read_text())
        captures = Path(directory)
        self.assertTrue(captures.is_absolute() and captures.is_dir())
        self.assertEqual(captures.name, "captures")
        self.assertEqual(captures.parent.name, "out")
        self.assertEqual(layer, "1")

    def test_game_outside_the_viewport_gets_no_capture_directory(self) -> None:
        observed = self.root / "no-capture.json"
        digest = self.write_project()
        runtime = self.make_runtime(
            "import json,os,sys\n"
            f"open({str(observed)!r},'w').write(json.dumps(os.environ.get('LUDUS_HOSTED_CAPTURE_DIRECTORY')))\n"
            "sys.exit(0)\n"
        )
        with patch.dict(os.environ, {"LUDUS_HOSTED_CAPTURE_DIRECTORY": "/tmp/ludus-stale-captures"}):
            client = self.client(self.context(runtime))
            client.send(self.request("build_run", digest))
            events = client.events()
        self.assertEqual(events[-1]["outcome"], "success", msg=str(events))
        self.assertIsNone(json.loads(observed.read_text()))

    # --- failed build never launches an old binary ------------------------- #
    def test_failed_build_does_not_launch_runtime(self) -> None:
        launched = self.root / "launched.flag"
        digest = self.write_project()
        runtime = self.make_runtime(f"open({str(launched)!r},'w').write('x')\n")
        # Pre-existing stale artifact from a prior success, at the codemodel path.
        stale = self.build / self.artifact_rel
        stale.parent.mkdir(parents=True, exist_ok=True)
        import shutil
        shutil.copy(runtime, stale)
        stale.chmod(0o755)
        client = self.client(self.context(runtime, control="build_fail"))
        client.send(self.request("build_run", digest))
        events = client.events()
        result = events[-1]
        self.assertEqual(result["code"], "BuildFailed")
        self.assertFalse(launched.exists(), "a failed build must not launch any artifact")
        self.assertNotIn("runtime_started", [e.get("type") for e in events])

    # --- real descendant cleanup ------------------------------------------ #
    def test_cancel_cleans_up_ordinary_grandchild(self) -> None:
        # The runtime spawns a grandchild that writes its pid, then both sleep.
        pidfile = self.root / "grandchild.pid"
        ready = self.root / "ready.flag"
        digest = self.write_project()
        grandchild = self.root / "grandchild.py"
        grandchild.write_text(
            "import os, time\n"
            f"with open({str(pidfile.with_suffix('.tmp'))!r}, 'w') as pid: pid.write(str(os.getpid()))\n"
            f"os.replace({str(pidfile.with_suffix('.tmp'))!r}, {str(pidfile)!r})\n"
            "time.sleep(120)\n"
        )
        runtime = self.make_runtime(
            "import subprocess, sys, time\n"
            f"subprocess.Popen([sys.executable, {str(grandchild)!r}])\n"
            f"open({str(ready)!r}, 'w').write('up')\n"
            "time.sleep(120)\n"
        )
        client = self.client(self.context(runtime))
        client.send(self.request("build_run", digest))
        # Wait for the grandchild to come up using a readiness file (not a sleep).
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline and not (pidfile.exists() and ready.exists()):
            time.sleep(0.02)
        self.assertTrue(pidfile.exists(), "grandchild did not start")
        grandchild_pid = int(pidfile.read_text())
        self.assertTrue(self._alive(grandchild_pid))
        client.send({"protocol": 1, "job": "0000000000000001", "type": "cancel"})
        events = client.events()
        result = events[-1]
        self.assertEqual(result["outcome"], "cancelled")
        self.assertTrue(result["cleanup_confirmed"])
        self.assertEqual(client.exit_code, 130)
        # The ordinary grandchild must be gone.
        self._assert_dead_within(grandchild_pid, 5.0)

    def test_cancel_before_spawn_prevents_launch(self) -> None:
        launched = self.root / "launched.flag"
        configuring = self.root / "configuring.flag"
        digest = self.write_project()
        runtime = self.make_runtime(f"open({str(launched)!r},'w').write('x')\n")
        # A slow configure gives a deterministic window to cancel before the
        # build/launch; we synchronize on the configure readiness flag.
        client = self.client(self.context(runtime, control="configure_slow", configure_ready=configuring))
        client.send(self.request("build_run", digest))
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline and not configuring.exists():
            time.sleep(0.02)
        self.assertTrue(configuring.exists(), "configure stage did not start")
        client.send({"protocol": 1, "job": "0000000000000001", "type": "cancel"})
        events = client.events()
        result = events[-1]
        self.assertEqual(result["outcome"], "cancelled")
        self.assertFalse(launched.exists(), "cancel accepted before spawn must prevent launch")

    def test_stdin_eof_cancels(self) -> None:
        digest = self.write_project()
        ready = self.root / "ready.flag"
        runtime = self.make_runtime(
            f"import time;open({str(ready)!r},'w').write('x');time.sleep(120)\n")
        client = self.client(self.context(runtime))
        client.send(self.request("build_run", digest))
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline and not ready.exists():
            time.sleep(0.02)
        self.assertTrue(ready.exists())
        client.close_stdin()  # parent loss
        events = client.events()
        result = events[-1]
        self.assertEqual(result["outcome"], "cancelled")

    def test_nonzero_runtime_exit_is_failed_run(self) -> None:
        digest = self.write_project()
        runtime = self.make_runtime("import sys; sys.exit(7)\n")
        client = self.client(self.context(runtime))
        client.send(self.request("build_run", digest))
        events = client.events()
        result = events[-1]
        self.assertEqual(result["code"], "RuntimeFailed")
        self.assertEqual(result["exit_code"], 7)
        self.assertEqual(client.exit_code, 1)

    def test_runtime_signal_is_structured(self) -> None:
        digest = self.write_project()
        runtime = self.make_runtime("import os,signal;os.kill(os.getpid(), signal.SIGSEGV)\n")
        client = self.client(self.context(runtime))
        client.send(self.request("build_run", digest))
        events = client.events()
        result = events[-1]
        self.assertEqual(result["code"], "RuntimeSignaled")
        self.assertEqual(result["signal"], int(signal.SIGSEGV))

    def test_no_newline_output_is_bounded(self) -> None:
        digest = self.write_project()
        # Emit a large chunk without newlines then exit.
        runtime = self.make_runtime(
            "import sys\nsys.stdout.write('x' * (300*1024))\nsys.stdout.flush()\nsys.exit(0)\n")
        client = self.client(self.context(runtime))
        client.send(self.request("build_run", digest))
        events = client.events()
        result = events[-1]
        self.assertEqual(result["outcome"], "success")
        # Output frames must each respect the protocol line bound; the client
        # parses them without unbounded growth (any single frame < 256 KiB).
        for e in events:
            if e.get("type") == "output":
                self.assertLessEqual(len(json.dumps(e).encode("utf-8")), editor_tool.MAX_PROTOCOL_LINE)

    def test_invalid_utf8_output_replaced(self) -> None:
        digest = self.write_project()
        runtime = self.make_runtime(
            "import os,sys\nos.write(1, b'before\\xff\\xfeafter\\n')\nsys.exit(0)\n")
        client = self.client(self.context(runtime))
        client.send(self.request("build_run", digest))
        events = client.events()
        self.assertEqual(events[-1]["outcome"], "success")

    def test_malformed_file_api_reply_is_reply_invalid(self) -> None:
        digest = self.write_project()
        runtime = self.make_runtime("import sys;sys.exit(0)\n")
        client = self.client(self.context(runtime, control="bad_reply"))
        client.send(self.request("configure", digest))
        events = client.events()
        result = events[-1]
        self.assertEqual(result["code"], "ReplyInvalid")
        self.assertEqual(client.exit_code, 1)

    def test_protocol_version_mismatch_fails(self) -> None:
        self.write_project()
        runtime = self.make_runtime("import sys;sys.exit(0)\n")
        client = self.client(self.context(runtime))
        client.send({"protocol": 99, "job": "0000000000000001", "operation": "configure",
                     "project": str(self.project), "expected_sha256": ""})
        events = client.events()
        self.assertEqual(events[-1]["code"], "ProtocolError")
        self.assertEqual(client.exit_code, 2)

    def test_bad_credit_offset_is_protocol_error(self) -> None:
        configuring = self.root / "configuring.flag"
        digest = self.write_project()
        runtime = self.make_runtime("import time;time.sleep(0.2)\n")
        client = self.client(self.context(runtime, control="configure_slow", configure_ready=configuring))
        client.send(self.request("build_run", digest))
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline and not configuring.exists():
            time.sleep(0.02)
        self.assertTrue(configuring.exists())
        # A future/non-boundary credit offset is a protocol error, handled while
        # the configure stage is draining control I/O.
        client.send({"protocol": 1, "job": "0000000000000001", "type": "credit",
                     "through": "ffffffffffffffff"})
        events = client.events()
        self.assertEqual(events[-1]["code"], "ProtocolError")
        self.assertEqual(client.exit_code, 2)

    # --- additional E0.3 real-process acceptance scenarios ----------------- #
    def test_term_ignoring_child_is_force_killed_and_confirmed(self) -> None:
        # The runtime installs a SIGTERM handler that ignores it, so cancellation
        # must escalate to SIGKILL within the deadline and still confirm cleanup.
        pidfile = self.root / "term_ignore.pid"
        ready = self.root / "ready.flag"
        digest = self.write_project()
        runtime = self.make_runtime(
            "import os, signal, time\n"
            "signal.signal(signal.SIGTERM, signal.SIG_IGN)\n"
            f"open({str(pidfile)!r}, 'w').write(str(os.getpid()))\n"
            f"open({str(ready)!r}, 'w').write('up')\n"
            "while True:\n    time.sleep(0.1)\n"
        )
        client = self.client(self.context(runtime))
        client.send(self.request("build_run", digest))
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline and not (pidfile.exists() and ready.exists()):
            time.sleep(0.02)
        self.assertTrue(pidfile.exists(), "term-ignoring runtime did not start")
        child_pid = int(pidfile.read_text())
        client.send({"protocol": 1, "job": "0000000000000001", "type": "cancel"})
        events = client.events()
        result = events[-1]
        self.assertEqual(result["outcome"], "cancelled")
        self.assertTrue(result["cleanup_confirmed"])  # KILL escalation confirmed
        self.assertEqual(client.exit_code, 130)
        self._assert_dead_within(child_pid, 6.0)

    def test_exiting_leader_with_surviving_writer_is_cleaned_up(self) -> None:
        # The leader spawns a grandchild that keeps a pipe open, then the leader
        # exits. Normal finalize must still clean up the surviving descendant.
        gpidfile = self.root / "writer.pid"
        ready = self.root / "ready.flag"
        digest = self.write_project()
        writer = self.root / "writer.py"
        writer.write_text(
            "import os, time\n"
            f"open({str(gpidfile)!r}, 'w').write(str(os.getpid()))\n"
            # Keep stdout open (inherited) and live well past the leader's exit.
            "time.sleep(120)\n"
        )
        runtime = self.make_runtime(
            "import subprocess, sys, time\n"
            f"subprocess.Popen([sys.executable, {str(writer)!r}])\n"
            f"open({str(ready)!r}, 'w').write('up')\n"
            # Leader exits quickly while the grandchild writer survives.
            "time.sleep(0.3)\n"
            "sys.exit(0)\n"
        )
        client = self.client(self.context(runtime))
        client.send(self.request("build_run", digest))
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline and not gpidfile.exists():
            time.sleep(0.02)
        self.assertTrue(gpidfile.exists(), "surviving writer did not start")
        writer_pid = int(gpidfile.read_text())
        events = client.events()
        result = events[-1]
        # The run completes (leader exited 0) only after the descendant is gone.
        self.assertEqual(result.get("type"), "result", events)
        self.assertTrue(result["cleanup_confirmed"], events)
        self._assert_dead_within(writer_pid, 6.0)

    def test_simultaneous_stdout_and_stderr_are_both_delivered(self) -> None:
        digest = self.write_project()
        runtime = self.make_runtime(
            "import sys\n"
            "sys.stdout.write('to-out\\n'); sys.stdout.flush()\n"
            "sys.stderr.write('to-err\\n'); sys.stderr.flush()\n"
            "sys.exit(0)\n"
        )
        client = self.client(self.context(runtime))
        client.send(self.request("build_run", digest))
        events = client.events()
        streams = {e.get("stream") for e in events if e.get("type") == "output"}
        self.assertIn("stdout", streams)
        self.assertIn("stderr", streams)
        self.assertEqual(events[-1]["outcome"], "success")

    def test_failed_executable_spawn_reports_spawn_failed(self) -> None:
        # Build an artifact without the execute bit so the pre-spawn validation
        # (or the spawn itself) fails and no runtime starts.
        digest = self.write_project()
        runtime = self.make_runtime("import sys; sys.exit(0)\n")
        client = self.client(self.context(runtime, control="build_nonexec"))
        client.send(self.request("build_run", digest))
        events = client.events()
        result = events[-1]
        self.assertIn(result["code"], ("ArtifactInvalid", "SpawnFailed"))
        self.assertNotIn("runtime_started", [e.get("type") for e in events])

    def test_repeated_stop_is_idempotent(self) -> None:
        ready = self.root / "ready.flag"
        digest = self.write_project()
        runtime = self.make_runtime(
            f"import time;open({str(ready)!r},'w').write('x');time.sleep(120)\n")
        client = self.client(self.context(runtime))
        client.send(self.request("build_run", digest))
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline and not ready.exists():
            time.sleep(0.02)
        self.assertTrue(ready.exists())
        # Multiple cancels must not error or produce a second terminal result.
        for _ in range(3):
            client.send({"protocol": 1, "job": "0000000000000001", "type": "cancel"})
        events = client.events()
        results = [e for e in events if e.get("type") == "result"]
        self.assertEqual(len(results), 1)
        self.assertEqual(results[0]["outcome"], "cancelled")

    def test_build_success_racing_stop_does_not_launch(self) -> None:
        # Cancel is latched during a slow configure; the subsequent build success
        # must not launch the runtime (stop wins before spawn).
        configuring = self.root / "configuring.flag"
        launched = self.root / "launched.flag"
        digest = self.write_project()
        runtime = self.make_runtime(f"open({str(launched)!r},'w').write('x')\n")
        client = self.client(self.context(runtime, control="configure_slow", configure_ready=configuring))
        client.send(self.request("build_run", digest))
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline and not configuring.exists():
            time.sleep(0.02)
        self.assertTrue(configuring.exists())
        client.send({"protocol": 1, "job": "0000000000000001", "type": "cancel"})
        events = client.events()
        self.assertEqual(events[-1]["outcome"], "cancelled")
        self.assertFalse(launched.exists(), "a late build success must not launch after Stop")

    def test_duplicate_credit_is_idempotent(self) -> None:
        # A credit acknowledging an already-acknowledged boundary is idempotent,
        # not a protocol error. 0 is always a valid (initial) boundary.
        digest = self.write_project()
        runtime = self.make_runtime("import sys;sys.exit(0)\n")
        client = self.client(self.context(runtime))
        client.send(self.request("build_run", digest))
        client.send({"protocol": 1, "job": "0000000000000001", "type": "credit",
                     "through": "0000000000000000"})
        client.send({"protocol": 1, "job": "0000000000000001", "type": "credit",
                     "through": "0000000000000000"})
        events = client.events()
        self.assertEqual(events[-1]["outcome"], "success")
        self.assertEqual(client.exit_code, 0)

    def test_unrelated_process_is_never_signaled(self) -> None:
        # A process started OUTSIDE the adapter's owned group must survive a full
        # cancel; the adapter only signals its own start_new_session group.
        import subprocess as sp

        marker = self.root / "bystander_done.flag"
        bystander = sp.Popen(
            [sys.executable, "-c",
             f"import time;time.sleep(2.5);open({str(marker)!r},'w').write('alive')"])
        self.addCleanup(lambda: (bystander.poll() is None and bystander.kill()))
        ready = self.root / "ready.flag"
        digest = self.write_project()
        runtime = self.make_runtime(
            f"import time;open({str(ready)!r},'w').write('x');time.sleep(120)\n")
        client = self.client(self.context(runtime))
        client.send(self.request("build_run", digest))
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline and not ready.exists():
            time.sleep(0.02)
        self.assertTrue(ready.exists())
        client.send({"protocol": 1, "job": "0000000000000001", "type": "cancel"})
        client.events()
        # The bystander must run to completion and write its marker.
        self.assertEqual(bystander.wait(timeout=10), 0)
        self.assertTrue(marker.exists(), "an unrelated process was signaled by cleanup")

    def test_second_instance_on_same_build_tree_is_busy(self) -> None:
        # A separate editor instance holding the per-build-tree lock forces Busy.
        import selectors
        import subprocess

        digest = self.write_project()
        runtime = self.make_runtime("import sys;sys.exit(0)\n")
        lock_dir = self.build / ".cmake"
        lock_dir.mkdir(parents=True, exist_ok=True)
        # The protocol harness runs in a thread; a separate child holds the
        # competing lock so this fixture proves interprocess exclusion.
        holder = subprocess.Popen(
            [sys.executable, "-c",
             "import fcntl,sys\n"
             "with open(sys.argv[1], 'a') as lock:\n"
             " fcntl.flock(lock, fcntl.LOCK_EX)\n"
             " print('locked', flush=True)\n"
             " sys.stdin.read(1)\n",
             str(lock_dir / ".ludus-editor.lock")],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            text=True)

        def stop_holder():
            holder.stdin.close()
            try:
                holder.wait(timeout=5)
            except subprocess.TimeoutExpired:
                holder.kill()
                holder.wait(timeout=5)
            holder.stdout.close()
            holder.stderr.close()

        self.addCleanup(stop_holder)
        with selectors.DefaultSelector() as selector:
            selector.register(holder.stdout, selectors.EVENT_READ)
            self.assertTrue(selector.select(timeout=5), "lock holder did not become ready")
            self.assertEqual(holder.stdout.readline(), "locked\n")
        client = self.client(self.context(runtime))
        client.send(self.request("build_run", digest))
        events = client.events()
        result = events[-1]
        self.assertEqual(result.get("code"), "Busy", events)
        self.assertEqual(client.exit_code, 1)

    # --- helpers ----------------------------------------------------------- #
    @staticmethod
    def _alive(pid: int) -> bool:
        try:
            os.kill(pid, 0)
            return True
        except (ProcessLookupError, PermissionError):
            return False

    def _assert_dead_within(self, pid: int, timeout: float) -> None:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if not self._alive(pid):
                return
            time.sleep(0.02)
        self.fail(f"process {pid} was not cleaned up within {timeout}s")


class HostedWindowRequestTests(unittest.TestCase):
    """Validate hosted and standalone window modes at the adapter boundary."""

    def base(self, operation: str = "build_run") -> dict:
        return {"protocol": 1, "job": "0123456789abcdef", "operation": operation,
                "project": "/tmp/project/ludus.project.json", "expected_sha256": "a" * 64}

    def test_accepts_a_channel_address(self) -> None:
        address = "1:" + "0f" * 32 + ":/tmp/ludus-hosted-x/window"
        editor_tool._validate_request({**self.base(), "hosted_window": address})

    def test_game_window_check_is_only_available_for_standalone_launch(self) -> None:
        editor_tool._validate_request({**self.base(), "wait_for_game_window": True})
        for message in (
            {**self.base("build"), "wait_for_game_window": True},
            {**self.base(), "wait_for_game_window": "yes"},
            {**self.base(), "wait_for_game_window": True,
             "hosted_window": "1:" + "0f" * 32 + ":/tmp/ludus-hosted-x/window"},
        ):
            with self.subTest(message=message), self.assertRaisesRegex(editor_tool.ProtocolError, "standalone"):
                editor_tool._validate_request(message)

    def test_standalone_capture_needs_play_world_in_its_own_window(self) -> None:
        play = {**self.base("play_world"), "world": "room.world.json", "spawn": "start"}
        editor_tool._validate_request({**play, "capture_next_frame": "/tmp/project/out/captures/a"})
        address = "1:" + "0f" * 32 + ":/tmp/ludus-hosted-x/window"
        for message in (
            {**self.base(), "capture_next_frame": "/tmp/project/out/captures/a"},
            {**play, "capture_next_frame": "relative/captures"},
            {**play, "capture_next_frame": "/tmp/a\nb"},
            {**play, "capture_next_frame": "/" + "a" * 1100},
            {**play, "capture_next_frame": "/tmp/a", "hosted_window": address},
        ):
            with self.assertRaises(editor_tool.ProtocolError):
                editor_tool._validate_request(message)

    def test_graph_choice_is_bounded_and_only_for_play_world(self) -> None:
        play = {**self.base("play_world"), "world": "room.world.json", "spawn": "start"}
        editor_tool._validate_request({**play, "graph": "menu", "configuration": "Night"})
        for message in (
            {**self.base(), "graph": "menu"},
            {**play, "graph": ""},
            {**play, "graph": 3},
            {**play, "configuration": "a\nb"},
            {**play, "graph": "g" * 200},
        ):
            with self.subTest(message=message), self.assertRaises(editor_tool.ProtocolError):
                editor_tool._validate_request(message)

    def test_draft_and_snapshot_options_are_validated_for_play_world(self) -> None:
        play = {**self.base("play_world"), "world": "room.world.json", "spawn": "start"}
        editor_tool._validate_request({**play, "world_draft": "/tmp/draft.world.json",
                                       "snapshot_output": "/tmp/world.luplay"})
        editor_tool._validate_request({**play, "snapshot_output": "/tmp/world.luplay", "reuse_snapshot": True})
        editor_tool._validate_request({**play, "snapshot_output": "/tmp/world.luplay", "prepare_only": True})
        address = "1:" + "0f" * 32 + ":/tmp/ludus-hosted-x/window"
        for message in (
            {**self.base(), "world_draft": "/tmp/draft.world.json"},
            {**play, "world_draft": "relative.world.json"},
            {**play, "snapshot_output": "/tmp/world.json"},
            {**play, "snapshot_output": "relative.luplay"},
            {**play, "reuse_snapshot": True},
            {**play, "snapshot_output": "/tmp/world.luplay", "reuse_snapshot": "yes"},
            {**play, "prepare_only": True},
            {**play, "snapshot_output": "/tmp/world.luplay", "prepare_only": True, "reuse_snapshot": True},
            {**play, "snapshot_output": "/tmp/world.luplay", "prepare_only": True, "hosted_window": address},
            {**play, "snapshot_output": "/tmp/world.luplay", "prepare_only": True,
             "capture_next_frame": "/tmp/captures"},
        ):
            with self.subTest(message=message), self.assertRaises(editor_tool.ProtocolError):
                editor_tool._validate_request(message)

    def test_capture_layer_needs_a_hosted_window_and_a_boolean(self) -> None:
        address = "1:" + "0f" * 32 + ":/tmp/ludus-hosted-x/window"
        editor_tool._validate_request({**self.base(), "hosted_window": address, "hosted_capture_layer": False})
        for message in (
            {**self.base(), "hosted_capture_layer": True},
            {**self.base(), "hosted_window": address, "hosted_capture_layer": "yes"},
        ):
            with self.assertRaises(editor_tool.ProtocolError):
                editor_tool._validate_request(message)

    def test_rejects_malformed_or_misplaced_addresses(self) -> None:
        good = "1:" + "0f" * 32 + ":/tmp/ludus-hosted-x/window"
        for message in (
            {**self.base("build"), "hosted_window": good},
            {**self.base(), "hosted_window": 7},
            {**self.base(), "hosted_window": "2:" + "0f" * 32 + ":/tmp/w"},
            {**self.base(), "hosted_window": "1:" + "0F" * 32 + ":/tmp/w"},
            {**self.base(), "hosted_window": "1:" + "0f" * 32 + ":relative/window"},
            {**self.base(), "hosted_window": "1:" + "0f" * 32 + ":/tmp/w\nX"},
            {**self.base(), "hosted_window": "1:" + "0f" * 32 + ":/" + "a" * 300},
        ):
            with self.subTest(message=message), self.assertRaises(editor_tool.ProtocolError):
                editor_tool._validate_request(message)


class GitHubCiRequestTests(unittest.TestCase):
    """Only project_create carries the boolean GitHub CI choice."""

    def base(self, operation: str = "project_create") -> dict:
        return {"protocol": 1, "job": "0123456789abcdef", "operation": operation, "project": "/tmp/new-game",
                "expected_sha256": "", "sdk": "", "web_sdk": "", "name": "game", "prepare_engine": False}

    def test_accepts_a_boolean_choice(self) -> None:
        for choice in (True, False):
            editor_tool._validate_request({**self.base(), "github_ci": choice})
        editor_tool._validate_request(self.base())

    def test_rejects_malformed_or_misplaced_choices(self) -> None:
        for message in ({**self.base(), "github_ci": "yes"}, {**self.base("project_setup"), "github_ci": True}):
            with self.subTest(message=message), self.assertRaises(editor_tool.ProtocolError):
                editor_tool._validate_request(message)


class ProjectTemplateRequestTests(unittest.TestCase):
    """project_create may name a bundled template."""

    def base(self, operation: str = "project_create") -> dict:
        return {"protocol": 1, "job": "0123456789abcdef", "operation": operation, "project": "/tmp/new-game",
                "expected_sha256": "", "sdk": "", "web_sdk": "", "name": "game", "prepare_engine": False}

    def test_accepts_bundled_templates(self) -> None:
        for template in ("minimal", "first-person"):
            editor_tool._validate_request({**self.base(), "template": template})

    def test_rejects_unknown_or_misplaced_templates(self) -> None:
        for message in ({**self.base(), "template": "../other"}, {**self.base(), "template": ["minimal"]},
                        {**self.base("project_setup"), "template": "minimal"}):
            with self.subTest(message=message), self.assertRaises(editor_tool.ProtocolError):
                editor_tool._validate_request(message)


class PlatformRequestTests(unittest.TestCase):
    """project_create may carry target platforms; project_platforms must."""

    def base(self, operation: str = "project_create") -> dict:
        message = {"protocol": 1, "job": "0123456789abcdef", "operation": operation, "project": "/tmp/new-game",
                   "expected_sha256": ""}
        if operation in ("project_create", "project_setup"):
            message.update({"sdk": "", "web_sdk": "", "name": "game", "prepare_engine": False})
        return message

    def test_accepts_distinct_known_platforms(self) -> None:
        editor_tool._validate_request({**self.base(), "platforms": ["macos-arm64", "linux-x64"]})
        editor_tool._validate_request({**self.base("project_platforms"), "platforms": ["macos-x64"]})
        editor_tool._validate_request(self.base())

    def test_rejects_malformed_missing_or_misplaced_platforms(self) -> None:
        for message in ({**self.base(), "platforms": []}, {**self.base(), "platforms": ["web"]},
                        {**self.base(), "platforms": "linux-x64"},
                        {**self.base(), "platforms": ["linux-x64", "linux-x64"]},
                        self.base("project_platforms"),
                        {**self.base("project_setup"), "platforms": ["linux-x64"]}):
            with self.subTest(message=message), self.assertRaises(editor_tool.ProtocolError):
                editor_tool._validate_request(message)


class ProjectPlatformsOperationTests(unittest.TestCase):
    """The Editor's Change Platforms job shares ludus project platforms and reports its summary."""

    def run_change(self, project: Path, platforms: list[str], digest: str) -> list[dict]:
        context = editor_tool.ToolContext(tooling_root=Path(self.temp.name), engine=Mock(), cmake_targets=Mock())
        client = ProtocolClient(context)
        client.send({"protocol": 1, "job": "0000000000000001", "operation": "project_platforms",
                     "project": str(project / "ludus.project.json"), "expected_sha256": digest,
                     "platforms": platforms})
        return client.events()

    def setUp(self) -> None:
        from ludus_tools import create
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.project = Path(self.temp.name) / "game"
        create.create_project(self.project, name="game", template_id="minimal", engine_version="0.1.0",
                              preset="linux-clang-development", ci="github", tools_ref="a" * 40)

    def digest(self) -> str:
        import hashlib
        return hashlib.sha256((self.project / "ludus.project.json").read_bytes()).hexdigest()

    def test_records_platforms_regenerates_ci_and_sends_details(self) -> None:
        events = self.run_change(self.project, ["linux-x64", "macos-arm64"], self.digest())
        result = next(event for event in events if event["type"] == "result")
        self.assertEqual((result["outcome"], result["code"]), ("success", "Ok"))
        self.assertEqual(result["message"], "Target platforms: linux-x64, macos-arm64")
        details = next(event for event in events if event["type"] == "setup_details")["text"]
        self.assertIn("Updated .github/workflows/ci.yml", details)
        self.assertIn("build-and-test-macos-arm64:", (self.project / ".github/workflows/ci.yml").read_text())

    def test_a_stale_digest_or_unavailable_platform_is_refused(self) -> None:
        before = (self.project / "ludus.project.json").read_bytes()
        for platforms, digest, text in ((["macos-arm64"], "0" * 64, "does not match"),
                                        (["linux-x64", "macos-x64"], self.digest(), "Intel macOS bottles")):
            with self.subTest(platforms=platforms):
                result = next(event for event in self.run_change(self.project, platforms, digest)
                              if event["type"] == "result")
                self.assertEqual(result["outcome"], "failed")
                self.assertIn(text, result["message"])
        self.assertEqual((self.project / "ludus.project.json").read_bytes(), before)


class PackageEngineTests(unittest.TestCase):
    """Package reports a missing Release engine, then prepares one only when the Editor's request says so."""

    def package(self, prepare_engine, select):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            options = {"profile": "macos-world-release", "version": "0.1.0", "sdk": "", "prepare_engine": prepare_engine}
            context = editor_tool.ToolContext(root, Mock(tool_env=Mock(return_value={})), None)
            operation = editor_tool.Operation(context, Mock(), "0000000000000001", "package",
                                              root / "ludus.project.json", "", -1, options)
            packaged = root / "packages/abc"

            def package_project(*_, select_engine, **__):
                select_engine("macos-clang-release", True)
                return packaged
            with patch.object(operation, "_load_clean_descriptor", return_value=Mock(version=2, provider="cmake")), \
                 patch.object(operation, "_check_release_cancel"), \
                 patch("ludus_tools.release.package_project", package_project), \
                 patch("ludus_tools.project_setup.select_release_sdk", side_effect=select) as selected, \
                 patch("ludus_tools.project_setup.record_engine_selection") as recorded:
                return operation.execute(), selected.call_args.kwargs, recorded

    def test_a_missing_engine_keeps_its_code_for_the_editor(self):
        failure = editor_tool.ToolingError("ReleaseEngineMissing", "Packaging needs a Release engine")
        result, asked, recorded = self.package(False, failure)
        self.assertEqual(("failed", "ReleaseEngineMissing", "Packaging needs a Release engine"),
                         (result.outcome, result.code, result.message))
        self.assertIsNone(asked["prepare"])
        recorded.assert_not_called()

    def test_a_confirmed_preparation_selects_the_engine_and_packages(self):
        result, asked, recorded = self.package(True, lambda *_, **__: Path("/store/engine"))
        self.assertEqual(("success", "Ok"), (result.outcome, result.code))
        self.assertIsNotNone(asked["prepare"])
        self.assertEqual(Path("/store/engine"), recorded.call_args.args[1])

    def test_a_failed_preparation_selects_nothing(self):
        failure = editor_tool._StageFailed("building", "BuildFailed", None, "building failed")
        result, _, recorded = self.package(True, failure)
        self.assertEqual("BuildFailed", result.code)
        recorded.assert_not_called()

    def test_the_request_field_is_an_optional_boolean(self):
        message = {"protocol": 1, "job": "0123456789abcdef", "operation": "package", "project": "/tmp/game",
                   "expected_sha256": "", "profile": "macos-world-release", "version": "0.1.0", "sdk": ""}
        editor_tool._validate_request(message)
        editor_tool._validate_request({**message, "prepare_engine": True})
        with self.assertRaises(editor_tool.ProtocolError):
            editor_tool._validate_request({**message, "prepare_engine": "yes"})


class CiPinOperationTests(unittest.TestCase):
    """After Use this editor's engine, the Editor offers and runs the shared ludus project ci pin operation."""

    TOOLS_REF = "a" * 40
    EDITOR_REF = "c" * 40

    def setUp(self) -> None:
        from ludus_tools import create
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.project = Path(self.temp.name) / "game"
        create.create_project(self.project, name="game", template_id="minimal", engine_version="0.1.0",
                              preset="linux-clang-development", ci="github", tools_ref=self.TOOLS_REF)
        self.pin = self.project / "config/ludus-tools-revision.txt"
        checkout = patch("ludus_tools.ci_setup.tooling_checkout_ref", return_value=self.EDITOR_REF)
        checkout.start()
        self.addCleanup(checkout.stop)
        offline = patch("ludus_tools.ci_pin._read_url",
                        side_effect=urllib.error.HTTPError("url", 404, "Not Found", None, None))
        offline.start()
        self.addCleanup(offline.stop)

    def digest(self) -> str:
        import hashlib
        return hashlib.sha256((self.project / "ludus.project.json").read_bytes()).hexdigest()

    def request(self, **fields) -> dict:
        message = {"protocol": 1, "job": "0000000000000001", "operation": "project_ci_pin",
                   "project": str(self.project / "ludus.project.json"), "expected_sha256": self.digest(),
                   "tools_ref": self.EDITOR_REF, "refresh": False, "files": ["config/ludus-tools-revision.txt"]}
        message.update(fields)
        return message

    def run_pin(self, **fields) -> list[dict]:
        context = editor_tool.ToolContext(tooling_root=Path(self.temp.name), engine=Mock(), cmake_targets=Mock())
        client = ProtocolClient(context)
        client.send(self.request(**fields))
        return client.events()

    def test_validates_the_confirmed_request(self) -> None:
        editor_tool._validate_request(self.request())
        editor_tool._validate_request(self.request(refresh=True, files=["config/ludus-tools-revision.txt",
                                                                        ".github/workflows/ci.yml"]))
        base = {"protocol": 1, "job": "0123456789abcdef", "operation": "configure", "project": "/tmp/game",
                "expected_sha256": ""}
        for message in (self.request(tools_ref="main"), self.request(tools_ref="C" * 40),
                        self.request(refresh="yes"), self.request(files=[]), self.request(files=["src/main.cpp"]),
                        self.request(files=["config/ludus-tools-revision.txt"] * 2),
                        {**base, "tools_ref": self.EDITOR_REF}):
            with self.subTest(message=message), self.assertRaises(editor_tool.ProtocolError):
                editor_tool._validate_request(message)

    def test_offer_frame_names_the_files_after_the_engine_moves(self) -> None:
        lines: list[bytes] = []
        writer = editor_tool.ProtocolWriter("0000000000000001", lines.append)
        operation = editor_tool.Operation(
            editor_tool.ToolContext(tooling_root=Path(self.temp.name), engine=Mock(), cmake_targets=Mock()),
            writer, "0000000000000001", "project_setup", self.project / "ludus.project.json", "", -1,
            {"prepare_engine": True})
        operation._offer_ci_pin()
        frames = [json.loads(line) for line in lines]
        self.assertEqual(len(frames), 1)
        offer = frames[0]
        self.assertEqual(offer["type"], "ci_pin_offer")
        self.assertEqual((offer["tools_ref"], offer["previous"], offer["refresh"], offer["files"]),
                         (self.EDITOR_REF, self.TOOLS_REF, False, ["config/ludus-tools-revision.txt"]))
        self.assertFalse(offer["verification_failed"])
        self.assertIn("- config/ludus-tools-revision.txt", offer["message"])
        # Nothing is offered once CI already builds this editor's engine.
        self.pin.write_text(self.EDITOR_REF + "\n")
        lines.clear()
        operation._offer_ci_pin()
        self.assertEqual(lines, [])

    def setup_operation(self, lines: list[bytes]) -> editor_tool.Operation:
        writer = editor_tool.ProtocolWriter("0000000000000001", lines.append)
        return editor_tool.Operation(
            editor_tool.ToolContext(tooling_root=Path(self.temp.name), engine=Mock(), cmake_targets=Mock()),
            writer, "0000000000000001", "project_setup", self.project / "ludus.project.json", "", -1,
            {"sdk": None, "web_sdk": None, "prepare_engine": False, "disable_web": False})

    def run_failed_repair(self, engine_revision: str) -> tuple[list[dict], editor_tool.OperationResult]:
        """Automatic repair selects an engine built from engine_revision, and the project fails to configure."""
        lines: list[bytes] = []
        operation = self.setup_operation(lines)
        failure = editor_tool._StageFailed("configuring", "ConfigureFailed", None)
        with patch("ludus_tools.project_setup.supported_project"), \
                patch.object(editor_tool.Operation, "_check_release_cancel"), \
                patch("ludus_tools.project_setup.select_repair_sdk", return_value=Path(self.temp.name) / "sdk"), \
                patch("ludus_tools.project_setup.repair_project", side_effect=failure), \
                patch("ludus_tools.engine_pin.diagnose_engine_pin", return_value=None), \
                patch.object(editor_tool.Operation, "_engine_revision", return_value=engine_revision):
            result = operation.execute()
        return [json.loads(line) for line in lines], result

    def test_a_configure_failure_from_a_pin_check_offers_the_move(self) -> None:
        cmake_lists = self.project / "CMakeLists.txt"
        original = cmake_lists.read_text()
        # Without a revision check, the failure has another cause: nothing is offered.
        frames, result = self.run_failed_repair(self.EDITOR_REF)
        self.assertEqual((result.outcome, result.code, result.message), ("failed", "ConfigureFailed",
                                                                         "configuring failed"))
        self.assertEqual([frame for frame in frames if frame["type"] == "ci_pin_offer"], [])
        # A check that spells the pinned commit is the cause; the offer also rewrites it.
        cmake_lists.write_text(original + f'if(NOT Ludus_SOURCE_REVISION STREQUAL "{self.TOOLS_REF}")\nendif()\n')
        frames, result = self.run_failed_repair(self.EDITOR_REF)
        self.assertEqual(result.code, "ConfigureFailed")
        self.assertIn("checks its engine against the CI pin aaaaaaaa", result.message)
        self.assertIn("Move CI to this engine", result.message)
        offers = [frame for frame in frames if frame["type"] == "ci_pin_offer"]
        self.assertEqual(len(offers), 1)
        self.assertTrue(offers[0]["verification_failed"])
        self.assertEqual(offers[0]["files"], ["config/ludus-tools-revision.txt", "CMakeLists.txt"])
        self.assertIn("- CMakeLists.txt (its engine revision check names aaaaaaaa)", offers[0]["message"])
        # The SDK helper reads the pin file, so only the pin moves.
        cmake_lists.write_text(original + "ludus_check_engine_pin()\n")
        frames, result = self.run_failed_repair(self.EDITOR_REF)
        offers = [frame for frame in frames if frame["type"] == "ci_pin_offer"]
        self.assertEqual(offers[0]["files"], ["config/ludus-tools-revision.txt"])
        # Repair kept another engine (an explicit selection): CI does not follow it.
        frames, result = self.run_failed_repair("d" * 40)
        self.assertEqual(result.message, "configuring failed")
        self.assertEqual([frame for frame in frames if frame["type"] == "ci_pin_offer"], [])
        self.assertEqual(self.pin.read_text(), self.TOOLS_REF + "\n")

    def test_automatic_repair_that_moves_the_engine_offers_the_move(self) -> None:
        lines: list[bytes] = []
        operation = self.setup_operation(lines)
        before = Mock(pinned_revision=self.TOOLS_REF)
        with patch("ludus_tools.project_setup.supported_project"), \
                patch.object(editor_tool.Operation, "_check_release_cancel"), \
                patch("ludus_tools.project_setup.select_repair_sdk", return_value=Path(self.temp.name) / "sdk"), \
                patch("ludus_tools.project_setup.repair_project", return_value="Project setup verified"), \
                patch("ludus_tools.engine_pin.diagnose_engine_pin", return_value=before), \
                patch.object(editor_tool.Operation, "_engine_revision", return_value=self.EDITOR_REF):
            result = operation.execute()
        self.assertEqual(result.code, "Ok")
        offers = [json.loads(line) for line in lines if json.loads(line)["type"] == "ci_pin_offer"]
        self.assertEqual(len(offers), 1)
        self.assertFalse(offers[0]["verification_failed"])
        # A repair that kept the same engine offers nothing.
        lines.clear()
        before = Mock(pinned_revision=self.EDITOR_REF)
        with patch("ludus_tools.project_setup.supported_project"), \
                patch.object(editor_tool.Operation, "_check_release_cancel"), \
                patch("ludus_tools.project_setup.select_repair_sdk", return_value=Path(self.temp.name) / "sdk"), \
                patch("ludus_tools.project_setup.repair_project", return_value="Project setup verified"), \
                patch("ludus_tools.engine_pin.diagnose_engine_pin", return_value=before), \
                patch.object(editor_tool.Operation, "_engine_revision", return_value=self.EDITOR_REF):
            self.assertEqual(self.setup_operation(lines).execute().code, "Ok")
        self.assertEqual([line for line in lines if json.loads(line)["type"] == "ci_pin_offer"], [])

    def test_moves_the_pin_and_reports_the_sdk_source(self) -> None:
        events = self.run_pin()
        result = next(event for event in events if event["type"] == "result")
        self.assertEqual((result["outcome"], result["code"]), ("success", "Ok"))
        self.assertEqual(result["message"], "Moved the CI pin to Ludus cccccccc: config/ludus-tools-revision.txt.")
        details = next(event for event in events if event["type"] == "setup_details")["text"]
        self.assertIn("builds the SDK from source", details)
        self.assertEqual(self.pin.read_text(), self.EDITOR_REF + "\n")

    def test_a_moved_checkout_or_changed_files_change_nothing(self) -> None:
        for fields, text in (({"tools_ref": "d" * 40}, "checkout moved"),
                             ({"refresh": True, "files": ["config/ludus-tools-revision.txt",
                                                          ".github/workflows/ci.yml"]}, "changed after")):
            with self.subTest(text=text):
                result = next(event for event in self.run_pin(**fields) if event["type"] == "result")
                self.assertEqual((result["outcome"], result["code"]), ("failed", "Conflict"))
                self.assertIn(text, result["message"])
        self.assertEqual(self.pin.read_text(), self.TOOLS_REF + "\n")


class RuntimeReadyTests(unittest.TestCase):
    """The built-in player's first-frame line becomes one runtime_ready control event."""

    def watch(self, chunks: list[tuple[str, str]]) -> list[dict]:
        lines: list[bytes] = []
        writer = editor_tool.ProtocolWriter("0000000000000001", lines.append)
        supervisor = editor_tool.Supervisor("0000000000000001", writer, -1, lambda _message: None)
        supervisor.watch_ready(editor_tool.BUILTIN_PLAYER_READY_MARKER)
        for stream, text in chunks:
            supervisor._output("running", stream, text)
        return [json.loads(line) for line in lines]

    def ready_count(self, events: list[dict]) -> int:
        return sum(1 for event in events if event["type"] == "runtime_ready")

    def test_marker_split_across_reads_is_reported_once(self) -> None:
        events = self.watch([("stdout", "[Player] Wor"), ("stdout", "ld rea"), ("stdout", "dy. WASD moves\n"),
                             ("stdout", "[Player] World ready. again\n")])
        self.assertEqual(self.ready_count(events), 1)
        ready = next(event for event in events if event["type"] == "runtime_ready")
        self.assertEqual(ready["job"], "0000000000000001")
        self.assertEqual(events[-1]["type"], "output")

    def test_ready_precedes_switch_records_in_the_same_output_chunk(self) -> None:
        events = self.watch([("stdout", "World ready.\nWorldSwitchInput 2 pressed\n")])
        self.assertEqual([event["type"] for event in events], ["runtime_ready", "output"])
        self.assertIn("WorldSwitchInput 2 pressed", events[-1]["text"])

    def test_stderr_and_other_text_are_not_readiness(self) -> None:
        events = self.watch([("stderr", "World ready.\n"), ("stdout", "World is not ready yet\n")])
        self.assertEqual(self.ready_count(events), 0)


class SetupDetailsProtocolTests(unittest.TestCase):
    def test_details_keep_long_unicode_paths_out_of_reserved_terminal(self):
        frames = []
        writer = editor_tool.ProtocolWriter("0000000000000001", frames.append)
        details = "Selected engine: Ludus 0.1.0\nInstallation: /" + "日本語/" * 100
        writer.setup_details(details)
        writer.result("success", "configuring", "Ok", "Setup checked", True, 0, None)
        self.assertEqual(details, json.loads(frames[0])["text"])
        self.assertEqual("Setup checked", json.loads(frames[1])["message"])
        self.assertLess(sum(map(len, frames)), editor_tool.CONTROL_RESERVE_BYTES)

    def test_details_bound_and_terminal_reserve(self):
        frames = []
        writer = editor_tool.ProtocolWriter("0000000000000001", frames.append)
        for text in ("", "日" * 6000):
            with self.assertRaises(editor_tool.ProtocolError):
                writer.setup_details(text)
        writer._control_total = editor_tool.CONTROL_AGGREGATE_CAP - editor_tool.CONTROL_RESERVE_BYTES
        with self.assertRaises(editor_tool.ProtocolError):
            writer.setup_details("identity")
        writer.result("failed", "configuring", "ProtocolError", "Details unavailable", True, None, None)
        self.assertEqual(1, len(frames))


class SetupCheckResultCodeTests(unittest.TestCase):
    def check_code(self, tooling_code: str) -> editor_tool.OperationResult:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            context = editor_tool.ToolContext(root, engine, None)
            operation = editor_tool.Operation(context, Mock(), "0000000000000001", "project_check",
                                              root / "ludus.project.json", "", -1)
            failure = editor_tool.ToolingError(tooling_code, "SDK or tool inputs changed; run repair")
            with patch.object(operation, "_load_clean_descriptor", return_value=Mock()), \
                 patch.object(operation, "_execute_setup", side_effect=failure):
                return operation.execute()

    def test_stale_and_missing_setup_keep_their_repairable_codes(self):
        # The Editor offers Repair for these codes; InvalidProject would send the user to the settings file.
        for code in ("BootstrapStale", "MissingTools"):
            with self.subTest(code=code):
                result = self.check_code(code)
                self.assertEqual(("failed", code), (result.outcome, result.code))
                self.assertTrue(result.message.startswith(f"{code}: "))

    def test_other_tooling_codes_still_report_an_invalid_project(self):
        self.assertEqual("InvalidProject", self.check_code("ManifestInvalid").code)


if __name__ == "__main__":
    unittest.main()
