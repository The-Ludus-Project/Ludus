"""Download fallback contracts for pinned shader tools and browser build inputs."""
import hashlib
import importlib.machinery
import importlib.util
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock
import urllib.error
import zipfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/python"))
import editor_web
import pinned_download as PROBE
import web_build

PAYLOAD = b"pinned package bytes"
PACKAGE = "spirv-tools_2025.1~rc1-1~ubuntu0.24.04.2_amd64.deb"
SECURITY_URL = "https://security.ubuntu.com/ubuntu/pool/universe/s/spirv-tools/" + PACKAGE


class Response:
    """Minimal urlopen context manager that serves fixed bytes."""

    def __init__(self, payload: bytes):
        self.payload = payload
        self.offset = 0

    def __enter__(self):
        return self

    def __exit__(self, *exception):
        return False

    def read(self, size: int = -1) -> bytes:
        end = len(self.payload) if size < 0 else min(len(self.payload), self.offset + size)
        chunk = self.payload[self.offset:end]
        self.offset = end
        return chunk


def forbidden(url: str) -> urllib.error.HTTPError:
    return urllib.error.HTTPError(url, 403, "Forbidden", {}, None)


def bad_gateway(url: str) -> urllib.error.HTTPError:
    return urllib.error.HTTPError(url, 502, "Bad Gateway", {}, None)


class ShaderProbeFetchTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.archive = Path(self.directory.name) / "spirv-tools.deb"
        self.pin = {"url": SECURITY_URL, "sha256": hashlib.sha256(PAYLOAD).hexdigest()}
        self.requested = []
        self.sleeps = []

    def tearDown(self):
        self.directory.cleanup()

    def fetch(self, serve):
        def urlopen(request, timeout):
            self.requested.append(request.full_url)
            return serve(request.full_url)
        with mock.patch.object(PROBE.urllib.request, "urlopen", urlopen):
            PROBE.fetch("spirv_tools", self.pin, self.archive, sleep=self.sleeps.append)

    def test_ubuntu_pool_package_lists_official_mirrors_after_the_pin(self):
        sources = PROBE.download_sources(self.pin)
        self.assertEqual(sources[0], SECURITY_URL)
        self.assertIn("http://azure.archive.ubuntu.com/ubuntu/pool/universe/s/spirv-tools/" + PACKAGE, sources)
        self.assertEqual(sources[-1], "https://launchpad.net/ubuntu/+archive/primary/+files/" + PACKAGE)
        self.assertEqual(len(sources), len(set(sources)))

    def test_release_assets_keep_api_then_release_url_without_mirrors(self):
        pin = {"release_asset_api": "https://api.github.com/asset/1", "url": "https://github.com/release.tar.gz"}
        self.assertEqual(PROBE.download_sources(pin), [pin["release_asset_api"], pin["url"]])

    def test_forbidden_security_mirror_falls_back_to_a_verified_mirror(self):
        def serve(url):
            if url.startswith("https://security.ubuntu.com/"):
                raise forbidden(url)
            return Response(PAYLOAD)
        self.fetch(serve)
        self.assertEqual(self.archive.read_bytes(), PAYLOAD)
        self.assertEqual(self.requested[:2], [SECURITY_URL, SECURITY_URL])
        self.assertTrue(self.requested[2].startswith("http://azure.archive.ubuntu.com/"))
        self.assertEqual(self.sleeps, [PROBE.RETRY_DELAY_SECONDS])

    def test_transient_failure_retries_the_same_source(self):
        failures = [forbidden(SECURITY_URL)]

        def serve(url):
            if failures:
                raise failures.pop()
            return Response(PAYLOAD)
        self.fetch(serve)
        self.assertEqual(self.requested, [SECURITY_URL, SECURITY_URL])
        self.assertEqual(self.archive.read_bytes(), PAYLOAD)

    def test_bad_gateway_from_a_single_source_archive_retries_it(self):
        # Batch 49889487541: GitHub's archive service answered the SPIRV-Cross source download with one 502.
        url = "https://github.com/KhronosGroup/SPIRV-Cross/archive/refs/tags/pinned.tar.gz"
        self.pin = {"url": url, "sha256": hashlib.sha256(PAYLOAD).hexdigest()}
        failures = [bad_gateway(url)]

        def serve(requested):
            if failures:
                raise failures.pop()
            return Response(PAYLOAD)
        self.fetch(serve)
        self.assertEqual(self.requested, [url, url])
        self.assertEqual(self.sleeps, [PROBE.RETRY_DELAY_SECONDS])
        self.assertEqual(self.archive.read_bytes(), PAYLOAD)

    def test_shader_probe_uses_the_shared_fetch(self):
        loader = importlib.machinery.SourceFileLoader("ludus_shader_probe", str(ROOT / "scripts/shader-probe"))
        probe = importlib.util.module_from_spec(importlib.util.spec_from_loader("ludus_shader_probe", loader))
        loader.exec_module(probe)
        self.assertIs(probe.fetch, PROBE.fetch)

    def test_mismatched_bytes_move_to_the_next_source_and_are_never_kept(self):
        def serve(url):
            return Response(b"tampered" if url == SECURITY_URL else PAYLOAD)
        self.fetch(serve)
        self.assertEqual(self.requested.count(SECURITY_URL), 1)
        self.assertEqual(self.archive.read_bytes(), PAYLOAD)

    def test_every_source_failing_reports_each_and_leaves_no_archive(self):
        def serve(url):
            raise forbidden(url)
        with self.assertRaises(RuntimeError) as failure:
            self.fetch(serve)
        sources = PROBE.download_sources(self.pin)
        self.assertEqual(len(self.requested), len(sources) * PROBE.DOWNLOAD_ATTEMPTS)
        for source in sources:
            self.assertIn(source, str(failure.exception))
        self.assertFalse(self.archive.exists())
        self.assertFalse(self.archive.with_suffix(".download").exists())

    def test_verified_existing_archive_skips_the_network(self):
        self.archive.write_bytes(PAYLOAD)
        self.fetch(lambda url: self.fail(f"unexpected download of {url}"))
        self.assertEqual(self.requested, [])


