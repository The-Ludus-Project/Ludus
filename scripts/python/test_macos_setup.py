"""Host selection regressions for the compile-only macOS slice."""
import contextlib
import io
import json
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest
from unittest.mock import patch

import engine
import init_ios
import init_progress
import init_ui
import mobile_probe

LLVM_MAJOR = engine.pinned_llvm_major(engine.repo_root())


class IosSetupTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.application = self.root / "Xcode.app"
        self.developer = self.application / "Contents/Developer"
        self.xcodebuild = self.developer / "usr/bin/xcodebuild"
        self.command_line_tools = self.root / "CommandLineTools"
        self.args = init_ui.apply_defaults(engine.make_parser().parse_args(
            ["init", "macos-clang-development", "--cli", "--with-ios"]))

        def enter(mock):
            result = mock.start()
            self.addCleanup(mock.stop)
            return result

        enter(patch.object(init_ios, "XCODE_APPLICATION", self.application))
        enter(patch.dict(os.environ, {"DEVELOPER_DIR": "", "CI": "", "LUDUS_INIT_PROGRESS": "1",
                                      init_progress.GUI_ENVIRONMENT: ""}))
        enter(patch.object(init_ios.sys.stdin, "isatty", return_value=True))
        enter(patch.object(init_ios.os, "geteuid", return_value=501))
        self.run_command = enter(patch.object(engine, "run"))
        enter(patch.object(engine, "capture_command_quiet", side_effect=self.query_tool))
        self.probe_record = {
            "probe": "apple-toolchain",
            "status": mobile_probe.STATUS_PASSED,
            "deploymentTarget": mobile_probe.DEFAULT_IOS_MINIMUM,
            "xcode": {"version": "16.2", "build": "16C5032a"},
            "sdks": [{"sdk": sdk, "version": "18.2"} for sdk in init_ios.IOS_SDKS],
        }
        self.run_probe = enter(patch.object(mobile_probe, "run_probe", return_value=self.probe_record))
        self.selected = self.command_line_tools
        self.first_launch_status = 0

    def query_tool(self, command, **_keywords):
        if command[0] == init_ios.XCODE_SELECT:
            return 0, str(self.selected)
        if command[0] == init_ios.XCODEBUILD:
            return self.first_launch_status, ""
        if command[1] == "--sdk":
            path = self.developer / command[2]
            return (0, str(path)) if path.is_dir() else (1, "")
        path = self.developer / "usr/bin/devicectl"
        return (0, str(path)) if path.is_file() else (1, "")

    def install_xcode(self):
        self.xcodebuild.parent.mkdir(parents=True)
        self.xcodebuild.touch()
        (self.developer / "usr/bin/devicectl").touch()

    def install_sdks(self):
        for sdk in init_ios.IOS_SDKS:
            (self.developer / sdk).mkdir()

    def test_missing_xcode_opens_the_store_and_requests_retry(self):
        with self.assertRaisesRegex(engine.EngineError, "Finish installing Xcode.*Retry"):
            init_ios.prepare_ios(self.args, self.root, engine)
        self.run_command.assert_called_once_with(["/usr/bin/open", init_ios.XCODE_STORE_LINK], cwd=self.root)

    def test_no_system_install_neither_opens_the_store_nor_selects_xcode(self):
        self.args.no_system_install = True
        with self.assertRaisesRegex(engine.EngineError, "Mac App Store"):
            init_ios.prepare_ios(self.args, self.root, engine)
        self.install_xcode()
        with self.assertRaisesRegex(engine.EngineError, "xcode-select --switch"):
            init_ios.prepare_ios(self.args, self.root, engine)
        self.run_command.assert_not_called()

    def test_invalid_developer_override_is_left_for_the_caller_to_fix(self):
        self.install_xcode()
        with patch.dict(os.environ, {"DEVELOPER_DIR": str(self.command_line_tools)}):
            with self.assertRaisesRegex(engine.EngineError, "Correct it or unset it"):
                init_ios.prepare_ios(self.args, self.root, engine)
        self.run_command.assert_not_called()

    def test_retry_selects_xcode_after_first_launch_download_and_probe(self):
        self.install_xcode()
        self.first_launch_status = 1

        def install_component(command, **_keywords):
            if "-downloadPlatform" in command:
                self.install_sdks()

        self.run_command.side_effect = install_component
        selection = init_ios.prepare_ios(self.args, self.root, engine)
        self.run_probe.assert_not_called()
        self.assertEqual(self.run_command.call_count, 2)
        init_ios.verify_ios_toolchain(selection, self.root, engine)
        self.assertEqual([item.args[0] for item in self.run_command.call_args_list], [
            ["/usr/bin/sudo", "/usr/bin/env", f"DEVELOPER_DIR={self.developer}", init_ios.XCODEBUILD, "-runFirstLaunch"],
            [init_ios.XCODEBUILD, "-downloadPlatform", "iOS"],
            ["/usr/bin/sudo", init_ios.XCODE_SELECT, "--switch", self.developer],
        ])
        self.assertEqual(self.run_command.call_args_list[1].kwargs["env"]["DEVELOPER_DIR"], str(self.developer))
        name, host, options = self.run_probe.call_args.args
        self.assertEqual(name, "apple-toolchain")
        self.assertEqual(host.environment["DEVELOPER_DIR"], str(self.developer))
        self.assertEqual(options.clang, str(engine.clang_cxx(self.root)))
        self.assertEqual(options.ios_minimum, mobile_probe.DEFAULT_IOS_MINIMUM)

    def test_failed_first_launch_keeps_command_line_tools_active(self):
        self.install_xcode()
        self.first_launch_status = 1
        self.run_command.side_effect = engine.EngineError("first launch failed")
        with self.assertRaisesRegex(engine.EngineError, "Open Xcode and finish its first-launch setup"):
            init_ios.prepare_ios(self.args, self.root, engine)
        self.assertEqual(self.run_command.call_count, 1)
        self.assertEqual(self.run_command.call_args.args[0][-1], "-runFirstLaunch")

    def test_gui_requests_native_administrator_approval_with_quoted_xcode_path(self):
        developer = self.root / "Xcode beta's.app" / "Contents/Developer"
        self.run_command.return_value = subprocess.CompletedProcess([], 0, stdout="")
        with patch.dict(os.environ, {init_progress.GUI_ENVIRONMENT: "1"}):
            init_ios.verify_ios_toolchain((developer, True), self.root, engine)
        self.run_command.assert_called_once()
        command = self.run_command.call_args.args[0]
        self.assertEqual(command[0], "/usr/bin/osascript")
        self.assertIn("with administrator privileges", command[4])
        self.assertEqual(shlex.split(command[-1]), [init_ios.XCODE_SELECT, "--switch", str(developer)])
        self.assertEqual(self.run_command.call_args.kwargs, {"cwd": self.root, "capture": True})

    def test_cancelled_native_authorization_offers_retry(self):
        def cancel(*_args, **_kwargs):
            cause = subprocess.CalledProcessError(1, [], output="execution error: User canceled. (-128)\n")
            raise engine.EngineError("osascript failed") from cause

        self.run_command.side_effect = cancel
        with patch.dict(os.environ, {init_progress.GUI_ENVIRONMENT: "1"}):
            with self.assertRaisesRegex(engine.EngineError, "Administrator approval was canceled. Choose Retry"):
                init_ios.verify_ios_toolchain((self.developer, True), self.root, engine)
        self.run_command.assert_called_once()

    def test_selected_xcode_is_reused_and_missing_download_is_detected(self):
        self.install_xcode()
        self.selected = self.application
        with self.assertRaisesRegex(engine.EngineError, "missing iphoneos SDK, iphonesimulator SDK"):
            init_ios.prepare_ios(self.args, self.root, engine)
        self.assertEqual(self.run_command.call_count, 1)
        self.assertEqual(self.run_command.call_args.args[0], [init_ios.XCODEBUILD, "-downloadPlatform", "iOS"])
        self.install_sdks()
        self.run_command.reset_mock()
        self.args.no_system_install = True
        selection = init_ios.prepare_ios(self.args, self.root, engine)
        init_ios.verify_ios_toolchain(selection, self.root, engine)
        self.run_command.assert_not_called()
        self.run_probe.assert_called_once()

    def test_failed_probe_saves_diagnostics_and_keeps_command_line_tools_active(self):
        self.install_xcode()
        self.install_sdks()
        self.probe_record["status"] = mobile_probe.STATUS_FAILED
        self.probe_record["steps"] = [{"step": "iphoneos: compile ARC Objective-C++", "ok": False,
                                       "diagnostics": ["error: UIKit header is unavailable"]}]
        selection = init_ios.prepare_ios(self.args, self.root, engine)
        with contextlib.redirect_stdout(io.StringIO()) as output, self.assertRaises(engine.EngineError) as failure:
            init_ios.verify_ios_toolchain(selection, self.root, engine)
        self.assertIn("iphoneos: compile ARC Objective-C++", str(failure.exception))
        self.assertIn("Settings > Components", str(failure.exception))
        self.assertIn("DEVELOPER_DIR", str(failure.exception))
        self.assertIn("UIKit header is unavailable", output.getvalue())
        self.assertEqual(json.loads((self.root / mobile_probe.OUTPUT_DIRECTORY / "apple-toolchain.json").read_text()),
                         self.probe_record)
        self.run_command.assert_not_called()

    def test_native_init_runs_both_mobile_steps_before_starting_conan(self):
        self.install_xcode()
        self.install_sdks()
        self.args.no_system_install = True
        self.args.with_android = True
        self.selected = self.application
        steps = []
        with (
            patch.object(engine, "run_init_preflight"),
            patch.object(engine, "check_current_python"),
            patch.object(engine, "configure_system_tool_shims", side_effect=lambda *_: steps.append("compiler")),
            patch.object(engine, "validate_required_system_tools"),
            patch.object(engine.init_progress, "begin", side_effect=steps.append),
            patch("init_android.install_android", side_effect=lambda *_, **__: steps.append("android")),
            patch.object(engine, "prepare_conan_artifacts", side_effect=lambda *_, **__: steps.append("conan")),
            patch("init_options.save_options"),
            patch("init_denoiser.setup_denoiser"),
            patch.object(engine, "run_remaining_init_steps", return_value=0),
            contextlib.redirect_stdout(io.StringIO()),
        ):
            self.assertEqual(engine.run_init_steps(self.args, self.root, {"minimum": {"python": "3.10"}},
                                                   self.args.preset, False), 0)
        self.assertEqual(steps, ["preflight", "ios", "system", "compiler", "ios_toolchain", "android", "conan"])
        self.run_probe.assert_called_once()
        self.run_command.assert_not_called()

    def test_resolved_mobile_selection_reaches_runner_and_progress_plan(self):
        self.args.with_android = True
        argv = init_ui.selection_to_argv(self.args)
        selection = engine.make_parser().parse_args(["init", *argv])
        self.assertTrue(selection.with_ios)
        self.assertTrue(selection.with_android)
        self.assertEqual([step.key for step in init_progress.plan(selection, environment={})][:6],
                         ["preflight", "ios", "system", "ios_toolchain", "android", "host_tools"])


