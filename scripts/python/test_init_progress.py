"""Setup progress markers, their parser and the progress window."""
from __future__ import annotations

import contextlib
import gc
import io
import os
import subprocess
import sys
import tempfile
import textwrap
import time
import unittest
from pathlib import Path
from unittest.mock import patch

import engine
import init_editor
import init_failure
import init_options
import init_progress
import init_script_editor
import init_ui
import init_window


def resolved(*options):
    return init_ui.apply_defaults(engine.make_parser().parse_args(["init", "--cli", *options]))


class ParserTests(unittest.TestCase):
    def test_user_action_survives_output_and_clears_explicitly(self):
        progress = init_progress.SetupProgress()
        self.assertFalse(progress.feed("LUDUS_PROGRESS_ACTION Approve in macOS", 0.0))
        self.assertTrue(progress.feed("+ osascript", 1.0))
        self.assertTrue(progress.feed("Command output while approval is active", 2.0))
        self.assertEqual(progress.user_action, "Approve in macOS")
        self.assertFalse(progress.feed("LUDUS_PROGRESS_ACTION", 3.0))
        self.assertEqual(progress.user_action, "")

    def test_steps_details_notes_and_ninja_status(self):
        progress = init_progress.SetupProgress.from_plan([init_progress.Step(str(i), f"Step {i}") for i in range(4)])
        self.assertFalse(progress.has_started_step)
        self.assertFalse(progress.feed("LUDUS_PROGRESS 1 4 Installing system prerequisites", 10.0))
        self.assertEqual(progress.steps[0].status, init_progress.RUNNING)
        self.assertEqual(progress.steps[0].label, "Installing system prerequisites")
        self.assertEqual(progress.fraction(), 0.0)
        self.assertFalse(progress.feed("LUDUS_PROGRESS_NOTE Waiting for your sudo password", 11.0))
        self.assertEqual(progress.note, "Waiting for your sudo password")
        self.assertTrue(progress.feed("+ sudo apt-get update", 12.0))
        self.assertEqual((progress.note, progress.last_line), ("", "+ sudo apt-get update"))
        self.assertFalse(progress.feed("LUDUS_PROGRESS 3 4 Conan install", 20.0))
        self.assertEqual([step.status for step in progress.steps],
                         [init_progress.DONE, init_progress.DONE, init_progress.RUNNING, init_progress.PENDING])
        self.assertEqual(progress.steps[0].finished_at, 20.0)
        self.assertFalse(progress.feed("LUDUS_PROGRESS_DETAIL 1 4 conan install linux-clang-debug", 21.0))
        self.assertEqual(progress.fraction(), (2 + 0.25) / 4)
        # A dependency's Ninja build inside Conan does not replace the runner's count.
        self.assertTrue(progress.feed("[45/45] Linking static target libfreetype.a", 22.0))
        self.assertEqual((progress.detail_done, progress.detail_total), (1, 4))
        self.assertEqual(progress.last_line, "[45/45] Linking static target libfreetype.a")
        self.assertFalse(progress.is_last_line_status)
        self.assertFalse(progress.feed("LUDUS_PROGRESS 4 4 Building the editor", 23.0))
        self.assertEqual(progress.detail_total, 0)
        self.assertTrue(progress.feed("[50/200] Building CXX object modules/a.cpp.o", 24.0))
        self.assertEqual((progress.detail_done, progress.detail_total), (50, 200))
        self.assertEqual(progress.detail_text, "Building CXX object modules/a.cpp.o")
        self.assertTrue(progress.is_last_line_status)
        self.assertEqual(progress.fraction(), (3 + 0.25) / 4)

    def test_runner_plan_replaces_a_different_prediction(self):
        progress = init_progress.SetupProgress.from_plan([init_progress.Step("a", "A")])
        progress.feed("LUDUS_PROGRESS 2 3 Second", 1.0)
        self.assertEqual(len(progress.steps), 3)
        self.assertEqual([step.status for step in progress.steps],
                         [init_progress.DONE, init_progress.RUNNING, init_progress.PENDING])
        for malformed in ("LUDUS_PROGRESS 0 3 Zero", "LUDUS_PROGRESS 4 3 Past the end", "LUDUS_PROGRESS x 3 Bad"):
            progress.feed(malformed, 2.0)
        self.assertEqual(progress.current, 1)

    def test_outcomes(self):
        steps = [init_progress.Step("a", "A"), init_progress.Step("b", "B"), init_progress.Step("c", "C")]
        success = init_progress.SetupProgress.from_plan(steps)
        success.feed("LUDUS_PROGRESS 1 3 A", 0.0)
        success.feed("", 0.0)
        success.feed("Ludus initialization complete. No engine targets were built.", 1.0)
        success.feed("Prepared presets: linux-clang-development", 1.0)
        success.finish(0, 2.0)
        self.assertEqual(success.outcome, init_progress.DONE)
        self.assertEqual(success.fraction(), 1.0)
        self.assertTrue(all(step.status == init_progress.DONE for step in success.steps))
        self.assertEqual(success.summary, ["Ludus initialization complete. No engine targets were built.",
                                           "Prepared presets: linux-clang-development"])

        failure = init_progress.SetupProgress.from_plan(steps)
        failure.feed("LUDUS_PROGRESS 2 3 B", 0.0)
        failure.feed("error: command failed with exit code 1: conan install", 1.0)
        failure.finish(1, 2.0)
        self.assertEqual(failure.outcome, init_progress.FAILED)
        self.assertEqual(failure.error, "command failed with exit code 1: conan install")
        self.assertEqual([step.status for step in failure.steps],
                         [init_progress.DONE, init_progress.FAILED, init_progress.PENDING])

        silent = init_progress.SetupProgress.from_plan(steps)
        silent.finish(3, 0.0)
        self.assertIn("exit code 3", silent.error)
        unstarted = init_progress.SetupProgress.from_plan(steps)
        unstarted.finish(None, 0.0)
        self.assertEqual(unstarted.error, "Setup could not start.")

        cancelled = init_progress.SetupProgress.from_plan(steps)
        cancelled.feed("LUDUS_PROGRESS 1 3 A", 0.0)
        cancelled.finish(-15, 1.0, cancelled=True)
        self.assertEqual(cancelled.outcome, init_progress.CANCELLED)
        self.assertEqual(cancelled.steps[0].status, init_progress.CANCELLED)

    def test_up_to_date_marks_only_the_current_step(self):
        steps = [init_progress.Step("a", "A"), init_progress.Step("b", "B")]
        progress = init_progress.SetupProgress.from_plan(steps)
        # A marker before any step has nowhere to go and must not fail.
        self.assertTrue(progress.feed("LUDUS_PROGRESS_UP_TO_DATE early", 0.0))
        progress.feed("LUDUS_PROGRESS 1 2 A", 1.0)
        self.assertTrue(progress.feed("LUDUS_PROGRESS_UP_TO_DATE the pins are installed", 1.5))
        self.assertEqual(progress.last_line, "the pins are installed")
        progress.feed("LUDUS_PROGRESS 2 2 B", 2.0)
        self.assertEqual([step.is_up_to_date for step in progress.steps], [True, False])

    def test_clean_line_and_elapsed(self):
        self.assertEqual(init_progress.clean_line("\x1b[32mok\x1b[0m\n"), "ok")
        self.assertEqual(init_progress.clean_line(" 10%\r 50%\r100%"), "100%")
        self.assertEqual(init_progress.format_elapsed(5), "00:05")
        self.assertEqual(init_progress.format_elapsed(3725), "1:02:05")


