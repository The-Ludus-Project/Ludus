"""Exercise locked dependency preparation and bounded analysis failure handling."""
from __future__ import annotations

import contextlib
import hashlib
import io
import json
import os
from pathlib import Path
import re
import runpy
import shutil
import subprocess
import sys
import tempfile
import threading
import unittest
from unittest.mock import patch

import ci_checks
import ctest_shard
import engine
import web_build


def load_macos_native_plan() -> list:
    """The macOS native batch job's checks (scripts/ci/macos_native.py), in run order."""
    return ci_checks.load_plan(Path(__file__).resolve().parents[2] / "scripts/ci/macos_native.py")


def load_linux_vulkan_plan() -> list:
    """The Linux Vulkan pixel batch job's checks (scripts/ci/linux_vulkan.py), in run order."""
    return ci_checks.load_plan(Path(__file__).resolve().parents[2] / "scripts/ci/linux_vulkan.py")


def load_linux_development_plan() -> list:
    """The Development and SDK batch job's checks (scripts/ci/linux_development.py), in run order."""
    return ci_checks.load_plan(Path(__file__).resolve().parents[2] / "scripts/ci/linux_development.py")


LLVM_MAJOR = engine.pinned_llvm_major(engine.repo_root())
CLANG_TIDY = engine.pinned_llvm_tool(engine.repo_root(), "clang-tidy")


class WindowsClosureTests(unittest.TestCase):
    """The Windows configure adds a fixed module list; every Ludus:: link in it must resolve."""
    ROOT = Path(__file__).resolve().parents[2]

    def windows_modules(self) -> list[str]:
        top = (self.ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
        branch = re.search(r'if\(CMAKE_SYSTEM_NAME STREQUAL "Windows"\)(.*?)\nendif\(\)', top, re.S)
        self.assertIsNotNone(branch, "Windows configure branch not found")
        modules = re.search(r"foreach\(module IN ITEMS ([^)]*)\)", branch.group(1))
        self.assertIsNotNone(modules, "Windows module list not found")
        # FoundationBase is added before the platform branch; the Direct3D 12
        # closure adds Input, Platform and the RHI after the Foundation list.
        foundation = [f"modules/foundation/{name}" for name in ["base", *modules.group(1).split()]]
        return [*foundation, *re.findall(r"add_subdirectory\((modules/[\w/]+)\)", branch.group(1))]

    def test_windows_module_list_is_closed_over_its_links(self):
        defined = set()
        referenced = {}
        for module in self.windows_modules():
            text = (self.ROOT / module / "CMakeLists.txt").read_text(encoding="utf-8")
            defined.update(re.findall(r"add_library\((Ludus::\w+) ALIAS", text))
            referenced[module] = set(re.findall(r"Ludus::\w+", text))
        for module, targets in referenced.items():
            self.assertEqual(targets - defined, set(),
                             f"{module} links targets the Windows configure does not add")

    def test_windows_sdk_installs_every_file_its_config_always_includes(self):
        config = (self.ROOT / "cmake/LudusConfig.cmake.in").read_text(encoding="utf-8")
        installer = (self.ROOT / "cmake/EngineWindowsSdk.cmake").read_text(encoding="utf-8")
        # Includes outside any condition, or only under the one that every Windows SDK meets.
        always, conditions = [], []
        for line in config.splitlines():
            statement = line.strip()
            if re.match(r"(function|macro|foreach|if)\(", statement):
                conditions.append(statement)
            elif re.match(r"end(function|macro|foreach|if)\(", statement):
                conditions.pop()
            included = re.match(r'include\("\$\{CMAKE_CURRENT_LIST_DIR\}/([\w.]+)"\)', statement)
            if included and set(conditions) <= {'if("@CMAKE_SYSTEM_NAME@" STREQUAL "Windows")'}:
                always.append(included[1])
        self.assertEqual(conditions, [])
        self.assertIn("LudusWindowsSdk.cmake", always)
        self.assertIn("install(EXPORT LudusTargets", installer)
        missing = [name for name in always if name != "LudusTargets.cmake" and f'/{name}"' not in installer]
        self.assertEqual(missing, [], "ludus_install_windows_sdk does not install these files")

    def test_windows_closure_includes_the_direct3d12_backends(self):
        modules = self.windows_modules()
        for module in ("modules/input", "modules/platform", "modules/graphics/rhi"):
            self.assertIn(module, modules)
        # Dependencies are configured first: Platform links Input, and the RHI links Platform.
        self.assertLess(modules.index("modules/input"), modules.index("modules/platform"))
        self.assertLess(modules.index("modules/platform"), modules.index("modules/graphics/rhi"))


class RenderGraphVulkanEvidenceTests(unittest.TestCase):
    """The Vulkan pixel job runs ludus_renderer_render_tests '[render-graph]' on llvmpipe and rejects skips."""
    ROOT = Path(__file__).resolve().parents[2]
    GATE = "ludus_renderer_render_tests '[render-graph]'"
    REJECTS_SKIPS = "if grep -Fq 'skipped' "

    def render_test_sources(self) -> list[Path]:
        text = (self.ROOT / "modules/graphics/renderer/CMakeLists.txt").read_text(encoding="utf-8")
        lists = re.findall(r"(?:add_executable|target_sources)\(ludus_renderer_render_tests\b([^)]*)\)", text)
        sources = sorted({name for listed in lists for name in re.findall(r"tests/[\w/]+\.cpp", listed)})
        self.assertIn("tests/hybrid_reflection_tests.cpp", sources)
        return [self.ROOT / "modules/graphics/renderer" / name for name in sources]

    def test_render_graph_evidence_has_no_native_ray_query_cases(self):
        # llvmpipe has no ray queries, so such a case skips and fails the gate (batch 44231568980).
        gates = [check.run for check in load_linux_vulkan_plan() if self.GATE in check.run]
        self.assertEqual(len(gates), 1)
        self.assertIn(self.REJECTS_SKIPS, gates[0])
        case = re.compile(r'TEST_CASE\(((?:\s*"(?:[^"\\]|\\.)*")+)\s*,\s*"([^"]*)"', re.S)
        offending = []
        for path in self.render_test_sources():
            for name, tags in case.findall(path.read_text(encoding="utf-8")):
                if "[render-graph]" in tags and "[native-ray-queries]" in tags:
                    offending.append(f"{path.name}: {name.strip()}")
        self.assertEqual(offending, [], "drop [render-graph] from native-query cases; ludus_renderer_pixels runs them")

    def test_unfiltered_skip_gated_suites_have_no_environment_gated_cases(self):
        # The light-transformer recipe benchmark skipped without LUDUS_RENDERER_BENCHMARK, which the
        # skip-rejecting Vulkan validation of its whole suite failed (#2333's evidence run 45918880026).
        executables = sorted({name for check in load_linux_vulkan_plan() if self.REJECTS_SKIPS in check.run
                              for name in re.findall(r"out/build/linux-clang-development/[\w/]+/(ludus_\w+) 2>&1",
                                                     check.run)})
        self.assertIn("ludus_light_transformer_render_tests", executables)
        listing = re.compile(r"(?:add_executable|target_sources)\((ludus_\w+)\b([^)]*)\)")
        sources = {}
        for lists in sorted((self.ROOT / "modules").rglob("CMakeLists.txt")):
            for target, listed in listing.findall(lists.read_text(encoding="utf-8")):
                if target in executables:
                    sources.setdefault(target, set()).update(
                        lists.parent / name for name in re.findall(r"tests/[\w/]+\.cpp", listed))
        self.assertEqual(sorted(sources), executables)
        case = re.compile(r'TEST_CASE\(((?:\s*"(?:[^"\\]|\\.)*")+)\s*,\s*"([^"]*)"', re.S)
        offending = []
        for target in executables:
            for path in sorted(sources[target]):
                text = path.read_text(encoding="utf-8")
                matches = list(case.finditer(text))
                for index, match in enumerate(matches):
                    end = matches[index + 1].start() if index + 1 < len(matches) else len(text)
                    body = text[match.end():end]
                    # A skip whose own condition reads the environment; device-capability skips stay.
                    conditions = re.findall(r"\bif\s*\(([^{;]*)\)\s*\{\s*SKIP\(", body)
                    is_environment_gated = any(re.search(r"\bgetenv\b|IsRecipeBenchmark\(", condition)
                                               for condition in conditions)
                    if is_environment_gated and "[." not in match.group(2):
                        offending.append(f"{target}: {path.name}: {match.group(1).strip()}")
        self.assertEqual(offending, [], "hide opt-in cases with a [.benchmark] tag; these suites run unfiltered")


class GeneratedSourceCheckTests(unittest.TestCase):
    """Freshness checks of checked-in generated sources run on pull requests, not only in batches."""
    ROOT = Path(__file__).resolve().parents[2]
    LABEL = "generated-source"
    STEP = "--label-regex '^generated-source$'"

    # The check runs on every pull request's Editor job after its build; keep it to quick
    # comparisons with already built tools, never a build, a fixture or a long run.
    MAXIMUM_TIMEOUT_SECONDS = 120

    def cmake_tests(self) -> dict[str, tuple[str, str]]:
        """Each CMake test, keyed by file and name, with its command and properties."""
        tests = {}
        for path in sorted(self.ROOT.glob("**/CMakeLists.txt")):
            relative = path.relative_to(self.ROOT).as_posix()
            if relative.startswith(("out/", "third_party/", "build/")):
                continue
            text = path.read_text(encoding="utf-8")
            properties = {}
            for names, listed in re.findall(r"set_tests_properties\(([^)]*?)\bPROPERTIES\b([^)]*)\)", text, re.S):
                for name in names.split():
                    properties[name] = properties.get(name, "") + listed
            for name, command in re.findall(r"add_test\(NAME\s+(\S+)\s+COMMAND\b(.*?)\)\s*\n", text, re.S):
                tests[f"{relative}: {name}"] = (command, properties.get(name, ""))
        return tests

    def labels(self, properties: str) -> set[str]:
        listed = re.search(r'\bLABELS\s+"([^"]*)"', properties)
        return set(listed.group(1).split(";")) if listed else set()

    def test_generator_freshness_tests_carry_the_label(self):
        freshness = {name: properties for name, (command, properties) in self.cmake_tests().items()
                     if "--check" in command and re.search(r"generate_\w+\.py|shared_shader_generator", command)}
        self.assertIn("tools/luslc/CMakeLists.txt: ludus_shared_shader_modules", freshness)
        unlabelled = [name for name, properties in freshness.items() if self.LABEL not in self.labels(properties)]
        self.assertEqual(unlabelled, [], f"label generator --check tests {self.LABEL} so pull requests run them")

    def test_labelled_tests_stay_cheap(self):
        for name, (_, properties) in self.cmake_tests().items():
            if self.LABEL not in self.labels(properties):
                continue
            with self.subTest(name):
                timeout = re.search(r"\bTIMEOUT\s+(\d+)\b", properties)
                self.assertIsNotNone(timeout, "declare a TIMEOUT for a pull-request generated-source check")
                self.assertLessEqual(int(timeout.group(1)), self.MAXIMUM_TIMEOUT_SECONDS)
                self.assertNotIn("FIXTURES_REQUIRED", properties, "a fixture would run its setup tests on every PR")

    def test_pull_request_editor_build_runs_the_label(self):
        # The SDK .luslh check ran only in batches, so stale headers reached develop (batch 44323710051).
        workflow = (self.ROOT / ".github/workflows/ci.yml").read_text(encoding="utf-8")
        editor = workflow.split("\n  editor:\n", 1)[1].split("\n  assertion-policy:\n", 1)[0]
        steps = editor.split("\n      - ")
        matching = [step for step in steps if self.STEP in step]
        self.assertEqual(len(matching), 1, "the Editor job checks generated sources once")
        self.assertNotIn("\n        if:", matching[0], "integration pull requests must run the check too")
        self.assertIn("--no-tests=error", matching[0])
        build = next(index for index, step in enumerate(steps) if "cmake --build --preset linux-clang-development" in step)
        self.assertGreater(steps.index(matching[0]), build, "the check needs the built generator tools")


class ToolchainPinTests(unittest.TestCase):
    """Copies of the LLVM pin that cannot read config/tool_versions.json must agree with it."""
    ROOT = Path(__file__).resolve().parents[2]

    def test_llvm_tool_minimums_share_the_pinned_major(self):
        minimum = engine.load_tool_versions(self.ROOT)["minimum"]
        for tool in ("clang", "lld", "clang-format", "clang-tidy"):
            self.assertEqual(engine.version_tuple(minimum[tool])[0], LLVM_MAJOR, tool)

    def test_redistributable_tooling_mirrors_the_pin(self):
        from ludus_tools import toolchain

        self.assertEqual(toolchain.PINNED_LLVM_MAJOR, LLVM_MAJOR)

    def test_conan_profiles_and_example_presets_use_the_pinned_compiler(self):
        for profile in sorted((self.ROOT / "config/conan/profiles").glob("*-clang-*")):
            with self.subTest(profile=profile.name):
                self.assertIn(f"\ncompiler.version={LLVM_MAJOR}\n", profile.read_text())
        compilers = set()
        for presets in sorted((self.ROOT / "examples").glob("*/CMakePresets.json")):
            for preset in json.loads(presets.read_text()).get("configurePresets", []):
                compiler = preset.get("cacheVariables", {}).get("CMAKE_CXX_COMPILER", "")
                if compiler.startswith("clang++-"):
                    compilers.add(compiler)
        self.assertEqual(compilers, {f"clang++-{LLVM_MAJOR}"})

    def test_generated_project_files_and_setup_follow_a_changed_pin(self):
        from ludus_tools import project_setup, release_setup, templates, toolchain, workflow_steps
        from ludus_tools.errors import ToolingError

        with patch.object(toolchain, "PINNED_LLVM_MAJOR", 23), patch.object(workflow_steps, "PINNED_LLVM_MAJOR", 23):
            linux = release_setup.workflow_text("linux-release", "game:linux", "linux-x64")
            macos = release_setup.workflow_text("macos-release", "game:mac", "macos-arm64")
            rendered = templates.render_files(templates.get_template("minimal"),
                                              templates.ProjectInputs("Game", "game", "1", []))
        self.assertIn("clang-23 lld-23", linux)
        self.assertIn("Suites: llvm-toolchain-noble-23\\n", linux)
        self.assertIn(f'[[ "$fingerprint" == {toolchain.LLVM_APT_KEY_FINGERPRINT} ]]', linux)
        self.assertNotIn("apt.llvm.org", macos)
        self.assertNotIn("LLVM_APT_KEY_TOKEN", linux)
        self.assertIn("brew install python@3.12 llvm@23\n", macos)
        self.assertIn('"$(brew --prefix llvm@23)"', macos)
        presets = next(item.content for item in rendered if item.relpath == "CMakePresets.json")
        self.assertIn('"CMAKE_CXX_COMPILER": "clang++-23"', presets)
        self.assertNotIn("LLVM_MAJOR_TOKEN", linux + macos)
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "config").mkdir()
            (root / "config/tool_versions.json").write_text(json.dumps(
                {"managed": {"cmake": "3.29.6", "ninja": "1.11.1.3"}, "minimum": {"clang": "23.0.0"}}))
            configured = {"cmake": Path("cmake"), "ninja": Path("ninja"), "compiler": Path("clang++")}

            def runner(compiler_version):
                replies = {"cmake": "cmake version 3.29.6", "ninja": "1.11.1",
                           "clang++": f"clang version {compiler_version}"}
                return lambda command, **_: replies[command[0]]

            project_setup.verify_tool_versions(configured, root, runner("23.1.4"), {})
            with self.assertRaisesRegex(ToolingError, "pinned version 23"):
                project_setup.verify_tool_versions(configured, root, runner("18.1.8"), {})

    def test_ci_and_devcontainer_install_the_pinned_llvm_from_its_apt_source(self):
        import re

        files = [*sorted((self.ROOT / ".github").rglob("*.yml")), self.ROOT / ".devcontainer/Dockerfile",
                 self.ROOT / ".github/actions/native-setup/install-packages.sh"]
        tools = r"(?:clang|clang\+\+|clang-format|clang-tidy|clang-tools|lld|llvm|libclang-rt)"
        versioned = re.compile(rf"\b{tools}[-@](\d+)\b")
        apt_package = re.compile(rf"(?<![/\w-]){tools}-\d+\b")
        for path in files:
            text = path.read_text()
            with self.subTest(path=path.relative_to(self.ROOT)):
                self.assertLessEqual({int(major) for major in versioned.findall(text)}, {LLVM_MAJOR})
                # Ubuntu 24.04 does not package the pinned LLVM.
                if "apt-get" in text and apt_package.search(text):
                    self.assertIn("llvm_apt_source.py", text)

    def test_windows_lanes_install_the_same_pinned_llvm(self):
        import re

        pins = set()
        for name in ("threading-platforms.yml", "windows-direct3d12.yml"):
            with self.subTest(workflow=name):
                workflow = (self.ROOT / ".github/workflows" / name).read_text()
                version = re.search(r"LLVM_WINDOWS_VERSION: (\d+)\.(\d+)\.(\d+)\n", workflow)
                digest = re.search(r"LLVM_WINDOWS_SHA256: ([0-9a-f]{64})\n", workflow)
                self.assertIsNotNone(version)
                self.assertIsNotNone(digest)
                self.assertEqual(int(version.group(1)), LLVM_MAJOR)
                self.assertIn("Get-FileHash -Algorithm SHA256", workflow)
                pins.add((version.group(0), digest.group(1)))
        self.assertEqual(len(pins), 1, "Windows lanes must share one LLVM installer pin")

    def test_committed_llvm_apt_key_matches_the_published_fingerprint(self):
        import llvm_apt_source

        from ludus_tools import toolchain

        key = (self.ROOT / llvm_apt_source.KEY_SOURCE).read_text(encoding="ascii")
        self.assertEqual(llvm_apt_source.openpgp_fingerprint(key), llvm_apt_source.KEY_FINGERPRINT)
        self.assertEqual(toolchain.LLVM_APT_KEY_FINGERPRINT, llvm_apt_source.KEY_FINGERPRINT)
        tampered = key.replace(key.splitlines()[3], key.splitlines()[4], 1)
        self.assertNotEqual(llvm_apt_source.openpgp_fingerprint(tampered), llvm_apt_source.KEY_FINGERPRINT)

    def test_llvm_apt_source_registers_only_the_pinned_suite_with_the_committed_key(self):
        import llvm_apt_source

        staged = {}

        def record(command, **_):
            if command[-1] == str(llvm_apt_source.SOURCE_LIST):
                staged["source"] = Path(command[-2]).read_text()
            return subprocess.CompletedProcess(command, 0)

        with patch.object(llvm_apt_source.subprocess, "run", side_effect=record) as run, \
                contextlib.redirect_stdout(io.StringIO()):
            llvm_apt_source.register(self.ROOT, "noble", LLVM_MAJOR, ["sudo"])
        commands = [call.args[0] for call in run.call_args_list]
        self.assertTrue(all(command[0] == "sudo" for command in commands))
        self.assertIn(["sudo", "install", "-m", "0644", str(self.ROOT / llvm_apt_source.KEY_SOURCE),
                       str(llvm_apt_source.KEYRING)], commands)
        self.assertIn(f"Suites: llvm-toolchain-noble-{LLVM_MAJOR}\n", staged["source"])
        self.assertIn(f"Signed-By: {llvm_apt_source.KEYRING}\n", staged["source"])
        with self.assertRaisesRegex(llvm_apt_source.SourceError, "codename"):
            llvm_apt_source.register(self.ROOT, "", LLVM_MAJOR, [])

    def test_ubuntu_setup_adds_the_llvm_source_only_when_the_archive_lacks_llvm(self):
        import llvm_apt_source

        clang = engine.AptPackageGroup("Clang", (f"clang-{LLVM_MAJOR}",))
        git = engine.AptPackageGroup("Git", ("git",))
        for missing, registered in (([clang], True), ([git], False)):
            with self.subTest(missing=missing[0].purpose), \
                    patch.object(engine, "configure_system_tool_shims"), \
                    patch.object(engine, "system_prerequisites_need_install", return_value=True), \
                    patch.object(engine, "host_supports_apt_install", return_value=True), \
                    patch.object(engine, "host_is_ubuntu", return_value=True), \
                    patch.object(engine, "sudo_command_prefix", return_value=["sudo"]), \
                    patch.object(engine, "required_ubuntu_package_groups", return_value=missing), \
                    patch.object(engine, "enable_ubuntu_universe"), \
                    patch.object(engine, "run"), \
                    patch.object(engine, "print_missing_apt_packages"), \
                    patch.object(engine, "resolve_apt_package_groups", return_value=([], missing)), \
                    patch.object(llvm_apt_source, "os_release_codename", return_value="noble"), \
                    patch.object(llvm_apt_source, "register") as register, \
                    contextlib.redirect_stdout(io.StringIO()):
                with self.assertRaises(engine.EngineError):
                    engine.install_ubuntu_system_prerequisites(self.ROOT, engine.load_tool_versions(self.ROOT))
                self.assertEqual(register.called, registered)
                if registered:
                    register.assert_called_once_with(self.ROOT, "noble", LLVM_MAJOR, ["sudo"])

    def test_ubuntu_sources_mirror_file_form_counts_as_ubuntu(self):
        source = """Types: deb
URIs: mirror+file:/etc/apt/apt-mirrors.txt
Suites: noble noble-updates noble-backports
Components: main universe restricted multiverse
Signed-By: /usr/share/keyrings/ubuntu-archive-keyring.gpg
"""
        self.assertTrue(engine.ubuntu_stanza_has_component(source, "universe"))
        with tempfile.TemporaryDirectory() as temporary:
            source_path = Path(temporary) / "ubuntu.sources"
            source_path.write_text(source, encoding="utf-8")
            with patch.object(engine, "ubuntu_sources_file", return_value=source_path):
                self.assertTrue(engine.ubuntu_apt_component_enabled("universe"))

    def test_missing_clang_pin_is_an_explicit_error(self):
        with self.assertRaisesRegex(engine.EngineError, "minimum.clang"):
            engine.llvm_major_version({"minimum": {"clang": ""}})


