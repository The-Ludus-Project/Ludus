"""Generated GitHub Actions build/test workflow: content, placement and no-overwrite setup."""
from __future__ import annotations

import contextlib
import hashlib
import io
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import textwrap
import unittest
import unittest.mock
import urllib.error
from pathlib import Path
from string import Template
from unittest import mock

from ludus_tools import (ci_pin, ci_setup, cli, create, project_platforms, published_sdk, target_platforms,
                         workflow_steps, world_assets)
from ludus_tools.errors import ToolingError
from ludus_tools.release_setup import setup_release
from ludus_tools.release_setup import workflow_text as release_workflow_text

try:
    import yaml
except ImportError:  # The host-tooling venv does not require PyYAML.
    yaml = None

TOOLS_REF = "a" * 40
OTHER_REF = "b" * 40


def make_project(root: Path, **options) -> Path:
    create.create_project(root, name="game", template_id="minimal", engine_version="0.1.0",
                          preset="linux-clang-development", **options)
    return root


class WorkflowTextTests(unittest.TestCase):
    def test_linux_workflow_provisions_and_uses_the_pin_without_secrets(self):
        text = ci_setup.workflow_text("linux-x64", preset="linux-clang-development")
        self.assertIn("runs-on: ubuntu-24.04", text)
        self.assertIn("permissions:\n  contents: read\n", text)
        self.assertIn("LUDUS_CI_PROFILE: linux-clang-development", text)
        self.assertIn("repository: The-Ludus-Project/Ludus", text)
        self.assertIn("ref: ${{ steps.ludus-revision.outputs.revision }}", text)
        self.assertIn("revision=$(cat config/ludus-tools-revision.txt)", text)
        self.assertLess(text.index("./scripts/shader-probe bootstrap"),
                        text.index('./scripts/install-sdk "$LUDUS_CI_PROFILE"'))
        self.assertIn('ludus project repair . --profile "$LUDUS_CI_PROFILE"', text)
        self.assertLess(text.index('ludus project ci check-world-assets .'),
                        text.index('./scripts/install-sdk "$LUDUS_CI_PROFILE"'))
        self.assertIn('--tools "$GITHUB_WORKSPACE/out/ludus-ci-engine" --sdk "$LUDUS_CI_SDK_PREFIX"', text)
        self.assertIn(workflow_steps.CHECKOUT_STEP, text)
        # Only the digest-checked download of the project's own variables gets the read-only job token;
        # published SDKs are public Ludus release assets.
        self.assertEqual(text.count("GH_TOKEN: ${{ github.token }}\n"), 1)
        for forbidden in ("secrets.", "pull_request_target", "BUTLER_API_KEY", "TOKEN"):
            self.assertNotIn(forbidden, text.replace("GH_TOKEN: ${{ github.token }}\n", ""))

    def test_macos_workflow_builds_selected_flavor(self):
        for flavor in ("debug", "development", "release"):
            with self.subTest(flavor=flavor):
                preset = f"macos-clang-{flavor}"
                text = ci_setup.workflow_text("macos-arm64", preset=preset)
                self.assertIn("runs-on: macos-15\n", text)
                self.assertIn(f"LUDUS_CI_PROFILE: {preset}", text)
                self.assertIn(f"vars.LUDUS_{flavor.upper()}_SDK_URL", text)

    def test_macos_x64_is_refused_without_a_hosted_toolchain(self):
        self.assertEqual(workflow_steps.HOSTED_PLATFORMS, ("linux-x64", "macos-arm64"))
        for platforms in (("macos-x64",), ("linux-x64", "macos-x64")):
            with self.subTest(platforms=platforms), self.assertRaisesRegex(ToolingError, "Intel macOS bottles"):
                ci_setup.workflow_text(*platforms, preset="macos-clang-development")

    @unittest.skipIf(yaml is None, "requires PyYAML")
    def test_workflow_keeps_the_build_job_and_selects_one_sdk_step(self):
        document = yaml.safe_load(ci_setup.workflow_text("linux-x64", preset="linux-clang-release"))
        self.assertEqual(document["permissions"], {"contents": "read"})
        self.assertEqual(set(document["jobs"]), {"build-and-test"})
        # PyYAML reads the bare on key as boolean true (YAML 1.1).
        self.assertIn("pull_request", document[True])
        job = document["jobs"]["build-and-test"]
        self.assertNotIn("if", job)
        steps = {step.get("name"): step for step in job["steps"]}
        self.assertEqual(steps["Prepare pinned Ludus tooling"]["working-directory"], "out/ludus-ci-engine")
        source = steps["Choose the Ludus SDK source"]
        self.assertEqual(source["id"], "sdk-source")
        self.assertEqual(source["env"]["SDK_URL"], "${{ vars.LUDUS_RELEASE_SDK_URL }}")
        self.assertEqual(source["env"]["SDK_SHA256"], "${{ vars.LUDUS_RELEASE_SDK_SHA256 }}")
        self.assertEqual(source["env"]["LUDUS_REVISION"], "${{ steps.ludus-revision.outputs.revision }}")
        # Exactly one SDK step runs, selected by the source step.
        for name, chosen in (("Acquire digest-pinned Release SDK", "variables"),
                             ("Install the published Release SDK", "published"),
                             ("Restore the pinned LLVM archive", "published"),
                             ("Install the pinned LLVM", "published"),
                             ("Build and install the pinned Ludus SDK", "build")):
            with self.subTest(step=name):
                self.assertEqual(steps[name]["if"], f"steps.sdk-source.outputs.source == '{chosen}'")
        fallback = steps["Build and install the pinned Ludus SDK"]
        self.assertEqual(fallback["working-directory"], "out/ludus-ci-engine")
        published = steps["Install the published Release SDK"]
        self.assertEqual(published["env"]["SDK_URL"], "${{ steps.sdk-source.outputs.archive_url }}")
        self.assertNotIn("GH_TOKEN", published["env"])
        restore = steps["Restore the pinned LLVM archive"]
        self.assertEqual(restore["uses"], ci_setup.CACHE_ACTION.split(" #", 1)[0])
        self.assertEqual(restore["with"]["key"], "ludus-llvm-${{ steps.sdk-source.outputs.toolchain_sha256 }}")
        prepare = steps["Prepare pinned Ludus tooling"]
        self.assertEqual(prepare["env"]["LUDUS_INIT_OPTIONS"], "${{ steps.sdk-source.outputs.init_options }}")
        # The exact compiler is on PATH before init.sh links the tooling shims.
        names = [step.get("name") for step in job["steps"]]
        self.assertLess(names.index("Install the pinned LLVM"), names.index("Prepare pinned Ludus tooling"))
        self.assertLess(names.index("Choose the Ludus SDK source"), names.index("Restore the pinned LLVM archive"))
        self.assertNotIn("if", steps["Build and test the game"])

    def test_published_linux_sdk_gets_the_system_packages_its_cmake_config_requires(self):
        # Ubuntu 24.04 packages for each pkg-config module LudusConfig.cmake may require.
        packages = {"wayland-client": "libwayland-dev"}
        config = (Path(__file__).resolve().parents[2] / "cmake/LudusConfig.cmake.in").read_text(encoding="utf-8")
        modules = re.findall(r"pkg_check_modules\(\w+ REQUIRED IMPORTED_TARGET ([^)]+)\)", config)
        self.assertEqual(len(modules), config.count("pkg_check_modules("))
        required = {packages[module] for names in modules for module in names.split()} | {"pkg-config"}
        name = "Install the published SDK's system packages"
        jobs = generated_jobs(self, workflow_steps.HOSTED_PLATFORMS, "linux-clang-development")
        steps = job_steps(jobs["build-and-test-linux-x64"])
        self.assertEqual(field(steps[name], "if"), "steps.sdk-source.outputs.source == 'published'")
        self.assertLessEqual(required, set(command(steps[name], "sudo apt-get install ")))
        self.assertLess(list(steps).index(name), list(steps).index(REPAIR))
        self.assertNotIn(name, job_steps(jobs["build-and-test-macos-arm64"]))

    def test_rejects_unknown_platform_or_preset(self):
        for platforms in (("web",), ("linux-x64", "web"), ()):
            with self.subTest(platforms=platforms), self.assertRaises(ToolingError):
                ci_setup.workflow_text(*platforms, preset="linux-clang-development")
        with self.assertRaisesRegex(ToolingError, "unsupported CI preset"):
            ci_setup.workflow_text("linux-x64", preset="windows-msvc-development")

    def test_sdk_install_failure_keeps_its_diagnostic(self):
        text = ci_setup.workflow_text("linux-x64", preset="linux-clang-development")
        self.assertIn("stdout=subprocess.PIPE", text)
        self.assertNotIn("capture_output", text)