class ReporterTests(unittest.TestCase):
    def tearDown(self):
        init_progress.stop()

    def test_terminal_and_machine_formats(self):
        steps = [init_progress.Step("a", "Alpha"), init_progress.Step("b", "Beta")]
        for machine, expected in ((False, "==> [2/2] Beta"), (True, "LUDUS_PROGRESS 2 2 Beta")):
            with self.subTest(machine=machine), contextlib.redirect_stdout(io.StringIO()) as output:
                reporter = init_progress.start(steps, environment={"LUDUS_INIT_PROGRESS": "1"} if machine else {})
                init_progress.begin("b")
                init_progress.begin("not-in-plan")
                init_progress.detail(1, 2, "half")
                init_progress.note("notice")
            self.assertEqual(reporter.machine_readable, machine)
            self.assertIn(expected, output.getvalue())
            self.assertEqual("LUDUS_PROGRESS_DETAIL 1 2 half" in output.getvalue(), machine)
            self.assertEqual("LUDUS_PROGRESS_NOTE notice" in output.getvalue(), machine)
        init_progress.stop()
        with contextlib.redirect_stdout(io.StringIO()) as output:
            init_progress.begin("a")
        self.assertEqual(output.getvalue(), "")

    def test_up_to_date_formats(self):
        steps = [init_progress.Step("a", "Alpha")]
        for machine, expected in ((False, "Up to date: nothing changed"),
                                  (True, "LUDUS_PROGRESS_UP_TO_DATE nothing changed")):
            with self.subTest(machine=machine), contextlib.redirect_stdout(io.StringIO()) as output:
                init_progress.start(steps, environment={"LUDUS_INIT_PROGRESS": "1"} if machine else {})
                init_progress.begin("a")
                init_progress.up_to_date("nothing changed")
            self.assertIn(expected, output.getvalue())
        init_progress.stop()
        with contextlib.redirect_stdout(io.StringIO()) as output:
            init_progress.up_to_date("plain")
        self.assertEqual(output.getvalue(), "plain\n")

    def test_sudo_password_notice(self):
        init_progress.start([], environment={"LUDUS_INIT_PROGRESS": "1"})
        for argv, cached, expected in ((["/usr/bin/sudo", "apt-get"], False, True),
                                       (["/usr/bin/sudo", "apt-get"], True, False),
                                       (["/usr/bin/sudo", "-n", "apt-get"], False, False),
                                       (["apt-get"], False, False)):
            with self.subTest(argv=argv, cached=cached), contextlib.redirect_stdout(io.StringIO()) as output:
                with init_progress.sudo_password_notice(argv, probe=lambda: cached):
                    print("command output")
            lines = output.getvalue().splitlines()
            if expected:
                self.assertIn("in the terminal that launched setup", lines[0])
                self.assertEqual(lines[1:], ["command output", init_progress.ACTION_MARKER])
            else:
                self.assertEqual(lines, ["command output"])