class ToolchainBootstrapTests(unittest.TestCase):
    def test_macos_consumers_keep_the_configured_homebrew_compiler(self):
        import re

        root = Path(__file__).resolve().parents[2]
        workflow = (root / ".github/workflows/ci.yml").read_text()
        jobs = re.split(r"(?m)^  [a-z][a-z0-9_-]*:\n", workflow)[1:]
        # The macOS native job runs its commands from its check plan.
        jobs.append("runs-on: macos-15\n" + (root / "scripts/ci/macos_native.py").read_text())
        checked = 0
        for job in jobs:
            if re.search(r"runs-on: macos-", job) and "-DCMAKE_CXX_COMPILER=" in job:
                self.assertNotIn("/usr/bin/clang++-", job)
                self.assertIn('-DCMAKE_CXX_COMPILER="$PWD/out/host-tools/bin/clang++"', job)
                checked += 1
        self.assertGreater(checked, 0)

    def test_trusted_workflow_installers_follow_the_checked_out_source_pin(self):
        root = Path(__file__).resolve().parents[2]
        installers = (
            ("ci.yml", "Install pinned formatter and GUI test dependencies", ("clang-format", "clang-tidy")),
            ("webgpu-probe.yml", "Prepare host tools and pinned SDK", ("clang", "clang-format", "clang-tidy")),
            ("wiki.yml", "Install native tools for precompiled web samples", ("clang", "lld")),
            ("project-sdk.yml", "Install native package inspection tools", ("clang",)),
        )
        for workflow, step_name, packages in installers:
            chunks = (root / ".github/workflows" / workflow).read_text().split(f"      - name: {step_name}\n")[1:]
            self.assertTrue(chunks, step_name)
            for index, chunk in enumerate(chunks):
                body = []
                for line in chunk.split("        run: |\n", 1)[1].splitlines():
                    if line.strip() and not line.startswith("          "):
                        break
                    body.append(line[10:])
                # The browser step continues with SDK downloads after host tools.
                script = "\n".join(body).split("python3 - <<", 1)[0]
                for major in (18, 23):
                    with self.subTest(workflow=workflow, step=index, major=major), \
                            tempfile.TemporaryDirectory() as temporary:
                        checkout = Path(temporary)
                        (checkout / "config").mkdir()
                        (checkout / "config/tool_versions.json").write_text(json.dumps(
                            {"minimum": {"clang": f"{major}.1.3"}}))
                        installer = checkout / ".github/actions/apt-install/apt-install.sh"
                        installer.parent.mkdir(parents=True)
                        shutil.copy2(root / ".github/actions/apt-install/apt-install.sh", installer)
                        shutil.copy2(root / ".github/actions/apt-install/use-required-sources.sh",
                                     installer.parent / "use-required-sources.sh")
                        (checkout / "sources.list.d").mkdir()
                        binaries = checkout / "bin"
                        binaries.mkdir()
                        (binaries / "python3").symlink_to(sys.executable)
                        sudo = binaries / "sudo"
                        sudo.write_text('#!/bin/sh\nprintf "%s\\n" "$*" >> "$APT_LOG"\n')
                        sudo.chmod(0o755)
                        if major == 23:
                            helper = checkout / "scripts/python/llvm_apt_source.py"
                            helper.parent.mkdir(parents=True)
                            helper.write_text('import os\nfrom pathlib import Path\n'
                                              'with Path(os.environ["APT_LOG"]).open("a") as stream:\n'
                                              '    stream.write("register-source\\n")\n')
                        log = checkout / "apt.log"
                        github_environment = checkout / "github.env"
                        environment = {**os.environ, "PATH": str(binaries) + os.pathsep + os.defpath,
                                       "APT_LOG": str(log), "GITHUB_ENV": str(github_environment),
                                       "LUDUS_APT_SOURCE_PARTS": str(checkout / "sources.list.d")}
                        subprocess.run(["/bin/bash", "-e", "-c", script], cwd=checkout, env=environment,
                                       check=True, capture_output=True, text=True)
                        commands = log.read_text().splitlines()
                        # The bounded installer downloads first, then installs the cached archives.
                        installed = next(line.split() for line in commands
                                         if "apt-get install --no-download " in line)
                        for package in packages:
                            self.assertIn(f"{package}-{major}", installed)
                            self.assertNotIn(f"{package}-{23 if major == 18 else 18}", installed)
                        self.assertEqual("register-source" in commands, major == 23)
                        if major == 23:
                            self.assertEqual(commands[0], "register-source")
                        if workflow == "ci.yml":
                            self.assertIn(f"LUDUS_CI_LLVM_MAJOR={major}\n", github_environment.read_text())