class WorldAssetTests(unittest.TestCase):
    MESH = "mesh/test-wall"
    MATERIAL = "material/test-wall"
    TEXTURE = "texture/test-wall"
    WORLD = "design/levels/room.world.json"

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = make_project(Path(temp.name) / "game")
        self.records = {}

    def write_json(self, relative, value):
        path = self.root / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(json.dumps(value), encoding="utf-8")

    def write_world(self, relative=WORLD):
        self.write_json(relative, {"version": 1, "scene": {"imports": []}, "entities": [
            {"id": "wall", "scene": {"mesh": self.MESH, "material": self.MATERIAL}},
        ]})

    def add_artifact(self, identity, data, dependencies=()):
        digest = hashlib.sha256(data).hexdigest()
        relative = f"assets/objects/{digest}.bin"
        path = self.root / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        self.records[identity] = {"path": relative, "bytes": len(data), "sha256": digest, "key": digest,
                                  "dependencies": list(dependencies),
                                  "dependency_keys": {child: self.records[child]["key"] for child in dependencies}}
        return path

    def add_assets(self):
        texture = self.add_artifact(self.TEXTURE, b"test texture")
        self.add_artifact(self.MATERIAL, b"test material", (self.TEXTURE,))
        self.add_artifact(self.MESH, b"test mesh")
        self.write_json("assets/catalog.json", {"version": 1, "resources": self.records})
        return texture

    def test_new_projects_keep_scene_assets_eligible_for_source_control(self):
        subprocess.run(["git", "init", "--quiet"], cwd=self.root, check=True)
        excludes = self.root / ".git/info/exclude"
        excludes.write_text("", encoding="utf-8")
        result = subprocess.run(["git", "-c", f"core.excludesFile={excludes}", "check-ignore",
                                 "assets/.scene-writer.lock", "assets/catalog.json", "assets/objects/wall.bin"],
                                cwd=self.root, capture_output=True, text=True, check=True)
        self.assertEqual(result.stdout.splitlines(), ["assets/.scene-writer.lock"])

    def test_no_catalog_needed_for_builtin_worlds_or_empty_projects(self):
        self.assertEqual(world_assets.check_world_assets(self.root), [])
        self.write_json("authoring/built-in.world.json", {"version": 1, "entities": [
            {"components": {"renderable": {"mesh": "mesh.cube"}}},
        ]})
        self.write_world("out/ludus-ci-engine/tests/fixture.world.json")
        self.assertEqual(world_assets.check_world_assets(self.root), ["authoring/built-in.world.json"])

    def test_ci_command_rejects_worlds_committed_without_the_catalog(self):
        self.write_world()
        self.write_world("other.world.json")
        result = subprocess.run([sys.executable, "-m", "ludus_tools.cli", "project", "ci",
                                 "check-world-assets", str(self.root)], capture_output=True, text=True, check=False)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(self.WORLD, result.stderr)
        self.assertIn("other.world.json", result.stderr)
        self.assertIn("assets/catalog.json", result.stderr)
        self.assertIn("run the project's asset cook", result.stderr)

    def test_accepts_a_complete_world_and_rejects_a_missing_transitive_object(self):
        self.write_world()
        texture = self.add_assets()
        self.assertEqual(world_assets.check_world_assets(self.root), [self.WORLD])
        texture.unlink()
        with self.assertRaisesRegex(ToolingError, f"{self.WORLD}: Missing or external cooked artifact for {self.TEXTURE}"):
            world_assets.check_world_assets(self.root)

    def test_reads_a_mesh_imported_into_a_renderable_component(self):
        self.write_json(self.WORLD, {"version": 1, "scene": {"imports": []}, "entities": [
            {"id": "wall", "components": {"renderable": {"mesh": self.MESH, "material": self.MATERIAL,
                                                         "visible": True}}},
            {"id": "cube", "components": {"renderable": {"mesh": "mesh.cube"}}},
        ]})
        texture = self.add_assets()
        self.assertEqual(world_assets.check_world_assets(self.root), [self.WORLD])
        texture.unlink()
        with self.assertRaisesRegex(ToolingError, f"{self.WORLD}: Missing or external cooked artifact for {self.TEXTURE}"):
            world_assets.check_world_assets(self.root)

    def test_checks_an_import_without_placements(self):
        self.write_json(self.WORLD, {"version": 1, "scene": {"imports": ["scene/retained"]}, "entities": []})
        self.add_assets()
        with self.assertRaisesRegex(ToolingError, "Missing cooked resource scene/retained"):
            world_assets.check_world_assets(self.root)

    def test_rejects_stale_dependency_revision_and_wrong_object_bytes(self):
        self.write_world()
        texture = self.add_assets()
        self.records[self.TEXTURE]["key"] = "2" * 64
        self.write_json("assets/catalog.json", {"version": 1, "resources": self.records})
        with self.assertRaisesRegex(ToolingError, f"revision mismatch for {self.TEXTURE}"):
            world_assets.check_world_assets(self.root)
        self.add_assets()
        texture.write_bytes(b"fake texture")
        with self.assertRaisesRegex(ToolingError, f"digest or size mismatch for {self.TEXTURE}"):
            world_assets.check_world_assets(self.root)


class SdkDownload:
    """Run a generated archive step with a local GitHub asset and an isolated installer."""

    REPOSITORY = "owner/game"

    def __init__(self, root: Path, archive: bytes):
        self.root = root
        self.bin = self.root / "bin"
        self.bin.mkdir()
        self.runner_temp = self.root / "runner"
        self.runner_temp.mkdir()
        self.github_env = self.root / "github-env"
        self.github_env.write_text("")
        # gh records its arguments and writes the archive as the requested asset.
        self.write_command("gh", f"""
            import json, pathlib, sys
            arguments = sys.argv[1:]
            pathlib.Path({str(self.root / "gh-argv.json")!r}).write_text(json.dumps(arguments))
            directory = pathlib.Path(arguments[arguments.index("--dir") + 1])
            directory.mkdir(parents=True, exist_ok=True)
            (directory / arguments[arguments.index("--pattern") + 1]).write_bytes({archive!r})
        """)

    def write_command(self, name: str, body: str) -> None:
        path = self.bin / name
        path.write_text(f"#!{sys.executable}\n" + textwrap.dedent(body))
        path.chmod(0o755)

    def run_step(self, step: str, url: str, digest: str) -> subprocess.CompletedProcess:
        script = step_script(step)
        env = {"PATH": str(self.bin) + os.pathsep + os.environ.get("PATH", os.defpath), "SDK_URL": url,
               "SDK_SHA256": digest, "GITHUB_REPOSITORY": self.REPOSITORY, "RUNNER_TEMP": str(self.runner_temp),
               "LUDUS_SDK_STORE": str(self.root / "store"),
               "GITHUB_ENV": str(self.github_env), "GH_TOKEN": "job-token",
               # Direct downloads go through an unreachable proxy so tests never use the network.
               "HTTPS_PROXY": "http://127.0.0.1:1", "https_proxy": "http://127.0.0.1:1"}
        return subprocess.run([sys.executable, "-I", "-"], input=script, env=env, text=True, capture_output=True,
                              timeout=60)


@unittest.skipIf(os.name == "nt", "runs POSIX stand-ins for gh and ludus")
class ReleaseSdkDownloadTests(unittest.TestCase):
    REPOSITORY = SdkDownload.REPOSITORY
    ARCHIVE = b"sdk archive"

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.download = SdkDownload(self.root, self.ARCHIVE)
        self.download.write_command("ludus", """
            import json, sys
            print(json.dumps({"installed": {"prefix": "/sdk/" + sys.argv[sys.argv.index("--digest") + 1]}}))
        """)

    def run_step(self, url: str, digest: str) -> subprocess.CompletedProcess:
        step = workflow_steps.release_sdk_step("Acquire SDK", "invalid SDK variables")
        return self.download.run_step(step, url, digest)

    def test_step_passes_the_job_token_to_gh(self):
        step = workflow_steps.release_sdk_step("Acquire SDK", "invalid SDK variables")
        self.assertIn("          GH_TOKEN: ${{ github.token }}\n        run: |\n", step)
        release_text = release_workflow_text("macos-release", "macos", "macos-arm64")
        self.assertIn(step.split("SystemExit('invalid SDK variables')\n", 1)[1], release_text)
        ci_text = ci_setup.workflow_text("linux-x64", preset="linux-clang-development")
        self.assertIn("          GH_TOKEN: ${{ github.token }}\n", ci_text)
        self.assertIn("output.write('LUDUS_CI_SDK_PREFIX=' + prefix", ci_text)

    def test_own_release_asset_is_downloaded_with_gh_and_digest_checked(self):
        digest = hashlib.sha256(self.ARCHIVE).hexdigest()
        url = f"https://github.com/{self.REPOSITORY}/releases/download/ludus-sdk-1/ludus-sdk.tar"
        result = self.run_step(url, digest)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads((self.root / "gh-argv.json").read_text()),
                         ["release", "download", "ludus-sdk-1", "--repo", self.REPOSITORY, "--pattern",
                          "ludus-sdk.tar", "--dir", str(self.download.runner_temp / "ludus-release-sdk-download"),
                          "--clobber"])
        self.assertEqual((self.download.runner_temp / "ludus-release-sdk.tar").read_bytes(), self.ARCHIVE)
        self.assertEqual(self.download.github_env.read_text(), f"LUDUS_RELEASE_SDK_PREFIX=/sdk/{digest}\n")

    def test_own_release_asset_with_another_digest_is_not_installed(self):
        url = f"https://github.com/{self.REPOSITORY}/releases/download/ludus-sdk-1/ludus-sdk.tar"
        result = self.run_step(url, "0" * 64)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("SDK archive digest mismatch", result.stderr)
        self.assertEqual(self.download.github_env.read_text(), "")

    def test_other_urls_are_downloaded_directly_without_gh(self):
        digest = hashlib.sha256(self.ARCHIVE).hexdigest()
        # Another repository's release, and a lookalike repository name, never reach gh and its token.
        for url in ("https://github.com/other/game/releases/download/ludus-sdk-1/ludus-sdk.tar",
                    f"https://github.com/{self.REPOSITORY}-fork/releases/download/ludus-sdk-1/ludus-sdk.tar"):
            with self.subTest(url=url):
                result = self.run_step(url, digest)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("urlopen", result.stderr)
                self.assertFalse((self.root / "gh-argv.json").exists())
                self.assertEqual(self.download.github_env.read_text(), "")

    def test_invalid_variables_fail_before_any_download(self):
        digest = hashlib.sha256(self.ARCHIVE).hexdigest()
        for url, checksum in (("http://example.invalid/sdk.tar", digest),
                              ("", digest), ("https://example.invalid/sdk.tar", "")):
            with self.subTest(url=url, checksum=checksum):
                result = self.run_step(url, checksum)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("invalid SDK variables", result.stderr)
                self.assertFalse((self.root / "gh-argv.json").exists())


def step_script(step: str) -> str:
    """Return the Python program of a generated ``python3 - <<'PYTHON'`` step."""
    return textwrap.dedent(step.split("<<'PYTHON'\n", 1)[1].split("          PYTHON\n", 1)[0])


def run_source_step(step, revision, response, variables):
    script = step_script(step)
    requested: list[str] = []

    class Response(io.BytesIO):
        def __enter__(self):
            return self

        def __exit__(self, *exception):
            return False

    def urlopen(url, timeout):
        requested.append(url)
        if isinstance(response, Exception):
            raise response
        return Response(response if isinstance(response, bytes) else json.dumps(response).encode())

    with tempfile.TemporaryDirectory() as temporary:
        output, summary = Path(temporary) / "output", Path(temporary) / "summary"
        environment = {"SDK_URL": variables[0], "SDK_SHA256": variables[1], "LUDUS_REVISION": revision,
                       "GITHUB_OUTPUT": str(output), "GITHUB_STEP_SUMMARY": str(summary)}
        with mock.patch.dict(os.environ, environment), mock.patch("urllib.request.urlopen", urlopen), \
                contextlib.redirect_stdout(io.StringIO()):
            exec(compile(script, "sdk-source", "exec"), {"__name__": "__main__"})
        outputs = dict(line.split("=", 1) for line in output.read_text().splitlines())
        return outputs, summary.read_text(), requested