class PlanTests(unittest.TestCase):
    def run_init(self, args):
        """Run command_init with every action stubbed below its progress announcements."""
        with contextlib.ExitStack() as stack:
            for name in ("check_current_python", "run_init_preflight", "configure_system_tool_shims", "install_ubuntu_system_prerequisites",
                         "validate_required_system_tools", "create_or_update_venv", "install_managed_tools",
                         "validate_managed_tools", "export_local_recipes", "create_conan_lock",
                         "conan_install_for_preset", "repair_existing_cmake_caches", "command_setup_rad_debugger",
                         "command_install_hooks", "command_build", "command_test", "command_check",
                         "command_install_sdk", "run", "cmake_configure", "cmake_build"):
                stack.enter_context(patch.object(engine, name))
            stack.enter_context(patch.object(engine, "install_conan_profile", return_value="profile"))
            stack.enter_context(patch.object(engine, "conan_cache_lock", return_value=contextlib.nullcontext()))
            stack.enter_context(patch.object(engine, "host_supports_apt_install", return_value=True))
            stack.enter_context(patch.object(engine, "capture_command_quiet", return_value=(0, "install ok installed")))
            tool_versions = {"minimum": {"python": "3.10"}, "script_editor": {}}
            stack.enter_context(patch.object(engine, "load_tool_versions", return_value=tool_versions))
            setup_script_editor = stack.enter_context(patch.object(init_script_editor, "setup_script_editor"))
            stack.enter_context(patch.object(engine, "command_doctor", return_value=0))
            stack.enter_context(patch.object(engine.platform, "system", return_value="Linux"))
            stack.enter_context(patch.object(init_editor.platform, "system", return_value="Linux"))
            stack.enter_context(patch.object(init_editor.platform, "machine", return_value="x86_64"))
            stack.enter_context(patch.object(init_editor.cmake_targets, "query_codemodel"))
            # The shader tool download runs in the background; never start it here.
            stack.enter_context(patch.object(init_editor, "BackgroundCommands"))
            stack.enter_context(patch.object(init_editor, "refresh_editor_engine_installs",
                                             side_effect=lambda *_: init_progress.begin("engine_refresh")))
            stack.enter_context(patch.object(init_options, "save_options"))
            stack.enter_context(patch.dict(os.environ, {"LUDUS_INIT_PROGRESS": "1"}))
            os.environ.pop("CI", None)
            output = stack.enter_context(contextlib.redirect_stdout(io.StringIO()))
            self.assertEqual(engine.command_init(args), 0)
            self.assertEqual(setup_script_editor.call_count, int(args.with_scripting))
        return [line for line in output.getvalue().splitlines() if line.startswith("LUDUS_PROGRESS ")]

    def test_runner_announces_every_planned_step_in_order(self):
        for options in ((), ("--no-system-install", "--preset-only"), ("--with-editor",), ("--with-scripting",),
                        ("--with-editor", "--no-editor-preview", "--no-engine-refresh", "--run-tests"),
                        ("--validate", "--with-rad-debugger", "--with-editor"),
                        ("--validate", "--skip-checks", "--skip-sanitizers", "--skip-sdk")):
            with self.subTest(options=options):
                args = resolved("linux-clang-development", *options)
                with patch.dict(os.environ, {}, clear=False):
                    os.environ.pop("CI", None)
                    expected = init_progress.native_plan(args, system="Linux")
                markers = self.run_init(args)
                total = len(expected)
                self.assertEqual(markers, [f"LUDUS_PROGRESS {index} {total} {step.label}"
                                           for index, step in enumerate(expected, start=1)])

    def test_browser_plan(self):
        args = resolved("web-emscripten-development")
        self.assertEqual([step.key for step in init_progress.plan(args)],
                         ["host_tools", "emsdk", "verify", "shader_tools", "configure"])
        self.assertNotIn("shader_tools", [step.key for step in init_progress.plan(resolved(
            "web-emscripten-development", "--no-smoke-app"))])


