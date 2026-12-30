"""Publication of prebuilt SDKs for promoted main commits (scripts/python/sdk_release.py)."""
from __future__ import annotations

import hashlib
import json
import subprocess
import tempfile
import unittest
import unittest.mock
from pathlib import Path
from types import SimpleNamespace

import sdk_release
from ludus_tools import published_sdk, workflow_steps

ROOT = Path(__file__).resolve().parents[2]
COMMIT = "c" * 40
TOOLCHAINS = {
    platform: {"llvm": "23.1.5", "size": 10, "sha256": "d" * 64,
               "url": f"https://github.com/llvm/llvm-project/releases/download/llvmorg-23.1.5/LLVM-23.1.5-{suffix}.tar.zst"}
    for platform, suffix in (("linux-x64", "Linux-X64"), ("macos-arm64", "macOS-ARM64"))
}


class Completed(SimpleNamespace):
    """A ``subprocess.run`` result."""


class RecordingRunner:
    """Answers ``gh``/``git`` calls from a table and records every command."""

    def __init__(self, *, ancestor: int = 0, release: str = "missing"):
        self.commands: list[list[str]] = []
        self.ancestor = ancestor
        self.release = release

    def __call__(self, command, **_options):
        command = [str(part) for part in command]
        self.commands.append(command)
        if command[:3] == ["git", "-C", command[2]] and "merge-base" in command:
            return Completed(returncode=self.ancestor, stdout="", stderr="")
        if command[:3] == ["gh", "release", "view"]:
            if self.release == "missing":
                return Completed(returncode=1, stdout="", stderr="release not found")
            return Completed(returncode=0, stdout=json.dumps({"isDraft": self.release == "draft"}), stderr="")
        return Completed(returncode=0, stdout="", stderr="")


def write_build(directory: Path, platform: str, flavor: str, *, compiler: str = "23.1.5",
                toolchain: dict | None = None) -> Path:
    name = published_sdk.archive_name(platform, flavor)
    data = f"{platform}-{flavor}".encode()
    (directory / name).write_bytes(data)
    entry = {"platform": platform, "flavor": flavor, "preset": published_sdk.preset_for(platform, flavor),
             "name": name, "size": len(data), "sha256": hashlib.sha256(data).hexdigest(),
             "source_revision": COMMIT, "target_triple": published_sdk.PLATFORMS[platform][1],
             "compiler_id": "Clang", "compiler_version": compiler, "sdk_variant": "variant",
             "toolchain": toolchain or TOOLCHAINS[platform]}
    record = directory / (name + ".json")
    record.write_text(json.dumps(entry))
    return record