class PublishedSdkSourceTests(unittest.TestCase):
    """Run the generated SDK source choice against stand-in Ludus release downloads."""

    REVISION = "c" * 40
    TOOLCHAIN_URL = ("https://github.com/llvm/llvm-project/releases/download/llvmorg-23.1.5/"
                     "LLVM-23.1.5-macOS-ARM64.tar.zst")

    def manifest(self, **changes) -> dict:
        archive = {"platform": "macos-arm64", "flavor": "Development", "preset": "macos-clang-development",
                   "name": "ludus-sdk-macos-arm64-development.tar.gz", "size": 1000, "sha256": "a" * 64,
                   "source_revision": self.REVISION, "target_triple": "arm64-apple-darwin",
                   "compiler_id": "Clang", "compiler_version": "23.1.5", "sdk_variant": "variant"}
        document = {"schema": published_sdk.SCHEMA, "commit": self.REVISION, "archives": [archive],
                    "toolchains": {"macos-arm64": {"llvm": "23.1.5", "url": self.TOOLCHAIN_URL,
                                                   "sha256": "b" * 64, "size": 870686518}}}
        for key, value in changes.items():
            if key in archive:
                archive[key] = value
            elif key == "toolchain_url":
                document["toolchains"]["macos-arm64"]["url"] = value
            else:
                document[key] = value
        return document

    def choose(self, response, *, platform="macos-arm64", flavor="Development", variables=("", "")):
        """Run the step; ``response`` is a manifest, an exception, or bytes. Return (outputs, summary, urls)."""
        step = ci_setup._source_step(platform, flavor, "URL_VAR", "SHA_VAR")
        return run_source_step(step, self.REVISION, response, variables)

    def test_repository_variables_win_without_reading_the_release(self):
        outputs, summary, requested = self.choose(self.manifest(), variables=("https://x/sdk.tar", ""))
        self.assertEqual(outputs["source"], "variables")
        self.assertEqual(requested, [])
        self.assertIn("URL_VAR and SHA_VAR", summary)

    def test_published_sdk_for_the_pinned_commit_and_variant(self):
        outputs, summary, requested = self.choose(self.manifest())
        self.assertEqual(requested, [published_sdk.download_url(self.REVISION, published_sdk.MANIFEST_NAME)])
        self.assertEqual(outputs["source"], "published")
        self.assertEqual(outputs["archive_url"],
                         published_sdk.download_url(self.REVISION, "ludus-sdk-macos-arm64-development.tar.gz"))
        self.assertEqual(outputs["archive_sha256"], "a" * 64)
        self.assertEqual(outputs["toolchain_root"], "LLVM-23.1.5-macOS-ARM64")
        self.assertEqual(outputs["toolchain_size"], "870686518")
        self.assertEqual(outputs["compiler_version"], "23.1.5")
        # Homebrew's LLVM must not shadow the archive's compiler on macOS.
        self.assertEqual(outputs["init_options"], "--no-system-install")
        self.assertIn("built with LLVM 23.1.5", summary)

    def test_linux_keeps_system_packages(self):
        manifest = self.manifest(platform="linux-x64", name="ludus-sdk-linux-x64-development.tar.gz")
        manifest["toolchains"] = {"linux-x64": dict(manifest["toolchains"]["macos-arm64"],
                                                    url=self.TOOLCHAIN_URL.replace("macOS-ARM64", "Linux-X64"))}
        outputs, _summary, _requested = self.choose(manifest, platform="linux-x64")
        self.assertEqual(outputs["source"], "published")
        self.assertEqual(outputs["init_options"], "")

    def test_missing_release_or_variant_builds_from_source_and_says_why(self):
        missing = urllib.error.HTTPError("url", 404, "Not Found", {}, None)
        cases = ((missing, "macos-arm64", "Development", "cccccccc has no published Ludus SDK (not a promoted main commit"),
                 (self.manifest(), "macos-arm64", "Debug", "none for macos-arm64 Debug"),
                 (urllib.error.HTTPError("url", 503, "Unavailable", {}, None), "macos-arm64", "Development", "HTTP 503"),
                 (urllib.error.URLError("offline"), "macos-arm64", "Development", "offline"))
        for response, platform, flavor, reason in cases:
            with self.subTest(reason=reason):
                outputs, summary, _requested = self.choose(response, platform=platform, flavor=flavor)
                self.assertEqual(outputs, {"source": "build", "init_options": ""})
                self.assertIn(reason, summary)
                self.assertIn("building the SDK from source", summary)

    def test_untrustworthy_manifests_fail_instead_of_building(self):
        cases = {"another commit": self.manifest(commit="d" * 40),
                 "another schema": self.manifest(schema="ludus.sdk-release/0"),
                 "unofficial compiler": self.manifest(toolchain_url="https://example.com/LLVM-23.1.5-macOS-ARM64.tar.zst"),
                 "compiler disagrees with toolchain": self.manifest(compiler_version="23.1.7"),
                 "renamed archive": self.manifest(name="../sdk.tar.gz"),
                 "oversized archive": self.manifest(size=published_sdk.MAX_ARCHIVE_BYTES + 1),
                 "uppercase digest": self.manifest(sha256="A" * 64),
                 "oversized manifest": b" " * (published_sdk.MAX_MANIFEST_BYTES + 1)}
        for case, response in cases.items():
            with self.subTest(case=case), self.assertRaises(SystemExit):
                self.choose(response)


@unittest.skipIf(shutil.which("zstd") is None, "requires zstd")
class PinnedLlvmInstallTests(unittest.TestCase):
    """Run the generated LLVM install against a stand-in official archive in the cache."""

    ROOT_NAME = "LLVM-23.1.5-Linux-X64"

    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.home = self.root / "home"
        tree = self.root / "tree" / self.ROOT_NAME / "bin"
        tree.mkdir(parents=True)
        for tool in ("clang", "ld.lld", "clang-format", "clang-tidy", "clangd"):
            (tree / tool).write_text("#!/bin/sh\n")
        (tree / "clang++").write_text("#!/bin/sh\necho 'clang version 23.1.5 (https://github.com/llvm/llvm-project)'\n")
        for tool in tree.iterdir():
            tool.chmod(0o755)
        cache = self.home / ".ludus-ci/llvm-archive"
        cache.mkdir(parents=True)
        self.archive = cache / (self.ROOT_NAME + ".tar.zst")
        subprocess.run(["bash", "-c", 'tar -C "$1" -cf - "$2" | zstd -q -o "$3"', "pack",
                        str(self.root / "tree"), self.ROOT_NAME, str(self.archive)], check=True)

    def install(self, digest: str, version: str = "23.1.5") -> subprocess.CompletedProcess:
        step = ci_setup._TOOLCHAIN_STEP.replace("TOOLCHAIN_CACHE_TOKEN", ci_setup._TOOLCHAIN_CACHE)
        self.runner_temp = self.root / "runner"
        self.runner_temp.mkdir(exist_ok=True)
        for name in ("path", "env"):
            (self.root / name).write_text("")
        environment = {"PATH": os.environ.get("PATH", os.defpath), "HOME": str(self.home),
                       "RUNNER_TEMP": str(self.runner_temp), "GITHUB_PATH": str(self.root / "path"),
                       "GITHUB_ENV": str(self.root / "env"), "TOOLCHAIN_ROOT": self.ROOT_NAME,
                       "TOOLCHAIN_SIZE": str(self.archive.stat().st_size), "TOOLCHAIN_SHA256": digest,
                       "COMPILER_VERSION": version,
                       # A cache miss downloads through an unreachable proxy, never the network.
                       "TOOLCHAIN_URL": "https://github.com/llvm/llvm-project/releases/download/x/y.tar.zst",
                       "HTTPS_PROXY": "http://127.0.0.1:1", "https_proxy": "http://127.0.0.1:1"}
        return subprocess.run([sys.executable, "-I", "-"], input=step_script(step), env=environment, text=True,
                              capture_output=True, timeout=120)

    def test_cached_archive_is_checked_unpacked_and_put_first_on_path(self):
        result = self.install(hashlib.sha256(self.archive.read_bytes()).hexdigest())
        self.assertEqual(result.returncode, 0, result.stderr)
        bin_directory = self.runner_temp / "ludus-llvm" / self.ROOT_NAME / "bin"
        links = self.runner_temp / "ludus-llvm/ludus-bin"
        # GitHub prepends each GITHUB_PATH line, so the versioned links come first.
        self.assertEqual((self.root / "path").read_text().splitlines(), [str(bin_directory), str(links)])
        for tool in ("clang", "clang++", "ld.lld", "clang-format", "clang-tidy", "clangd"):
            self.assertEqual((links / f"{tool}-23").resolve(), (bin_directory / tool).resolve())

    def test_altered_cache_or_wrong_compiler_is_refused(self):
        result = self.install("0" * 64)
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual((self.root / "path").read_text(), "")
        self.setUp()
        result = self.install(hashlib.sha256(self.archive.read_bytes()).hexdigest(), version="23.1.7")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("is not Clang 23.1.7", result.stderr)
        self.assertEqual((self.root / "path").read_text(), "")


# Thanks to Ipek Ozkaya, "Infrastructure as Code and Software Architecture Conformance
# Checking" (IEEE Software 40(1), pp. 4–8, https://ieeexplore.ieee.org/document/9994061),
# and Murphy, Notkin and Sullivan, "Software Reflexion Models: Bridging the Gap Between
# Source and High-Level Models" (FSE 1995 §§1–2, https://doi.org/10.1145/222124.222136),
# for comparing declared intent with extracted relationships. Thanks to Kakarla, Yan and
# Beckett, "Diffy: Data-Driven Bug Finding for Configurations" (PLDI 2024 §§1–2,
# https://doi.org/10.1145/3656385), for aligning sibling steps by role. The generator
# inputs tell us exactly which differences to expect.
SOURCE_CHOICE = "Choose the Ludus SDK source"
SOURCE_INSTALL = "Build and install the pinned Ludus SDK"
REPAIR = "Build and test the game"
MAC_DEVELOPMENT = "macos-clang-development"