class SelectionTests(unittest.TestCase):
    def test_every_init_option_reaches_the_child_runner(self):
        parser = engine.make_parser()
        init = next(action for action in parser._subparsers._group_actions[0].choices.values()
                    if action.prog.endswith(" init"))
        covered = {name for name, _ in init_ui.STORE_TRUE_OPTIONS} | {item[0] for item in init_ui.PAIRED_OPTIONS}
        # Android-only is a terminal entry point with no selector or GUI worker.
        interface = {"help", "cli", "gui", "preset", "persona", "func", "android_only"}
        for action in init._actions:
            if action.dest not in interface:
                self.assertIn(action.dest, covered, f"{action.dest} is not forwarded by selection_to_argv")
        for options in ((), ("--persona", "application", "--with-editor", "--with-scripting",
                             "--no-editor-preview", "--locked"),
                        ("--persona", "validation", "--skip-sdk", "--with-rad-debugger", "--no-system-install"),
                        ("--persona", "browser", "--with-web-probes")):
            with self.subTest(options=options):
                selection = resolved(*options)
                argv = init_ui.selection_to_argv(selection)
                self.assertIn("--cli", argv)
                child = init_ui.apply_defaults(engine.make_parser().parse_args(["init", *argv]))
                for name in covered | {"preset", "persona"}:
                    self.assertEqual(getattr(child, name), getattr(selection, name), name)

    def test_gui_selection_opens_progress_instead_of_running_in_process(self):
        selection = resolved("--no-system-install")
        with patch.object(init_ui, "wants_gui", return_value=True), \
                patch.object(init_ui, "select_options", return_value=selection), \
                patch("init_options.save_gui_selection"), \
                patch("init_window.run_setup", return_value=0) as window, \
                patch.object(engine, "command_init") as install:
            self.assertEqual(engine.main(["init"]), 0)
        install.assert_not_called()
        window.assert_called_once()
        self.assertTrue(window.call_args.args[0].no_system_install)

    def test_gui_can_deselect_validation_before_starting_the_child(self):
        selection = resolved("--persona", "validation")
        selection.validate = False
        selection.with_tests = False
        child = init_ui.apply_defaults(engine.make_parser().parse_args(["init", *init_ui.selection_to_argv(selection)]))
        self.assertFalse(child.validate or child.with_tests)