class ContractTests(unittest.TestCase):
    def test_published_platforms_are_hosted_and_use_the_generated_runners(self):
        for platform, (runner, triple, family) in published_sdk.PLATFORMS.items():
            with self.subTest(platform=platform):
                self.assertIn(platform, workflow_steps.HOSTED_PLATFORMS)
                self.assertEqual(runner, workflow_steps.runner_for(platform))
                self.assertTrue(platform.startswith(family + "-"))
        self.assertEqual(published_sdk.FLAVORS, ("Development", "Release"))
        self.assertEqual(published_sdk.preset_for("macos-arm64", "Release"), "macos-clang-release")
        self.assertEqual(published_sdk.archive_name("linux-x64", "Development"),
                         "ludus-sdk-linux-x64-development.tar.gz")
        with self.assertRaises(ValueError):
            published_sdk.archive_name("linux-x64", "Debug")
        with self.assertRaises(ValueError):
            published_sdk.tag_for("c1247c05")
        self.assertEqual(published_sdk.download_url(COMMIT, "a.json"),
                         f"https://github.com/The-Ludus-Project/Ludus/releases/download/sdk-{COMMIT}/a.json")

    def test_checked_in_toolchain_pin_is_one_official_patch_of_the_pinned_major(self):
        config = ROOT / sdk_release.TOOLCHAIN_CONFIG
        minimum = json.loads((ROOT / "config/tool_versions.json").read_text())["minimum"]["clang"]
        versions = set()
        for platform in published_sdk.PLATFORMS:
            with self.subTest(platform=platform):
                toolchain = sdk_release.load_toolchain([config], platform)
                versions.add(toolchain["llvm"])
                self.assertEqual(toolchain["llvm"].split(".")[0], minimum.split(".")[0])
                parts = [int(part) for part in toolchain["llvm"].split(".")]
                self.assertGreaterEqual(parts, [int(part) for part in minimum.split(".")])
        self.assertEqual(len(versions), 1, "publish every platform with the same LLVM patch")

    def test_toolchain_config_falls_back_and_rejects_unofficial_archives(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            config = directory / "sdk_toolchain.json"
            # A packaged commit older than the pin falls back to the trusted checkout's file.
            trusted = ROOT / sdk_release.TOOLCHAIN_CONFIG
            fallback = sdk_release.load_toolchain([directory / "missing.json", trusted], "linux-x64")
            self.assertEqual(fallback, sdk_release.load_toolchain([trusted], "linux-x64"))
            for change in ({"url": "https://example.com/LLVM-23.1.5-Linux-X64.tar.zst"},
                           {"llvm": "23.1.4"}, {"sha256": "D" * 64}, {"size": 0}):
                with self.subTest(change=change):
                    config.write_text(json.dumps({"linux-x64": dict(TOOLCHAINS["linux-x64"], **change)}))
                    with self.assertRaises(sdk_release.ReleaseError):
                        sdk_release.load_toolchain([config], "linux-x64")


class PlanTests(unittest.TestCase):
    def plan(self, runner: RecordingRunner, commit: str = COMMIT) -> int:
        arguments = SimpleNamespace(commit=commit, checkout=".", main_ref="origin/main",
                                    repository="The-Ludus-Project/Ludus")
        return sdk_release.command_plan(arguments, runner)

    def test_refuses_a_commit_outside_main(self):
        with self.assertRaisesRegex(sdk_release.ReleaseError, "not in origin/main's history"):
            self.plan(RecordingRunner(ancestor=1))
        with self.assertRaisesRegex(sdk_release.ReleaseError, "full 40-character"):
            self.plan(RecordingRunner(), "c1247c05")

    def test_builds_unless_published(self):
        for state, expected in (("missing", "true"), ("draft", "true"), ("published", "false")):
            with self.subTest(state=state), tempfile.TemporaryDirectory() as temporary:
                output = Path(temporary) / "output"
                output.write_text("")
                with unittest.mock.patch.dict("os.environ", {"GITHUB_OUTPUT": str(output)}):
                    self.assertEqual(self.plan(RecordingRunner(release=state)), 0)
                lines = dict(line.split("=", 1) for line in output.read_text().splitlines())
                self.assertEqual(lines["should_build"], expected)
                self.assertEqual(json.loads(lines["matrix"]), sdk_release.build_matrix())

    def test_one_build_job_per_platform(self):
        self.assertEqual(sdk_release.build_matrix(), {"include": [
            {"platform": "linux-x64", "runner": "ubuntu-24.04"},
            {"platform": "macos-arm64", "runner": "macos-15"}]})


class IdentityTests(unittest.TestCase):
    MANIFEST = {"source_revision": COMMIT, "target_triple": "arm64-apple-darwin", "build_flavor": "Release",
                "compiler_id": "Clang", "compiler_version": "23.1.5", "sdk_variant": "variant",
                "features": ["GameplayPlayableWorld", "PlayableWorldRaster"]}

    def test_accepts_the_requested_sdk(self):
        sdk_release.check_identity(self.MANIFEST, commit=COMMIT, platform="macos-arm64", flavor="Release",
                                   llvm="23.1.5")

    def test_rejects_another_commit_target_flavor_or_compiler(self):
        for field, value in (("source_revision", "d" * 40), ("target_triple", "x86_64-linux-gnu"),
                             ("build_flavor", "Development"), ("compiler_version", "23.1.7"),
                             ("sdk_variant", "")):
            with self.subTest(field=field), self.assertRaises(sdk_release.ReleaseError):
                sdk_release.check_identity(dict(self.MANIFEST, **{field: value}), commit=COMMIT,
                                           platform="macos-arm64", flavor="Release", llvm="23.1.5")

    def test_only_the_macos_release_sdk_needs_the_world_player(self):
        without_player = dict(self.MANIFEST, features=["GameplayPlayableWorld"])
        with self.assertRaisesRegex(sdk_release.ReleaseError, "PlayableWorldRaster"):
            sdk_release.check_identity(without_player, commit=COMMIT, platform="macos-arm64", flavor="Release",
                                       llvm="23.1.5")
        for platform, flavor in (("macos-arm64", "Development"), ("linux-x64", "Release")):
            manifest = dict(without_player, build_flavor=flavor, target_triple=published_sdk.PLATFORMS[platform][1])
            with self.subTest(platform=platform, flavor=flavor):
                sdk_release.check_identity(manifest, commit=COMMIT, platform=platform, flavor=flavor, llvm="23.1.5")


class BuildTests(unittest.TestCase):
    def build(self, platform: str, flavor: str) -> list[list[str]]:
        """Run the build recipe against a runner whose install step writes the SDK manifest."""
        preset = published_sdk.preset_for(platform, flavor)
        commands: list[list[str]] = []
        # The engine registers the player's feature only when its shader worker is configured.
        features: list[str] = []
        with tempfile.TemporaryDirectory() as temporary:
            engine = Path(temporary) / "engine"

            def runner(command, **options):
                self.assertEqual(options["cwd"], engine)
                if "-DLUDUS_BUILD_SHADER_WORKER=ON" in command:
                    features.append("PlayableWorldRaster")
                if str(command[0]) == "./scripts/install-sdk":
                    manifest = engine / "out/install" / preset / "share/Ludus/LudusSdkManifest.json"
                    manifest.parent.mkdir(parents=True)
                    manifest.write_text(json.dumps({
                        "source_revision": COMMIT, "target_triple": published_sdk.PLATFORMS[platform][1],
                        "build_flavor": flavor, "compiler_id": "Clang", "compiler_version": "23.1.5",
                        "sdk_variant": "variant", "features": features}))
                commands.append([str(part) for part in command])
                return Completed(returncode=0, stdout="", stderr="")

            output = Path(temporary) / "output"
            sdk_release.build_flavor(engine, COMMIT, platform, flavor, TOOLCHAINS[platform], output, runner)
            self.assertTrue((output / published_sdk.archive_name(platform, flavor)).is_file())
        return commands

    def test_macos_installs_both_shader_tools_before_configuring(self):
        # Publisher run 51235022067: Slang without SPIRV-Cross ended the macOS configure.
        for flavor in published_sdk.FLAVORS:
            with self.subTest(flavor=flavor):
                commands = self.build("macos-arm64", flavor)
                self.assertEqual([Path(command[0]).name for command in commands],
                                 ["init.sh", "shader-probe", "bootstrap-spirv-cross", "cmake", "install-sdk"])
                self.assertTrue(any(part.startswith("-DLUDUS_SLANG_COMPILER=") for part in commands[3]))
                self.assertEqual("-DLUDUS_BUILD_SHADER_WORKER=ON" in commands[3], flavor == "Release")

    def test_linux_builds_position_independent_renderer_with_offline_shaders(self):
        # A consumer can cook the Default graph, but cannot supply a missing renderer glass pass.
        for flavor in published_sdk.FLAVORS:
            with self.subTest(flavor=flavor):
                commands = self.build("linux-x64", flavor)
                self.assertEqual([Path(command[0]).name for command in commands],
                                 ["init.sh", "shader-probe", "bootstrap-spirv-cross", "cmake", "install-sdk"])
                configure = commands[3]
                tools = Path(configure[0]).parents[3] / "shader-tools"
                self.assertIn("-DCMAKE_POSITION_INDEPENDENT_CODE=ON", configure)
                self.assertIn(f"-DLUDUS_SLANG_COMPILER={tools}/slang/bin/slangc", configure)
                self.assertIn(f"-DLUDUS_SPIRV_VALIDATOR={tools}/spirv-tools/usr/bin/spirv-val", configure)
                self.assertIn(f"-DLUDUS_SPIRV_CROSS={tools}/spirv-cross/bin/spirv-cross", configure)

    def test_macos_presets_use_the_translator_the_recipe_installs(self):
        presets = {preset["name"]: preset for preset in
                   json.loads((ROOT / "CMakePresets.json").read_text(encoding="utf-8"))["configurePresets"]}

        def translator(name: str) -> str | None:
            variables = presets[name].get("cacheVariables", {})
            if "LUDUS_SPIRV_CROSS" in variables:
                return variables["LUDUS_SPIRV_CROSS"]
            parents = presets[name].get("inherits", [])
            for parent in [parents] if isinstance(parents, str) else parents:
                if (value := translator(parent)) is not None:
                    return value
            return None

        for flavor in published_sdk.FLAVORS:
            with self.subTest(flavor=flavor):
                self.assertEqual(translator(published_sdk.preset_for("macos-arm64", flavor)),
                                 "${sourceDir}/out/shader-tools/spirv-cross/bin/spirv-cross")


class ManifestTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.directory = Path(temporary.name)
        for platform in published_sdk.PLATFORMS:
            for flavor in published_sdk.FLAVORS:
                write_build(self.directory, platform, flavor)

    def test_complete_builds_make_a_manifest_with_every_digest_and_toolchain(self):
        manifest = sdk_release.build_manifest(self.directory, COMMIT, "https://run")
        self.assertEqual(manifest["schema"], published_sdk.SCHEMA)
        self.assertEqual(manifest["tag"], "sdk-" + COMMIT)
        self.assertEqual(manifest["toolchains"], TOOLCHAINS)
        self.assertEqual([(entry["platform"], entry["flavor"]) for entry in manifest["archives"]],
                         [(platform, flavor) for platform in published_sdk.PLATFORMS
                          for flavor in published_sdk.FLAVORS])
        for entry in manifest["archives"]:
            self.assertNotIn("toolchain", entry)
            data = (self.directory / entry["name"]).read_bytes()
            self.assertEqual(entry["sha256"], hashlib.sha256(data).hexdigest())

    def test_incomplete_or_altered_builds_are_refused(self):
        name = published_sdk.archive_name("macos-arm64", "Release")
        cases = {
            "missing": lambda: (self.directory / name).unlink(),
            "altered": lambda: (self.directory / name).write_bytes(b"other"),
            "compiler": lambda: write_build(self.directory, "macos-arm64", "Release", compiler="23.1.7"),
            "toolchain": lambda: write_build(self.directory, "macos-arm64", "Release",
                                             toolchain=dict(TOOLCHAINS["macos-arm64"], sha256="e" * 64)),
        }
        for case, damage in cases.items():
            with self.subTest(case=case):
                self.setUp()
                damage()
                with self.assertRaises(sdk_release.ReleaseError):
                    sdk_release.build_manifest(self.directory, COMMIT, "https://run")


class PublishTests(unittest.TestCase):
    def publish(self, state: str) -> RecordingRunner:
        runner = RecordingRunner(release=state)
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            (directory / published_sdk.MANIFEST_NAME).write_text(json.dumps({"commit": COMMIT}))
            arguments = SimpleNamespace(commit=COMMIT, directory=str(directory), run_url="https://run", checkout=".",
                                        repository="The-Ludus-Project/Ludus")
            self.assertEqual(sdk_release.command_publish(arguments, runner, runner), 0)
        return runner

    def test_a_published_release_is_never_replaced(self):
        runner = self.publish("published")
        self.assertEqual([command[:3] for command in runner.commands], [["gh", "release", "view"]])

    def test_draft_then_archives_then_manifest_then_publication(self):
        for state in ("missing", "draft"):
            with self.subTest(state=state):
                commands = [command[:3] for command in self.publish(state).commands if command[0] == "gh"]
                expected = [["gh", "release", "view"], ["gh", "release", "create"],
                            ["gh", "release", "upload"], ["gh", "release", "edit"]]
                if state == "draft":
                    expected.insert(1, ["gh", "release", "delete"])
                self.assertEqual(commands, expected)

    def test_release_is_a_prerelease_draft_that_never_becomes_latest(self):
        create = next(command for command in self.publish("missing").commands if command[2] == "create")
        self.assertEqual(create[3], "sdk-" + COMMIT)
        for flag in ("--draft", "--prerelease", "--latest=false"):
            self.assertIn(flag, create)
        self.assertEqual(create[create.index("--target") + 1], COMMIT)
        self.assertFalse(any(part.endswith(published_sdk.MANIFEST_NAME) for part in create))
        archives = [Path(part).name for part in create if part.endswith(".tar.gz")]
        self.assertEqual(len(archives), len(published_sdk.PLATFORMS) * len(published_sdk.FLAVORS))

    def test_unreadable_history_is_reported_without_stopping_publication(self):
        class FailingGit(RecordingRunner):
            def __call__(self, command, **options):
                result = super().__call__(command, **options)
                return Completed(returncode=128, stdout="", stderr="bad object") if command[0] == "git" else result

        with unittest.mock.patch(f"{__name__}.RecordingRunner", FailingGit):
            commands = self.publish("missing").commands
        create = next(command for command in commands if command[:3] == ["gh", "release", "create"])
        self.assertIn("could not be collected", create[create.index("--notes") + 1])
        self.assertEqual(commands[-1][:3], ["gh", "release", "edit"])


class ChangesTests(unittest.TestCase):
    """The change notes, read from one real Git history that every test shares.

    ``main``: start (published), merges 7 and 8 (8 published), merge 10, squash 11 (published).
    ``outside`` is published too, but only on a branch that ``main`` never merged.
    """

    REPOSITORY = "The-Ludus-Project/Ludus"
    HISTORY = (  # name, first parent, merged parent, message
        ("start", None, None, "Start"),
        ("topic7", "start", None, "Reuse the buffer"),
        ("merge7", "start", "topic7", "Merge pull request #7 from The-Ludus-Project/seven\n\nSpeed up a cook"),
        ("topic8", "merge7", None, "Draw it"),
        ("merge8", "merge7", "topic8", "Merge pull request #8 from The-Ludus-Project/eight\n\nDraw a grid"),
        ("topic10", "merge8", None, "Reject single statements\n\nProject-Change: Put braces around `if` bodies."),
        ("merge10", "merge8", "topic10", "Merge pull request #10 from The-Ludus-Project/ten\n\nRequire braces"),
        ("squash11", "merge10", None, "Rename a port (#11)\n\nProject-Change: Rename `Hits` to `Records`.\n"
                                      "Project-Change: Rename `Hits` to `Records`."),
        ("outside", "start", None, "Outside main"),
    )
    PUBLISHED = ("start", "merge8", "squash11", "outside")

    @classmethod
    def setUpClass(cls):
        temporary = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temporary.cleanup)
        cls.checkout = Path(temporary.name)
        marks = {name: index for index, (name, *_rest) in enumerate(cls.HISTORY, start=1)}
        stream = []
        for name, parent, merged, message in cls.HISTORY:
            stream += [f"commit refs/heads/{name}", f"mark :{marks[name]}",
                       f"committer Test <test@example.com> {marks[name]} +0000",
                       f"data {len(message.encode())}", message]
            stream += [f"from :{marks[parent]}"] if parent is not None else []
            stream += [f"merge :{marks[merged]}"] if merged is not None else []
        # One process writes the whole history; a commit per process is slow on a busy runner.
        cls.git("init", "-q")
        cls.git("fast-import", "--quiet", "--export-marks=marks", stdin="\n".join(stream) + "\n")
        exported = dict(line.split() for line in (cls.checkout / "marks").read_text().splitlines())
        cls.commits = {name: exported[f":{mark}"] for name, mark in marks.items()}
        cls.git("update-ref", "--stdin", stdin="".join(
            f"create refs/tags/{published_sdk.tag_for(cls.commits[name])} {cls.commits[name]}\n"
            for name in cls.PUBLISHED))

    @classmethod
    def git(cls, *arguments: str, stdin: str = "") -> None:
        subprocess.run(["git", *arguments], cwd=cls.checkout, check=True, text=True, input=stdin)

    def notes(self, name: str) -> str:
        return sdk_release.describe_release_changes(self.checkout, self.commits[name], self.REPOSITORY)

    def test_notes_put_recorded_edits_before_merged_pull_requests(self):
        edits, merged = self.notes("squash11").split("### Merged pull requests")
        self.assertIn("- Put braces around `if` bodies.\n", edits)
        self.assertEqual(edits.count("Rename `Hits` to `Records`."), 1)
        # Starting at merge8 also shows that neither the commit's own release, the older
        # start release nor the unmerged branch's release was taken as the predecessor.
        self.assertEqual([line for line in merged.splitlines() if line.startswith("- ")],
                         ["- Rename a port (#11)", "- Require braces (#10)"])
        self.assertIn(f"/compare/{self.commits['merge8']}...{self.commits['squash11']}", merged)

    def test_a_range_without_recorded_edits_does_not_claim_none_are_needed(self):
        notes = self.notes("merge8")
        self.assertIn("No commit in this range records", notes)
        self.assertIn("- Draw a grid (#8)\n- Speed up a cook (#7)\n", notes)

    def test_the_first_published_sdk_has_no_change_list(self):
        self.assertIn("No earlier published SDK", self.notes("start"))

    def test_a_long_range_stays_within_the_release_body_limit(self):
        limit = len(self.notes("merge8")) - 1
        with unittest.mock.patch.object(sdk_release, "MAX_CHANGES_CHARACTERS", limit):
            notes = self.notes("merge8")
        self.assertIn("- Draw a grid (#8)\n", notes)
        self.assertRegex(notes, r"- 1 earlier pull requests are not listed\.\n$")

    def test_reversed_commits_are_refused(self):
        arguments = SimpleNamespace(checkout=str(self.checkout), since=self.commits["merge8"],
                                    commit=self.commits["start"], repository=self.REPOSITORY)
        with self.assertRaisesRegex(sdk_release.ReleaseError, "pass the older commit"):
            sdk_release.command_changes(arguments)


if __name__ == "__main__":
    unittest.main()