def generated_jobs(case, platforms, preset):
    """Read only the generator's fixed indentation. Host tests do not require PyYAML."""
    files = {file.relpath: file.content for file in ci_setup.ci_files(platforms, TOOLS_REF, preset=preset)}
    case.assertEqual(files["config/ludus-tools-revision.txt"], TOOLS_REF + "\n")
    jobs = files[ci_setup.WORKFLOW_RELPATH].split("\njobs:\n", 1)[1]
    return dict(block.split(":\n", 1) for block in re.split(r"(?m)^  (?=build-and-test)", jobs)[1:])


def job_steps(job):
    steps = {}
    for block in re.split(r"(?m)^      - ", job)[1:]:
        title, body = block.split("\n", 1)
        if title.startswith("name: "):
            steps[title.removeprefix("name: ")] = body
        elif title.startswith("uses: actions/checkout@") and "repository: The-Ludus-Project/Ludus" in body:
            steps["Ludus checkout"] = body
    return steps


def field(block, key):
    matches = re.findall(rf"^ +{key}: (.+)$", block, re.MULTILINE)
    if len(matches) != 1:
        raise AssertionError(f"Expected one generated {key} field, found {matches}")
    return matches[0]


def command(step, start):
    """Read one command in a generated run block, joining shell continuation lines."""
    line, = (line.strip() for line in step.replace("\\\n", "").splitlines() if line.strip().startswith(start))
    return shlex.split(line)


def repair_inputs(step, profile, prefix):
    arguments = command(step, "ludus project repair ")
    environment = {"LUDUS_CI_PROFILE": profile, "LUDUS_CI_SDK_PREFIX": prefix}
    return tuple(Template(arguments[arguments.index(flag) + 1]).substitute(environment)
                 for flag in ("--profile", "--sdk"))


def archive_repair_inputs(case, root, preset, archive):
    """Follow repository variables through the generated chooser, download and repair."""
    job = generated_jobs(case, ("macos-arm64",), preset)["build-and-test"]
    steps = job_steps(job)
    choice = steps[SOURCE_CHOICE]
    acquire = steps["Acquire digest-pinned Development SDK"]
    variables = {
        "${{ vars.LUDUS_DEVELOPMENT_SDK_URL }}":
            f"https://github.com/{SdkDownload.REPOSITORY}/releases/download/sdk/game-sdk.tar",
        "${{ vars.LUDUS_DEVELOPMENT_SDK_SHA256 }}": hashlib.sha256(archive).hexdigest(),
    }

    def inputs(step):
        return variables[field(step, "SDK_URL")], variables[field(step, "SDK_SHA256")]

    outputs, _, requested = run_source_step(choice, TOOLS_REF, None, inputs(choice))
    case.assertEqual(requested, [])
    case.assertEqual(outputs["source"], "variables")
    condition = f"steps.{field(choice, 'id')}.outputs.source == '{outputs['source']}'"
    case.assertEqual(field(acquire, "if"), condition)
    case.assertEqual(field(steps[SOURCE_INSTALL], "if"), f"steps.{field(choice, 'id')}.outputs.source == 'build'")

    download = SdkDownload(root, archive)
    # Route the generated install command to this checkout's CLI and a temporary SDK store.
    download.write_command("ludus", f"""
        import sys
        sys.path.insert(0, {str(Path(__file__).resolve().parent)!r})
        from ludus_tools import cli
        sys.exit(cli.main(sys.argv[1:]))
    """)
    result = download.run_step(acquire, *inputs(acquire))
    case.assertEqual(result.returncode, 0, result.stderr)
    environment = dict(line.split("=", 1) for line in download.github_env.read_text().splitlines())
    return repair_inputs(steps[REPAIR], field(job, "LUDUS_CI_PROFILE"), environment["LUDUS_CI_SDK_PREFIX"])


class GeneratedProfileTests(unittest.TestCase):
    def check_jobs(self, jobs, platforms, preset):
        flavor = preset.rsplit("-", 1)[1].capitalize()
        for platform in platforms:
            name = "build-and-test" if len(platforms) == 1 else "build-and-test-" + platform
            self.check_job(name, jobs[name], platform, flavor)

    def check_job(self, name, job, platform, flavor):
        expected = f"{platform.split('-')[0]}-clang-{flavor.lower()}"
        suffix = "" if name == "build-and-test" else "_" + platform.upper().replace("-", "_")
        steps = job_steps(job)
        profile = field(job, "LUDUS_CI_PROFILE")
        self.assertEqual(profile, expected, name)
        self.assertEqual(field(job, "runs-on"), workflow_steps.runner_for(platform))
        pin = steps["Read pinned Ludus revision"]
        self.assertIn("          revision=$(cat config/ludus-tools-revision.txt)", pin.splitlines())
        self.assertIn('          echo "revision=$revision" >> "$GITHUB_OUTPUT"', pin.splitlines())
        revision = "${{ steps." + field(pin, "id") + ".outputs.revision }}"
        self.assertEqual(field(steps["Ludus checkout"], "ref"), revision)
        choice = steps[SOURCE_CHOICE]
        self.assertEqual(field(choice, "LUDUS_REVISION"), revision)
        for key in ("URL", "SHA256"):
            variable = f"LUDUS_{flavor.upper()}_SDK_{key}{suffix}"
            for step in (choice, steps[f"Acquire digest-pinned {flavor} SDK"]):
                self.assertEqual(field(step, "SDK_" + key), "${{ vars." + variable + " }}")
        self.assertIn(f"'{platform}', '{flavor}'", choice)
        self.assertIn(f"'ludus-sdk-{platform}-{flavor.lower()}.tar.gz'", choice)
        # No repository variables or published SDK for this pin.
        outputs, _, requested = run_source_step(choice, TOOLS_REF, urllib.error.URLError("offline"), ("", ""))
        self.assertEqual(requested, [published_sdk.download_url(TOOLS_REF, published_sdk.MANIFEST_NAME)])
        self.assertEqual(outputs["source"], "build")
        install = steps[SOURCE_INSTALL]
        self.assertEqual(field(install, "if"), f"steps.{field(choice, 'id')}.outputs.source == 'build'")

        self.check_commands(name, steps, profile, expected)

    def check_commands(self, name, steps, profile, expected):
        install = steps[SOURCE_INSTALL]
        tooling = "Prepare pinned Ludus tooling"
        for role in (tooling, SOURCE_INSTALL):
            self.assertEqual(field(steps[role], "working-directory"), field(steps["Ludus checkout"], "path"))
        init = command(steps[tooling], "./init.sh ")
        preset = init[init.index("--preset") + 1]
        _, sdk = command(install, "./scripts/install-sdk ")
        _, export, redirect, destination = command(install, 'echo "LUDUS_CI_SDK_PREFIX=')
        self.assertEqual((redirect, destination), (">>", "$GITHUB_ENV"))
        environment = {"LUDUS_CI_PROFILE": profile, "PWD": field(install, "working-directory")}
        prefix = Template(export.split("=", 1)[1]).substitute(environment)
        repair, selected = repair_inputs(steps[REPAIR], profile, prefix)
        for role, observed in ((tooling, Template(preset).substitute(environment)),
                               (SOURCE_INSTALL, Template(sdk).substitute(environment)), (REPAIR, repair)):
            self.assertEqual(observed, expected, f"{name} / {role}: expected {expected}, observed {observed}")
        self.assertEqual(prefix, f"{environment['PWD']}/out/install/{expected}", f"{name} / SDK prefix")
        self.assertEqual(selected, prefix, f"{name} / {REPAIR}")

    def test_dolomites_and_sibling_source_profiles(self):
        for platforms, preset in ((("macos-arm64",), MAC_DEVELOPMENT),
                                  (workflow_steps.HOSTED_PLATFORMS, MAC_DEVELOPMENT),
                                  (workflow_steps.HOSTED_PLATFORMS, "macos-clang-release")):
            with self.subTest(platforms=platforms, preset=preset):
                self.check_jobs(generated_jobs(self, platforms, preset), platforms, preset)

    def test_only_the_install_command_uses_another_valid_profile(self):
        for platforms, wrong in ((("macos-arm64",), "macos-clang-release"),
                                 (workflow_steps.HOSTED_PLATFORMS, "linux-clang-development")):
            with self.subTest(wrong=wrong):
                jobs = generated_jobs(self, platforms, MAC_DEVELOPMENT)
                name = "build-and-test" if len(platforms) == 1 else "build-and-test-macos-arm64"
                original = './scripts/install-sdk "$LUDUS_CI_PROFILE"'
                self.assertEqual(jobs[name].count(original), 1)
                jobs[name] = jobs[name].replace(original, f'./scripts/install-sdk "{wrong}"')
                with self.assertRaisesRegex(AssertionError, f"{name} / {SOURCE_INSTALL}: "
                                                           f"expected {MAC_DEVELOPMENT}, observed {wrong}"):
                    self.check_jobs(jobs, platforms, MAC_DEVELOPMENT)


class MultiPlatformWorkflowTests(unittest.TestCase):
    PLATFORMS = ("macos-arm64", "linux-x64", "linux-x64")

    def test_deduplicates_and_orders_platforms(self):
        text = ci_setup.workflow_text(*self.PLATFORMS, preset=MAC_DEVELOPMENT)
        self.assertNotIn("  build-and-test:\n", text)
        self.assertEqual(text.count("  build-and-test-"), 2)
        self.assertLess(text.index("build-and-test-linux-x64:"), text.index("build-and-test-macos-arm64:"))

    def test_single_release_platform_keeps_the_shared_archive_variables(self):
        preset = "linux-clang-release"
        self.assertEqual(ci_setup.workflow_text("linux-x64", "linux-x64", preset=preset),
                         ci_setup.workflow_text("linux-x64", preset=preset))
        self.assertEqual(ci_setup.sdk_variables("linux-x64", ("linux-x64",), "Release"),
                         ("LUDUS_RELEASE_SDK_URL", "LUDUS_RELEASE_SDK_SHA256"))