class MacosSetupTests(unittest.TestCase):
    def test_mac_presets_share_the_prepared_shader_translator(self):
        # Fresh Debug/Release caches must work after Development prepared the tools;
        # trusted promotion workflows do not repeat editor-specific configure flags.
        presets = json.loads((engine.repo_root() / "CMakePresets.json").read_text())["configurePresets"]
        by_name = {preset["name"]: preset for preset in presets}
        expected = "${sourceDir}/out/shader-tools/spirv-cross/bin/spirv-cross"
        self.assertEqual(by_name["macos-clang-base"]["cacheVariables"]["LUDUS_SPIRV_CROSS"], expected)
        for flavor in ("debug", "development", "profile", "release", "asan-ubsan"):
            preset = by_name["macos-clang-" + flavor]
            self.assertEqual(preset["inherits"], "macos-clang-base")
            self.assertNotIn("LUDUS_SPIRV_CROSS", preset["cacheVariables"])

    def test_native_profiles_distinguish_mac_architectures(self):
        for arch in ("arm64", "x86_64"):
            with self.subTest(arch=arch), patch.object(engine.platform, "system", return_value="Darwin"), \
                    patch.object(engine.platform, "machine", return_value=arch):
                self.assertEqual(engine.native_profile_name(), "macos-clang-" + arch)
        with patch.object(engine.platform, "system", return_value="Darwin"), \
                patch.object(engine.platform, "machine", return_value="unsupported"):
            with self.assertRaises(engine.EngineError):
                engine.native_profile_name()
        with patch.object(engine.platform, "system", return_value="Linux"):
            self.assertEqual(engine.native_profile_name(), "linux-clang-x86_64")

    def test_profile_install_is_repeatable_and_tracks_changes(self):
        with tempfile.TemporaryDirectory() as temporary, \
                patch.object(engine.platform, "system", return_value="Darwin"), \
                patch.object(engine.platform, "machine", return_value="arm64"):
            root = Path(temporary)
            source = root / "config/conan/profiles/macos-clang-arm64"
            source.parent.mkdir(parents=True)
            source.write_text("first\n")
            installed = engine.install_conan_profile(root)
            self.assertTrue(installed.read_text().startswith("first\n"))
            self.assertIn("tools.apple:sdk_path=", installed.read_text())
            self.assertIn("tools.build:cxxflags=", installed.read_text())
            source.write_text("updated\n")
            self.assertTrue(engine.install_conan_profile(root).read_text().startswith("updated\n"))

    def test_sdk_selection_tracks_clang_and_rejects_missing_sdk(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            compiler = root / "toolchain/bin/clang++"
            compiler.parent.mkdir(parents=True)
            compiler.touch()
            (root / "toolchain/include/c++/v1").mkdir(parents=True)
            selected = patch.object(engine, "clang_cxx", return_value=compiler)
            selected.start()
            self.addCleanup(selected.stop)
            first = root / "SDK with spaces"
            second = root / "relocated SDK"
            first.mkdir()
            second.mkdir()
            for sdk in (first, second):
                (sdk / "SDKSettings.json").write_text("{}")
            (root / "toolchain/include/c++/v1/__config").write_text("fixture")
            with patch.dict(engine.os.environ, {"SDKROOT": ""}), \
                    patch.object(engine, "capture_command_quiet", return_value=(0, f'"-isysroot" "{first}"')):
                engine.configure_macos_sdk(root, LLVM_MAJOR)
            link = root / "out/host-tools/macos-sdk"
            self.assertEqual(link.resolve(), first.resolve())
            with patch.dict(engine.os.environ, {"SDKROOT": str(second)}), \
                    patch.object(engine, "probe_macos_sdk", return_value=(0, "")):
                engine.configure_macos_sdk(root, LLVM_MAJOR)
                engine.configure_macos_sdk(root, LLVM_MAJOR)
            self.assertEqual(link.resolve(), second.resolve())
            with patch.dict(engine.os.environ, {"SDKROOT": str(root / "missing")}):
                with self.assertRaises(engine.EngineError):
                    engine.configure_macos_sdk(root, LLVM_MAJOR)
            self.assertEqual(link.resolve(), second.resolve())

    def test_incompatible_default_sdk_falls_back_to_validated_sibling(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            compiler = root / "llvm/bin/clang++"
            compiler.parent.mkdir(parents=True)
            compiler.touch()
            (root / "llvm/include/c++/v1").mkdir(parents=True)
            newest = root / "SDKs/MacOSX27.0.sdk"
            older = root / "SDKs/MacOSX26.5.sdk"
            for sdk, version in ((newest, "27.0"), (older, "26.5")):
                sdk.mkdir(parents=True)
                (sdk / "SDKSettings.json").write_text('{"Version": "' + version + '"}')
            with patch.dict(engine.os.environ, {"SDKROOT": ""}), \
                    patch.object(engine, "clang_cxx", return_value=compiler), \
                    patch.object(engine, "capture_command_quiet", return_value=(0, f'"-isysroot" "{newest}"')), \
                    patch.object(engine, "probe_macos_sdk", side_effect=[(1, "NAN missing"), (0, "")]) as probe:
                engine.configure_macos_sdk(root, LLVM_MAJOR)
            self.assertEqual((root / "out/host-tools/macos-sdk").resolve(), older.resolve())
            self.assertEqual([call.args[1] for call in probe.call_args_list], [newest.resolve(), older.resolve()])

    def test_explicit_incompatible_sdk_fails_before_changing_valid_links(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            compiler = root / "llvm/bin/clang++"
            compiler.parent.mkdir(parents=True)
            compiler.touch()
            (root / "llvm/include/c++/v1").mkdir(parents=True)
            old = root / "validated SDK"
            new = root / "incompatible SDK"
            old.mkdir()
            new.mkdir()
            link = root / "out/host-tools/macos-sdk"
            engine.link_or_replace_symlink(link, old)
            with patch.dict(engine.os.environ, {"SDKROOT": str(new)}), \
                    patch.object(engine, "clang_cxx", return_value=compiler), \
                    patch.object(engine, "probe_macos_sdk", return_value=(1, "NAN missing")) as probe:
                with self.assertRaisesRegex(engine.EngineError, "Explicit SDKROOT is incompatible") as failure:
                    engine.configure_macos_sdk(root, LLVM_MAJOR)
            self.assertIn("SDKROOT=/absolute/path", str(failure.exception))
            self.assertIn("before dependency downloads", str(failure.exception))
            self.assertEqual(probe.call_count, 1)
            self.assertEqual(link.resolve(), old.resolve())

    def test_no_compatible_installed_sdk_reports_recovery(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            compiler = root / "llvm/bin/clang++"
            compiler.parent.mkdir(parents=True)
            compiler.touch()
            (root / "llvm/include/c++/v1").mkdir(parents=True)
            sdk = root / "SDKs/MacOSX27.sdk"
            sdk.mkdir(parents=True)
            with patch.dict(engine.os.environ, {"SDKROOT": ""}), \
                    patch.object(engine, "clang_cxx", return_value=compiler), \
                    patch.object(engine, "capture_command_quiet", return_value=(0, f'"-isysroot" "{sdk}"')), \
                    patch.object(engine, "probe_macos_sdk", return_value=(1, "NAN missing")):
                with self.assertRaisesRegex(engine.EngineError, "No installed compatible") as failure:
                    engine.configure_macos_sdk(root, LLVM_MAJOR)
            self.assertIn("Changing only the deployment target", str(failure.exception))
            self.assertFalse((root / "out/host-tools/macos-sdk").exists())

    def test_probe_uses_exact_headers_and_bounded_compile_link(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            sdk = root / "SDK with spaces"
            libcxx = root / "libcxx with spaces"
            sdk.mkdir()
            libcxx.mkdir()
            (sdk / "SDKSettings.json").write_text("{}")
            (libcxx / "__config").write_text("fixture")
            with patch.object(engine, "capture_command_quiet", return_value=(0, "")) as capture:
                engine.probe_macos_sdk(root, sdk, libcxx)
            command = capture.call_args.args[0]
            self.assertIn("-nostdinc++", command)
            self.assertIn(root / "SDK with spaces", command)
            self.assertIn(root / "libcxx with spaces", command)
            self.assertIn("-o", command)
            self.assertEqual(capture.call_args.kwargs["timeout"], 30)
            self.assertIn("LudusSDK_missing_NAN", capture.call_args.kwargs["input_text"])

    def test_probe_requires_cfloat_limits_after_cmath(self):
        # libc++ 22 with the macOS 27 SDK leaves <cfloat> empty after <cmath>
        # (llvm/llvm-project#175849); the probe must reject that pairing.
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "SDKSettings.json").write_text("{}")
            (root / "__config").write_text("fixture")
            with patch.object(engine, "capture_command_quiet", return_value=(0, "")) as capture:
                engine.probe_macos_sdk(root, root, root)
            source = capture.call_args.kwargs["input_text"]
            self.assertLess(source.index("#include <cmath>"), source.index("#include <cfloat>"))
            self.assertIn("#ifndef DBL_MAX_10_EXP\n#error LudusSDK_missing_DBL_MAX_10_EXP", source)

    def test_probe_links_pointer_hashing_against_the_system_libcxx(self):
        # Official LLVM headers without availability annotations reference
        # std::__1::__hash_memory, which a macOS 15 SDK's libc++ lacks.
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "SDKSettings.json").write_text("{}")
            (root / "__config").write_text("fixture")
            with patch.object(engine, "capture_command_quiet", return_value=(0, "")) as capture:
                engine.probe_macos_sdk(root, root, root)
            source = capture.call_args.kwargs["input_text"]
            self.assertIn("#include <unordered_map>", source)
            self.assertIn("std::unordered_map<const void*, int>", source)

    def write_libcxx(self, root: Path, annotations: str) -> Path:
        headers = root / "llvm/include/c++/v1"
        (headers / "__functional").mkdir(parents=True)
        (headers / "__config").write_text("#include <__config_site>\n")
        (headers / "vector").write_text("// vector\n")
        (headers / "__config_site").write_text(
            "#define _LIBCPP_ABI_VERSION 1\n"
            f"#define _LIBCPP_HAS_VENDOR_AVAILABILITY_ANNOTATIONS {annotations}\n")
        return headers

    def test_annotated_libcxx_headers_are_used_unchanged(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            headers = self.write_libcxx(root, "1")
            self.assertEqual(engine.macos_libcxx_headers(root, headers), headers)
            self.assertFalse((root / "out/host-tools/libcxx-availability").exists())
            (headers / "__config_site").unlink()
            self.assertEqual(engine.macos_libcxx_headers(root, headers), headers)

    def test_unannotated_libcxx_headers_get_an_annotated_overlay(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            headers = self.write_libcxx(root, "0")
            overlay = engine.macos_libcxx_headers(root, headers)
            self.assertEqual(overlay, root / "out/host-tools/libcxx-availability")
            site = (overlay / "__config_site").read_text()
            self.assertIn("#define _LIBCPP_HAS_VENDOR_AVAILABILITY_ANNOTATIONS 1", site)
            self.assertNotIn("_LIBCPP_HAS_VENDOR_AVAILABILITY_ANNOTATIONS 0", site)
            self.assertIn("#define _LIBCPP_ABI_VERSION 1", site)
            self.assertFalse((overlay / "__config_site").is_symlink())
            for name in ("__config", "vector", "__functional"):
                self.assertEqual((overlay / name).resolve(), (headers / name).resolve())
            self.assertIn("ANNOTATIONS 0", (headers / "__config_site").read_text())

            # Unchanged inputs reuse the overlay; a new LLVM rebuilds it.
            before = (overlay / "__config_site").stat().st_mtime_ns
            self.assertEqual(engine.macos_libcxx_headers(root, headers), overlay)
            self.assertEqual((overlay / "__config_site").stat().st_mtime_ns, before)
            (headers / "new_header").write_text("// new\n")
            (headers / "__config_site").write_text(
                "#define _LIBCPP_ABI_VERSION 2\n#define _LIBCPP_HAS_VENDOR_AVAILABILITY_ANNOTATIONS 0\n")
            engine.macos_libcxx_headers(root, headers)
            self.assertIn("_LIBCPP_ABI_VERSION 2", (overlay / "__config_site").read_text())
            self.assertTrue((overlay / "new_header").is_symlink())
            self.assertFalse((root / "out/host-tools/libcxx-availability.tmp").exists())

    def test_overlay_never_replaces_a_directory_it_did_not_create(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            headers = self.write_libcxx(root, "0")
            foreign = root / "out/host-tools/libcxx-availability"
            foreign.mkdir(parents=True)
            (foreign / "keep").write_text("user file")
            with self.assertRaisesRegex(engine.EngineError, "not created by init.sh"):
                engine.macos_libcxx_headers(root, headers)
            self.assertEqual((foreign / "keep").read_text(), "user file")

    def test_configure_links_the_annotated_overlay_for_unannotated_headers(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            headers = self.write_libcxx(root, "0")
            compiler = root / "llvm/bin/clang++"
            compiler.parent.mkdir(parents=True)
            compiler.touch()
            sdk = root / "SDK"
            sdk.mkdir()
            (sdk / "SDKSettings.json").write_text("{}")
            with patch.dict(engine.os.environ, {"SDKROOT": str(sdk)}), \
                    patch.object(engine, "clang_cxx", return_value=compiler), \
                    patch.object(engine, "probe_macos_sdk", return_value=(0, "")) as probe:
                engine.configure_macos_sdk(root, LLVM_MAJOR)
            overlay = root / "out/host-tools/libcxx-availability"
            self.assertEqual(probe.call_args.args[2], overlay)
            self.assertEqual((root / "out/host-tools/libcxx-include").resolve(), overlay.resolve())
            self.assertNotEqual(overlay.resolve(), headers.resolve())

    def test_sdk_recovery_names_the_pinned_llvm(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            compiler = root / "llvm/bin/clang++"
            compiler.parent.mkdir(parents=True)
            compiler.touch()
            with patch.dict(engine.os.environ, {"SDKROOT": str(root)}), \
                    patch.object(engine, "clang_cxx", return_value=compiler):
                with self.assertRaisesRegex(engine.EngineError, "Restore llvm@23 "):
                    engine.configure_macos_sdk(root, 23)

    def test_homebrew_setup_installs_llvm_and_lld_for_the_pinned_major(self):
        self.assertEqual(engine.homebrew_llvm_formulae(23), (("llvm@23", "clang"), ("lld@23", "ld.lld")))

    def test_missing_tool_help_on_macos_refreshes_homebrew_before_installing(self):
        # Stale formula metadata installed LLVM 23.1.0 on a CI runner, below the 23.1.3 minimum.
        output = io.StringIO()
        with patch.object(engine.platform, "system", return_value="Darwin"), contextlib.redirect_stdout(output):
            engine.print_missing_tool_help("Clang", "Homebrew clang version 23.1.0", "/opt/homebrew/opt/llvm/bin/clang++",
                                           "23.1.3", 23)
        self.assertIn("brew update && brew install llvm@23 lld@23 && brew upgrade llvm@23 lld@23", output.getvalue())
        self.assertNotIn("apt-get", output.getvalue())

    def test_homebrew_alias_drift_to_another_major_is_rejected(self):
        # llvm@<major> aliases the unversioned formula until Homebrew versions
        # it, so `brew upgrade` can move it to the next major.
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            tool = root / "opt/llvm/bin/clang"
            tool.parent.mkdir(parents=True)
            tool.touch()
            with patch.object(engine, "executable_version", return_value="Homebrew clang version 24.1.0"):
                with self.assertRaisesRegex(engine.EngineError, "llvm@23 resolves to .* LLVM 24.1.0"):
                    engine.check_homebrew_llvm_major(root, "llvm@23", tool, 23)
            with patch.object(engine, "executable_version", return_value="Homebrew clang version 23.1.3"):
                engine.check_homebrew_llvm_major(root, "llvm@23", tool, 23)
            engine.check_homebrew_llvm_major(root, "lld@23", root / "missing/ld.lld", 23)

    def test_bootstrap_identity_changes_when_sdk_moves_at_same_link(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            first = root / "first SDK"
            second = root / "second SDK"
            for sdk in (first, second):
                sdk.mkdir()
                (sdk / "SDKSettings.json").write_text("{}")
            link = root / "out/host-tools/macos-sdk"
            engine.link_or_replace_symlink(link, first)
            with patch.object(engine.platform, "system", return_value="Darwin"):
                before = engine.bootstrap_fingerprint(root)
                engine.link_or_replace_symlink(link, second)
                after = engine.bootstrap_fingerprint(root)
            self.assertNotEqual(before, after)

    def test_cache_repair_tracks_sdk_changes_and_accepts_equivalent_paths(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            preset = "macos-clang-development"
            cache = engine.build_dir_for_preset(root, preset) / "CMakeCache.txt"
            cache.parent.mkdir(parents=True)
            cache.write_text("\n".join(
                f"{key}:FILEPATH={path.resolve()}" for key, path in (
                    ("CMAKE_CXX_COMPILER", engine.clang_cxx(root)),
                    ("CMAKE_MAKE_PROGRAM", engine.ninja(root)),
                    ("CMAKE_TOOLCHAIN_FILE", root / "out/conan" / preset / "conan_toolchain.cmake"))))
            stamp = cache.parent / ".ludus-macos-toolchain.json"
            stamp.write_text(json.dumps(engine.macos_toolchain_identity(root)))
            self.assertEqual(engine.cmake_cache_repair_reasons(root, preset), [])
            first = root / "first SDK"
            first.mkdir()
            engine.link_or_replace_symlink(root / "out/host-tools/macos-sdk", first)
            self.assertIn("macOS SDK/compiler/libc++ inputs changed or have not been recorded",
                          engine.cmake_cache_repair_reasons(root, preset))

    def test_all_mac_profiles_have_build_types_and_host_defaults(self):
        for flavor in ("debug", "development", "profile", "release", "asan-ubsan"):
            self.assertIn("macos-clang-" + flavor, engine.PRESET_BUILD_TYPES)
        args = init_ui.apply_defaults(engine.make_parser().parse_args(["init", "--cli"]))
        self.assertEqual(args.preset, engine.DEFAULT_PRESET)
        self.assertTrue(all(name.startswith(engine.NATIVE_PRESET_PREFIX) for name in engine.HOST_PRESETS))