class NativePrerequisiteTests(unittest.TestCase):
    ROOT = Path(__file__).resolve().parents[2]

    def test_captured_native_action_selects_only_software_correctness_jobs(self):
        action = (self.ROOT / ".github/actions/native-setup/action.yml").read_text()
        step = action.split("    - name: Select software-driver correctness profile\n", 1)[1]
        command = step.split("      run: |\n", 1)[1].split("    - name:", 1)[0]
        cases = [
            ("Linux", "development", "linux-clang-development", True),
            ("Linux", "vulkan-pixels", "linux-clang-development", True),
            ("Linux", "vulkan-renderer", "linux-clang-development", True),
            ("Linux", "sanitizers", "linux-clang-asan-ubsan", True),
            ("Linux", "nightly-sanitizers", "linux-clang-asan-ubsan", True),
            ("Linux", "editor", "linux-clang-development", True),
            ("Linux", "build-budget", "linux-clang-development", False),
            ("Linux", "performance", "linux-clang-development", False),
            ("Linux", "development", "linux-clang-profile", False),
            ("Linux", "development", "linux-clang-release", False),
            ("Linux", "debug-runtime", "linux-clang-debug", False),
            ("Linux", "sanitizers", "linux-clang-development", False),
            ("Linux", "editor", "linux-clang-asan-ubsan", False),
            ("macOS", "development", "linux-clang-development", False),
            ("Windows", "development", "linux-clang-development", False),
            ("", "development", "linux-clang-development", False),
            ("Linux", "", "linux-clang-development", False),
        ]
        for operating_system, job, preset, should_select in cases:
            with self.subTest(platform=operating_system, job=job, preset=preset), \
                    tempfile.TemporaryDirectory() as temporary:
                environment_file = Path(temporary) / "github.env"
                environment_file.write_text("PRESERVED=value\n")
                environment = {**os.environ, "RUNNER_OS": operating_system, "GITHUB_JOB": job,
                               "PRESET": preset, "GITHUB_ENV": str(environment_file)}
                result = subprocess.run(["/bin/bash", "-e", "-u", "-c", command], env=environment,
                                        capture_output=True, text=True, check=True)
                expected = "PRESERVED=value\n" + ("GALLIVM_PERF=nopt\n" if should_select else "")
                self.assertEqual(environment_file.read_text(), expected)
                self.assertEqual("Mesa correctness profile: nopt" in result.stdout, should_select)

    def test_conan_cache_keys_hash_only_conan_inputs(self):
        # Vendored FetchContent trees under third_party are not Conan inputs. Hashing
        # them gave develop pull requests a key the batch on main never saved.
        native = (self.ROOT / ".github/actions/native-setup/action.yml").read_text()
        macos = (self.ROOT / ".github/actions/macos-setup/action.yml").read_text()
        # native-setup names its key once; the writer and the read-only restore below both use it.
        keys = re.findall(r"(?mi)^        key: conan-[^\n]*$", native + macos)
        self.assertEqual(len(keys), 2)
        recipes = sorted(path.parent.name for path in (self.ROOT / "third_party").glob("*/conanfile.py"))
        self.assertIn("catch2", recipes)
        catch2 = (self.ROOT / "third_party/catch2/conanfile.py").read_text()
        exported = re.search(r"for name in \(([^)]*)\):", catch2)
        self.assertIsNotNone(exported)
        for key in keys:
            with self.subTest(key=key):
                self.assertNotIn("'third_party/**'", key)
                self.assertIn("'third_party/*/conanfile.py'", key)
                for name in re.findall(r'"([^"]+)"', exported.group(1)):
                    self.assertTrue(f"'tests/support/{name}'" in key
                                    or f"'tests/support/{name.rsplit('.', 1)[0]}.*'" in key, name)
        # Only the read-only restore falls back to an older package set; writers save exact keys.
        writer = native.split("    - name: Cache selected Conan packages\n", 1)[1].split("    - name:", 1)[0]
        reader = native.split("    - name: Restore selected Conan packages without saving\n", 1)[1]
        reader = reader.split("    - name:", 1)[0]
        for step in (writer, reader):
            self.assertIn("        key: ${{ steps.conan-key.outputs.key }}\n", step)
        self.assertNotIn("restore-keys", writer)
        self.assertIn("restore-keys: |\n          conan-v3-${{ runner.os }}-${{ runner.arch }}-${{ inputs.preset }}-\n",
                      reader)

    def test_native_image_selection_uses_the_dependency_revision(self):
        image = self.ROOT / ".github/actions/native-image"
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            def git(*arguments):
                return subprocess.check_output(["git", *arguments], cwd=root, text=True).strip()

            git("init", "-q")
            git("config", "user.email", "test@example.invalid")
            git("config", "user.name", "CI test")
            recipe = root / ".github/actions/native-image/Dockerfile"
            recipe.parent.mkdir(parents=True)
            shutil.copy(image / "Dockerfile", recipe)
            git("add", ".")
            git("commit", "-qm", "base")
            base = git("rev-parse", "HEAD")
            docker = root / "docker"
            docker.write_text('#!/bin/sh\ncase "$1" in\n  login) cat >/dev/null;;\n'
                              '  buildx) echo "$4" >> "$TAGS"; echo "$DIGEST";;\n  *) exit 1;;\nesac\n')
            docker.chmod(0o755)
            output = root / "output"
            tags = root / "tags"
            digest = "sha256:" + "1" * 64
            environment = {**os.environ, "PATH": str(root) + os.pathsep + os.environ["PATH"],
                           "BASE_SHA": base, "GITHUB_REPOSITORY": "Owner/Repo", "GITHUB_ACTOR": "tester",
                           "GH_TOKEN": "test", "GITHUB_OUTPUT": str(output), "TAGS": str(tags)}
            def resolve(manifest):
                output.write_text("")
                subprocess.run(["bash", str(image / "image.sh"), "resolve"], cwd=root,
                               env={**environment, "DIGEST": manifest}, check=True, capture_output=True)
                return output.read_text().splitlines()

            expected = [f"image=ghcr.io/owner/repo-native-ci@{digest}"]
            self.assertEqual(resolve(digest), expected)
            (root / "engine.cpp").touch()
            git("add", "engine.cpp")
            git("commit", "-qm", "source")
            self.assertEqual(resolve(digest), expected)
            recipe.write_text("FROM ubuntu:24.04\n")
            git("commit", "-qam", "changed dependencies")
            self.assertEqual(resolve("missing"), ["recipe_changed=true"])
            self.assertEqual(resolve(digest), ["recipe_changed=true", *expected])
            first, unchanged, changed, retried = tags.read_text().splitlines()
            self.assertEqual(first, unchanged)
            self.assertNotEqual(first, changed)
            self.assertEqual(changed, retried)

    def native_prerequisite_command(self):
        return (self.ROOT / ".github/actions/native-setup/install-packages.sh").read_text()

    def test_editor_and_development_setup_install_software_vulkan_before_initialization(self):
        command = self.native_prerequisite_command()
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            for name, body in (("timeout", 'shift 3; exec "$@"'), ("sudo", 'exec "$@"'),
                               ("apt-get", 'printf "%s\n" "$@"'), ("python3", 'printf "python3 %s\n" "$*"')):
                tool = root / name
                tool.write_text("#!/bin/sh\n" + body + "\n")
                tool.chmod(0o755)
            for editor, job in (("false", "other"), ("false", "development"), ("false", "vulkan-pixels"),
                                ("false", "vulkan-renderer"), ("true", "editor")):
                environment = {**os.environ, "PATH": str(root), "WITH_EDITOR": editor, "GITHUB_JOB": job}
                result = subprocess.run(["/bin/bash", "-e", "-c", command], env=environment,
                                        capture_output=True, text=True, check=True)
                arguments = result.stdout.splitlines()
                # The pinned LLVM suite is registered before apt resolves clang-<major>.
                self.assertEqual(arguments[0], "python3 scripts/python/llvm_apt_source.py")
                self.assertIn(f"clang-{LLVM_MAJOR}", arguments)
                for package in ("qt6-base-dev", "qt6-declarative-dev", "qt6-wayland"):
                    self.assertEqual(package in arguments, editor == "true", package)
                for package in ("libvulkan1", "mesa-vulkan-drivers"):
                    self.assertEqual(package in arguments, editor == "true" or job in (
                        "development", "vulkan-pixels", "vulkan-renderer"), package)

    def write_apt_tools(self, root, apt_body, *, should_mock_timeout):
        tools = [("python3", "exit 0"), ("sudo", 'exec "$@"'), ("apt-get", apt_body),
                 ("dpkg", 'printf "unexpected dpkg call\\n"; exit 1')]
        if should_mock_timeout:
            tools.append(("timeout", 'export UNDER_DEADLINE=true; shift 3; exec "$@"'))
        for name, body in tools:
            tool = root / name
            tool.write_text("#!/bin/sh\n" + body + "\n")
            tool.chmod(0o755)

    @unittest.skipUnless(shutil.which("timeout"), "GNU timeout is provided by the Linux CI runner")
    def test_silent_package_update_has_a_wall_clock_deadline(self):
        command = self.native_prerequisite_command().replace("fetch_with_apt 5m", "fetch_with_apt 0.1s")
        command = command.replace("--kill-after=30s", "--kill-after=0.1s")
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            self.write_apt_tools(root, "exec /bin/sleep 30", should_mock_timeout=False)
            environment = {**os.environ, "PATH": str(root) + os.pathsep + os.environ["PATH"],
                           "WITH_EDITOR": "false"}
            result = subprocess.run(["/bin/bash", "-e", "-c", command],
                                    env=environment, capture_output=True, text=True, timeout=10)
            # Every attempt meets its deadline; the job fails with timeout's status after the last.
            self.assertEqual(result.returncode, 124, result.stdout + result.stderr)
            self.assertEqual(result.stdout.count("::warning::apt-get update attempt"), 3, result.stdout)
            self.assertNotIn("unexpected dpkg call", result.stdout)

    def test_install_uses_cached_packages_only_after_download_succeeds(self):
        command = self.native_prerequisite_command()
        apt_body = """
case " $* " in
  *" update "*) printf "update %s\\n" "$UNDER_DEADLINE";;
  *" install --download-only "*)
    printf "download %s\\n" "$UNDER_DEADLINE"
    [ "$FAIL_ALL_DOWNLOADS" = false ] && [ -e "$DOWNLOAD_ATTEMPT" ] && exit 0
    : > "$DOWNLOAD_ATTEMPT"
    exit 124
    ;;
  *" install --no-download "*) printf "install %s\\n" "$UNDER_DEADLINE";;
  *) exit 1;;
esac
"""
        for should_fail_all_downloads in (False, True):
            with (self.subTest(should_fail_all_downloads=should_fail_all_downloads),
                  tempfile.TemporaryDirectory() as temporary):
                root = Path(temporary)
                self.write_apt_tools(root, apt_body, should_mock_timeout=True)
                environment = {**os.environ, "PATH": str(root), "WITH_EDITOR": "false",
                               "DOWNLOAD_ATTEMPT": str(root / "download-attempt"),
                               "FAIL_ALL_DOWNLOADS": str(should_fail_all_downloads).lower(),
                               "UNDER_DEADLINE": "false"}
                result = subprocess.run(["/bin/bash", "-e", "-c", command], env=environment,
                                        capture_output=True, text=True, timeout=10)
                expected = ["update true", "download true", "download true"]
                expected.append("download true" if should_fail_all_downloads else "install false")
                self.assertEqual(result.returncode, 124 if should_fail_all_downloads else 0,
                                 result.stdout + result.stderr)
                self.assertIn("::warning::apt-get install attempt 1 of 3 failed with exit status 124", result.stdout)
                self.assertEqual([line for line in result.stdout.splitlines() if not line.startswith("::warning::")],
                                 expected)

    def test_linux_compiler_cache_is_trimmed_before_it_can_fill_the_repository(self):
        # Without a limit develop's Editor cache grew to ccache's default of 5 GiB, and saving the
        # next one evicted the caches of the batch (52436951882 found no sanitizer cache).
        action = (self.ROOT / ".github/actions/native-setup/action.yml").read_text()
        command = action.split("    - name: Configure compiler caching\n", 1)[1]
        command = command.split("      run: |\n", 1)[1].split("    - name:", 1)[0]
        for enabled, expected in (("true", ["--max-size=1500M", "--cleanup", "--zero-stats"]), ("false", [])):
            with self.subTest(enabled=enabled), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                calls = root / "calls"
                calls.touch()
                tool = root / "ccache"
                tool.write_text(f'#!/bin/sh\necho "$1" >> "{calls}"\n')
                tool.chmod(0o755)
                environment = {**os.environ, "PATH": str(root), "COMPILER_CACHE": enabled,
                               "GITHUB_ENV": str(root / "github-env")}
                subprocess.run(["/bin/bash", "-e", "-c", command], env=environment, check=True)
                self.assertEqual(calls.read_text().splitlines(), expected)

    def test_macos_cache_launchers_survive_restricted_consumer_path(self):
        action = (self.ROOT / ".github/actions/macos-setup/action.yml").read_text()
        command = action.split("    - name: Configure compiler caching\n", 1)[1]
        command = command.split("      run: |\n", 1)[1].split("    - name:", 1)[0]
        with tempfile.TemporaryDirectory(prefix="cache launcher ") as temporary:
            root = Path(temporary)
            tool = root / "ccache"
            tool.write_text('#!/bin/sh\ncase "$1" in --max-size=*|--zero-stats) exit 0;; esac\nexec "$@"\n')
            tool.chmod(0o755)
            environment_file = root / "github-env"
            environment = {**os.environ, "PATH": str(root), "GITHUB_ENV": str(environment_file),
                           "GITHUB_WORKSPACE": str(root)}
            subprocess.run(["/bin/bash", "-e", "-c", command], env=environment, check=True)
            exported = dict(line.split("=", 1) for line in environment_file.read_text().splitlines())
            for language in ("C", "CXX", "OBJCXX"):
                launcher = exported[f"CMAKE_{language}_COMPILER_LAUNCHER"]
                self.assertEqual(launcher, str(tool))
                # Release/relocation tests deliberately exclude Homebrew's bin
                # directory. The launcher must work without searching PATH.
                result = subprocess.run([launcher, "/bin/echo", "compiler-ran"],
                                        env={"PATH": "/usr/bin:/bin"}, capture_output=True, text=True)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(result.stdout.strip(), "compiler-ran")

    def test_macos_profile_can_disable_editor_packages_and_initialization(self):
        action = (self.ROOT / ".github/actions/macos-setup/action.yml").read_text()
        install = action.split(f"    - name: Install upstream Clang {LLVM_MAJOR} and native prerequisites\n", 1)[1]
        install = install.split("      run: |\n", 1)[1].split("    - name:", 1)[0]
        initialize = action.split("    - name: Prepare pinned native dependencies\n", 1)[1]
        initialize = initialize.split("      run: |\n", 1)[1].split("    - name:", 1)[0]
        self.assertRegex(action, r"editor:\n    description: [^\n]+\n    default: 'true'")
        workflow = (self.ROOT / ".github/workflows/performance.yml").read_text()
        profile_setup = workflow.split("      - name: Prepare macOS tools and the Profile preset\n", 1)[1]
        self.assertIn("editor: 'true'", profile_setup.split("      - name:", 1)[0])
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            for name, body in (("brew", 'printf "%s\\n" "$@"'), ("git", "exit 0"),
                               ("init.sh", 'printf "%s\\n" "$@" > "$INVOCATION_LOG"')):
                tool = root / name
                tool.write_text("#!/bin/sh\n" + body + "\n")
                tool.chmod(0o755)
            invocation = root / "initialization"
            for editor, preset in (("false", "macos-clang-profile"), ("true", "macos-clang-development")):
                with self.subTest(editor=editor, preset=preset):
                    environment = {**os.environ, "PATH": str(root), "WITH_EDITOR": editor,
                                   "PRESET": preset, "INVOCATION_LOG": str(invocation)}
                    result = subprocess.run(["/bin/bash", "-e", "-c", install], cwd=root,
                                            env=environment, check=True, capture_output=True, text=True)
                    packages = result.stdout.splitlines()
                    for package in ("qtbase", "qtdeclarative"):
                        self.assertEqual(package in packages, editor == "true")
                    for package in (f"llvm@{LLVM_MAJOR}", "ccache"):
                        self.assertIn(package, packages)
                    subprocess.run(["/bin/bash", "-e", "-c", initialize], cwd=root,
                                   env=environment, check=True, capture_output=True)
                    arguments = invocation.read_text().splitlines()
                    self.assertEqual("--with-editor" in arguments, editor == "true")
                    self.assertEqual(arguments[arguments.index("--preset") + 1], preset)
                    for argument in ("--locked", "--with-tests", "--no-system-install", "--preset-only"):
                        self.assertIn(argument, arguments)

    def test_cache_report_survives_missing_prerequisite_and_reports_when_available(self):
        workflow = (self.ROOT / ".github/workflows/ci.yml").read_text()
        commands = [line.strip().removeprefix("run: ") for line in workflow.splitlines()
                    if "ccache --show-stats" in line]
        self.assertTrue(commands)
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            summary = root / "summary"
            environment = {**os.environ, "PATH": str(root), "GITHUB_STEP_SUMMARY": str(summary)}
            for command in commands:
                result = subprocess.run(["/bin/bash", "-c", command], env=environment, capture_output=True)
                self.assertEqual(result.returncode, 0, result.stderr)
            self.assertFalse(summary.exists())
            tool = root / "ccache"
            tool.write_text('#!/bin/sh\n[ "$1" = --show-stats ] || exit 1\necho cache-statistics\n')
            tool.chmod(0o755)
            result = subprocess.run(["/bin/bash", "-c", commands[0]], env=environment, capture_output=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(summary.read_text(), "cache-statistics\n")


class LockedSetupTests(unittest.TestCase):
    def test_missing_system_tools_fail_before_venv_or_network(self):
        with tempfile.TemporaryDirectory() as temporary, contextlib.ExitStack() as stack:
            root = Path(temporary)
            stack.enter_context(patch.object(engine, "check_current_python"))
            shims = stack.enter_context(patch.object(engine, "configure_system_tool_shims"))
            stack.enter_context(patch.object(engine, "validate_required_system_tools",
                                            side_effect=engine.EngineError("missing Clang")))
            setup = stack.enter_context(patch.object(engine, "create_or_update_venv"))
            install = stack.enter_context(patch.object(engine, "install_managed_tools"))
            run = stack.enter_context(patch.object(engine, "run"))
            versions = {"minimum": {"python": "3.10"}}
            with self.assertRaisesRegex(engine.EngineError, "missing Clang"):
                engine.prepare_conan_artifacts(root, versions, (engine.DEFAULT_PRESET,))
            shims.assert_called_once_with(root, versions)
            setup.assert_not_called()
            install.assert_not_called()
            run.assert_not_called()

    def test_unlocked_setup_preserves_other_hosts_and_failed_refresh_preserves_lock(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            lock = root / "conan.lock"
            original = b'{"version":"0.5","requires":["volk/1.4#linux-pin%1.0"]}\n'
            lock.write_bytes(original)
            merged = b'{"version":"0.5","requires":["volk/1.4#linux-pin%1.0","freetype/2.14#mac-pin%1.0"]}\n'

            def execute(command, **kwargs):
                self.assertEqual(lock.read_bytes(), original)
                if command[2] == "create":
                    self.assertIn("--lockfile-partial", command)
                    pins = Path(command[command.index("--lockfile") + 1])
                    self.assertEqual(json.loads(pins.read_text()), json.loads(original))
                    Path(command[command.index("--lockfile-out") + 1]).write_text("new graph")
                else:
                    self.assertEqual(command[2], "merge")
                    Path(command[command.index("--lockfile-out") + 1]).write_bytes(merged)

            with patch.object(engine, "tool_env", return_value={}), patch.object(engine, "run", side_effect=execute):
                engine.create_conan_lock(root, root / "profile", {})
            self.assertEqual(lock.read_bytes(), merged)
            for fail_on in ("create", "merge"):
                lock.write_bytes(original)

                def fail(command, **kwargs):
                    if command[2] == fail_on:
                        raise engine.EngineError("refresh failed")
                    execute(command, **kwargs)

                with self.subTest(command=fail_on), patch.object(engine, "tool_env", return_value={}), \
                        patch.object(engine, "run", side_effect=fail):
                    with self.assertRaisesRegex(engine.EngineError, "refresh failed"):
                        engine.create_conan_lock(root, root / "profile", {})
                self.assertEqual(lock.read_bytes(), original)

    def test_unlocked_setup_replaces_only_pins_of_edited_local_recipes(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "conan.lock").write_text(json.dumps({
                "version": "0.5",
                "requires": ["volk/1.4#pinned%3.0", "harfbuzz/14.5.1#old%2.0", "catch2/3.4.0#same%1.0"],
                "build_requires": ["meson/1.10.2#pinned%1.0"],
            }))
            pins = root / "pins.json"
            engine.write_committed_pins(root / "conan.lock", pins,
                                        {"harfbuzz/14.5.1": "edited", "catch2/3.4.0": "same"})
            self.assertEqual(json.loads(pins.read_text()), {
                "version": "0.5",
                "requires": ["volk/1.4#pinned%3.0", "catch2/3.4.0#same%1.0"],
                "build_requires": ["meson/1.10.2#pinned%1.0"],
            })

    def test_setup_without_a_lock_resolves_a_new_one(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)

            def execute(command, **kwargs):
                self.assertEqual(command[2], "create")
                self.assertIn("--lockfile=", command)
                Path(command[command.index("--lockfile-out") + 1]).write_text("new graph")

            with patch.object(engine, "tool_env", return_value={}), patch.object(engine, "run", side_effect=execute):
                engine.create_conan_lock(root, root / "profile", {})
            self.assertEqual((root / "conan.lock").read_text(), "new graph")

    def test_locked_setup_preserves_lock_and_prepares_only_selected_preset(self):
        with tempfile.TemporaryDirectory() as temporary, contextlib.ExitStack() as stack:
            root = Path(temporary)
            lock = root / "conan.lock"
            lock.write_bytes(b'{"version": "0.5", "requires": []}\n')
            before = lock.read_bytes()
            for name in ("check_current_python", "create_or_update_venv", "install_managed_tools",
                         "validate_managed_tools", "configure_system_tool_shims", "validate_required_system_tools",
                         "export_local_recipes", "run"):
                stack.enter_context(patch.object(engine, name))
            stack.enter_context(patch.object(engine, "install_conan_profile", return_value=root / "profile"))
            regenerate = stack.enter_context(patch.object(engine, "create_conan_lock"))
            install = stack.enter_context(patch.object(engine, "conan_install_for_preset"))
            engine.prepare_conan_artifacts(root, {"minimum": {"python": "3.10"}},
                                           (engine.DEFAULT_PRESET,), locked=True)
            regenerate.assert_not_called()
            install.assert_called_once_with(root, root / "profile", engine.DEFAULT_PRESET, locked=True)
            self.assertEqual(lock.read_bytes(), before)

    def test_missing_lock_fails_before_tools_or_network(self):
        with tempfile.TemporaryDirectory() as temporary, patch.object(engine, "run") as run, \
                patch.object(engine, "create_or_update_venv") as setup:
            with self.assertRaisesRegex(engine.EngineError, "committed conan.lock"):
                engine.prepare_conan_artifacts(Path(temporary), {}, (engine.DEFAULT_PRESET,), locked=True)
            setup.assert_not_called()
            run.assert_not_called()

    def test_locked_install_does_not_allow_unlocked_dependencies(self):
        with tempfile.TemporaryDirectory() as temporary, patch.object(engine, "run") as run, \
                patch.object(engine, "tool_env", return_value={}):
            root = Path(temporary)
            engine.conan_install_for_preset(root, root / "profile", engine.DEFAULT_PRESET, locked=True)
            command = run.call_args.args[0]
            self.assertIn("--lockfile", command)
            self.assertNotIn("--lockfile-partial", command)
            self.assertEqual(command[command.index("--lockfile") + 1], str(root / "conan.lock"))


class SharedConanHomeTests(unittest.TestCase):
    def make_root(self, temporary: str) -> Path:
        root = Path(temporary) / "checkout"
        (root / "config").mkdir(parents=True)
        (root / "config/tool_versions.json").write_text('{"managed": {"conan": "2.8.1"}, "minimum": {}}')
        return root

    def test_checkout_home_is_default_and_shared_home_is_versioned_and_absolute(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = self.make_root(temporary)
            with patch.dict(os.environ, {engine.SHARED_CONAN_HOME_VARIABLE: ""}):
                self.assertEqual(engine.conan_home(root), root / "out/conan/home")
                self.assertEqual(engine.tool_env(root)["CONAN_HOME"], str(root / "out/conan/home"))
            shared = Path(temporary) / "shared"
            with patch.dict(os.environ, {engine.SHARED_CONAN_HOME_VARIABLE: str(shared)}):
                self.assertEqual(engine.conan_home(root), shared / "conan-2.8.1")
                self.assertEqual(engine.tool_env(root)["CONAN_HOME"], str(shared / "conan-2.8.1"))
            with patch.dict(os.environ, {engine.SHARED_CONAN_HOME_VARIABLE: "relative/home"}):
                with self.assertRaisesRegex(engine.EngineError, "absolute path"):
                    engine.conan_home(root)

    def test_profile_stays_in_checkout_when_home_is_shared(self):
        with tempfile.TemporaryDirectory() as temporary, \
                patch.dict(os.environ, {engine.SHARED_CONAN_HOME_VARIABLE: str(Path(temporary) / "shared")}):
            root = self.make_root(temporary)
            source = root / "config/conan/profiles" / engine.native_profile_name()
            source.parent.mkdir(parents=True)
            source.write_text("[settings]\n")
            installed = engine.install_conan_profile(root)
            self.assertEqual(installed, root / "out/conan/profiles" / engine.native_profile_name())
            self.assertFalse((Path(temporary) / "shared").exists())

    def test_shared_home_lock_excludes_other_checkouts_until_released(self):
        import fcntl

        with tempfile.TemporaryDirectory() as temporary:
            root = self.make_root(temporary)
            shared = Path(temporary) / "shared"
            with patch.dict(os.environ, {engine.SHARED_CONAN_HOME_VARIABLE: str(shared)}):
                lock_path = engine.conan_home(root) / ".ludus-cache.lock"
                with engine.conan_cache_lock(root):
                    with lock_path.open("a") as other:
                        with self.assertRaises(BlockingIOError):
                            fcntl.flock(other, fcntl.LOCK_EX | fcntl.LOCK_NB)
                with lock_path.open("a") as other:
                    fcntl.flock(other, fcntl.LOCK_EX | fcntl.LOCK_NB)
            with patch.dict(os.environ, {engine.SHARED_CONAN_HOME_VARIABLE: ""}):
                with engine.conan_cache_lock(root):
                    pass
            self.assertFalse((root / "out").exists())

    def test_conan_cache_writes_run_inside_the_shared_lock(self):
        with tempfile.TemporaryDirectory() as temporary, contextlib.ExitStack() as stack:
            root = Path(temporary)
            (root / "conan.lock").write_text('{"version": "0.5", "requires": []}\n')
            held = []

            @contextlib.contextmanager
            def lock(_root):
                held.append(True)
                yield
                held.append(False)

            def record(*args, **kwargs):
                self.assertEqual(held, [True])

            for name in ("check_current_python", "create_or_update_venv", "install_managed_tools",
                         "validate_managed_tools", "configure_system_tool_shims", "validate_required_system_tools"):
                stack.enter_context(patch.object(engine, name))
            stack.enter_context(patch.object(engine, "install_conan_profile", return_value=root / "profile"))
            stack.enter_context(patch.object(engine, "tool_env", return_value={}))
            stack.enter_context(patch.object(engine, "conan_cache_lock", side_effect=lock))
            for name in ("run", "export_local_recipes", "create_conan_lock", "conan_install_for_preset"):
                stack.enter_context(patch.object(engine, name, side_effect=record))
            engine.prepare_conan_artifacts(root, {"minimum": {"python": "3.10"}}, (engine.DEFAULT_PRESET,))
            self.assertEqual(held, [True, False])

    def test_locked_export_rejects_recipe_revision_missing_from_lock(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            for recipe in engine.LOCAL_CONAN_RECIPES:
                (root / recipe).mkdir(parents=True)
                (root / recipe / "conanfile.py").write_text("")
            (root / "conan.lock").write_text(json.dumps({
                "version": "0.5",
                "requires": ["harfbuzz/14.5.1#pinned%1790885077.9", "catch2/3.4.0#catch"],
            }))
            exported = {"third_party/harfbuzz": "harfbuzz/14.5.1#pinned", "third_party/catch2": "catch2/3.4.0#catch"}

            def export(argv, **kwargs):
                recipe = Path(argv[2]).relative_to(root).as_posix()
                return subprocess.CompletedProcess(argv, 0, json.dumps({"reference": exported[recipe]}))

            with patch.object(engine, "tool_env", return_value={}), \
                    patch.object(engine.subprocess, "run", side_effect=export):
                engine.export_local_recipes(root, locked=True)
                exported["third_party/harfbuzz"] = "harfbuzz/14.5.1#edited"
                self.assertEqual(engine.export_local_recipes(root),
                                 {"harfbuzz/14.5.1": "edited", "catch2/3.4.0": "catch"})
                with self.assertRaisesRegex(engine.EngineError, "pins harfbuzz/14.5.1#pinned.*#edited"):
                    engine.export_local_recipes(root, locked=True)


class AnalysisTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.root = Path(self.directory.name)

    @staticmethod
    def result(code, text, log):
        from quality_process import ProcessResult
        log.write_text(text)
        return ProcessResult(code, log, len(text.encode()), False, False)

    def test_shards_execute_every_translation_unit_once(self):
        commands = [["tidy", str(i)] for i in range(11)]
        visited = []

        def analyze(command, **kwargs):
            visited.append(command[1])
            return self.result(0, "", kwargs["log"])

        with patch.dict(os.environ, {"LUDUS_TIDY_JOBS": "2", "LUDUS_TIDY_SHARD_COUNT": "3"}), \
                patch.object(engine, "run_bounded", side_effect=analyze), \
                contextlib.redirect_stdout(io.StringIO()):
            for index in range(3):
                with patch.dict(os.environ, {"LUDUS_TIDY_SHARD_INDEX": str(index)}):
                    engine.run_analysis_commands(self.root, commands)
        self.assertCountEqual(visited, [str(i) for i in range(11)])

    def test_invalid_or_empty_shards_fail_before_launching_analysis(self):
        for count, index in (("0", "0"), ("2", "2"), ("2", "-1"), ("two", "0"), ("2", "one"), ("2", "1")):
            with self.subTest(count=count, index=index), \
                    patch.dict(os.environ, {"LUDUS_TIDY_SHARD_COUNT": count, "LUDUS_TIDY_SHARD_INDEX": index}), \
                    patch.object(engine, "run_bounded") as run:
                with self.assertRaises(engine.EngineError):
                    engine.run_analysis_commands(self.root, [["tidy", "source.cpp"]])
                run.assert_not_called()

    def test_failed_shard_keeps_diagnostics_and_fails_the_gate(self):
        commands = [[sys.executable, "-c", "print('other shard')"],
                    [sys.executable, "-c", "import sys; print('failed shard'); sys.exit(1)"]]
        output = io.StringIO()
        with patch.dict(os.environ, {"LUDUS_TIDY_SHARD_COUNT": "2", "LUDUS_TIDY_SHARD_INDEX": "1"}), \
                contextlib.redirect_stdout(output):
            with self.assertRaisesRegex(engine.EngineError, "1 translation unit"):
                engine.run_analysis_commands(self.root, commands)
        self.assertIn("failed shard\n", output.getvalue())
        self.assertNotIn("other shard", output.getvalue())

    def test_empty_database_cannot_pass_a_sharded_gate(self):
        with patch.dict(os.environ, {"LUDUS_TIDY_SHARD_COUNT": "2", "LUDUS_TIDY_SHARD_INDEX": "0"}), \
                patch.object(engine, "run_bounded") as run:
            with self.assertRaisesRegex(engine.EngineError, "no translation units"):
                engine.run_analysis_commands(self.root, [])
            run.assert_not_called()

    def test_concurrency_is_bounded_and_all_failures_are_reported(self):
        barrier = threading.Barrier(2)
        mutex = threading.Lock()
        active = 0
        peak = 0
        visited = []

        def analyze(command, **kwargs):
            nonlocal active, peak
            with mutex:
                active += 1
                peak = max(peak, active)
                visited.append(command[1])
            barrier.wait(timeout=5)
            with mutex:
                active -= 1
            return self.result(1 if command[1] in ("0", "3") else 0,
                               f"diagnostic {command[1]}\n", kwargs["log"])

        output = io.StringIO()
        with patch.dict(os.environ, {"LUDUS_TIDY_JOBS": "2"}), \
                patch.object(engine, "run_bounded", side_effect=analyze), contextlib.redirect_stdout(output):
            with self.assertRaisesRegex(engine.EngineError, "2 translation unit"):
                engine.run_analysis_commands(self.root, [["tidy", str(i)] for i in range(4)])
        self.assertEqual(peak, 2)
        self.assertCountEqual(visited, ["0", "1", "2", "3"])
        diagnostics = [line for line in output.getvalue().splitlines() if line.startswith("diagnostic")]
        self.assertEqual(diagnostics, [f"diagnostic {i}" for i in range(4)])

    def test_invalid_worker_count_fails_without_launching_analysis(self):
        for value in ("0", "-1", "two"):
            with self.subTest(value=value), patch.dict(os.environ, {"LUDUS_TIDY_JOBS": value}), \
                    patch.object(engine, "run_bounded") as run:
                with self.assertRaisesRegex(engine.EngineError, "positive integer"):
                    engine.run_analysis_commands(self.root, [["tidy", "source.cpp"]])
                run.assert_not_called()

    def test_real_process_diagnostics_survive_a_failed_command(self):
        commands = [
            [sys.executable, "-c", "import sys; print('analysis error', file=sys.stderr); sys.exit(2)"],
            [sys.executable, "-c", "print('analysis completed')"],
        ]
        output = io.StringIO()
        with patch.dict(os.environ, {"LUDUS_TIDY_JOBS": "2"}), contextlib.redirect_stdout(output):
            with self.assertRaisesRegex(engine.EngineError, "1 translation unit"):
                engine.run_analysis_commands(self.root, commands)
        self.assertIn("analysis error\n", output.getvalue())
        self.assertIn("analysis completed\n", output.getvalue())
        self.assertIn("Analysis exited with code 2", output.getvalue())

    def test_missing_analyzer_reports_actionable_error(self):
        with tempfile.TemporaryDirectory() as temporary:
            with self.assertRaisesRegex(engine.EngineError, "Cannot launch analysis"):
                engine.run_analysis_commands(Path(temporary), [[Path(temporary) / "missing-analyzer"]])

    def listed_source_fixture(self, preset="linux-clang-development"):
        build = self.root / "out/build" / preset
        build.mkdir(parents=True)
        sources = []
        for name in ("apps/editor/src/controller.cpp", "apps/editor/tests/controller_tests.cpp"):
            source = self.root / name
            source.parent.mkdir(parents=True, exist_ok=True)
            source.write_text("int main() { return 0; }\n")
            sources.append(name)
        (build / "compile_commands.json").write_text(json.dumps([
            {"directory": str(build), "file": str(self.root / name), "arguments": ["clang++", "-c", name]}
            for name in sources]))
        patches = [patch.object(engine, "load_tool_versions", return_value={"minimum": {"clang": f"{LLVM_MAJOR}.0.0"}}),
                   patch.object(engine, "find_system_tool", return_value="/pinned/clang-tidy"),
                   patch.object(engine, "executable_version", return_value=f"{LLVM_MAJOR}.1.8")]
        for item in patches:
            self.addCleanup(item.stop)
            item.start()
        return build, sources

    def test_listed_sources_run_through_the_bounded_concurrent_runner(self):
        build, sources = self.listed_source_fixture()
        with patch.object(engine, "run_analysis_commands") as runner, contextlib.redirect_stdout(io.StringIO()):
            engine.run_tidy_sources(self.root, "linux-clang-development", sources)
        runner.assert_called_once()
        root, commands = runner.call_args.args
        self.assertEqual(root, self.root)
        # One ordinary database lookup per listed source: the same command a
        # serial workflow step ran, so diagnostics and header filtering match.
        self.assertEqual(commands, [["/pinned/clang-tidy", "-p", build, "--warnings-as-errors=*",
                                     str((self.root / name).resolve())] for name in sources])

    def test_unlisted_duplicate_or_uncompiled_sources_fail_before_analysis(self):
        _, sources = self.listed_source_fixture()
        (self.root / "apps/editor/src/orphan.cpp").write_text("")
        cases = {"at least one": [], "listed twice": [sources[0], sources[0]],
                 "not compiled": [sources[0], "apps/editor/src/orphan.cpp"]}
        for message, listed in cases.items():
            with self.subTest(message=message), patch.object(engine, "run_analysis_commands") as runner:
                with self.assertRaisesRegex(engine.EngineError, message):
                    engine.run_tidy_sources(self.root, "linux-clang-development", listed)
                runner.assert_not_called()

    def test_moved_listed_sources_are_analyzed_at_their_new_path(self):
        build, sources = self.listed_source_fixture()
        moved = "apps/sample/editor/controller.cpp"
        (self.root / moved).parent.mkdir(parents=True)
        (self.root / sources[0]).rename(self.root / moved)
        compile_database = build / "compile_commands.json"
        compile_database.write_text(json.dumps([
            {"directory": str(build), "file": str(self.root / name), "arguments": ["clang++", "-c", name]}
            for name in (moved, sources[1])]))
        (self.root / "config").mkdir(exist_ok=True)
        (self.root / "config/analysis_source_moves.json").write_text(json.dumps({"moves": {sources[0]: moved}}))
        output = io.StringIO()
        with patch.object(engine, "run_analysis_commands") as runner, contextlib.redirect_stdout(output):
            engine.run_tidy_sources(self.root, "linux-clang-development", sources)
        _, commands = runner.call_args.args
        self.assertEqual([command[-1] for command in commands],
                         [str((self.root / name).resolve()) for name in (moved, sources[1])])
        self.assertIn(f"Analysis source moved: {sources[0]} -> {moved}", output.getvalue())
        # Listing both paths is still a duplicate, and an unrecorded missing source still fails.
        for message, listed in {"listed twice": [sources[0], moved],
                                "not compiled": ["apps/editor/src/missing.cpp"]}.items():
            with self.subTest(message=message), patch.object(engine, "run_analysis_commands"), \
                    contextlib.redirect_stdout(io.StringIO()):
                with self.assertRaisesRegex(engine.EngineError, message):
                    engine.run_tidy_sources(self.root, "linux-clang-development", listed)

    def test_listed_sources_require_built_analysis_inputs(self):
        self.listed_source_fixture()
        with patch.object(engine, "run_analysis_commands") as runner:
            with self.assertRaisesRegex(engine.EngineError, "build analysis inputs"):
                engine.run_tidy_sources(self.root, "macos-clang-development", ["apps/editor/src/controller.cpp"])
            runner.assert_not_called()

    def test_generated_sources_come_from_custom_commands_only(self):
        listing = "\n".join((
            "modules/a/generated/table.hpp: CUSTOM_COMMAND",
            "/checkout/out/build/modules/a/generated/table.hpp: CUSTOM_COMMAND",
            "/checkout/generated/registry.cpp: CUSTOM_COMMAND",
            "assets/world.lupak: CUSTOM_COMMAND",
            "CMakeFiles/a.dir/a.cpp.o: CXX_COMPILER__a_RelWithDebInfo",
            "generate_tables: phony",
            "build.ninja: RERUN_CMAKE"))
        self.assertEqual(engine.generated_cxx_files(listing, Path("/checkout/out/build")),
                         ["/checkout/generated/registry.cpp", "modules/a/generated/table.hpp"])

    def build_generated(self, stdout, returncode=0):
        listing = subprocess.CompletedProcess([], returncode, stdout=stdout, stderr="ninja: error: loading 'build.ninja'")
        with patch.object(engine.subprocess, "run", return_value=listing), \
                patch.object(engine, "cmake_build") as build, contextlib.redirect_stdout(io.StringIO()):
            engine.build_generated_sources(self.root, "linux-clang-development")
        return [call.args[2] for call in build.call_args_list]

    def test_generated_source_build_names_every_file_in_bounded_commands(self):
        names = [f"generated/{index:04}.h" for index in range(engine.MAX_GENERATED_TARGETS_PER_BUILD + 1)]
        commands = self.build_generated("".join(f"{name}: CUSTOM_COMMAND\n" for name in names))
        self.assertEqual(len(commands), 2)
        self.assertTrue(all(command[0] == "--target" for command in commands))
        self.assertEqual([name for command in commands for name in command[1:]], names)

    def test_generated_source_build_fails_without_a_usable_build_graph(self):
        with self.assertRaisesRegex(engine.EngineError, "loading 'build.ninja'"):
            self.build_generated("", returncode=1)
        with self.assertRaisesRegex(engine.EngineError, "generates no C\\+\\+ file"):
            self.build_generated("a.o: CXX_COMPILER__a\n")

    def test_generated_source_option_selects_the_targets_itself(self):
        arguments = engine.make_parser().parse_args(["build", "--generated-sources", "linux-clang-development"])
        self.assertTrue(arguments.generated_sources)
        self.assertEqual((arguments.preset, arguments.extra), ("linux-clang-development", []))
        arguments.extra = ["--target", "ludus_editor"]
        with patch.object(engine, "ensure_bootstrap_for_preset"), patch.object(engine, "cmake_configure"), \
                patch.object(engine, "cmake_build") as build:
            with self.assertRaisesRegex(engine.EngineError, "selects its own targets"):
                engine.command_build(arguments)
        build.assert_not_called()

    def test_listed_source_process_failure_preserves_all_diagnostics(self):
        self.listed_source_fixture()
        analyzer = self.root / "fake-tidy"
        analyzer.write_text(
            f"#!{sys.executable}\n"
            "import sys\n"
            "source = sys.argv[-1]\n"
            "print('checked ' + source, flush=True)\n"
            "sys.exit(1 if source.endswith('/controller.cpp') else 0)\n")
        analyzer.chmod(0o755)
        sources = ["apps/editor/src/controller.cpp", "apps/editor/tests/controller_tests.cpp"]
        output = io.StringIO()
        with patch.object(engine, "find_system_tool", return_value=str(analyzer)), \
                patch.dict(os.environ, {"LUDUS_TIDY_JOBS": "2", "LUDUS_TIDY_SHARD_COUNT": "1",
                                        "LUDUS_TIDY_SHARD_INDEX": "0"}), contextlib.redirect_stdout(output):
            with self.assertRaisesRegex(engine.EngineError, "1 translation unit"):
                engine.run_tidy_sources(self.root, "linux-clang-development", sources)
        for source in sources:
            self.assertIn("checked " + str((self.root / source).resolve()), output.getvalue())
        reports = list((self.root / "out/quality/analysis").glob("*/results.json"))
        self.assertEqual(len(reports), 1)
        report = json.loads(reports[0].read_text())
        self.assertEqual(report["completed"], 2)
        self.assertEqual([result["state"] for result in report["results"]], ["fail", "pass"])

    def test_editor_source_lists_use_bounded_analysis_entrypoint(self):
        workflow = (Path(__file__).resolve().parents[2] / ".github/workflows/ci.yml").read_text()
        for job, preset, workers, step in (
            ("macos-compile", "macos-clang-development", 3, "Analyze native Editor production and regression sources"),
            ("editor", "linux-clang-development", 4, "Analyze document interactions and regressions"),
        ):
            with self.subTest(job=job):
                # Read the job until the next two-space job key, preserving step indentation.
                section = re.split(r"\n  [a-z][a-z0-9-]*:\n", workflow.split(f"\n  {job}:\n", 1)[1], 1)[0]
                self.assertIn(f'LUDUS_TIDY_JOBS: "{workers}"', section)
                if job == "macos-compile":
                    # This job's commands live in its candidate-owned check plan.
                    command = next(check.run for check in load_macos_native_plan() if check.title == step)
                else:
                    command = section.split(f"- name: {step}\n", 1)[1].split("\n      - ", 1)[0]
                self.assertIn(f"./scripts/check {preset} --tidy-sources", command)
                self.assertNotIn("out/host-tools/bin/clang-tidy", command)

    def test_check_routes_listed_sources_without_running_other_checks(self):
        args = engine.make_parser().parse_args(
            ["check", "macos-clang-development", "--tidy-sources", "apps/editor/src/a.cpp", "apps/editor/src/b.cpp"])
        self.assertEqual(args.tidy_sources, ["apps/editor/src/a.cpp", "apps/editor/src/b.cpp"])
        with patch.object(engine, "repo_root", return_value=self.root), \
                patch.object(engine, "ensure_bootstrap_for_preset") as bootstrap, \
                patch.object(engine, "run_format_check") as formatting, \
                patch.object(engine, "run_tidy") as tidy, \
                patch.object(engine, "run_tidy_sources") as listed:
            self.assertEqual(engine.command_check(args), 0)
        bootstrap.assert_called_once_with(self.root, "macos-clang-development")
        listed.assert_called_once_with(self.root, "macos-clang-development",
                                       ["apps/editor/src/a.cpp", "apps/editor/src/b.cpp"])
        formatting.assert_not_called()
        tidy.assert_not_called()

    def test_missing_worker_result_cannot_pass(self):
        with patch.dict(os.environ, {}, clear=True), patch.object(engine, "ThreadPoolExecutor") as pool:
            pool.return_value.__enter__.return_value.map.return_value = []
            with self.assertRaisesRegex(engine.EngineError, "omitted required"):
                engine.run_analysis_commands(self.root, [["tidy", "source.cpp"]])
            pool.assert_called_once_with(max_workers=1)


class BrowserAnalysisTests(unittest.TestCase):
    def test_only_explicit_owned_generated_file_is_analyzed(self):
        root = Path("/tmp/browser-analysis").resolve()
        sources = [root / "out/script-interaction/cooked/bindings.cpp", root / "out/vendor.cpp"]
        entries = [{"file": str(source), "command": f"em++ -c {source} -o object.o"}
                   for source in sources]
        commands = web_build.analysis_commands(root, entries, CLANG_TIDY, root / "sysroot",
                                              owned_generated=(sources[0],))
        self.assertEqual([command[2] for command in commands], [str(sources[0])])

    def test_owns_engine_apps_and_probes_but_not_vendor_or_generated_sources(self):
        root = Path("/tmp/browser-analysis").resolve()
        sources = ["modules/audio/src/audio.cpp", "apps/smoke/main.cpp", "tools/web-rhi-probe/main.cpp",
                   "tests/sdk_consumer/strings.cpp", "third_party/yyjson/yyjson.c", "out/generated.cpp",
                   "modules-other/file.cpp"]
        entries = [{"file": name, "directory": str(root),
                    "command": f"em++ -std=c++23 --use-port=emdawnwebgpu -DWEB=1 -c {name} -o object.o"}
                   for name in sources]
        commands = web_build.analysis_commands(root, entries, CLANG_TIDY, root / "sysroot")
        self.assertEqual([command[2] for command in commands], [str(root / source) for source in sources[:4]])
        for command in commands:
            self.assertIn("--warnings-as-errors=*", command)
            self.assertIn("--target=wasm32-unknown-emscripten", command)
            self.assertIn("-DWEB=1", command)
            self.assertIn("-std=c++23", command)
            self.assertNotIn("-frelaxed-template-template-args", command)
            self.assertNotIn("object.o", command)
            self.assertNotIn("-c", command)
            self.assertNotIn("--use-port=emdawnwebgpu", command)

    def test_audio_worker_setting_reaches_clang_as_shared_memory_features(self):
        root = Path("/tmp/browser-analysis").resolve()
        source = str(root / "apps/browser_audio/main.cpp")
        entries = [{"file": source, "arguments": ["em++", "-sWASM_WORKERS=1", "-c", source]}]
        command = web_build.analysis_commands(root, entries, CLANG_TIDY, root / "sysroot")[0]
        self.assertNotIn("-sWASM_WORKERS=1", command)
        for flag in ("-matomics", "-mbulk-memory", "-D__EMSCRIPTEN_SHARED_MEMORY__=1",
                     "-D__EMSCRIPTEN_WASM_WORKERS__=1"):
            self.assertIn(flag, command)

    def test_argument_arrays_and_paths_with_spaces_are_preserved(self):
        root = Path("/tmp/browser project").resolve()
        source = str(root / "modules/base/src/main.cpp")
        entries = [{"file": source, "arguments": ["em++", "-I", str(root / "include"), "-c", source, "-o", "main.o"]}]
        command = web_build.analysis_commands(root, entries, CLANG_TIDY, root / "sysroot")[0]
        self.assertEqual(command[2], source)
        self.assertIn(str(root / "include"), command)


class BuildAnalyzerBootstrapTests(unittest.TestCase):
    def test_include_profile_preserves_bodies_and_rejects_changed_anchors(self):
        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary)
            files = (
                ("enkiTS/TaskScheduler.cpp", '#include "TaskScheduler.h"\n'),
                ("llvm-Demangle/include/Utility.h", '#include "StringView.h"\n'),
                ("llvm-Demangle/include/ItaniumDemangle.h", '#include "DemangleConfig.h"\n'),
            )
            for name, anchor in files:
                path = source / "src/external" / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text("// upstream license\n" + anchor + "// unchanged body\n")
            engine.prepare_clang_build_analyzer_includes(source)
            patched = {name: (source / "src/external" / name).read_text() for name, _ in files}
            engine.prepare_clang_build_analyzer_includes(source)
            for name, anchor in files:
                text = (source / "src/external" / name).read_text()
                self.assertEqual(text, patched[name])
                self.assertTrue(text.startswith("// upstream license\n" + anchor))
                self.assertTrue(text.endswith("// unchanged body\n"))
            path = source / "src/external" / files[0][0]
            for changed in ("unrecognized source", files[0][1] * 2,
                            patched[files[0][0]].replace("#include <cstdlib>\n", "")):
                path.write_text(changed)
                with self.assertRaisesRegex(engine.EngineError, "include profile no longer matches"):
                    engine.prepare_clang_build_analyzer_includes(source)

    def test_an_older_cached_binary_cannot_satisfy_the_current_pin(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            old = root / "out/host-tools/clang-build-analyzer/build/ClangBuildAnalyzer"
            old.parent.mkdir(parents=True)
            old.write_bytes(b"old analyzer")
            source = engine.clang_build_analyzer_dir(root)
            source.mkdir(parents=True)
            (source / "CMakeLists.txt").touch()
            binary = engine.clang_build_analyzer_binary(root)

            def build(command, **kwargs):
                if "--build" in command:
                    binary.write_bytes(b"current analyzer")

            with patch.object(engine, "run", side_effect=build) as run, \
                    patch.object(engine, "prepare_clang_build_analyzer_includes"):
                self.assertEqual(engine.ensure_clang_build_analyzer(root), binary)
                self.assertEqual(binary.read_bytes(), b"current analyzer")
                self.assertEqual(old.read_bytes(), b"old analyzer")
                self.assertEqual(run.call_count, 2)
                self.assertEqual(engine.ensure_clang_build_analyzer(root), binary)
                self.assertEqual(run.call_count, 2)


class BuildBudgetRunnerSpeedTests(unittest.TestCase):
    """The budget gate compares timings at the reference run's speed (ADR 0005)."""

    PRESET = "linux-clang-development"
    # Batch 51759136919: compilations, frontend seconds and reference header averages on a slow runner.
    COMPILATIONS = 1301
    FRONTEND_SECONDS = 644.5
    SLOW_HEADERS = (148, 54, 40, 34)
    BASELINE_HEADERS = (111, 40, 25, 26)

    @staticmethod
    def analysis(root: Path, frontend_s: float, standard: tuple[int | None, ...], header_ms: int,
                 compilations: int = COMPILATIONS) -> str:
        # Include counts from CI run 40639240762; a None average leaves that header out, as when it
        # falls out of the list.
        string_ms, span_ms, view_ms, array_ms = standard
        lines = ["**** Time summary:", f"Compilation ({compilations} times):", f"  Parsing (frontend):          {frontend_s:.1f} s",
                 "", "**** Expensive headers:"]
        for name, count, avg_ms in (("string", 348, string_ms), ("span", 424, span_ms), ("array", 425, array_ms),
                                    ("string_view", 455, view_ms)):
            if avg_ms is not None:
                lines.append(f"{avg_ms * count} ms: /usr/include/c++/14/{name} (included {count} times, avg {avg_ms} ms), "
                             "included via:")
        lines.append(f"{header_ms * 46} ms: {root}/modules/graphics/renderer/include/ludus/graphics/renderer/environment.hpp "
                     f"(included 46 times, avg {header_ms} ms), included via:")
        lines += ["", "**** Done", ""]
        return "\n".join(lines)

    @staticmethod
    def compilation_budget() -> int:
        return engine.load_build_budget(engine.repo_root())["frontend_ms_per_compilation"]

    def check(self, frontend_s: float, standard: tuple[int | None, ...], header_ms: int = 600,
              compilations: int = COMPILATIONS) -> str:
        committed = engine.load_build_budget(engine.repo_root())
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "config").mkdir()
            (root / "config/build_budget.json").write_text(json.dumps(committed), encoding="utf-8")
            profile = root / "out/profile"
            profile.mkdir(parents=True)
            (profile / f"{self.PRESET}-analysis.txt").write_text(
                self.analysis(root, frontend_s, standard, header_ms, compilations), encoding="utf-8")
            (profile / f"{self.PRESET}-profile.json").write_text("{}\n", encoding="utf-8")
            output = io.StringIO()
            with patch.object(engine, "repo_root", return_value=root), contextlib.redirect_stdout(output):
                try:
                    engine.command_check_build_budget(engine.argparse.Namespace(preset=None, profile=False))
                except engine.EngineError as error:
                    return f"FAILED\n{output.getvalue()}{error}"
            return "PASSED\n" + output.getvalue()

    def test_a_slow_runner_passes_the_unchanged_graph(self):
        result = self.check(self.FRONTEND_SECONDS, self.SLOW_HEADERS)
        self.assertTrue(result.startswith("PASSED"), result)
        self.assertIn("budgets compare timings divided by 1.37", result)
        self.assertRegex(result, r"\[OK\] frontend parsing per compilation: 495 ms, 36\d ms normalized")
        self.assertRegex(result, r"total 644\.5 s, 47\d\.\d s normalized over 1301 compilations")

    def test_more_files_at_the_same_cost_pass_and_costlier_files_fail(self):
        budget_ms = self.compilation_budget()
        for compilations in (self.COMPILATIONS, 3 * self.COMPILATIONS):
            affordable = self.check(budget_ms * 0.96 * compilations / 1000, self.BASELINE_HEADERS, 600, compilations)
            self.assertTrue(affordable.startswith("PASSED"), affordable)
            costly = self.check(budget_ms * 1.04 * compilations / 1000, self.BASELINE_HEADERS, 600, compilations)
            self.assertTrue(costly.startswith("FAILED"), costly)
            self.assertIn("[OVER] frontend parsing per compilation:", costly)
            self.assertIn(f"measured) exceeds budget {budget_ms} ms", costly)

    def test_a_report_without_a_compilation_count_fails(self):
        result = self.check(self.FRONTEND_SECONDS, self.SLOW_HEADERS, 600, 0)
        self.assertTrue(result.startswith("FAILED"), result)
        self.assertIn("no compilation count and frontend time", result)

    def test_a_heavy_header_fails_after_normalization(self):
        result = self.check(240.0, (111, 40, 25, 26), header_ms=2400)
        self.assertTrue(result.startswith("FAILED"), result)
        self.assertIn("[OVER] modules/graphics/renderer/include/ludus/graphics/renderer/environment.hpp", result)

    def test_a_slow_runner_passes_when_a_cheap_reference_header_drops_out(self):
        # As in run 41110487152, where <string_view> fell out of the listed headers.
        string_ms, span_ms, _view_ms, array_ms = self.SLOW_HEADERS
        result = self.check(self.FRONTEND_SECONDS, (string_ms, span_ms, None, array_ms))
        self.assertTrue(result.startswith("PASSED"), result)
        self.assertIn("3 reference headers parsed 1.3", result)
        self.assertIn("[OK] frontend parsing per compilation: 495 ms", result)

    def test_missing_or_implausible_reference_uses_raw_timings(self):
        measured_seconds = self.compilation_budget() * 1.04 * self.COMPILATIONS / 1000
        reference = engine.load_build_budget(engine.repo_root())["runner_speed_reference"]
        headers = engine.parse_expensive_headers(
            self.analysis(Path("/work"), 240.0, (111, 40, 25, 26), 300))
        factor, _note = engine.measure_runner_speed(headers, reference)
        self.assertAlmostEqual(factor, 1.0, delta=0.01)
        # A cheap reference header can drop out of the top-ten list; the rest still measure speed.
        without_view = [entry for entry in headers if not entry[0].endswith("/string_view")]
        factor, note = engine.measure_runner_speed(without_view, reference)
        self.assertAlmostEqual(factor, 1.0, delta=0.01)
        self.assertIn("3 reference headers", note)
        only_string = [entry for entry in headers if entry[0].endswith("/string") or "/c++/" not in entry[0]]
        factor, note = engine.measure_runner_speed(only_string, reference)
        self.assertIsNone(factor)
        self.assertIn("at least 2 required", note)
        self.assertIn("/usr/include/c++/14/array", note)
        implausible = engine.parse_expensive_headers(self.analysis(Path("/work"), 240.0, (999, 400, 250, 260), 300))
        factor, note = engine.measure_runner_speed(implausible, reference)
        self.assertIsNone(factor)
        self.assertIn("outside", note)
        result = self.check(measured_seconds, (999, 400, 250, 260))
        self.assertTrue(result.startswith("FAILED"), result)
        self.assertIn("comparing raw timings", result)


class ShaderBootstrapCacheTests(unittest.TestCase):
    def test_relocated_verified_tool_needs_no_download_or_cmake_build(self):
        script = Path(engine.__file__).resolve().parents[2] / "scripts/bootstrap-spirv-cross"
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            copy = root / "scripts/bootstrap-spirv-cross"
            copy.parent.mkdir()
            copy.write_bytes(script.read_bytes())
            binary = root / "out/shader-tools/spirv-cross/bin/spirv-cross"
            binary.parent.mkdir(parents=True)
            binary.write_bytes(b"verified translator")
            (binary.parent.parent / "LICENSE").touch()
            archive = root / "out/shader-tools/spirv-cross-src/spirv-cross.tar.gz"
            archive.parent.mkdir()
            archive.write_bytes(b"verified source archive")
            pin = {"tag": "pinned-tag", "commit": "pinned-revision",
                   "source_sha256": hashlib.sha256(archive.read_bytes()).hexdigest()}
            (root / "config").mkdir()
            (root / "config/spirv_cross_toolchain.json").write_text(json.dumps({"spirv_cross": pin}))
            shutil.copyfile(engine.repo_root() / "config/tool_versions.json", root / "config/tool_versions.json")
            compiler = f"clang version {LLVM_MAJOR}.1.8"
            manifest = {**pin, "compiler": compiler, "binary_sha256": hashlib.sha256(binary.read_bytes()).hexdigest()}
            Path(str(binary) + ".build.json").write_text(json.dumps(manifest))
            namespace = runpy.run_path(str(copy))
            with patch.object(subprocess, "check_output", return_value=compiler + "\n"), \
                    patch.object(subprocess, "run") as build, \
                    patch("urllib.request.urlretrieve") as download, contextlib.redirect_stdout(io.StringIO()):
                namespace["main"]()
            build.assert_not_called()
            download.assert_not_called()
            check = namespace["cached_translator"]
            self.assertFalse(check(binary.parent.parent, {**pin, "commit": "different"}, "clang version 18.1.8"))
            self.assertFalse(check(binary.parent.parent, pin, "Clang 19"))
            binary.write_bytes(b"modified translator")
            self.assertFalse(check(binary.parent.parent, pin, "clang version 18.1.8"))



class BatchWorkflowDefinitionTests(unittest.TestCase):
    """Batches run main's workflow definitions against the develop candidate's sources.

    A page or test that only the workflow names stays missing in every batch until
    promotion, and the batch cannot promote while it fails: R14c added r14c.html
    to the candidate's raster test and to develop's upload list, so every batch
    failed on main's list. The candidate owns its consumer pages and test lists.
    """

    ROOT = Path(__file__).resolve().parents[2]

    def test_web_sdk_consumer_uploads_use_patterns_not_page_lists(self):
        workflow = (self.ROOT / ".github/workflows/webgpu-probe.yml").read_text()
        paths = re.findall(r"(?m)^            (out/build/[a-z0-9-]+-web-sdk/\S+)$", workflow)
        self.assertTrue(paths)
        for path in paths:
            with self.subTest(path=path):
                self.assertRegex(path, r"/\*\.(?:html|js|wasm)$")

    def test_candidate_names_every_sdk_consumer_browser_test_once(self):
        suites = json.loads((self.ROOT / "tests/sdk_consumer/browser-suites.json").read_text())
        listed = [test["script"] for tests in suites.values() for test in tests]
        self.assertEqual(len(listed), len(set(listed)))
        results = [test["results"] for tests in suites.values() for test in tests]
        self.assertEqual(len(results), len(set(results)))
        workflows = "".join(path.read_text() for path in (self.ROOT / ".github/workflows").glob("*.yml"))
        # A job's check plan may run a test too; the candidate owns that plan.
        plans = "".join(path.read_text() for path in (self.ROOT / "scripts/ci").glob("*.py"))
        for script in sorted((self.ROOT / "tests/sdk_consumer").glob("*-browser-test.mjs")):
            with self.subTest(script=script.name):
                # A workflow-named test changes only with main's definitions.
                self.assertNotIn(f"tests/sdk_consumer/{script.name} out/build/", workflows)
                if f"tests/sdk_consumer/{script.name}" not in workflows + plans:
                    self.assertIn(script.name, listed)
        for script in listed:
            self.assertTrue((self.ROOT / "tests/sdk_consumer" / script).is_file(), script)
            self.assertNotIn(f"tests/sdk_consumer/{script}", workflows + plans)

    def test_one_browser_job_runs_every_candidate_renderer_suite(self):
        # The packaged tests and the renderer suites share one job and one runner; the job
        # names only the 'renderer-*' prefix, so a new suite in browser-suites.json needs
        # no workflow change (and no promotion).
        suites = json.loads((self.ROOT / "tests/sdk_consumer/browser-suites.json").read_text())
        workflow = (self.ROOT / ".github/workflows/webgpu-probe.yml").read_text()
        self.assertNotIn("\n  renderer-browser:\n", workflow)
        self.assertNotIn("matrix.suite", workflow)
        job = workflow.split("\n  browser-software-gpu:\n", 1)[1]
        self.assertIn("run-browser-suite.mjs 'renderer-*' out/renderer-web-sdk-consumer", job)
        self.assertIn("run-browser-suite.mjs raster out/raster-web-sdk-consumer", job)
        self.assertTrue(any(name.startswith("renderer-") for name in suites))
        # Each test step still runs after an earlier one fails, once the runner installed.
        steps = re.split(r"\n      - ", job.split("\n    steps:\n", 1)[1])
        tests = [step for step in steps if step.startswith("name: Test") or step.startswith("name: Check")
                 or step.startswith("name: Qualify")]
        self.assertGreaterEqual(len(tests), 6)
        for step in tests:
            with self.subTest(step=step.splitlines()[0]):
                self.assertIn("if: ${{ !cancelled() && steps.runner.outcome == 'success' }}", step)


class MacosAnalysisOrderTests(unittest.TestCase):
    """The macOS job analyzes the development build before its long test checks.

    Batch 44661689378 reached its two-second Metal analysis after 51 minutes of
    tests, so a clang-tidy error failed the batch nearly an hour later than needed.
    """

    def test_development_analysis_precedes_the_first_test_check(self):
        checks = load_macos_native_plan()
        first_test = next(i for i, check in enumerate(checks) if "ctest " in check.run)
        # Analyze checks that read only the development build; the Debug helper's analysis
        # follows the check that configures macos-clang-debug.
        analyses = [(i, check.title) for i, check in enumerate(checks) if check.title.startswith("Analyze ")
                    and "macos-clang-debug" not in check.run]
        self.assertGreaterEqual(len(analyses), 6)
        late = [title for i, title in analyses if i > first_test]
        self.assertEqual(late, [], "run development-build analysis before the macOS test checks")


class BoundedAptInstallTests(unittest.TestCase):
    """Workflow package installs go through the bounded, retrying installer.

    A stalled mirror held the required host-tooling check of #2059 for 37 minutes
    inside a direct apt-get install; without a job timeout it would have waited 6 hours.
    """

    ROOT = Path(__file__).resolve().parents[2]
    INSTALLER = ".github/actions/apt-install/apt-install.sh"

    def test_workflows_do_not_call_apt_get_directly(self):
        direct = re.compile(r"\bapt-get\b[^\n]*\b(?:install|update)\b")
        offending = []
        for path in sorted((self.ROOT / ".github/workflows").glob("*.yml")):
            for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), start=1):
                if direct.search(line) is not None:
                    offending.append(f"{path.name}:{number}: {line.strip()}")
        self.assertEqual(offending, [], f"install packages with bash {self.INSTALLER} <packages>")

    def test_installer_bounds_every_network_attempt(self):
        text = (self.ROOT / self.INSTALLER).read_text(encoding="utf-8")
        self.assertIn("timeout --signal=TERM --kill-after=30s", text)
        self.assertIn("install --download-only", text)
        self.assertIn("apt-get install --no-download", text)

    SOURCE_FILTER = ".github/actions/apt-install/use-required-sources.sh"

    def run_source_filter(self, sources, runner_environment):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            parts = root / "sources.list.d"
            parts.mkdir()
            for name, text in sources.items():
                (parts / name).write_text(text, encoding="utf-8")
            binaries = root / "bin"
            binaries.mkdir()
            sudo = binaries / "sudo"
            sudo.write_text('#!/bin/sh\nexec "$@"\n')
            sudo.chmod(0o755)
            environment = {**os.environ, "PATH": str(binaries) + os.pathsep + os.environ["PATH"],
                           "RUNNER_ENVIRONMENT": runner_environment, "LUDUS_APT_SOURCE_PARTS": str(parts),
                           "LUDUS_APT_SET_ASIDE_SOURCES": str(root / "set-aside")}
            result = subprocess.run(["/bin/bash", str(self.ROOT / self.SOURCE_FILTER)], env=environment,
                                    capture_output=True, text=True, check=True)
            aside = sorted(path.name for path in (root / "set-aside").glob("*"))
            return sorted(path.name for path in parts.iterdir()), aside, result.stdout

    def test_hosted_runner_sets_aside_sources_no_job_installs_from(self):
        """Batch 45920191091: packages.microsoft.com answered 403 and failed every index update."""
        sources = {
            "ubuntu.sources": "Types: deb\nURIs: http://azure.archive.ubuntu.com/ubuntu/\nSuites: noble\n"
                              "URIs: http://security.ubuntu.com/ubuntu\n",
            "ludus-apt.llvm.org.sources": "Types: deb\nURIs: https://apt.llvm.org/noble/\n",
            "microsoft-prod.list": "deb [arch=amd64,armhf,arm64] https://packages.microsoft.com/ubuntu/24.04/prod noble main\n",
            "mixed.list": "deb http://archive.ubuntu.com/ubuntu noble main\ndeb https://ppa.launchpadcontent.net/x/y noble main\n",
            "commented.list": "# deb https://packages.microsoft.com/ubuntu/24.04/prod noble main\n",
            "notes.txt": "deb https://packages.microsoft.com/ubuntu/24.04/prod noble main\n",
        }
        kept, aside, output = self.run_source_filter(sources, "github-hosted")
        self.assertEqual(kept, ["commented.list", "ludus-apt.llvm.org.sources", "notes.txt", "ubuntu.sources"])
        self.assertEqual(aside, ["microsoft-prod.list", "mixed.list"])
        self.assertIn("Set aside unused APT source microsoft-prod.list (packages.microsoft.com)", output)
        # Self-hosted runners and developer machines keep their configuration.
        kept, aside, _ = self.run_source_filter(sources, "self-hosted")
        self.assertEqual(kept, sorted(sources))
        self.assertEqual(aside, [])

    def test_every_hosted_package_update_first_sets_aside_unused_sources(self):
        filter_call = "bash \"$(dirname \"${BASH_SOURCE[0]}\")/use-required-sources.sh\""
        installer = (self.ROOT / self.INSTALLER).read_text(encoding="utf-8")
        self.assertLess(installer.index(filter_call), installer.index("fetch_with_apt 5m update"))
        action = (self.ROOT / ".github/actions/native-setup/action.yml").read_text(encoding="utf-8")
        hosted = action.split("bash /opt/ludus-ci/use-tools.sh", 1)[1].split("        fi\n", 1)[0]
        self.assertLess(hosted.index(f"bash {self.SOURCE_FILTER}"),
                        hosted.index("bash .github/actions/native-setup/install-packages.sh"))


class MacosCrashReportTests(unittest.TestCase):
    """Failed macOS test jobs keep their crash reports.

    Batch 44677372848 lost ludus_editor_tests_2 to SIGTRAP with no stderr, so the log
    could not name the trap; only a macOS crash report records it.
    """

    ROOT = Path(__file__).resolve().parents[2]

    def test_macos_test_jobs_upload_crash_reports_on_failure(self):
        workflow = (self.ROOT / ".github/workflows/ci.yml").read_text(encoding="utf-8")
        for job in ("macos-compile", "macos-sanitizers"):
            with self.subTest(job=job):
                body = workflow.split(f"\n  {job}:\n", 1)[1]
                body = re.split(r"\n  [A-Za-z0-9_-]+:\n", body, maxsplit=1)[0]
                preserve = body.split("      - name: Preserve macOS crash reports\n", 1)
                self.assertEqual(len(preserve), 2, "collect crash reports in this job")
                self.assertTrue(preserve[1].startswith("        if: failure()\n"))
                self.assertIn("Library/Logs/DiagnosticReports", preserve[1])
                upload = body.split("      - name: Upload macOS crash reports\n", 1)
                self.assertEqual(len(upload), 2)
                self.assertTrue(upload[1].startswith("        if: failure()\n"))


class BatchJobCheckPlanTests(unittest.TestCase):
    """The macOS native batch job keeps its commands in a candidate-owned check plan.

    Batches run main's workflow definitions, and a failed step skipped every later
    one: for weeks each batch reached one more macOS step, as hidden failures queued
    behind the last. The runner reports every failure of one run.
    """

    ROOT = Path(__file__).resolve().parents[2]

    def test_macos_native_job_runs_only_its_plan(self):
        workflow = (self.ROOT / ".github/workflows/ci.yml").read_text(encoding="utf-8")
        job = re.split(r"\n  [A-Za-z0-9_-]+:\n", workflow.split("\n  macos-compile:\n", 1)[1], maxsplit=1)[0]
        steps = re.split(r"\n      - ", job.split("\n    steps:\n", 1)[1])
        # Besides setup and the plan runner, only artifact, cache and report steps may run here.
        commands = [step for step in steps if "\n        run:" in step or step.startswith("name:") and " run:" in step]
        runners = [step for step in commands if "scripts/python/ci_checks.py scripts/ci/macos_native.py" in step]
        self.assertEqual(len(runners), 1)
        others = [step.splitlines()[0] for step in commands if step not in runners
                  and "if: always()" not in step and "if: failure()" not in step]
        self.assertEqual(others, [], "put macOS native commands in scripts/ci/macos_native.py")
        self.assertIn("steps.checks.outputs.build == 'success'", job)

    def test_every_check_follows_the_build(self):
        checks = load_macos_native_plan()
        self.assertEqual(checks[0].id, "build")
        # These build or install everything they use, so a failed engine build must not hide them.
        independent = {"threading-races", "project-tooling-cli", "documentation-tools"}
        self.assertEqual({check.id for check in checks[1:] if len(check.needs) == 0}, independent,
                         "a check that does not need the build runs without one")

    def test_short_arm_checks_run_in_the_native_job_and_not_in_batch_jobs_of_their_own(self):
        # Each was a separate macos-15 job that repeated this setup; 18 of 41 such jobs in seven batches found
        # no runner. A batch asks for ARM runners in ci.yml only.
        checks = {check.id: check for check in load_macos_native_plan()}
        for identifier, command in (("threading-races", "-DLUDUS_ENABLE_TSAN=ON"),
                                    ("threading-races", "--label-regex sanitizer-control"),
                                    ("threading-races", "--repeat until-fail:10"),
                                    ("butler-install", "tests/sdk_consumer/verify_butler_install.py"),
                                    ("butler-install", 'module="test_ludus_butler"'),
                                    ("documentation-tools", "scripts/build-api --bootstrap"),
                                    ("documentation-tools", "scripts/check-wiki --documentation-only"),
                                    ("documentation-tools", "scripts/package-docs")):
            with self.subTest(check=identifier, command=command):
                self.assertIn(command, checks[identifier].run)
                self.assertIsNotNone(checks[identifier].timeout_minutes)
        # The saved setup choices of the native job would add the Editor to the race-detection build.
        self.assertIn("-DLUDUS_USE_INIT_OPTIONS=OFF", checks["threading-races"].run)
        workflows = self.ROOT / ".github/workflows"
        batch = (workflows / "batch-ci.yml").read_text(encoding="utf-8")
        self.assertNotIn("batch_platform: macos", batch)
        self.assertNotRegex(batch, r"batch_macos_tools_runner: macos-15\n")
        butler = (workflows / "project-sdk.yml").read_text(encoding="utf-8")
        self.assertIn("|| inputs.batch_sha && '[\"ubuntu-24.04\", \"macos-15-intel\"]' ||", butler)
        # Runs outside batches use the same commands instead of a second copy.
        for name, identifier in (("threading-platforms.yml", "threading-races"), ("wiki.yml", "documentation-tools")):
            with self.subTest(workflow=name):
                self.assertIn(f"scripts/python/ci_checks.py scripts/ci/macos_native.py --only {identifier}\n",
                              (workflows / name).read_text(encoding="utf-8"))
        native = (workflows / "ci.yml").read_text(encoding="utf-8")
        job = re.split(r"\n  [A-Za-z0-9_-]+:\n", native.split("\n  macos-compile:\n", 1)[1], maxsplit=1)[0]
        self.assertIn("name: threading-macos-tsan", job)

    def test_hair_skin_bust_qualifies_from_the_installed_sdk_and_uploads_its_evidence(self):
        # Issue 1400: the standalone hair/skin game ran only locally while its composite action
        # had no caller. The plan owns the command; the workflow uploads the evidence directory.
        check = next(check for check in load_macos_native_plan() if check.id == "hair-skin-bust")
        self.assertEqual(check.needs, ("sdk-install",))
        self.assertIsNotNone(check.timeout_minutes)
        self.assertIn("tests/sdk_consumer/hair_skin_bust/verify.py", check.run)
        self.assertIn("--sdk out/install/macos-clang-development", check.run)
        self.assertIn("--editor out/build/macos-clang-development/apps/editor/ludus_editor_tests", check.run)
        self.assertIn("--evidence out/hair-skin-bust", check.run)
        # Pinned analysis packages in the check's own environment, not the shared host-tools venv.
        self.assertRegex(check.run, r"pip install numpy==\S+ Pillow==\S+")
        self.assertNotIn("out/host-tools/venv/bin/python -m pip", check.run)
        workflow = (self.ROOT / ".github/workflows/ci.yml").read_text(encoding="utf-8")
        job = re.split(r"\n  [A-Za-z0-9_-]+:\n", workflow.split("\n  macos-compile:\n", 1)[1], maxsplit=1)[0]
        upload = next(step for step in re.split(r"\n      - ", job) if "path: out/hair-skin-bust/" in step)
        self.assertIn("if: always()", upload)
        self.assertIn("uses: actions/upload-artifact@", upload)

    def test_every_composite_action_has_a_caller(self):
        # An action no workflow uses looks like CI coverage that does not exist.
        github = self.ROOT / ".github"
        sources = {path: path.read_text(encoding="utf-8") for path in sorted(github.rglob("*.yml"))}
        for action in sorted((github / "actions").glob("*/action.yml")):
            reference = f"./.github/actions/{action.parent.name}"
            callers = [path for path, text in sources.items()
                       if path.parent != action.parent and re.search(re.escape(reference) + r"(?![\w-])", text)]
            with self.subTest(action=action.parent.name):
                self.assertTrue(callers, f"no workflow or action uses {reference}")


class MacosReferencePlanTests(unittest.TestCase):
    """The CPU/GPU reference oracle and wave-graph template cases run in their own macOS job, exactly once."""

    ROOT = Path(__file__).resolve().parents[2]
    PREFIX = "'^(ludus_renderer_reference|ludus_wave_graph_pixels): '"

    def test_reference_cases_move_from_the_native_plan_to_the_reference_plan(self):
        native = {check.id: check for check in load_macos_native_plan()}
        reference = {check.id: check for check in
                     ci_checks.load_plan(self.ROOT / "scripts/ci/macos_reference.py")}
        self.assertIn(f"--exclude-regex {self.PREFIX}", native["native-tests"].run)
        self.assertIn(f"--tests-regex {self.PREFIX}", reference["reference-tests"].run)
        # Only a Metal compiler-service failure reruns, once, in a new process, in both jobs. The junit
        # report keeps the path the timeout headroom check reads.
        for check, junit in ((reference["reference-tests"], "macos-reference-tests.xml"),
                             (native["native-tests"], "macos-native-tests.xml")):
            self.assertIn("scripts/python/ctest_rerun_compiler_failures.py", check.run)
            self.assertIn(f'--junit "$RUNNER_TEMP/{junit}"', check.run)
        self.assertEqual(list(reference)[0], "build")
        self.assertIn("--target ludus_renderer_render_tests ludus_wave_graph_tests", reference["build"].run)
        # Same configure as the native job, so both use one compiler cache.
        configure = native["build"].run.split("out/host-tools/venv/bin/cmake --build", 1)[0]
        self.assertTrue(reference["build"].run.startswith(configure))

    def test_nightly_sanitizer_suites_run_without_sanitizers_in_every_batch(self):
        suites = ctest_shard.read_suites(self.ROOT / "config/nightly_sanitizer_suites.txt")
        self.assertEqual(suites, sorted(suites))
        reference = {check.id: check for check in
                     ci_checks.load_plan(self.ROOT / "scripts/ci/macos_reference.py")}["reference-tests"].run
        cmake = (self.ROOT / "modules/graphics/renderer/CMakeLists.txt").read_text(encoding="utf-8")
        nightly = {check.id: check for check in
                   ci_checks.load_plan(self.ROOT / "scripts/ci/nightly_sanitizers.py")}
        batch = re.search(r"--tests-regex '([^']+)'", reference).group(1)
        for suite in suites:
            with self.subTest(suite=suite):
                # Without a batch run, moving the suite would remove it from promotion entirely.
                self.assertRegex(f"{suite}: case", batch)
                # A renamed suite would leave the nightly job nothing to select.
                prefix = f'TEST_PREFIX "{suite}: "'
                self.assertIn(prefix, cmake)
                executable = re.findall(r"catch_discover_tests\((\w+)", cmake.split(prefix, 1)[0])[-1]
                self.assertIn(f" {executable} ", nightly["build"].run)
        self.assertEqual(nightly["tests"].needs, ("controls", "select"))

    def test_offline_tools_read_the_reference_captures_back(self):
        plan = {check.id: check for check in ci_checks.load_plan(self.ROOT / "scripts/ci/macos_reference.py")}
        directory = plan["reference-tests"].env["LUDUS_REFERENCE_HDR_DIRECTORY"]
        self.assertIn('mkdir -p "$LUDUS_REFERENCE_HDR_DIRECTORY"', plan["reference-tests"].run)
        for tool in ("reference-hdr", "compare-render"):
            with self.subTest(tool=tool):
                self.assertIn(f"scripts/python/check_reference_hdr.py {tool} ", plan[tool].run)
                self.assertIn(f'--directory "{directory}"', plan[tool].run)
                # A failed reference case must not hide the result for the files that were saved.
                self.assertEqual(plan[tool].needs, ("build",))
        # Without the coverage check, skipped optical cases would leave a passing comparison of geometric files.
        self.assertIn("--require-gpu-settings", plan["compare-render"].run)
        # compare-render reports a skip without them, which this job must not accept.
        self.assertIn("pip install numpy Pillow", plan["compare-render"].run)

    def test_reference_job_runs_its_plan_and_never_saves_the_shared_cache(self):
        workflow = (self.ROOT / ".github/workflows/ci.yml").read_text(encoding="utf-8")
        job = re.split(r"\n  [A-Za-z0-9_-]+:\n", workflow.split("\n  macos-reference:\n", 1)[1], maxsplit=1)[0]
        self.assertIn("scripts/python/ci_checks.py scripts/ci/macos_reference.py", job)
        self.assertIn("cache-variant: native", job)
        self.assertNotIn("actions/cache/save", job)
        gate = re.split(r"\n  [A-Za-z0-9_-]+:\n", workflow.split("\n  linux:\n", 1)[1], maxsplit=1)[0]
        needs = re.search(r"(?m)^    needs: \[(.*)\]$", gate)
        self.assertIsNotNone(needs)
        self.assertIn("macos-reference", [name.strip() for name in needs.group(1).split(",")])


class LinuxVulkanPlanTests(unittest.TestCase):
    """The Vulkan pixel programs run in two Linux jobs, which report each failing program."""

    ROOT = Path(__file__).resolve().parents[2]

    def read_job(self, name):
        workflow = (self.ROOT / ".github/workflows/ci.yml").read_text(encoding="utf-8")
        return re.split(r"\n  [A-Za-z0-9_-]+:\n", workflow.split(f"\n  {name}:\n", 1)[1], maxsplit=1)[0]

    def test_job_runs_only_its_plan_and_never_saves_the_development_caches(self):
        job = self.read_job("vulkan-pixels")
        steps = re.split(r"\n      - ", job.split("\n    steps:\n", 1)[1])
        commands = [step for step in steps if "\n        run:" in step and "if: always()" not in step]
        self.assertEqual(len(commands), 1, "put Vulkan pixel commands in scripts/ci/linux_vulkan.py")
        self.assertIn("scripts/python/ci_checks.py scripts/ci/linux_vulkan.py", commands[0])
        self.assertIn("compiler-cache-writer: 'false'", job)
        self.assertIn("conan-cache-writer: 'false'", job)
        self.assertNotIn("VK_LAYER_KHRONOS_validation out/build", self.read_job("development"))
        needs = re.search(r"(?m)^    needs: \[(.*)\]$", self.read_job("linux"))
        self.assertIsNotNone(needs)
        self.assertIn("vulkan-pixels", [name.strip() for name in needs.group(1).split(",")])

    def test_a_program_failure_does_not_hide_the_others(self):
        checks = {check.id: check for check in load_linux_vulkan_plan()}
        setup = {"sdk-install", "shader-tools", "build", "renderer-build", "raster-consumers", "renderer-consumers"}
        for check in checks.values():
            with self.subTest(check=check.id):
                self.assertLessEqual(set(check.needs), setup, "a program must not depend on another program")
        # The SDK installs before the tools exist: a tree that knows them builds every GPU test.
        order = list(checks)
        self.assertLess(order.index("sdk-install"), order.index("shader-tools"))
        # The longest suite runs last, so a stopped batch has the other results.
        self.assertEqual(order[-1], "renderer-pixels")

    def test_two_jobs_run_every_renderer_case_once(self):
        shards = []
        for name in ("vulkan-pixels", "vulkan-renderer"):
            job = self.read_job(name)
            self.assertIn("      RENDERER_SHARDS: '2'\n", job)
            shards.append(re.search(r"(?m)^      RENDERER_SHARD: '(\d)'$", job).group(1))
        self.assertEqual(shards, ["0", "1"])
        checks = {check.id: check for check in load_linux_vulkan_plan()}
        program = checks["renderer-pixels"].run.split(" 2>&1", 1)[0]
        # Batches on a main without the second job set no shard, so that job must run every case.
        for environment, expected in (({}, ["1", "0"]), ({"RENDERER_SHARDS": "2", "RENDERER_SHARD": "1"}, ["2", "1"])):
            with self.subTest(environment=environment):
                arguments = program.replace(program.split(" ", 1)[0], "printf '%s\\n'", 1)
                result = subprocess.run([*ci_checks.SHELL, arguments], env={"PATH": os.environ["PATH"], **environment},
                                        capture_output=True, text=True, check=True)
                self.assertEqual(result.stdout.split(), ["--shard-count", expected[0], "--shard-index", expected[1]])

    def test_the_renderer_job_selects_checks_that_need_nothing_else(self):
        job = self.read_job("vulkan-renderer")
        self.assertIn("scripts/python/ci_checks.py scripts/ci/linux_vulkan.py", job)
        self.assertIn("compiler-cache-writer: 'false'", job)
        self.assertIn("conan-cache-writer: 'false'", job)
        selected = re.findall(r"--only (\S+)", job)
        checks = {check.id: check for check in load_linux_vulkan_plan()}
        self.assertEqual(selected[-1], "renderer-pixels")
        for identifier in selected:
            # The runner assumes an unselected need has succeeded, which would hide a missing build.
            self.assertLessEqual(set(checks[identifier].needs), set(selected), identifier)
        needs = re.search(r"(?m)^    needs: \[(.*)\]$", self.read_job("linux"))
        self.assertIn("vulkan-renderer", [name.strip() for name in needs.group(1).split(",")])

    def test_validated_programs_reject_validation_messages_and_missing_text(self):
        source = next(check for check in load_linux_vulkan_plan() if check.id == "render-graph").run
        program, checks = source.split("\n", 1)
        log = program.rsplit("tee ", 1)[1]
        cases = (("All tests passed", 0), ("All tests passed\nVUID-example", 1), ("Validation Error: x", 1),
                 ("All tests passed (1 skipped)", 1), ("test cases: 1", 1))
        for text, status in cases:
            with self.subTest(text=text), tempfile.TemporaryDirectory() as directory:
                (Path(directory) / "out").mkdir()
                (Path(directory) / log).write_text(text + "\n")
                result = subprocess.run([*ci_checks.SHELL, checks], cwd=directory, capture_output=True, check=False)
                self.assertEqual(result.returncode, status)

    def test_the_precompiled_header_job_keeps_no_compiler_cache(self):
        # Its cache was 2.1 of the repository's 10 GB and saved a few minutes of one short job.
        job = self.read_job("pch")
        self.assertIn("compiler-cache: 'false'", job)
        self.assertNotIn("cache-variant:", job)


class LinuxDevelopmentPlanTests(unittest.TestCase):
    """The Development and SDK job reports every failure instead of stopping at the first."""

    ROOT = Path(__file__).resolve().parents[2]

    def transitive_needs(self, checks, identifier):
        needs = set(checks[identifier].needs)
        for need in checks[identifier].needs:
            needs |= self.transitive_needs(checks, need)
        return needs

    def test_job_runs_only_its_plan(self):
        workflow = (self.ROOT / ".github/workflows/ci.yml").read_text(encoding="utf-8")
        job = re.split(r"\n  [A-Za-z0-9_-]+:\n", workflow.split("\n  development:\n", 1)[1], maxsplit=1)[0]
        steps = re.split(r"\n      - ", job.split("\n    steps:\n", 1)[1])
        commands = [step for step in steps if "\n        run:" in step and "if: always()" not in step]
        self.assertEqual(len(commands), 1, "put Development and SDK commands in scripts/ci/linux_development.py")
        self.assertIn("scripts/python/ci_checks.py scripts/ci/linux_development.py", commands[0])
        # The browser checks need the pinned Node, so its setup comes before the plan.
        self.assertLess(job.index("actions/setup-node@"), job.index("ci_checks.py"))
        outputs = set(re.findall(r"steps\.checks\.outputs\.([\w-]+)", job))
        self.assertEqual(outputs, {"script-provider"})
        self.assertLessEqual(outputs, {check.id for check in load_linux_development_plan()})

    def test_a_failed_test_or_scripting_stage_does_not_hide_the_sdk_checks(self):
        # Batch 52199290698: a one-second test hid the broken render-graph package check for a whole batch.
        checks = {check.id: check for check in load_linux_development_plan()}
        self.assertEqual(list(checks)[0], "build")
        stages = {"luau-probe", "script-interaction", "script-session", "script-provider", "visual-sequence"}
        for check in checks.values():
            with self.subTest(check=check.id):
                self.assertNotIn("development-tests", check.needs)
        for identifier in ("development-tests", "sdk-install", "relocated-sdk", "shader-contracts", "wayland-lifecycle",
                           "render-callbacks", "render-graph-packages", "render-graph-execution",
                           "render-graph-browser", "reference-scene-sanitized", "cornell-box"):
            with self.subTest(check=identifier):
                self.assertEqual(self.transitive_needs(checks, identifier) & stages, set())
        # Without script-provider the installed SDK has no Behavior component to check.
        for identifier in ("behavior-sdk", "behavior-optional"):
            self.assertEqual(checks[identifier].needs, ("sdk-install", "script-provider"))

    def test_the_sdk_installs_before_the_shader_tools_with_fixed_options(self):
        checks = {check.id: check for check in load_linux_development_plan()}
        order = list(checks)
        self.assertLess(order.index("sdk-install"), order.index("shader-tools"))
        self.assertIn("-DLUDUS_WARNINGS_AS_ERRORS=ON -DLUDUS_COMPILED_LOG_LEVEL=2", checks["sdk-install"].run)


class EditorReferenceComputeRegistrationTests(unittest.TestCase):
    """Editor shards exclude [reference-compute], so each such case needs its own CTest."""

    ROOT = Path(__file__).resolve().parents[2]

    def registered_tag_filters(self, cmake: str) -> list[set[str]]:
        """Tag-only alternatives of each `add_test(... COMMAND ludus_editor_tests "<filter>")`."""
        filters = []
        for expression in re.findall(r'COMMAND ludus_editor_tests\s+"([^"]+)"', cmake):
            for alternative in expression.split(","):
                tags = re.findall(r"\[[^\]]+\]", alternative)
                if tags != [] and "".join(tags) == alternative.strip():
                    filters.append(set(tags))
        return filters

    def test_every_reference_compute_case_has_a_registered_test(self):
        # The saved-World project-provider capture (#1310) never ran in a batch: no CTest selected it.
        cmake = (self.ROOT / "apps/editor/CMakeLists.txt").read_text(encoding="utf-8")
        shard_filter = re.search(r'set\(editor_shard_filter "([^"]*)"\)', cmake)
        self.assertIsNotNone(shard_filter)
        self.assertIn("~[reference-compute]", shard_filter.group(1))
        filters = self.registered_tag_filters(cmake)
        case = re.compile(r'TEST_CASE\(((?:\s*"(?:[^"\\]|\\.)*")+)\s*,\s*"([^"]*)"', re.S)
        reference_cases = []
        unregistered = []
        for path in sorted((self.ROOT / "apps/editor/tests").rglob("*.cpp")):
            for name, tag_text in case.findall(path.read_text(encoding="utf-8")):
                tags = set(re.findall(r"\[[^\]]+\]", tag_text))
                if "[reference-compute]" not in tags or "[." in tag_text:
                    continue
                reference_cases.append(name)
                if not any(selected <= tags for selected in filters):
                    unregistered.append(f"{path.name}: {name.strip()}")
        self.assertGreater(len(reference_cases), 0)
        self.assertEqual(unregistered, [], "add an add_test for these cases beside ludus_editor_reference_*")


class GpuDeviceLaneTests(unittest.TestCase):
    """The physical GPU suite lane admits only trusted main runs of its own workflow (issue #2970)."""

    ROOT = Path(__file__).resolve().parents[2]
    WORKFLOW_REF = "The-Ludus-Project/Ludus/.github/workflows/{name}@{ref}"

    def run_hook(self, hook: str, overrides: dict) -> subprocess.CompletedProcess:
        accepted = {"GITHUB_REPOSITORY": "The-Ludus-Project/Ludus", "GITHUB_REF": "refs/heads/main",
                    "GITHUB_EVENT_NAME": "schedule",
                    "GITHUB_WORKFLOW_REF": self.WORKFLOW_REF.format(name="gpu-device.yml", ref="refs/heads/main")}
        values = {**accepted, **overrides}
        environment = {key: value for key, value in os.environ.items() if not key.startswith("GITHUB_")}
        environment.update({key: value for key, value in values.items() if value is not None})
        return subprocess.run([str(self.ROOT / hook)], env=environment, capture_output=True, text=True, check=False)

    def test_gpu_hook_admits_only_scheduled_or_dispatched_main_runs_of_gpu_device(self):
        hook = "tools/ci/gpu-runner-job-started.sh"
        self.assertTrue(os.access(self.ROOT / hook, os.X_OK), "the hook must be executable")
        pull_request = self.WORKFLOW_REF.format(name="gpu-device.yml", ref="refs/pull/7/merge")
        cases = {
            "schedule": ({}, 0),
            "dispatch": ({"GITHUB_EVENT_NAME": "workflow_dispatch"}, 0),
            "pull request": ({"GITHUB_EVENT_NAME": "pull_request", "GITHUB_REF": "refs/pull/7/merge",
                              "GITHUB_WORKFLOW_REF": pull_request}, 1),
            "pull request event only": ({"GITHUB_EVENT_NAME": "pull_request_target"}, 1),
            "push": ({"GITHUB_EVENT_NAME": "push"}, 1),
            "branch": ({"GITHUB_REF": "refs/heads/feature",
                        "GITHUB_WORKFLOW_REF": self.WORKFLOW_REF.format(name="gpu-device.yml",
                                                                        ref="refs/heads/feature")}, 1),
            "ci workflow": ({"GITHUB_WORKFLOW_REF": self.WORKFLOW_REF.format(name="ci.yml",
                                                                             ref="refs/heads/main")}, 1),
            "performance workflow": ({"GITHUB_WORKFLOW_REF": self.WORKFLOW_REF.format(
                name="performance.yml", ref="refs/heads/main")}, 1),
            "fork": ({"GITHUB_REPOSITORY": "someone/Ludus"}, 1),
            "unset": ({"GITHUB_WORKFLOW_REF": None}, 1),
        }
        for name, (overrides, expected) in cases.items():
            with self.subTest(case=name):
                completed = self.run_hook(hook, overrides)
                self.assertEqual(completed.returncode, expected, completed.stderr)
                if expected:
                    self.assertIn("ludus-gpu admission: refusing job", completed.stderr)
                else:
                    self.assertIn("ludus-gpu admission: accepted", completed.stdout)

    def test_performance_hook_refuses_the_gpu_workflow(self):
        # Each runner admits exactly one workflow; a shared machine registers one runner per lane.
        completed = self.run_hook("tools/ci/perf-runner-job-started.sh", {})
        self.assertEqual(completed.returncode, 1)
        self.assertIn("refusing job", completed.stderr)

    def test_workflow_runs_only_trusted_main_code_without_credentials(self):
        workflow = (self.ROOT / ".github/workflows/gpu-device.yml").read_text(encoding="utf-8")
        triggers = workflow[workflow.index("\non:\n"):workflow.index("\npermissions:\n")]
        self.assertRegex(triggers, r"\n  schedule:\n")
        self.assertIn("\n  workflow_dispatch:\n", triggers)
        self.assertNotIn("pull_request", workflow)
        self.assertNotIn("push:", triggers)
        self.assertIn("permissions:\n  contents: read\n\nconcurrency:", workflow)
        self.assertNotIn("secrets.", workflow, "the device lane needs no secrets")
        job = workflow[workflow.index("\n  device:\n"):]
        for condition in ("vars.LUDUS_GPU_DEVICE_LANES != ''", "github.ref == 'refs/heads/main'",
                          "github.repository == 'The-Ludus-Project/Ludus'",
                          "(github.event_name == 'schedule' || github.event_name == 'workflow_dispatch')"):
            self.assertIn(condition, job)
        self.assertIn('runs-on: [self-hosted, ludus-gpu, linux, "${{ matrix.gpu_class }}"]', job)
        checkouts = re.findall(r"uses: actions/checkout@\S+\n        with:\n((?:          .*\n)+)", job)
        self.assertEqual(len(checkouts), 2)
        for options in checkouts:
            self.assertIn("persist-credentials: false", options)
        self.assertIn("timeout-minutes:", job)

    def test_workflow_keeps_test_lists_in_the_tested_commit(self):
        # Batches and schedules run main's workflow definitions; the selection travels with the commit.
        workflow = (self.ROOT / ".github/workflows/gpu-device.yml").read_text(encoding="utf-8")
        self.assertNotRegex(workflow, r"ludus_(sdk|rhi|renderer|render_graph|light_transformer)_\w+")
        self.assertNotIn("ctest", workflow)
        self.assertIn("config/gpu_device_lane.json", workflow)
        for step in ("Report device identity and results", "Save report, CTest logs and JUnit results"):
            body = workflow.split(f"      - name: {step}\n", 1)[1]
            self.assertTrue(body.startswith("        if: always()\n"), step)
        self.assertIn("name: gpu-device-${{ matrix.lane }}", workflow)

    def test_lane_stays_outside_pull_requests_batches_and_promotion(self):
        # The device lane must not add pull-request jobs or batch time (#2970).
        workflow = (self.ROOT / ".github/workflows/gpu-device.yml").read_text(encoding="utf-8")
        self.assertNotIn("workflow_run", workflow)
        self.assertNotIn("ludus-batch", workflow)
        self.assertIn("group: ${{ github.workflow }}-${{ github.ref }}", workflow)
        for name in ("batch-ci.yml", "ci.yml", "sdk-publish.yml"):
            with self.subTest(workflow=name):
                self.assertNotIn("gpu-device", (self.ROOT / ".github/workflows" / name).read_text(encoding="utf-8"))


if __name__ == "__main__":
    unittest.main()