class WebGpuPortTests(unittest.TestCase):
    """Use the shipping archive and both entry points without installing an SDK."""

    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.lock = json.loads((ROOT / "config/web_toolchain.json").read_text())
        self.version = self.lock["emdawnwebgpu"]
        self.filename = f"emdawnwebgpu_pkg-{self.version}.zip"
        self.url = f"https://github.com/google/dawn/releases/download/{self.version}/{self.filename}"
        relative = Path("third_party/emdawnwebgpu") / self.filename
        self.archive = self.root / relative
        self.archive.parent.mkdir(parents=True)
        self.archive.write_bytes((ROOT / relative).read_bytes())
        self.sdk = self.root / "emsdk"
        self.emscripten = self.sdk / "upstream/emscripten"
        self.ports = self.emscripten / "cache/ports"
        self.destination = self.ports / "emdawnwebgpu"
        self.header = self.destination / "emdawnwebgpu_pkg/webgpu/include/webgpu/webgpu.h"
        self.port = self.emscripten / "tools/ports/emdawnwebgpu.py"
        self.port.parent.mkdir(parents=True)
        self.port.write_text(f"_VERSION = '{self.version}'\nSHA512 = '{self.lock['emdawnwebgpu_sha512']}'\n"
                             "EXTERNAL_PORT = f'https://github.com/google/dawn/releases/download/{_VERSION}/"
                             "emdawnwebgpu_pkg-{_VERSION}.zip'\n"
                             "PORT_FILE = 'emdawnwebgpu_pkg/emdawnwebgpu.port.py'\n")
        loader = importlib.machinery.SourceFileLoader("ludus_webgpu_probe", str(ROOT / "scripts/webgpu-probe"))
        self.probe = importlib.util.module_from_spec(importlib.util.spec_from_loader(loader.name, loader))
        loader.exec_module(self.probe)
        self.probe.ROOT = self.root
        self.probe.run = mock.Mock(return_value=self.lock["emscripten"])
        self.probe.tool = mock.Mock(return_value="cmake")

    def prepare(self):
        with mock.patch("subprocess.check_output", return_value=str(self.ports)):
            self.probe.verify_sdk(self.sdk, self.lock)

    def test_probe_and_editor_restore_from_clean_cache_without_network(self):
        with mock.patch("urllib.request.urlopen", side_effect=AssertionError("unexpected download")):
            self.prepare()
            self.assertEqual((self.destination / ".emscripten_url").read_text(), self.url + "\n")
            with zipfile.ZipFile(self.archive) as source:
                expected = source.read(self.header.relative_to(self.destination).as_posix())
            self.assertEqual(self.header.read_bytes(), expected)
            self.ports.rename(self.root / "probe-cache")
            with mock.patch.object(editor_web, "ROOT", self.root), \
                    mock.patch("subprocess.run", return_value=mock.Mock(stdout=b"PATH=/bin\0")), \
                    mock.patch("subprocess.check_output", side_effect=[self.lock["emscripten"], str(self.ports)]):
                editor_web.sdk_environment(self.sdk, self.lock)
            self.assertEqual(self.header.read_bytes(), expected)
            self.assertEqual((self.destination / ".emscripten_url").read_text(), self.url + "\n")

    def test_warm_cache_preserves_headers_and_repairs_edits_despite_matching_marker(self):
        self.prepare()
        original = self.header.read_bytes()
        bytecode = self.destination / "emdawnwebgpu_pkg/__pycache__/stale.pyc"
        bytecode.parent.mkdir()
        bytecode.write_bytes(b"stale")
        self.header.touch()
        before = self.header.stat()
        self.prepare()
        self.assertFalse(bytecode.exists())
        self.assertEqual(self.header.stat().st_mtime_ns, before.st_mtime_ns)
        self.header.write_bytes(b"edited")
        self.prepare()
        self.assertEqual(self.header.read_bytes(), original)
        self.header.unlink()
        self.prepare()
        self.assertEqual(self.header.read_bytes(), original)

    def test_wrong_digest_refuses_cold_and_warm_restore_without_redownloading(self):
        original = self.archive.read_bytes()
        self.archive.write_bytes(original + b"changed")
        with mock.patch("urllib.request.urlopen", side_effect=AssertionError("unexpected download")):
            with self.assertRaisesRegex(RuntimeError, "SHA-512 mismatch.*emdawnwebgpu_sha512"):
                self.prepare()
            self.assertFalse(self.destination.exists())
            self.archive.write_bytes(original)
            self.prepare()
            before = self.header.read_bytes()
            self.archive.write_bytes(b"wrong")
            with self.assertRaisesRegex(RuntimeError, "SHA-512 mismatch"):
                self.prepare()
            self.assertEqual(self.header.read_bytes(), before)

    def test_missing_archive_download_checks_pin_and_explains_offline_repair(self):
        original = self.archive.read_bytes()
        self.archive.unlink()
        with mock.patch("urllib.request.urlopen", side_effect=forbidden(self.url)):
            with self.assertRaisesRegex(RuntimeError, "emdawnwebgpu_sha512.*git restore") as failure:
                self.prepare()
            self.assertIn(self.url, str(failure.exception))
        with mock.patch("urllib.request.urlopen", return_value=Response(b"wrong")):
            with self.assertRaisesRegex(RuntimeError, "SHA-512 mismatch"):
                self.prepare()
        self.assertFalse(self.destination.exists())
        with mock.patch("urllib.request.urlopen", return_value=Response(original)):
            self.prepare()
        self.assertTrue(self.header.is_file())

    def test_failed_publication_restores_the_previous_tree(self):
        self.prepare()
        self.header.write_bytes(b"previous")
        rename = Path.rename

        def fail_publication(path, target):
            if path.name == "staged" and target == self.destination:
                raise OSError("publication failed")
            return rename(path, target)

        with mock.patch.object(Path, "rename", fail_publication):
            with self.assertRaisesRegex(OSError, "publication failed"):
                self.prepare()
        self.assertEqual(self.header.read_bytes(), b"previous")
        self.assertEqual(list(self.ports.iterdir()), [self.destination])

    def test_rejects_different_compiler_cache_before_publication(self):
        with mock.patch("subprocess.check_output", return_value=str(self.root / "other")):
            with self.assertRaisesRegex(RuntimeError, "EM_PORTS"):
                self.probe.verify_sdk(self.sdk, self.lock)
        self.assertFalse(self.ports.exists())

    def test_rejects_mismatched_sdk_before_publication(self):
        self.port.write_text(self.port.read_text().replace(self.version, "v0"))
        with self.assertRaisesRegex(RuntimeError, "config/web_toolchain.json"):
            self.prepare()
        self.assertFalse(self.ports.exists())


