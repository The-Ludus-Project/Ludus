"""Regressions for accidental publication and documentation coverage loss."""
import hashlib
import io
import json
from pathlib import Path
import shutil
import subprocess
import tarfile
import tempfile
import unittest
import stat
import zipfile
import warnings
from unittest.mock import patch

from api_markdown import render_reference
from doxygen_intel_backport import patch_comment_scanner
from api_reference import (ROOT, baseline_at_revision, bootstrap, check_baseline_growth, check_coverage,
                           check_extracted_files, coverage, main, public_inputs, validate_coverage,
                           verify_or_download_archive)


class ApiReferenceTests(unittest.TestCase):
    def setUp(self):
        mac_version = patch("api_reference.platform.mac_ver", return_value=("15.0", ("", "", ""), ""))
        mac_version.start()
        self.addCleanup(mac_version.stop)
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.root = Path(self.directory.name)

    def header(self, name):
        path = self.root / "modules/example" / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text("struct Example {};\n")
        return path

    def cmake(self, files):
        path = self.root / "modules/example/CMakeLists.txt"
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text("target_sources(example PUBLIC FILE_SET public_headers TYPE HEADERS "
                        "BASE_DIRS include FILES " + files + ")\n")

    def test_only_registered_public_headers_are_inputs(self):
        public = self.header("include/ludus/example.h")
        self.header("src/internal/private.h")
        self.header("tests/test.h")
        self.header("include/ludus/detail/helper.h")
        self.cmake("include/ludus/example.h include/ludus/detail/helper.h")
        self.assertEqual(public_inputs(self.root), [public])

    def test_unregistered_and_missing_headers_fail(self):
        self.header("include/ludus/example.h")
        self.header("include/ludus/unregistered.h")
        self.cmake("include/ludus/example.h")
        with self.assertRaisesRegex(ValueError, "missing from"):
            public_inputs(self.root)
        self.cmake("include/ludus/missing.h")
        with self.assertRaisesRegex(ValueError, "Missing"):
            public_inputs(self.root)

    def test_unknown_generated_header_and_glob_fail_closed(self):
        self.cmake('"${GENERATED}/new_policy.hpp"')
        with self.assertRaisesRegex(ValueError, "Unknown generated"):
            public_inputs(self.root)
        self.cmake("${PUBLIC_HEADERS}")
        with self.assertRaises(ValueError):
            public_inputs(self.root)

    def test_removed_description_or_changed_signature_is_new_gap(self):
        baseline = ["function ns::Old()"]
        self.assertEqual(check_coverage({"function ns::Old()"}, baseline), [])
        self.assertEqual(check_coverage({"function ns::Old(int)"}, baseline), ["function ns::Old(int)"])
        self.assertEqual(check_coverage({"function ns::Documented()"}, baseline), ["function ns::Documented()"])

    def test_adding_a_gap_to_the_baseline_cannot_excuse_a_new_api(self):
        previous = ["function ns::Legacy()"]
        proposed = previous + ["function ns::New()"]
        # This bypassed the old gate: both missing descriptions were allowlisted.
        self.assertEqual(check_coverage(set(proposed), proposed), [])
        with self.assertRaisesRegex(ValueError, "may only shrink.*"):
            check_baseline_growth(proposed, previous)
        with self.assertRaisesRegex(ValueError, "ns::Legacy\\(int\\)"):
            check_baseline_growth(["function ns::Legacy(int)"], previous)

    def test_resolved_and_deleted_baseline_entries_cannot_be_reactivated(self):
        baseline = ["function ns::Legacy()", "function ns::Resolved()", "struct ns::Deleted"]
        missing = {"function ns::Legacy()"}
        with self.assertRaisesRegex(ValueError, "Remove resolved or deleted symbols"):
            validate_coverage(missing, baseline)
        reduced = sorted(missing)
        check_baseline_growth(reduced, baseline)
        validate_coverage(missing, reduced)
        with self.assertRaisesRegex(ValueError, "New undocumented.*"):
            validate_coverage(missing | {"function ns::Resolved()"}, reduced)

    def commit_baseline(self, baseline):
        subprocess.run(["git", "init", "--quiet"], cwd=self.root, check=True)
        (self.root / "docs").mkdir()
        (self.root / "docs/api-undocumented.json").write_text(json.dumps(baseline))
        subprocess.run(["git", "add", "docs/api-undocumented.json"], cwd=self.root, check=True)
        subprocess.run(["git", "-c", "user.name=Documentation test", "-c", "user.email=test@example.invalid",
                        "commit", "--quiet", "-m", "Baseline"], cwd=self.root, check=True)
        return subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=self.root, text=True).strip()

    def test_cli_uses_the_base_commit_and_rejects_growth_before_bootstrap(self):
        original = ["function ns::Legacy()"]
        commit = self.commit_baseline(original)
        path = self.root / "docs/api-undocumented.json"
        proposed = original + ["enumvalue ns::Mode::New"]
        path.write_text(json.dumps(proposed))
        self.assertEqual(baseline_at_revision(self.root, commit), original)
        with patch("api_reference.ROOT", self.root), patch("api_reference.bootstrap") as download:
            with self.assertRaisesRegex(ValueError, "ns::Mode::New"):
                main(["--bootstrap", "--baseline-ref", commit])
            download.assert_not_called()
        self.assertEqual(json.loads(path.read_text()), proposed)

    def test_unavailable_comparison_history_fails_closed(self):
        self.commit_baseline([])
        with patch("api_reference.ROOT", self.root), patch("api_reference.bootstrap") as download:
            with self.assertRaisesRegex(ValueError, "Cannot read API baseline"):
                main(["--bootstrap", "--baseline-ref", "missing-commit"])
            download.assert_not_called()

    def test_update_baseline_cannot_be_combined_with_comparison(self):
        with patch("sys.stderr", new_callable=io.StringIO):
            with self.assertRaises(SystemExit) as failure:
                main(["--update-baseline", "--baseline-ref", "HEAD"])
        self.assertEqual(failure.exception.code, 2)

    def test_extraction_cannot_omit_or_add_input_files(self):
        public = self.root / "public.h"
        self.root.joinpath("index.xml").write_text(
            '<doxygenindex><compound refid="file" kind="file"/></doxygenindex>')
        self.root.joinpath("file.xml").write_text(
            '<doxygen><compounddef><location file="private.h"/></compounddef></doxygen>')
        with self.assertRaisesRegex(ValueError, "inventory mismatch"):
            check_extracted_files(self.root, self.root, [public])
        self.root.joinpath("file.xml").write_text(
            '<doxygen><compounddef><location file="public.h"/></compounddef></doxygen>')
        check_extracted_files(self.root, self.root, [public])

    def test_comment_scanner_backport_guards_both_option_lookups(self):
        scanner = self.root / "commentscan.l"
        guard = "(idx > 1) && (yytext[idx-1] == 'f')"
        scanner.write_text(
            f"{guard}\nsize_t idxEnd = fullMatch.find('}}',idx+1);\n"
            f'{guard}\nsize_t idxEnd = fullMatch.find("}}",idx+1);\n'
        )
        patch_comment_scanner(scanner)
        result = scanner.read_text()
        self.assertEqual(result.count("(idx != DString::npos) && " + guard), 2)
        self.assertEqual(result.count("size_t idxEnd = DString::npos;"), 2)
        self.assertEqual(result.count("if (idx != DString::npos) idxEnd = fullMatch.find("), 2)
        scanner.write_text(guard)
        with self.assertRaisesRegex(ValueError, "Unexpected Doxygen source"):
            patch_comment_scanner(scanner)
        self.assertEqual(scanner.read_text(), guard)

    @patch("api_reference.platform.machine", return_value="x86_64")
    @patch("api_reference.platform.system", return_value="Darwin")
    def test_intel_bootstrap_reuses_verified_backport_without_network(self, _system, _machine):
        sources = {
            "doxygen": ("doxygen-intel-source.tar.gz", b"Doxygen source"),
            "bison": ("doxygen-intel-bison.tar.gz", b"Bison source"),
        }
        directory = self.root / "out/doxygen-tools"
        directory.mkdir(parents=True)
        for archive, content in sources.values():
            (directory / archive).write_bytes(content)
        pin = {"macos_x64": {
            "minimum_macos": "15.0",
            "source_backport": {
                name: {"url": "https://example.test/" + archive, "sha256": hashlib.sha256(content).hexdigest()}
                for name, (archive, content) in sources.items()
            },
        }}

        def build(staging, doxygen, bison, minimum_macos):
            self.assertEqual(doxygen.read_bytes(), sources["doxygen"][1])
            self.assertEqual(bison.read_bytes(), sources["bison"][1])
            self.assertEqual(minimum_macos, "15.0")
            candidate = staging / "backported-doxygen"
            candidate.write_bytes(b"patched CLI")
            candidate.chmod(0o755)
            return candidate

        with (
            patch("api_reference.doxygen_intel_backport.build_intel_backport", side_effect=build) as build_tool,
            patch("api_reference.urllib.request.urlopen", side_effect=AssertionError("unexpected download")),
        ):
            binary = Path(bootstrap(self.root, pin))
            self.assertEqual(binary.read_bytes(), b"patched CLI")
            binary.write_bytes(b"damaged installed copy")
            self.assertEqual(Path(bootstrap(self.root, pin)).read_bytes(), b"patched CLI")
            build_tool.assert_called_once()
            (directory / "doxygen-intel-backport").write_bytes(b"damaged cache")
            self.assertEqual(Path(bootstrap(self.root, pin)).read_bytes(), b"patched CLI")
            self.assertEqual(build_tool.call_count, 2)

    def test_pinned_registry_archive_uses_anonymous_access(self):
        content = b"published package"
        archive = self.root / "bison.tar.gz"
        with tempfile.TemporaryDirectory(dir=self.root) as directory:
            artifact = {
                "url": "https://example.test/package",
                "sha256": hashlib.sha256(content).hexdigest(),
                "anonymous_token_url": "https://example.test/token",
            }
            with patch("api_reference.urllib.request.urlopen",
                       side_effect=[io.BytesIO(b'{"token": "anonymous"}'), io.BytesIO(content)]) as download:
                verify_or_download_archive(archive, artifact, Path(directory))
                verify_or_download_archive(archive, artifact, Path(directory))
        self.assertEqual(archive.read_bytes(), content)
        self.assertEqual(download.call_count, 2)
        self.assertEqual(download.call_args_list[0].args[0], artifact["anonymous_token_url"])
        request = download.call_args.args[0]
        self.assertEqual(request.get_full_url(), artifact["url"])
        self.assertEqual(request.unredirected_hdrs["Authorization"], "Bearer anonymous")

    def test_xml_includes_enum_values_and_excludes_private_members(self):
        self.root.joinpath("index.xml").write_text(
            '<doxygenindex><compound refid="sample" kind="struct"/></doxygenindex>')
        self.root.joinpath("sample.xml").write_text('''<doxygen><compounddef kind="struct">
          <compoundname>ns::Sample</compoundname>
          <briefdescription><para>Public state.</para></briefdescription>
          <sectiondef><memberdef kind="function" prot="private"><name>Secret</name></memberdef>
          <memberdef kind="enum" prot="public"><name>Mode</name><qualifiedname>ns::Sample::Mode</qualifiedname>
            <briefdescription><para>Modes.</para></briefdescription>
            <enumvalue><name>Ready</name><briefdescription><para>Ready to use.</para></briefdescription></enumvalue>
            <enumvalue><name>Pending</name></enumvalue>
          </memberdef></sectiondef></compounddef></doxygen>''')
        symbols, missing = coverage(self.root)
        self.assertIn("struct ns::Sample", symbols)
        self.assertEqual(missing, {"enumvalue ns::Sample::Mode::Pending"})
        self.assertFalse(any("Secret" in key for key in symbols))

    def bootstrap_archive(self):
        data = io.BytesIO()
        with tarfile.open(fileobj=data, mode="w:gz") as archive:
            entry = tarfile.TarInfo("doxygen/bin/doxygen")
            binary = b"pinned binary"
            entry.size = len(binary)
            archive.addfile(entry, io.BytesIO(binary))
        content = data.getvalue()
        pin = {"linux_x64_url": "https://example.test/doxygen.tar.gz",
               "sha256": hashlib.sha256(content).hexdigest(),
               "archive_binary": "doxygen/bin/doxygen"}
        return content, pin

    @patch("api_reference.platform.machine", return_value="x86_64")
    @patch("api_reference.platform.system", return_value="Linux")
    def test_bootstrap_identifies_client_and_verifies_download(self, _system, _machine):
        content, pin = self.bootstrap_archive()
        with patch("api_reference.urllib.request.urlopen", return_value=io.BytesIO(content)) as download:
            binary = Path(bootstrap(self.root, pin))
        request = download.call_args.args[0]
        self.assertEqual(request.full_url, pin["linux_x64_url"])
        self.assertEqual(request.get_header("User-agent"), "Ludus-docs/1.0")
        self.assertEqual(binary.read_bytes(), b"pinned binary")
        self.assertTrue(binary.stat().st_mode & 0o111)
        with patch("api_reference.urllib.request.urlopen") as download:
            bootstrap(self.root, pin)
            download.assert_not_called()

    @patch("api_reference.platform.machine", return_value="x86_64")
    @patch("api_reference.platform.system", return_value="Linux")
    def test_bootstrap_rejects_corrupt_download_before_extraction(self, _system, _machine):
        _, pin = self.bootstrap_archive()
        with patch("api_reference.urllib.request.urlopen", return_value=io.BytesIO(b"corrupt")):
            with self.assertRaisesRegex(ValueError, "SHA-256 mismatch"):
                bootstrap(self.root, pin)
        self.assertFalse((self.root / "out/doxygen-tools/bin/doxygen").exists())

    def mac_archive(self, kind="regular", duplicate=False):
        data = io.BytesIO()
        with zipfile.ZipFile(data, "w") as archive:
            entry = zipfile.ZipInfo("doxygen/doxygen")
            entry.create_system = 3
            entry.external_attr = ((stat.S_IFLNK if kind == "symlink" else stat.S_IFREG) | 0o755) << 16
            archive.writestr(entry, b"native binary")
            archive.writestr("../../unexpected", b"never extract")
            if duplicate:
                archive.writestr(entry, b"duplicate")
        content = data.getvalue()
        selected = {"minimum_macos": "15.0", "url": "https://example.test/doxygen.zip",
                    "sha256": hashlib.sha256(content).hexdigest(),
                    "archive_binary": "doxygen/doxygen"}
        return content, {"macos_arm64": selected, "macos_x64": selected}

    def test_mac_architectures_and_cached_binary_repair(self):
        content, pin = self.mac_archive()
        for machine in ("arm64", "aarch64", "x86_64", "AMD64"):
            with self.subTest(machine=machine), patch("api_reference.platform.system", return_value="Darwin"), \
                    patch("api_reference.platform.machine", return_value=machine):
                with patch("api_reference.urllib.request.urlopen", return_value=io.BytesIO(content)):
                    binary = Path(bootstrap(self.root, pin))
                self.assertEqual(binary.read_bytes(), b"native binary")
                binary.write_bytes(b"damaged")
                with patch("api_reference.urllib.request.urlopen", side_effect=AssertionError("network")):
                    bootstrap(self.root, pin)
                self.assertEqual(binary.read_bytes(), b"native binary")
                self.assertFalse((self.root / "unexpected").exists())

    @patch("api_reference.platform.machine", return_value="arm64")
    @patch("api_reference.platform.system", return_value="Darwin")
    def test_mac_rejects_symlink_and_preserves_existing_binary(self, _system, _machine):
        content, pin = self.mac_archive("symlink")
        binary = self.root / "out/doxygen-tools/bin/doxygen"
        binary.parent.mkdir(parents=True)
        binary.write_bytes(b"existing tool")
        with patch("api_reference.urllib.request.urlopen", return_value=io.BytesIO(content)):
            with self.assertRaisesRegex(ValueError, "regular archive member"):
                bootstrap(self.root, pin)
        self.assertEqual(binary.read_bytes(), b"existing tool")
        self.assertFalse(list(binary.parents[1].glob("staging-*")))

    @patch("api_reference.platform.machine", return_value="x86_64")
    @patch("api_reference.platform.system", return_value="Darwin")
    def test_failed_mac_download_preserves_existing_archive_and_binary(self, _system, _machine):
        content, pin = self.mac_archive()
        with patch("api_reference.urllib.request.urlopen", return_value=io.BytesIO(content)):
            binary = Path(bootstrap(self.root, pin))
        pin["macos_x64"]["sha256"] = "0" * 64
        with patch("api_reference.urllib.request.urlopen", return_value=io.BytesIO(b"bad")):
            with self.assertRaisesRegex(ValueError, "SHA-256 mismatch"):
                bootstrap(self.root, pin)
        self.assertEqual(binary.read_bytes(), b"native binary")
        self.assertEqual((binary.parents[1] / "doxygen-macos-x64.zip").read_bytes(), content)

    @patch("api_reference.platform.machine", return_value="arm64")
    @patch("api_reference.platform.system", return_value="Darwin")
    def test_mac_duplicate_and_missing_cli_members_fail(self, _system, _machine):
        with warnings.catch_warnings():
            warnings.simplefilter("ignore", UserWarning)
            content, pin = self.mac_archive(duplicate=True)
        for member in ("doxygen/doxygen", "missing"):
            with self.subTest(member=member):
                pin["macos_arm64"]["archive_binary"] = member
                with patch("api_reference.urllib.request.urlopen", return_value=io.BytesIO(content)):
                    with self.assertRaisesRegex(ValueError, "exactly one CLI binary"):
                        bootstrap(self.root, pin)
                self.assertFalse((self.root / "out/doxygen-tools/bin/doxygen").exists())

    @patch("api_reference.platform.machine", return_value="arm64")
    @patch("api_reference.platform.system", return_value="Darwin")
    def test_old_or_unknown_macos_fails_before_download(self, _system, _machine):
        _, pin = self.mac_archive()
        for version in ("14.7.8", "13.0", "", "unknown"):
            with self.subTest(version=version), \
                    patch("api_reference.platform.mac_ver", return_value=(version, (), "")), \
                    patch("api_reference.urllib.request.urlopen") as download:
                with self.assertRaisesRegex(ValueError, "use --doxygen"):
                    bootstrap(self.root, pin)
                download.assert_not_called()
                self.assertFalse((self.root / "out").exists())

    def test_unsupported_host_fails_before_network_or_output(self):
        for system, machine in (("Windows", "AMD64"), ("Linux", "aarch64"), ("Darwin", "ppc")):
            with self.subTest(system=system, machine=machine), \
                    patch("api_reference.platform.system", return_value=system), \
                    patch("api_reference.platform.machine", return_value=machine), \
                    patch("api_reference.urllib.request.urlopen") as download:
                with self.assertRaisesRegex(ValueError, "use --doxygen"):
                    bootstrap(self.root, {})
                download.assert_not_called()
                self.assertFalse((self.root / "out").exists())

    def test_concepts_are_subject_to_the_coverage_gate(self):
        self.root.joinpath("index.xml").write_text(
            '<doxygenindex><compound refid="concept" kind="concept"/></doxygenindex>')
        self.root.joinpath("concept.xml").write_text(
            '<doxygen><compounddef kind="concept"><compoundname>ns::Valid</compoundname>'
            '</compounddef></doxygen>')
        symbols, missing = coverage(self.root)
        self.assertEqual(symbols, {"concept ns::Valid"})
        self.assertEqual(missing, symbols)

    def write_xml(self, directory, compounds):
        directory.mkdir(parents=True, exist_ok=True)
        directory.joinpath("index.xml").write_text("<doxygenindex>" + "".join(
            f'<compound refid="{refid}" kind="{kind}"/>' for refid, kind, _ in compounds) + "</doxygenindex>")
        for refid, kind, body in compounds:
            directory.joinpath(refid + ".xml").write_text(
                f'<doxygen><compounddef kind="{kind}" id="{refid}">{body}</compounddef></doxygen>')

    def render(self, xml, header):
        (self.root / "docs").mkdir(exist_ok=True)
        (self.root / "docs/api-main.md").write_text("# API\n\nPublic contracts.\n")
        output = self.root / "markdown"
        render_reference(self.root, xml, output, [header])
        return {path.name: path.read_text() for path in (output / "api").glob("*.md")}

    def test_detail_and_internal_namespaces_are_neither_counted_nor_rendered(self):
        header = self.header("include/ludus/example.h")
        xml = self.root / "xml"
        undocumented = ('<memberdef kind="function" prot="public" id="{id}"><name>{name}</name>'
                        '<qualifiedname>{qualified}</qualifiedname><definition>void {qualified}</definition>'
                        '<argsstring>() noexcept</argsstring></memberdef>')
        self.write_xml(xml, [
            ("namespacens", "namespace",
             "<compoundname>ns</compoundname><briefdescription><para>Public.</para></briefdescription>"
             '<innernamespace refid="namespacens_1_1detail">ns::detail</innernamespace>'
             '<sectiondef kind="func">' +
             undocumented.format(id="namespacens_1avisible", name="Visible", qualified="ns::Visible") +
             undocumented.format(id="namespacens_1adetail", name="detail", qualified="ns::detail") +
             # File and namespace compounds can both list a hidden namespace's members.
             undocumented.format(id="namespacens_1_1detail_1ahelper", name="Helper",
                                 qualified="ns::detail::Helper") + "</sectiondef>"),
            ("namespacens_1_1detail", "namespace", "<compoundname>ns::detail</compoundname>"
             '<sectiondef kind="func">' + undocumented.format(
                 id="namespacens_1_1detail_1ahelper", name="Helper", qualified="ns::detail::Helper") +
             "</sectiondef>"),
            ("namespacens_1_1internal", "namespace", "<compoundname>ns::internal</compoundname>"),
            ("structns_1_1detail_1_1nested_1_1Impl", "struct",
             "<compoundname>ns::detail::nested::Impl</compoundname>"),
            ("classns_1_1internal_1_1Device", "class", "<compoundname>ns::internal::Device</compoundname>"),
        ])
        symbols, missing = coverage(xml)
        self.assertEqual(symbols, {"function ns::Visible() noexcept", "function ns::detail() noexcept"})
        self.assertEqual(missing, symbols)
        pages = self.render(xml, header)
        self.assertEqual(set(pages), {"namespacens.md", "namespaces.md", "annotated.md", "concepts.md",
                                      "files.md", "index.md"})
        rendered = "".join(pages.values())
        for hidden in ("Helper", "Impl", "Device", "ns::internal", "namespacens_1_1detail"):
            self.assertNotIn(hidden, rendered)
        self.assertIn("ns::Visible", pages["namespacens.md"])
        self.assertIn("ns::detail() noexcept", pages["namespacens.md"])

    def pinned_doxygen(self):
        pin = json.loads((ROOT / "config/doxygen_toolchain.json").read_text())
        for candidate in (ROOT / "out/doxygen-tools/bin/doxygen", shutil.which("doxygen")):
            if candidate is None or not Path(candidate).is_file():
                continue
            try:
                version = subprocess.check_output([str(candidate), "--version"], text=True).split()[0]
            except (OSError, subprocess.CalledProcessError, IndexError):
                continue
            if version == pin["version"]:
                return str(candidate)
        self.skipTest(f"pinned Doxygen {pin['version']} is unavailable; run scripts/build-api --bootstrap")

    def test_doxyfile_excludes_detail_and_internal_namespaces(self):
        executable = self.pinned_doxygen()
        # Doxygen matches the main page against resolved inputs (macOS /var is a symlink).
        self.root = self.root.resolve()
        header = self.root / "modules/example/include/ludus/example.hpp"
        header.parent.mkdir(parents=True)
        header.write_text("""#pragma once
/// @file
/// Public example declarations.
namespace ns
{
/// Public entry point.
void Visible() noexcept;
/// A public type whose member reuses a hidden scope's spelling.
struct Holder
{
    /// Public accessor.
    void detail() noexcept;
};
namespace detail
{
void Helper() noexcept;
namespace nested
{
struct Impl
{
    int Value;
};
}
}
namespace internal
{
enum class State
{
    On,
};
}
}
""")
        (self.root / "docs").mkdir()
        main_page = self.root / "docs/api-main.md"
        main_page.write_text("# API\n\nPublic contracts.\n")
        output = self.root / "out"
        config = self.root / "Doxyfile"
        config.write_text((ROOT / "docs/Doxyfile").read_text() + f'\nOUTPUT_DIRECTORY = "{output}"\n' +
                          f'INPUT = "{header}" "{main_page}"\n')
        subprocess.run([executable, str(config)], cwd=self.root, check=True)
        xml = output / "xml"
        self.assertEqual(sorted(path.name for path in xml.glob("namespace*.xml")), ["namespacens.xml"])
        symbols, _ = coverage(xml)
        self.assertEqual(symbols, {"function ns::Visible() noexcept", "struct ns::Holder",
                                   "function ns::Holder::detail() noexcept"})
        rendered = "".join(self.render(xml, header).values())
        for hidden in ("Helper", "Impl", "State", "ns::internal"):
            self.assertNotIn(hidden, rendered)


if __name__ == "__main__":
    unittest.main()