class RepositoryPlacementTests(unittest.TestCase):
    def test_nested_project_is_refused(self):
        with tempfile.TemporaryDirectory() as temp:
            repository = Path(temp) / "repository"
            (repository / ".git").mkdir(parents=True)
            with self.assertRaisesRegex(ToolingError, "repository root"):
                ci_setup.require_workflow_root(repository / "games" / "game")
            ci_setup.require_workflow_root(repository)

    def test_linked_worktree_file_counts_as_a_root(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            (root / ".git").write_text("gitdir: /elsewhere\n")
            self.assertEqual(ci_setup.find_git_root(root / "missing" / "child"), root.resolve())

    def test_describe_repository(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            self.assertIn("Not a Git repository", ci_setup.describe_repository(root))
            (root / ".git").mkdir()
            (root / ".git/config").write_text("[core]\n\tbare = false\n")
            self.assertIn("No origin remote", ci_setup.describe_repository(root))
            (root / ".git/config").write_text('[remote "origin"]\n\turl = https://gitlab.com/me/game.git\n')
            self.assertIn("not on github.com", ci_setup.describe_repository(root))
            (root / ".git/config").write_text('[remote "origin"]\n\turl = git@github.com:me/game.git\n')
            self.assertIn("runs on GitHub Actions", ci_setup.describe_repository(root))


class SetupTests(unittest.TestCase):
    def test_setup_adds_workflow_and_never_overwrites(self):
        with tempfile.TemporaryDirectory() as temp:
            root = make_project(Path(temp) / "game")
            source = (root / "src/main.cpp").read_bytes()
            files = ci_setup.setup_ci(root, tools_ref=TOOLS_REF)
            self.assertEqual(files, [ci_setup.WORKFLOW_RELPATH, workflow_steps.TOOLS_REVISION_RELPATH])
            self.assertEqual((root / workflow_steps.TOOLS_REVISION_RELPATH).read_text(), TOOLS_REF + "\n")
            self.assertEqual((root / ci_setup.WORKFLOW_RELPATH).read_text(), ci_setup.workflow_text("linux-x64", preset="linux-clang-development"))
            self.assertEqual(source, (root / "src/main.cpp").read_bytes())
            (root / ci_setup.WORKFLOW_RELPATH).write_text("edited\n")
            with self.assertRaisesRegex(ToolingError, "overwrite"):
                ci_setup.setup_ci(root, tools_ref=TOOLS_REF)
            self.assertEqual((root / ci_setup.WORKFLOW_RELPATH).read_text(), "edited\n")
            self.assertEqual([path.name for path in root.iterdir() if path.name.startswith(".ci-setup-")], [])

    def test_refresh_replaces_only_an_unedited_generated_workflow(self):
        legacy = (Path(__file__).parent / "fixtures/ci_workflow_c1247c053_macos_development.yml").read_text()
        with tempfile.TemporaryDirectory() as temp:
            root = make_project(Path(temp) / "game")
            workflow = root / ci_setup.WORKFLOW_RELPATH
            current = ci_setup.workflow_text("macos-arm64", preset="macos-clang-development")
            # Unmarked c1247c053 output is refreshed; marked output with one edited byte is not.
            for existing in (legacy, current.replace("source == 'build'", "source == 'build' ")):
                with self.subTest(existing="legacy" if existing is legacy else "edited"):
                    workflow.parent.mkdir(parents=True, exist_ok=True)
                    workflow.write_text(existing)
                    (root / workflow_steps.TOOLS_REVISION_RELPATH).unlink(missing_ok=True)
                    if existing is legacy:
                        files = ci_setup.setup_ci(root, platform="macos-arm64", tools_ref=TOOLS_REF, refresh=True)
                        # The explicit --platform differs from the Linux project's record, so it is recorded too.
                        self.assertEqual(sorted(files), sorted([ci_setup.WORKFLOW_RELPATH,
                                                                workflow_steps.TOOLS_REVISION_RELPATH,
                                                                target_platforms.PLATFORMS_RELPATH]))
                        self.assertEqual(target_platforms.read_recorded_platforms(root), ["macos-arm64"])
                        self.assertEqual(workflow.read_text(), ci_setup.workflow_text(
                            "macos-arm64", preset="linux-clang-development"))
                    else:
                        # One edited byte keeps the file and leaves the project unchanged.
                        with self.assertRaisesRegex(ToolingError, "has been edited"):
                            ci_setup.setup_ci(root, platform="macos-arm64", tools_ref=TOOLS_REF, refresh=True)
                        self.assertEqual(workflow.read_text(), existing)
                        self.assertFalse((root / workflow_steps.TOOLS_REVISION_RELPATH).exists())
            # Refreshing current output is idempotent and keeps a matching pin.
            workflow.write_text(current)
            (root / workflow_steps.TOOLS_REVISION_RELPATH).write_text(TOOLS_REF + "\n")
            self.assertEqual(ci_setup.setup_ci(root, platform="macos-arm64", tools_ref=TOOLS_REF, refresh=True),
                             [ci_setup.WORKFLOW_RELPATH])
            self.assertEqual(workflow.read_text(), current)
            # Refresh never changes the pinned commit.
            with self.assertRaisesRegex(ToolingError, "different Ludus commit"):
                ci_setup.setup_ci(root, platform="macos-arm64", tools_ref=OTHER_REF, refresh=True)
            self.assertEqual([path.name for path in root.iterdir() if path.name.startswith(".ci-setup-")], [])

    def test_generated_workflows_carry_a_matching_marker(self):
        legacy = (Path(__file__).parent / "fixtures/ci_workflow_c1247c053_macos_development.yml").read_text()
        self.assertTrue(ci_setup.is_unmodified_workflow(legacy))
        self.assertFalse(ci_setup.is_unmodified_workflow(legacy + "\n"))
        for platforms in (("linux-x64",), ("macos-arm64",), ("linux-x64", "macos-arm64")):
            for flavor in ("debug", "development", "release"):
                with self.subTest(platforms=platforms, flavor=flavor):
                    text = ci_setup.workflow_text(*platforms, preset=f"linux-clang-{flavor}")
                    self.assertEqual(text.count(ci_setup._MARKER), 1)
                    self.assertTrue(ci_setup.is_unmodified_workflow(text))
                    self.assertFalse(ci_setup.is_unmodified_workflow(text.replace("timeout-minutes: 60",
                                                                                  "timeout-minutes: 90")))
                    self.assertFalse(ci_setup.is_unmodified_workflow(text + text.splitlines(True)[5]))

    def test_setup_requires_an_immutable_tools_commit(self):
        with tempfile.TemporaryDirectory() as temp:
            root = make_project(Path(temp) / "game")
            for ref in (None, "main", "A" * 40):
                with self.subTest(ref=ref), self.assertRaises(ToolingError):
                    ci_setup.setup_ci(root, tools_ref=ref)
            self.assertFalse((root / ".github").exists())

    def test_macos_x64_workflows_are_refused_without_writing(self):
        with tempfile.TemporaryDirectory() as temp:
            root = make_project(Path(temp) / "game")
            with self.assertRaisesRegex(ToolingError, "Intel macOS bottles"):
                ci_setup.setup_ci(root, platform=["linux-x64", "macos-x64"], tools_ref=TOOLS_REF)
            with self.assertRaisesRegex(ToolingError, "Intel macOS bottles"):
                setup_release(root, platform="macos-x64", tools_ref=TOOLS_REF)
            self.assertFalse((root / ".github").exists())
            self.assertFalse((root / workflow_steps.TOOLS_REVISION_RELPATH).exists())

    def test_setup_shares_the_release_tools_pin(self):
        with tempfile.TemporaryDirectory() as temp:
            root = make_project(Path(temp) / "game")
            setup_release(root, platform="linux-x64", tools_ref=TOOLS_REF)
            self.assertEqual(ci_setup.setup_ci(root, tools_ref=TOOLS_REF), [ci_setup.WORKFLOW_RELPATH])
            other = make_project(Path(temp) / "other")
            ci_setup.setup_ci(other, tools_ref=TOOLS_REF)
            setup_release(other, platform="linux-x64", tools_ref=TOOLS_REF)
            self.assertTrue((other / ".github/workflows/itch-release.yml").is_file())

    def test_setup_refuses_a_different_tools_pin_without_writing(self):
        with tempfile.TemporaryDirectory() as temp:
            root = make_project(Path(temp) / "game")
            (root / workflow_steps.TOOLS_REVISION_RELPATH).write_text(OTHER_REF + "\n")
            with self.assertRaisesRegex(ToolingError, "different Ludus commit"):
                ci_setup.setup_ci(root, tools_ref=TOOLS_REF)
            self.assertFalse((root / ".github").exists())
            with self.assertRaisesRegex(ToolingError, "different Ludus commit"):
                setup_release(root, platform="linux-x64", tools_ref=TOOLS_REF)

    def test_setup_refuses_a_project_nested_in_a_repository(self):
        with tempfile.TemporaryDirectory() as temp:
            (Path(temp) / ".git").mkdir()
            root = make_project(Path(temp) / "game")
            with self.assertRaisesRegex(ToolingError, "repository root"):
                ci_setup.setup_ci(root, tools_ref=TOOLS_REF)
            self.assertFalse((root / ".github").exists())


class CreationTests(unittest.TestCase):
    def test_create_stages_the_workflow_with_the_project(self):
        with tempfile.TemporaryDirectory() as temp:
            root = make_project(Path(temp) / "game", ci="github", tools_ref=TOOLS_REF)
            self.assertEqual((root / ci_setup.WORKFLOW_RELPATH).read_text(), ci_setup.workflow_text("linux-x64", preset="linux-clang-development"))
            self.assertEqual((root / workflow_steps.TOOLS_REVISION_RELPATH).read_text(), TOOLS_REF + "\n")

    def test_create_validates_ci_options_before_writing(self):
        with tempfile.TemporaryDirectory() as temp:
            (Path(temp) / "repository/.git").mkdir(parents=True)
            for destination, options in (
                (Path(temp) / "repository/game", {"ci": "github", "tools_ref": TOOLS_REF}),
                (Path(temp) / "no-ref", {"ci": "github"}),
                (Path(temp) / "no-ci", {"tools_ref": TOOLS_REF}),
                (Path(temp) / "gitlab", {"ci": "gitlab", "tools_ref": TOOLS_REF}),
            ):
                with self.subTest(destination=destination.name), self.assertRaises(ToolingError):
                    make_project(destination, **options)
                self.assertFalse(destination.exists())

    def test_cli_create_and_init(self):
        with tempfile.TemporaryDirectory() as temp:
            created = Path(temp) / "created"
            with contextlib.redirect_stdout(io.StringIO()):
                code = cli.main(["project", "create", str(created), "--name", "game", "--engine", "0.1.0",
                                 "--profile", "linux-clang-development", "--ci", "github", "--tools-ref", TOOLS_REF])
            self.assertEqual(code, 0)
            self.assertTrue((created / ci_setup.WORKFLOW_RELPATH).is_file())
            existing = make_project(Path(temp) / "existing")
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                code = cli.main(["--json", "project", "ci", "init", str(existing), "--tools-ref", TOOLS_REF])
            self.assertEqual(code, 0)
            result = json.loads(output.getvalue())
            self.assertEqual(result["files"], [ci_setup.WORKFLOW_RELPATH, workflow_steps.TOOLS_REVISION_RELPATH])
            self.assertIn("Not a Git repository", result["repository"])
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                self.assertNotEqual(cli.main(["project", "ci", "init", str(existing), "--tools-ref", TOOLS_REF]), 0)

    def test_cli_init_accepts_several_platforms(self):
        with tempfile.TemporaryDirectory() as temp:
            root = make_project(Path(temp) / "game")
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                code = cli.main(["project", "ci", "init", str(root), "--tools-ref", TOOLS_REF,
                                 "--platform", "macos-arm64", "--platform", "linux-x64"])
            self.assertEqual(code, 0)
            self.assertEqual((root / ci_setup.WORKFLOW_RELPATH).read_text(),
                             ci_setup.workflow_text("linux-x64", "macos-arm64", preset="linux-clang-development"))
            self.assertIn("CI installs the SDK Ludus published for the main commit", output.getvalue())
            # --refresh replaces the unedited workflow; without it the CLI refuses.
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                self.assertNotEqual(cli.main(["project", "ci", "init", str(root), "--tools-ref", TOOLS_REF,
                                              "--platform", "linux-x64"]), 0)
                self.assertEqual(cli.main(["project", "ci", "init", str(root), "--tools-ref", TOOLS_REF,
                                           "--platform", "linux-x64", "--refresh"]), 0)
            self.assertEqual((root / ci_setup.WORKFLOW_RELPATH).read_text(),
                             ci_setup.workflow_text("linux-x64", preset="linux-clang-development"))


def recorded(root: Path):
    path = root / target_platforms.PLATFORMS_RELPATH
    return json.loads(path.read_text())["platforms"] if path.exists() else None


class PlatformCreationTests(unittest.TestCase):
    def test_new_projects_record_the_host_platform_by_default(self):
        with tempfile.TemporaryDirectory() as temp:
            self.assertEqual(recorded(make_project(Path(temp) / "linux")), ["linux-x64"])
            with unittest.mock.patch("ludus_tools.native.target_for_profile", return_value="arm64-apple-darwin"):
                macos = create.create_project(Path(temp) / "macos", name="game", template_id="minimal",
                                              engine_version="0.1.0", preset="macos-clang-development")
            self.assertEqual(recorded(macos.destination), ["macos-arm64"])

    def test_chosen_platforms_are_recorded_in_order_and_each_gets_a_job(self):
        with tempfile.TemporaryDirectory() as temp:
            root = make_project(Path(temp) / "game", platforms=["macos-arm64", "linux-x64"], ci="github",
                                tools_ref=TOOLS_REF)
            self.assertEqual(recorded(root), ["linux-x64", "macos-arm64"])
            self.assertEqual((root / ci_setup.WORKFLOW_RELPATH).read_text(),
                             ci_setup.workflow_text("linux-x64", "macos-arm64", preset="linux-clang-development"))

    def test_a_platform_without_hosted_ci_is_recorded_but_refused_with_ci(self):
        with tempfile.TemporaryDirectory() as temp:
            self.assertEqual(recorded(make_project(Path(temp) / "intel", platforms=["macos-x64"])), ["macos-x64"])
            destination = Path(temp) / "intel-ci"
            with self.assertRaisesRegex(ToolingError, "Intel macOS bottles"):
                make_project(destination, platforms=["linux-x64", "macos-x64"], ci="github", tools_ref=TOOLS_REF)
            self.assertFalse(destination.exists())
            with self.assertRaisesRegex(ToolingError, "unknown platform"):
                make_project(Path(temp) / "web", platforms=["web"])

    def test_cli_create_takes_repeatable_platforms(self):
        with tempfile.TemporaryDirectory() as temp:
            created = Path(temp) / "created"
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                code = cli.main(["--json", "project", "create", str(created), "--name", "game", "--engine", "0.1.0",
                                 "--profile", "linux-clang-development", "--platform", "macos-arm64",
                                 "--platform", "linux-x64", "--ci", "github", "--tools-ref", TOOLS_REF])
            self.assertEqual(code, 0)
            self.assertEqual(json.loads(output.getvalue())["platforms"], ["linux-x64", "macos-arm64"])
            self.assertIn("build-and-test-macos-arm64:", (created / ci_setup.WORKFLOW_RELPATH).read_text())
            refused = Path(temp) / "refused"
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                self.assertNotEqual(cli.main(["project", "create", str(refused), "--name", "game", "--engine", "0.1.0",
                                              "--profile", "linux-clang-development", "--platform", "macos-x64",
                                              "--ci", "github", "--tools-ref", TOOLS_REF]), 0)
            self.assertFalse(refused.exists())

    def test_ci_init_uses_and_records_the_platforms(self):
        with tempfile.TemporaryDirectory() as temp:
            root = make_project(Path(temp) / "game", platforms=["linux-x64", "macos-arm64"])
            self.assertEqual(ci_setup.setup_ci(root, tools_ref=TOOLS_REF),
                             [ci_setup.WORKFLOW_RELPATH, workflow_steps.TOOLS_REVISION_RELPATH])
            self.assertIn("build-and-test-macos-arm64:", (root / ci_setup.WORKFLOW_RELPATH).read_text())
            other = make_project(Path(temp) / "other")
            self.assertIn("ludus.platforms.json", ci_setup.setup_ci(other, platform=["macos-arm64"], tools_ref=TOOLS_REF))
            self.assertEqual(recorded(other), ["macos-arm64"])


class ProjectPlatformsTests(unittest.TestCase):
    def workflow(self, root: Path) -> Path:
        return root / ci_setup.WORKFLOW_RELPATH

    def test_an_unmodified_workflow_follows_added_and_removed_platforms(self):
        with tempfile.TemporaryDirectory() as temp:
            root = make_project(Path(temp) / "game", ci="github", tools_ref=TOOLS_REF)
            change = project_platforms.change_platforms(root, add=["macos-arm64"])
            self.assertEqual((change.platforms, change.previous), (["linux-x64", "macos-arm64"], ["linux-x64"]))
            self.assertEqual((change.workflow, change.workflow_changed), ("generated", True))
            self.assertEqual(self.workflow(root).read_text(),
                             ci_setup.workflow_text("linux-x64", "macos-arm64", preset="linux-clang-development"))
            self.assertEqual(recorded(root), ["linux-x64", "macos-arm64"])
            self.assertIn("LUDUS_DEVELOPMENT_SDK_URL_MACOS_ARM64", change.new_variables)
            self.assertIn("LUDUS_DEVELOPMENT_SDK_URL", change.retired_variables)
            self.assertIn("in place of LUDUS_DEVELOPMENT_SDK_SHA256", change.summary())
            change = project_platforms.change_platforms(root, remove=["linux-x64"])
            self.assertEqual(self.workflow(root).read_text(),
                             ci_setup.workflow_text("macos-arm64", preset="linux-clang-development"))
            change = project_platforms.set_platforms(root, ["macos-arm64"])
            self.assertEqual((change.recorded_changed, change.workflow_changed), (False, False))
            self.assertIn("already builds macos-arm64", change.summary())

    def test_a_rewrite_follows_the_preset_and_says_it_refreshed_the_workflow(self):
        with tempfile.TemporaryDirectory() as temp:
            root = make_project(Path(temp) / "game", ci="github", tools_ref=TOOLS_REF)
            path = root / "ludus.project.json"
            path.write_text(path.read_text().replace("linux-clang-development", "linux-clang-debug"))
            change = project_platforms.change_platforms(root, add=["macos-arm64"])
            # Like `ci init --refresh`, the descriptor's preset picks the regenerated flavor.
            self.assertEqual(self.workflow(root).read_text(),
                             ci_setup.workflow_text("linux-x64", "macos-arm64", preset="linux-clang-debug"))
            self.assertTrue(change.workflow_refreshed)
            self.assertIn("current generated steps", change.summary())

    def test_an_unedited_legacy_workflow_is_regenerated(self):
        legacy = (Path(__file__).parent / "fixtures/ci_workflow_c1247c053_macos_development.yml").read_text()
        with tempfile.TemporaryDirectory() as temp:
            root = make_project(Path(temp) / "game", ci="github", tools_ref=TOOLS_REF)
            path = root / "ludus.project.json"
            path.write_text(path.read_text().replace("linux-clang-development", "macos-clang-development"))
            (root / target_platforms.PLATFORMS_RELPATH).unlink()
            self.workflow(root).write_text(legacy)
            change = project_platforms.set_platforms(root, ["linux-x64", "macos-arm64"])
            self.assertEqual((change.workflow, change.workflow_changed, change.workflow_refreshed),
                             ("generated", True, True))
            self.assertEqual(self.workflow(root).read_text(),
                             ci_setup.workflow_text("linux-x64", "macos-arm64", preset="macos-clang-development"))
            self.assertIn("LUDUS_DEVELOPMENT_SDK_URL_LINUX_X64", change.new_variables)

    def test_an_unchanged_choice_leaves_an_outdated_unedited_workflow_and_names_refresh(self):
        legacy = (Path(__file__).parent / "fixtures/ci_workflow_c1247c053_macos_development.yml").read_text()
        with tempfile.TemporaryDirectory() as temp:
            root = make_project(Path(temp) / "game", ci="github", tools_ref=TOOLS_REF)
            path = root / "ludus.project.json"
            path.write_text(path.read_text().replace("linux-clang-development", "macos-clang-development"))
            (root / target_platforms.PLATFORMS_RELPATH).write_text(
                target_platforms.serialize_platforms(["macos-arm64"]))
            self.workflow(root).write_text(legacy)
            change = project_platforms.set_platforms(root, ["macos-arm64"])
            self.assertEqual(self.workflow(root).read_text(), legacy)
            self.assertFalse(change.workflow_changed)
            self.assertIn("--refresh", change.instructions)
            self.assertNotIn("already builds", change.summary())

    def test_an_edited_workflow_is_never_rewritten_and_the_change_is_explained(self):
        with tempfile.TemporaryDirectory() as temp:
            root = make_project(Path(temp) / "game", ci="github", tools_ref=TOOLS_REF)
            edited = self.workflow(root).read_text().replace("branches: [main]", "branches: [main, release]")
            self.workflow(root).write_text(edited)
            change = project_platforms.change_platforms(root, add=["macos-arm64"])
            self.assertEqual(self.workflow(root).read_text(), edited)
            self.assertEqual((change.workflow, change.workflow_changed), ("edited", False))
            self.assertEqual(recorded(root), ["linux-x64", "macos-arm64"])
            job = change.instructions.split("to build macos-arm64:\n\n", 1)[1]
            self.assertTrue(job.startswith("  build-and-test-macos-arm64:\n    runs-on: macos-15\n"), job[:200])
            self.assertIn("LUDUS_CI_PROFILE: macos-clang-development", job)
            self.assertIn("vars.LUDUS_DEVELOPMENT_SDK_URL_MACOS_ARM64", job)
            self.assertNotIn("build-and-test-linux-x64", job)
            self.assertIn("ludus project ci init", change.instructions)
            change = project_platforms.change_platforms(root, remove=["linux-x64"])
            self.assertIn("Delete the job that runs on `ubuntu-24.04`", change.instructions)
            self.assertNotIn("Add this job", change.instructions)
            self.assertEqual(self.workflow(root).read_text(), edited)

    def test_refusals_leave_both_files_unchanged(self):
        with tempfile.TemporaryDirectory() as temp:
            root = make_project(Path(temp) / "game", ci="github", tools_ref=TOOLS_REF)
            platforms = root / target_platforms.PLATFORMS_RELPATH
            before = (self.workflow(root).read_bytes(), platforms.read_bytes())
            for options, pattern in (({"add": ["macos-x64"]}, "Intel macOS bottles"),
                                     ({"remove": ["linux-x64"]}, "at least one target platform"),
                                     ({"add": ["web"]}, "unknown platform")):
                with self.subTest(options=options), self.assertRaisesRegex(ToolingError, pattern):
                    project_platforms.change_platforms(root, **options)
            self.assertEqual((self.workflow(root).read_bytes(), platforms.read_bytes()), before)
            self.assertEqual(sorted(path.name for path in root.iterdir() if path.name.startswith(".ludus.platforms")),
                             [])
            self.assertEqual([path.name for path in (root / ".github/workflows").iterdir()], ["ci.yml"])

    def test_without_a_workflow_only_the_descriptor_changes(self):
        with tempfile.TemporaryDirectory() as temp:
            root = make_project(Path(temp) / "game")
            change = project_platforms.change_platforms(root, add=["macos-x64"])
            self.assertEqual(change.workflow, "absent")
            self.assertEqual(recorded(root), ["linux-x64", "macos-x64"])
            self.assertFalse(self.workflow(root).exists())
            self.assertIn("ludus project ci init", change.summary())

    def test_a_project_without_recorded_platforms_starts_from_its_preset(self):
        with tempfile.TemporaryDirectory() as temp:
            root = make_project(Path(temp) / "game", ci="github", tools_ref=TOOLS_REF)
            descriptor_bytes = (root / "ludus.project.json").read_bytes()
            (root / target_platforms.PLATFORMS_RELPATH).unlink()
            self.assertIsNone(target_platforms.read_recorded_platforms(root))
            change = project_platforms.change_platforms(root, add=["macos-arm64"])
            self.assertEqual((change.previous, change.workflow_changed), (["linux-x64"], True))
            self.assertEqual(recorded(root), ["linux-x64", "macos-arm64"])
            # The descriptor never changes: tools pinned before ludus.platforms.json still read it.
            self.assertEqual((root / "ludus.project.json").read_bytes(), descriptor_bytes)

    def test_an_invalid_record_is_refused_with_its_repair(self):
        path_name = target_platforms.PLATFORMS_RELPATH
        for text, reason in (('{"version": 1, "platforms": ["macos-arm64", "linux-x64"]}', "in that order"),
                             ('{"version": 1, "platforms": []}', "one or more"),
                             ('{"version": 2, "platforms": ["linux-x64"]}', "'version' must be 1"),
                             ('{"version": 1, "platforms": ["linux-x64"], "web": true}', "unknown field"),
                             ('{"version": 1, "version": 1, "platforms": ["linux-x64"]}', "unique field"),
                             ("[]", "JSON object")):
            with self.subTest(text=text), self.assertRaisesRegex(ToolingError, reason) as context:
                target_platforms.parse_platforms_bytes(text.encode())
            self.assertIn(f"delete the file to target the build profile's platform", str(context.exception))
            self.assertIn(path_name, str(context.exception))
        self.assertEqual(target_platforms.parse_platforms_bytes(b'{"version": 1, "platforms": ["macos-x64"]}'),
                         ["macos-x64"])

    def test_choosing_platforms_replaces_an_invalid_record(self):
        with tempfile.TemporaryDirectory() as temp:
            root = make_project(Path(temp) / "game", ci="github", tools_ref=TOOLS_REF)
            (root / target_platforms.PLATFORMS_RELPATH).write_text('{"version": 1, "platforms": []}')
            with self.assertRaisesRegex(ToolingError, "choose the platforms again in Project Settings"):
                project_platforms.change_platforms(root, add=["macos-arm64"])
            change = project_platforms.set_platforms(root, ["linux-x64", "macos-arm64"])
            self.assertEqual((change.previous, change.recorded_changed), (["linux-x64"], True))
            self.assertEqual(recorded(root), ["linux-x64", "macos-arm64"])
            self.assertTrue(change.workflow_changed)

    def test_cli_shows_and_changes_platforms(self):
        with tempfile.TemporaryDirectory() as temp:
            root = make_project(Path(temp) / "game", ci="github", tools_ref=TOOLS_REF)
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                self.assertEqual(cli.main(["project", "platforms", str(root)]), 0)
            self.assertEqual(output.getvalue(), "Target platforms: linux-x64\n")
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                self.assertEqual(cli.main(["--json", "project", "platforms", str(root), "--add", "macos-arm64"]), 0)
            result = json.loads(output.getvalue())["platforms"]
            self.assertEqual((result["platforms"], result["workflow"]), (["linux-x64", "macos-arm64"], "generated"))
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                self.assertNotEqual(cli.main(["project", "platforms", str(root), "--add", "macos-x64"]), 0)
            self.assertEqual(recorded(root), ["linux-x64", "macos-arm64"])


def manifest_reader(commit: str, variants=(("linux-x64", "Development"), ("linux-x64", "Release"))):
    """Return a ci_pin manifest reader that serves one published release."""
    def read(url: str, limit: int) -> bytes:
        if url != published_sdk.download_url(commit, published_sdk.MANIFEST_NAME):
            raise urllib.error.HTTPError(url, 404, "Not Found", None, None)
        return json.dumps({"schema": published_sdk.SCHEMA, "commit": commit, "archives": [
            {"platform": platform, "flavor": flavor} for platform, flavor in variants]}).encode()
    return read


class CiPinTests(unittest.TestCase):
    """`ludus project ci pin` moves CI to another Ludus commit and says which SDK CI will use."""

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = make_project(Path(self.temp.name) / "game", ci="github", tools_ref=TOOLS_REF)
        self.pin = self.root / workflow_steps.TOOLS_REVISION_RELPATH
        self.workflow = self.root / ci_setup.WORKFLOW_RELPATH

    def test_moves_the_pin_and_reports_published_sdks(self):
        change = ci_pin.pin_ci(self.root, OTHER_REF, reader=manifest_reader(OTHER_REF))
        self.assertEqual(change.files, [workflow_steps.TOOLS_REVISION_RELPATH])
        self.assertEqual(self.pin.read_text(), OTHER_REF + "\n")
        self.assertEqual(change.plan.previous, TOOLS_REF)
        self.assertEqual(change.publication.state, ci_pin.PUBLICATION_PUBLISHED)
        summary = change.summary()
        self.assertIn("Moved the CI pin to Ludus bbbbbbbb", summary)
        self.assertIn("CI installs the published Development SDK for linux-x64", summary)
        self.assertNotIn("Warning", summary)
        # The current workflow reads the pin, so it is left as generated.
        self.assertTrue(ci_setup.is_unmodified_workflow(self.workflow.read_text()))
        # Moving to the same commit again changes nothing.
        again = ci_pin.pin_ci(self.root, OTHER_REF, reader=manifest_reader(OTHER_REF))
        self.assertEqual(again.files, [])
        self.assertIn("nothing changed", again.summary())

    def test_unpublished_partial_unreachable_and_invalid_releases_warn_but_still_move(self):
        def missing(url, limit):
            raise urllib.error.HTTPError(url, 404, "Not Found", None, None)

        def offline(url, limit):
            raise urllib.error.URLError("no route to host")

        def wrong_commit(url, limit):
            return json.dumps({"schema": published_sdk.SCHEMA, "commit": TOOLS_REF, "archives": []}).encode()

        target_platforms_path = self.root / target_platforms.PLATFORMS_RELPATH
        target_platforms_path.write_text(target_platforms.serialize_platforms(["linux-x64", "macos-arm64"]))
        cases = (
            (missing, ci_pin.PUBLICATION_UNPUBLISHED, "builds the SDK from source"),
            (manifest_reader(OTHER_REF), ci_pin.PUBLICATION_PUBLISHED,
             "no published Development SDK for macos-arm64 (the release has no such archive)"),
            (offline, ci_pin.PUBLICATION_UNREACHABLE, "no route to host"),
            (wrong_commit, ci_pin.PUBLICATION_INVALID, "names another commit"),
        )
        for reader, state, text in cases:
            with self.subTest(state=state):
                self.pin.write_text(TOOLS_REF + "\n")
                change = ci_pin.pin_ci(self.root, OTHER_REF, reader=reader)
                self.assertEqual(change.publication.state, state)
                self.assertIn(text, change.summary())
                self.assertEqual(self.pin.read_text(), OTHER_REF + "\n")
        self.assertIn("promoted main commit", ci_pin.pin_ci(self.root, OTHER_REF, reader=missing).summary())
        offline_change = ci_pin.pin_ci(self.root, OTHER_REF, check=False)
        self.assertEqual(offline_change.publication.state, ci_pin.PUBLICATION_NOT_CHECKED)

    def test_debug_projects_are_told_no_sdk_is_published(self):
        publication = ci_pin.Publication(ci_pin.PUBLICATION_PUBLISHED, "url", variants=[("linux-x64", "Development")])
        self.assertIn("Ludus publishes no Debug SDKs",
                      "\n".join(publication.describe(OTHER_REF, ["linux-x64"], "Debug")))

    def test_refresh_regenerates_only_an_unedited_workflow(self):
        legacy = (Path(__file__).parent / "fixtures/ci_workflow_c1247c053_macos_development.yml").read_text()
        self.workflow.write_text(legacy)
        # Without --refresh only the pin moves, and the summary names the refresh.
        change = ci_pin.pin_ci(self.root, OTHER_REF, check=False)
        self.assertEqual(change.files, [workflow_steps.TOOLS_REVISION_RELPATH])
        self.assertEqual(self.workflow.read_text(), legacy)
        self.assertIn("rerun with --refresh", change.summary())
        change = ci_pin.pin_ci(self.root, TOOLS_REF, refresh=True, check=False)
        self.assertEqual(change.files, [workflow_steps.TOOLS_REVISION_RELPATH, ci_setup.WORKFLOW_RELPATH])
        self.assertEqual(self.workflow.read_text(),
                         ci_setup.workflow_text("linux-x64", preset="linux-clang-development"))

        # An edited workflow is a Conflict with the adoption steps; nothing changes.
        edited = self.workflow.read_text().replace("branches: [main]", "branches: [main, release]")
        self.workflow.write_text(edited)
        with self.assertRaisesRegex(ToolingError, "Rerun without --refresh.*Install the published SDK") as raised:
            ci_pin.pin_ci(self.root, OTHER_REF, refresh=True, check=False)
        self.assertEqual(raised.exception.code, "Conflict")
        self.assertEqual(self.pin.read_text(), TOOLS_REF + "\n")
        self.assertEqual(self.workflow.read_text(), edited)
        # Without --refresh the pin moves and the summary explains the edited workflow.
        change = ci_pin.pin_ci(self.root, OTHER_REF, check=False)
        self.assertEqual(change.files, [workflow_steps.TOOLS_REVISION_RELPATH])
        self.assertIn("has been edited and was left unchanged", change.summary())
        self.assertEqual(self.workflow.read_text(), edited)

    def test_refuses_invalid_input_without_writing(self):
        for ref in (None, "main", "B" * 40):
            with self.subTest(ref=ref), self.assertRaises(ToolingError):
                ci_pin.pin_ci(self.root, ref, check=False)
        bare = make_project(Path(self.temp.name) / "bare")
        with self.assertRaisesRegex(ToolingError, "ludus project ci init"):
            ci_pin.pin_ci(bare, OTHER_REF, check=False)
        self.assertFalse((bare / workflow_steps.TOOLS_REVISION_RELPATH).exists())
        self.pin.unlink()
        self.pin.mkdir()
        with self.assertRaisesRegex(ToolingError, "not a regular file"):
            ci_pin.pin_ci(self.root, OTHER_REF, check=False)
        self.pin.rmdir()
        # A confirmed plan that no longer matches the project is refused.
        self.pin.write_text(OTHER_REF + "\n")
        with self.assertRaisesRegex(ToolingError, "changed after the move was confirmed"):
            ci_pin.pin_ci(self.root, OTHER_REF, check=False,
                          expected_files=[workflow_steps.TOOLS_REVISION_RELPATH])

    def test_a_failed_workflow_write_restores_the_pin(self):
        legacy = (Path(__file__).parent / "fixtures/ci_workflow_c1247c053_macos_development.yml").read_text()
        self.workflow.write_text(legacy)
        real = ci_pin._replace

        def fail_on_workflow(path, data):
            if path.name == "ci.yml":
                raise OSError("disk full")
            real(path, data)

        with mock.patch.object(ci_pin, "_replace", side_effect=fail_on_workflow), \
                self.assertRaisesRegex(OSError, "disk full"):
            ci_pin.pin_ci(self.root, OTHER_REF, refresh=True, check=False)
        self.assertEqual(self.pin.read_text(), TOOLS_REF + "\n")
        self.assertEqual(self.workflow.read_text(), legacy)

    def test_moves_a_cmake_revision_check_with_the_pin(self):
        cmake_lists = self.root / "CMakeLists.txt"
        module = self.root / "cmake/engine.cmake"
        module.parent.mkdir(exist_ok=True)
        authored = (f'set(pinned "{TOOLS_REF}")\n'
                    f'if(NOT Ludus_SOURCE_REVISION STREQUAL "{TOOLS_REF}")\n    message(FATAL_ERROR "pin")\nendif()\n')
        cmake_lists.write_text("project(Game)\n" + authored)
        module.write_text(authored)
        unrelated = self.root / "cmake/other.cmake"
        unrelated.write_text("# no revision here\n")
        self.assertTrue(ci_pin.checks_engine_pin(self.root, TOOLS_REF))
        plan = ci_pin.plan_ci_pin(self.root, OTHER_REF)
        self.assertEqual(plan.revision_checks, ["CMakeLists.txt", "cmake/engine.cmake"])
        self.assertEqual(plan.files, [workflow_steps.TOOLS_REVISION_RELPATH, "CMakeLists.txt", "cmake/engine.cmake"])
        self.assertIn("- CMakeLists.txt (its engine revision check names aaaaaaaa)", plan.describe())
        change = ci_pin.pin_ci(self.root, OTHER_REF, check=False, expected_files=plan.files)
        self.assertEqual(change.files, plan.files)
        self.assertEqual(cmake_lists.read_text(), "project(Game)\n" + authored.replace(TOOLS_REF, OTHER_REF))
        self.assertEqual(module.read_text(), authored.replace(TOOLS_REF, OTHER_REF))
        self.assertEqual(unrelated.read_text(), "# no revision here\n")
        self.assertFalse(ci_pin.checks_engine_pin(self.root, TOOLS_REF))

    def test_detects_the_sdk_pin_check_helper(self):
        cmake_lists = self.root / "CMakeLists.txt"
        cmake_lists.write_text("project(Game)\nfind_package(Ludus CONFIG REQUIRED)\n")
        self.assertFalse(ci_pin.checks_engine_pin(self.root, TOOLS_REF))
        cmake_lists.write_text("project(Game)\nfind_package(Ludus CONFIG REQUIRED)\nludus_check_engine_pin()\n")
        self.assertTrue(ci_pin.checks_engine_pin(self.root, TOOLS_REF))
        # The helper reads the pin file, so moving the pin rewrites no CMake file.
        self.assertEqual(ci_pin.plan_ci_pin(self.root, OTHER_REF).files, [workflow_steps.TOOLS_REVISION_RELPATH])

    def test_a_failed_revision_check_write_restores_the_pin(self):
        cmake_lists = self.root / "CMakeLists.txt"
        authored = f'set(pinned "{TOOLS_REF}")\n'
        cmake_lists.write_text(authored)
        real = ci_pin._replace

        def fail_on_cmake(path, data):
            if path.name == "CMakeLists.txt":
                raise OSError("disk full")
            real(path, data)

        with mock.patch.object(ci_pin, "_replace", side_effect=fail_on_cmake), \
                self.assertRaisesRegex(OSError, "disk full"):
            ci_pin.pin_ci(self.root, OTHER_REF, check=False)
        self.assertEqual(self.pin.read_text(), TOOLS_REF + "\n")
        self.assertEqual(cmake_lists.read_text(), authored)

    def test_offer_names_the_files_and_skips_projects_without_ci(self):
        legacy = (Path(__file__).parent / "fixtures/ci_workflow_c1247c053_macos_development.yml").read_text()
        self.workflow.write_text(legacy)
        offer = ci_pin.offer_ci_pin(self.root, OTHER_REF)
        self.assertEqual(offer.files, [workflow_steps.TOOLS_REVISION_RELPATH, ci_setup.WORKFLOW_RELPATH])
        self.assertTrue(offer.refresh)
        self.assertIn("- .github/workflows/ci.yml", offer.describe())
        self.workflow.write_text(legacy + "# mine\n")
        offer = ci_pin.offer_ci_pin(self.root, OTHER_REF)
        self.assertEqual(offer.files, [workflow_steps.TOOLS_REVISION_RELPATH])
        self.assertFalse(offer.refresh)
        self.assertIn("has been edited, so it is left unchanged", offer.describe())
        self.assertIsNone(ci_pin.offer_ci_pin(self.root, TOOLS_REF))
        self.assertIsNone(ci_pin.offer_ci_pin(make_project(Path(self.temp.name) / "bare"), OTHER_REF))
        self.assertEqual(self.pin.read_text(), TOOLS_REF + "\n")

    def test_ci_init_conflict_names_the_pin_command(self):
        with self.assertRaisesRegex(ToolingError, "ludus project ci pin .* --tools-ref " + OTHER_REF):
            ci_setup.setup_ci(self.root, tools_ref=OTHER_REF, refresh=True)

    def test_cli_pin(self):
        output = io.StringIO()
        with contextlib.redirect_stdout(output), \
                mock.patch.object(ci_pin, "_read_url", side_effect=manifest_reader(OTHER_REF)):
            code = cli.main(["--json", "project", "ci", "pin", str(self.root), "--tools-ref", OTHER_REF])
        self.assertEqual(code, 0)
        result = json.loads(output.getvalue())
        self.assertEqual(result["files"], [workflow_steps.TOOLS_REVISION_RELPATH])
        self.assertEqual(result["publication"]["state"], ci_pin.PUBLICATION_PUBLISHED)
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            code = cli.main(["project", "ci", "pin", str(self.root), "--tools-ref", TOOLS_REF, "--offline",
                             "--refresh"])
        self.assertEqual(code, 0)
        self.assertIn("Moved the CI pin to Ludus aaaaaaaa", output.getvalue())
        self.workflow.write_text(self.workflow.read_text() + "# mine\n")
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            self.assertNotEqual(cli.main(["project", "ci", "pin", str(self.root), "--tools-ref", OTHER_REF,
                                          "--offline", "--refresh"]), 0)
        self.assertEqual(self.pin.read_text(), TOOLS_REF + "\n")



if __name__ == "__main__":
    unittest.main()