class FontArchiveTests(unittest.TestCase):
    """Batch 51360303392: a runner could not reach FreeType's only listed host, which was tried once."""
    FIRST = "https://first.test/font-1.tar.xz"
    SECOND = "https://second.test/font-1.tar.xz"

    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.archive = self.root / "out/host-tools/web-text/font-1.tar.xz"
        self.requested = []

    def prepare(self, serve):
        def urlopen(request, timeout):
            self.requested.append(request.full_url)
            return serve(request.full_url)
        pin = {"version": "1", "urls": [self.FIRST, self.SECOND], "sha256": hashlib.sha256(PAYLOAD).hexdigest()}
        with mock.patch.object(PROBE.urllib.request, "urlopen", urlopen):
            web_build.prepare_font_archives(self.root, {"font": pin}, sleep=lambda seconds: None)

    def test_unreachable_host_gives_way_to_the_next_source(self):
        def serve(url):
            if url == self.FIRST:
                raise urllib.error.URLError("Network is unreachable")
            return Response(PAYLOAD)
        self.prepare(serve)
        self.assertEqual(self.requested, [self.FIRST] * PROBE.DOWNLOAD_ATTEMPTS + [self.SECOND])
        self.assertEqual(self.archive.read_bytes(), PAYLOAD)

    def test_every_failed_source_is_named_and_altered_bytes_are_never_kept(self):
        def serve(url):
            if url == self.FIRST:
                raise urllib.error.URLError("Network is unreachable")
            return Response(b"tampered")
        with self.assertRaises(RuntimeError) as failure:
            self.prepare(serve)
        self.assertIn(self.FIRST, str(failure.exception))
        self.assertIn(self.SECOND, str(failure.exception))
        self.assertFalse(self.archive.exists())

    def test_every_pinned_font_has_a_second_source(self):
        pins = json.loads((ROOT / "config/web_toolchain.json").read_text(encoding="utf-8"))["font_sources"]
        for name, pin in pins.items():
            with self.subTest(font=name):
                self.assertGreater(len(set(pin["urls"])), 1)


if __name__ == "__main__":
    unittest.main()