class SetupLogTests(unittest.TestCase):
    def test_the_log_starts_with_where_the_windows_went_then_takes_later_notes(self):
        import init_theme

        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        log_path = Path(directory.name) / "setup.log"
        process = subprocess.Popen([sys.executable, "-c", "import sys, time; sys.stdin.readline(); print('child output')"],
                                   stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        window_line = "Ludus Setup window (options): test"
        with patch.object(init_theme, "_diagnostics", [window_line]):
            pump = init_window.OutputPump(process, log_path)
            pump.start()
            for _ in range(200):
                if init_theme._diagnostic_sink:
                    break
                time.sleep(0.01)
            # The progress window's own line, recorded once it shows, lands in the open log.
            init_theme._diagnostic_sink[0]("Ludus Setup window (progress): test")
            process.stdin.write(b"go\n")
            process.stdin.close()
            while pump.lines.get(timeout=10) is not None:
                pass
            process.wait(timeout=10)
            process.stdout.close()
        self.assertEqual(init_theme._diagnostic_sink, [])
        lines = log_path.read_text(encoding="utf-8").splitlines()
        self.assertEqual(lines, [window_line, "Ludus Setup window (progress): test", "child output"])


class EditorCommandTests(unittest.TestCase):
    class FakeEngine:
        @staticmethod
        def venv_python(root):
            return root / "out/host-tools/venv/bin/python"

    def test_only_setup_that_builds_the_editor_offers_to_run_it(self):
        root = Path("/checkout")
        built = resolved("--with-editor", "--no-system-install")
        command = init_window.editor_command(built, root, self.FakeEngine)
        self.assertEqual(command, [str(root / "out/host-tools/venv/bin/python"),
                                   str(root / "scripts/python/editor_launch.py"), "--preset", built.preset])
        configured = resolved("--with-editor", "--configure-editor-only", "--no-system-install")
        self.assertIsNone(init_window.editor_command(configured, root, self.FakeEngine))
        self.assertIsNone(init_window.editor_command(resolved("--no-system-install"), root, self.FakeEngine))


@unittest.skipIf(os.name == "nt", "POSIX process tree")
class ProcessTreeTests(unittest.TestCase):
    def test_cancel_reaches_grandchildren(self):
        process = subprocess.Popen(["sh", "-c", "sleep 60 & wait"])
        try:
            deadline = time.monotonic() + 5
            descendants = []
            while not descendants and time.monotonic() < deadline:
                descendants = init_window.descendant_process_ids(process.pid)
                time.sleep(0.05)
            self.assertTrue(descendants)
            init_window.signal_process_tree(process, force=False)
            process.wait(timeout=5)
            deadline = time.monotonic() + 5
            while any(alive(pid) for pid in descendants) and time.monotonic() < deadline:
                time.sleep(0.05)
            self.assertEqual([pid for pid in descendants if alive(pid)], [])
        finally:
            if process.poll() is None:
                process.kill()


def alive(process_id: int) -> bool:
    """True while the process runs; an unreaped zombie has already stopped."""
    state = subprocess.run(["ps", "-o", "stat=", "-p", str(process_id)], capture_output=True, text=True,
                           check=False).stdout.strip()
    return bool(state) and not state.startswith("Z")


FAKE_RUNNER = textwrap.dedent("""
    import sys, time
    outcome = sys.argv[1]
    print("Ludus one-command onboarding", flush=True)
    print("LUDUS_PROGRESS 1 3 Installing system prerequisites", flush=True)
    if outcome == "authorization":
        print("LUDUS_PROGRESS_ACTION Approve the macOS administrator prompt to select Xcode.", flush=True)
        print("+ osascript", flush=True)
        time.sleep(1.0)
        print("LUDUS_PROGRESS_ACTION", flush=True)
    print("LUDUS_PROGRESS_NOTE Waiting for your sudo password in the terminal that launched setup", flush=True)
    time.sleep(0.2)
    print("+ sudo apt-get update", flush=True)
    print("LUDUS_PROGRESS 2 3 Conan install (all native presets)", flush=True)
    print("LUDUS_PROGRESS_UP_TO_DATE Conan dependencies already match conan.lock", flush=True)
    print("LUDUS_PROGRESS_DETAIL 1 4 conan install linux-clang-development", flush=True)
    if outcome == "hang":
        import subprocess
        subprocess.run(["sleep", "60"])
    if outcome == "fail":
        print("error: command failed with exit code 1: conan install", flush=True)
        sys.exit(1)
    if outcome == "disk_full":
        for i in range(30):
            print(f"conan output line {i}", flush=True)
        print("OSError: [Errno 28] No space left on device", flush=True)
        print("error: command failed with exit code 1: conan install", flush=True)
        sys.exit(1)
    time.sleep(0.5)
    print("LUDUS_PROGRESS 3 3 Building the editor", flush=True)
    for i in range(1, 6):
        print(f"[{i}/5] Building CXX object apps/editor/src/file{i}.cpp.o", flush=True)
    print("", flush=True)
    print("Ludus initialization complete. The optional editor and its dependencies were built.", flush=True)
    print("Launch the editor: ./scripts/editor --preset linux-clang-development", flush=True)
""")


@unittest.skipUnless(os.environ.get("LUDUS_TEST_GUI") == "1", "requires a desktop display")
class WindowTests(unittest.TestCase):
    def run_window(self, outcome, action=None, log_path=None):
        import tkinter as tk
        from tkinter import ttk
        steps = [init_progress.Step("system", "Installing system prerequisites"),
                 init_progress.Step("conan", "Conan install (all native presets)"),
                 init_progress.Step("editor_build", "Building the editor")]
        window = init_window.SetupWindow(tk, ttk, steps=steps, command=[sys.executable, "-c", FAKE_RUNNER, outcome],
                                         title="test", log_path=log_path, cwd=engine.repo_root(),
                                         environment=init_window.child_environment())
        errors = []
        window.window.report_callback_exception = lambda *error: (errors.append(error), window.window.quit())
        observed = {}

        def observe_running():
            observed["initialize"] = str(window.initialize_button.cget("state"))
            observed["mode"] = str(window.bar.cget("mode"))
            if action is not None:
                action(window)
        window.window.after(300, observe_running)
        window.window.after(20000, window.window.quit)

        def close_when_done():
            if window.finished_at is not None:
                observed["status"] = window.status.get()
                observed["outcome"] = window.outcome.get()
                observed["retry"] = (str(window.initialize_button.cget("text")),
                                     str(window.initialize_button.cget("state")))
                observed["log_visible"] = window.log_frame.winfo_ismapped()
                observed["durations"] = [str(duration.cget("text")) for _icon, _label, duration in window.step_rows]
                observed["copy_label"] = str(window.copy_button.cget("text"))
                observed["log_height"] = int(window.log.cget("height"))
                observed["icons"] = [icon.status for icon, _label, _duration in window.step_rows]
                window.window.update()
                top = window.window.winfo_rooty()
                observed["window_height"] = window.window.winfo_height()
                observed["footer_bottoms"] = [button.winfo_rooty() + button.winfo_height() - top
                                              for button in (window.copy_button, window.cancel_button)]
                observed["outcome_visible"] = (window.outcome_label.winfo_rooty() + window.outcome_label.winfo_height()
                                               <= window.scroll.canvas.winfo_rooty()
                                               + window.scroll.canvas.winfo_height())
                window.copy_log()
                observed["clipboard"] = window.window.clipboard_get()
                if log_path is not None:
                    with patch.object(init_window.init_failure, "open_in_viewer", return_value=False):
                        observed["opened"] = window.open_log()
                    observed["path_clipboard"] = window.window.clipboard_get()
                    observed["note"] = window.note.get()
                window.window.quit()
            else:
                window.window.after(100, close_when_done)
        window.window.after(100, close_when_done)
        code = window.run()
        self.assertEqual(errors, [])
        return code, window, observed

    def test_success(self):
        code, window, observed = self.run_window("pass")
        self.assertEqual(code, 0)
        self.assertEqual(observed["initialize"], "disabled")
        self.assertEqual(window.progress.outcome, init_progress.DONE)
        self.assertIn("Ludus initialization complete", observed["outcome"])
        self.assertEqual([step.status for step in window.progress.steps], [init_progress.DONE] * 3)
        # A skipped step says so instead of showing a near-zero time.
        self.assertEqual(observed["durations"][1], init_progress.UP_TO_DATE_LABEL)
        self.assertNotEqual(observed["durations"][0], init_progress.UP_TO_DATE_LABEL)

    def test_administrator_action_stays_visible_after_command_echo(self):
        running = {}

        def observe(window):
            running["action"] = window.note.get()
            running["visible"] = window.note_label.winfo_ismapped()
            running["activity"] = window.activity.get()

        code, window, _ = self.run_window("authorization", action=observe)
        self.assertEqual(code, 0)
        self.assertTrue(running["visible"])
        self.assertIn("Approve the macOS administrator prompt", running["action"])
        self.assertIn("+ osascript", running["activity"])
        self.assertEqual(window.progress.user_action, "")

    def test_short_screen_keeps_the_footer_and_outcome_visible(self):
        # Shorter than the finished window, as on a MacBook Air with the Dock shown.
        usable = 420
        for outcome in ("pass", "fail"):
            with self.subTest(outcome=outcome), \
                    patch.object(init_window.init_theme, "usable_screen_area", return_value=(0, usable)):
                _code, _window, observed = self.run_window(outcome)
                self.assertLessEqual(observed["window_height"], usable)
                for bottom in observed["footer_bottoms"]:
                    self.assertLessEqual(bottom, observed["window_height"])
                self.assertTrue(observed["outcome_visible"])

    def test_failure_shows_error_and_offers_retry(self):
        code, window, observed = self.run_window("fail")
        self.assertEqual(code, 1)
        self.assertIn("Conan install", observed["status"])
        self.assertIn("command failed with exit code 1", observed["outcome"])
        self.assertIn(init_window.DEFAULT_FAILURE_ADVICE, observed["outcome"])
        self.assertEqual(observed["retry"], ("Retry", "normal"))
        self.assertTrue(observed["log_visible"])

    def test_recognised_failure_explains_the_cause(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        log_path = Path(directory.name) / "setup.log"
        code, window, observed = self.run_window("disk_full", log_path=log_path)
        self.assertEqual(code, 1)
        self.assertIn("Conan install", observed["status"])
        self.assertIn("The disk is full", observed["outcome"])
        self.assertEqual(observed["icons"][1], init_progress.FAILED)
        self.assertEqual(observed["copy_label"], init_window.COPY_REPORT_LABEL)
        self.assertEqual(observed["log_height"], init_window.FAILURE_LOG_HEIGHT_LINES)
        report = observed["clipboard"]
        self.assertIn("Setup failed during: Conan install (all native presets)", report)
        self.assertIn(init_failure.HINT_PREFIX + "The disk is full", report)
        self.assertIn(init_failure.LOG_PREFIX + str(log_path), report)
        self.assertIn("No space left on device", report)
        self.assertNotIn("conan output line 5\n", report)
        # Without a viewer, Open full log copies the path and says so.
        self.assertFalse(observed["opened"])
        self.assertEqual(observed["path_clipboard"], str(log_path))
        self.assertEqual(observed["note"], init_window.OPEN_LOG_FAILED_NOTE)
        self.assertIn("No space left on device", log_path.read_text(encoding="utf-8"))

    def test_enter_retries_after_a_failure(self):
        import tkinter as tk
        from tkinter import ttk
        steps = [init_progress.Step("system", "Installing system prerequisites"),
                 init_progress.Step("conan", "Conan install (all native presets)")]
        window = init_window.SetupWindow(tk, ttk, steps=steps, command=[sys.executable, "-c", FAKE_RUNNER, "fail"],
                                         title="test", log_path=None, cwd=engine.repo_root(),
                                         environment=init_window.child_environment())
        try:
            window.start()
            deadline = time.monotonic() + 20
            while window.finished_at is None and time.monotonic() < deadline:
                window.window.update()
                time.sleep(0.02)
            self.assertEqual(str(window.initialize_button.cget("text")), "Retry")
            window.window.event_generate("<Return>")
            window.window.update()
            self.assertIsNone(window.finished_at)
            self.assertEqual(str(window.initialize_button.cget("state")), "disabled")
        finally:
            if window.process is not None and window.process.poll() is None:
                init_window.signal_process_tree(window.process, force=True)
                window.process.wait()
            for timer in window.timers.values():
                window.window.after_cancel(timer)
            if window.process is not None and window.process.stdout is not None:
                window.process.stdout.close()
            window.window.destroy()

    def drive_editor_window(self, editor_script, *arguments):
        """Finish a passing setup, take Enter's action to run a fake editor and wait for setup to close or report."""
        import tkinter as tk
        from tkinter import ttk
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        editor_log = Path(directory.name) / "editor.log"
        steps = [init_progress.Step("system", "Installing system prerequisites"),
                 init_progress.Step("conan", "Conan install (all native presets)"),
                 init_progress.Step("editor_build", "Building the editor")]
        window = init_window.SetupWindow(
            tk, ttk, steps=steps, command=[sys.executable, "-c", FAKE_RUNNER, "pass"], title="test", log_path=None,
            cwd=engine.repo_root(), environment=init_window.child_environment(),
            editor_command=[sys.executable, "-c", editor_script, *arguments], editor_log_path=editor_log)
        observed = {}
        try:
            window.start()
            deadline = time.monotonic() + 20
            while window.finished_at is None and time.monotonic() < deadline:
                window.window.update()
                time.sleep(0.02)
            window.window.update()
            observed["editor_button"] = (window.editor_button.winfo_ismapped(),
                                         str(window.editor_button.cget("text")))
            observed["hint"] = str(window.footer.hint.cget("text"))
            # Enter's handler, called directly: a key event needs keyboard focus, which a test window may lack.
            # A shorter wait for the launcher keeps the test quick; the fake editor outlives it.
            with patch.object(init_window, "EDITOR_START_CHECK_MILLISECONDS", 300):
                window.activate_default()
            window.window.update()
            observed["starting"] = (window.status.get(), str(window.editor_button.cget("state")))
            deadline = time.monotonic() + 10
            while (window.is_editor_started is False and window.editor_process is not None
                   and time.monotonic() < deadline):
                window.window.update()
                time.sleep(0.02)
            window.window.update()
            observed["note"] = window.note.get()
            observed["note_visible"] = window.note_label.winfo_ismapped()
            observed["editor_state"] = str(window.editor_button.cget("state"))
            observed["is_editor_started"] = window.is_editor_started
            observed["is_editor_running"] = window.editor_process is not None
        finally:
            if window.editor_process is not None and window.editor_process.poll() is None:
                window.editor_process.kill()
                window.editor_process.wait()
            for timer in window.timers.values():
                try:
                    window.window.after_cancel(timer)
                except tk.TclError:
                    pass
            if window.process is not None and window.process.stdout is not None:
                window.process.stdout.close()
            # Release, never destroy, the shared root as SetupWindow.run does, and finalize this
            # window's Tk variables here on the Tk thread: Tk objects collected later, on another
            # thread or after their interpreter was deleted, crash the following window tests.
            init_window.init_theme.release_root(window.window)
            del window
            gc.collect()
        return observed, editor_log

    def test_run_editor_starts_the_built_editor_and_closes_setup(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        marker = Path(directory.name) / "ran"
        script = ("import os, pathlib, sys, time; "
                  "pathlib.Path(sys.argv[1]).write_text(os.environ.get('LUDUS_INIT_PROGRESS', 'unset')); "
                  "print('+ ludus_editor', flush=True); time.sleep(10)")
        observed, editor_log = self.drive_editor_window(script, str(marker))
        self.assertEqual(observed["editor_button"], (True, init_window.RUN_EDITOR_LABEL))
        self.assertEqual(observed["hint"], init_window.SUCCESS_EDITOR_HINT)
        self.assertEqual(observed["starting"], (init_window.STARTING_EDITOR_STATUS, "disabled"))
        self.assertTrue(observed["is_editor_started"])
        # The editor never sees setup's progress protocol, and its output lands in the editor log.
        self.assertEqual(marker.read_text(encoding="utf-8"), "unset")
        self.assertIn("+ ludus_editor", editor_log.read_text(encoding="utf-8"))
        self.assertFalse(observed["note_visible"])

    def test_run_editor_failure_stays_open_with_the_launcher_fix(self):
        script = ("import sys; "
                  "print('The editor is not built for this preset. Prepare it explicitly, then retry:'); "
                  "print('  ./init.sh --cli --with-editor linux-clang-development'); sys.exit(1)")
        observed, editor_log = self.drive_editor_window(script)
        self.assertFalse(observed["is_editor_started"])
        self.assertFalse(observed["is_editor_running"])
        self.assertTrue(observed["note_visible"])
        self.assertIn("exit code 1", observed["note"])
        self.assertIn("./init.sh --cli --with-editor linux-clang-development", observed["note"])
        self.assertIn(str(editor_log), observed["note"])
        # The button is ready again once the fix is applied.
        self.assertEqual(observed["editor_state"], "normal")

    def test_cancel_stops_the_runner(self):
        code, window, observed = self.run_window("hang", action=lambda window: window.cancel())
        self.assertEqual(code, init_window.CANCELLED_EXIT_CODE)
        self.assertEqual(window.progress.outcome, init_progress.CANCELLED)
        self.assertEqual(observed["retry"], ("Retry", "normal"))


if __name__ == "__main__":
    unittest.main()
