"""Regressions for editor payload admission and pinned source archives."""
import hashlib
import io
import json
import os
import shutil
import subprocess
from pathlib import Path
import tarfile
import tempfile
import unittest
from unittest.mock import patch

import editor_web
import editor_web_check
from editor_web import (PAYLOAD, PLAYER_PAYLOAD, PLAYERS, QT_SOURCE_CHANGES_NOTICE, ROOT,
                        TREE_SITTER_GRAMMAR_NOTICES, apply_qt_source_changes, describe_qt_source_changes, download,
                        check_qt_host, extract, qt_source_notice, validate_package)


class EditorPackageTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.site = Path(self.directory.name)
        changes = patch("editor_web.QT_SOURCE_CHANGES", ())
        changes.start()
        self.addCleanup(changes.stop)
        for name in (*PAYLOAD, *PLAYER_PAYLOAD):
            (self.site / name).parent.mkdir(parents=True, exist_ok=True)
            (self.site / name).write_text("ludus_editor.wasm")
        # Editor: 64 MiB initial (1024 pages), 2 GiB maximum (32768); players: 32 MiB (512), 256 MiB (4096).
        (self.site / "ludus_editor.wasm").write_bytes(b"\0asm\x01\0\0\0\x05\x07\x01\x01\x80\x08\x80\x80\x02")
        for sample in PLAYERS:
            (self.site / "players" / sample / "game.wasm").write_bytes(b"\0asm\x01\0\0\0\x05\x06\x01\x01\x80\x04\x80\x20")
            (self.site / "players" / sample / "game.js").write_text("game.wasm")
        (self.site / "licenses").mkdir()
        self.qt = json.loads((ROOT / "config/editor_web_toolchain.json").read_text())
        (self.site / "NOTICE.txt").write_text(qt_source_notice(self.qt))
        for name in ("Ludus.txt", "Qt-LGPL-3.0.txt", "Emscripten.txt", "miniaudio.txt", "yyjson.txt", "tree-sitter.txt", *TREE_SITTER_GRAMMAR_NOTICES, "Luau.txt", "Luau-lua.txt", "emdawnwebgpu.txt", "webgpu-native.txt"):
            (self.site / "licenses" / name).write_text("notice")
        self.manifest()

    def manifest(self, **values):
        data = {"qt": self.qt, "single_threaded": True, "sha256": {
            name: hashlib.sha256((self.site / name).read_bytes()).hexdigest() for name in (*PAYLOAD, *PLAYER_PAYLOAD)}}
        data.update(values)
        (self.site / "build-info.json").write_text(json.dumps(data))

    def test_complete_package(self):
        validate_package(self.site)

    def test_player_is_required_and_checked(self):
        asset = self.site / "players/live-edit-game/game.wasm"
        asset.write_bytes(b"broken")
        with self.assertRaisesRegex(ValueError, "checksum mismatch"):
            validate_package(self.site)
        asset.unlink()
        with self.assertRaisesRegex(ValueError, "Missing or symlinked"):
            validate_package(self.site)

    def test_icon_is_required_in_browser_payload(self):
        (self.site / "ludus-icon.png").unlink()
        with self.assertRaisesRegex(ValueError, "Missing or symlinked editor asset: ludus-icon.png"):
            validate_package(self.site)

    def test_modified_missing_and_symlinked_assets(self):
        asset = self.site / "editor.js"
        asset.write_text("changed")
        with self.assertRaisesRegex(ValueError, "checksum mismatch"):
            validate_package(self.site)
        asset.unlink()
        with self.assertRaisesRegex(ValueError, "Missing or symlinked"):
            validate_package(self.site)
        asset.symlink_to(self.site / "index.html")
        with self.assertRaisesRegex(ValueError, "Missing or symlinked"):
            validate_package(self.site)

    def test_shared_memory_and_false_identity(self):
        wasm = self.site / "ludus_editor.wasm"
        wasm.write_bytes(wasm.read_bytes().replace(b"\x05\x07\x01\x01", b"\x05\x07\x01\x03"))
        self.manifest()
        with self.assertRaisesRegex(ValueError, "memory policy"):
            validate_package(self.site)
        wasm.write_bytes(wasm.read_bytes().replace(b"\x05\x07\x01\x03", b"\x05\x07\x01\x01"))
        self.manifest(single_threaded=False)
        with self.assertRaisesRegex(ValueError, "shared memory"):
            validate_package(self.site)

    def test_license_cannot_be_omitted(self):
        (self.site / "licenses/Qt-LGPL-3.0.txt").unlink()
        with self.assertRaisesRegex(ValueError, "Missing editor license"):
            validate_package(self.site)

    def test_wrong_qt_source_is_rejected(self):
        self.manifest(qt={**self.qt, "qt": "old"})
        with self.assertRaisesRegex(ValueError, "Qt source differs"):
            validate_package(self.site)
        self.manifest()
        (self.site / "NOTICE.txt").write_text("Qt source base: old")
        with self.assertRaisesRegex(ValueError, "Qt source differs"):
            validate_package(self.site)

    def test_unpatched_qt_has_no_stale_diff(self):
        self.assertIn(self.qt["qtbase_archive"], (self.site / "NOTICE.txt").read_text())
        (self.site / "licenses" / QT_SOURCE_CHANGES_NOTICE).write_text("old diff")
        with self.assertRaisesRegex(ValueError, "Unexpected Qt source diff"):
            validate_package(self.site)

    @patch("editor_web.QT_SOURCE_CHANGES", ({"path": "example.cpp"},))
    def test_patched_qt_still_requires_a_diff(self):
        (self.site / "NOTICE.txt").write_text(qt_source_notice(self.qt))
        with self.assertRaisesRegex(ValueError, "Missing editor license: " + QT_SOURCE_CHANGES_NOTICE):
            validate_package(self.site)

    def test_grammar_license_cannot_be_omitted(self):
        (self.site / "licenses/tree-sitter-luau.txt").unlink()
        with self.assertRaisesRegex(ValueError, "Missing editor license: tree-sitter-luau.txt"):
            validate_package(self.site)

    def test_wrong_host_tool_version_is_rejected(self):
        (self.site / "libexec").mkdir()
        for name in ("moc", "rcc"):
            (self.site / "libexec" / name).touch()
        with patch("editor_web.subprocess.check_output", side_effect=["moc 1", "rcc 2"]):
            with self.assertRaisesRegex(ValueError, "rcc.*Supply Qt 1"):
                check_qt_host(self.site, "1")

    def test_verified_archive_is_reused_without_network(self):
        archive = self.site / "source.tar"
        archive.write_bytes(b"source")
        with patch("editor_web.urllib.request.urlretrieve") as retrieve:
            download("https://example.test/source", archive, hashlib.sha256(b"source").hexdigest())
            retrieve.assert_not_called()

    def test_unverified_archive_is_rejected(self):
        archive = self.site / "source.tar"
        archive.write_bytes(b"source")
        with patch("editor_web.urllib.request.urlretrieve"):
            with self.assertRaisesRegex(ValueError, "checksum mismatch"):
                download("https://example.test/source", archive, "wrong")

    def test_archive_cannot_escape_output(self):
        archive = self.site / "source.tar"
        with tarfile.open(archive, "w") as target:
            entry = tarfile.TarInfo("../escaped")
            entry.size = 1
            target.addfile(entry, io.BytesIO(b"x"))
        with self.assertRaises(tarfile.FilterError):
            extract(archive, self.site / "extract")
        self.assertFalse((self.site / "escaped").exists())


class QtSourceChangeTests(unittest.TestCase):
    """The Qt source the browser editor builds and ships, relative to the pinned archive."""

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.source = Path(self.directory.name)
        self.changes = ({"path": "src/example.cpp", "original": "before();\n", "replacement": "after();\n"},)
        changes = patch("editor_web.QT_SOURCE_CHANGES", self.changes)
        changes.start()
        self.addCleanup(changes.stop)
        self.pinned = {}
        for change in self.changes:
            path = self.source / change["path"]
            path.parent.mkdir(parents=True, exist_ok=True)
            self.pinned[change["path"]] = "// before\n" + change["original"] + "// after\n"
            path.write_text(self.pinned[change["path"]])

    def test_change_applies_once_and_is_idempotent(self):
        apply_qt_source_changes(self.source)
        apply_qt_source_changes(self.source)
        for change in self.changes:
            text = (self.source / change["path"]).read_text()
            self.assertEqual(text, "// before\n" + change["replacement"] + "// after\n")

    def test_unknown_source_is_refused_unchanged(self):
        change = self.changes[0]
        path = self.source / change["path"]
        path.write_text("// a different Qt\n")
        with self.assertRaisesRegex(ValueError, "matches neither the pinned Qt nor Ludus's change"):
            apply_qt_source_changes(self.source)
        self.assertEqual(path.read_text(), "// a different Qt\n")

    def test_shipped_diff_restores_the_pinned_source(self):
        apply_qt_source_changes(self.source)
        diff = describe_qt_source_changes(self.source)
        # Each test file fits in one hunk, so its two sides are the pinned and the built source.
        for change, section in zip(self.changes, diff.split("--- a/")[1:], strict=True):
            header, _, body = section.partition("\n@@")
            self.assertEqual(header, change["path"] + "\n+++ b/" + change["path"])
            lines = body.splitlines(keepends=True)[1:]
            pinned = "".join(line[1:] for line in lines if line[0] in " -")
            built = "".join(line[1:] for line in lines if line[0] in " +")
            self.assertEqual(pinned, self.pinned[change["path"]])
            self.assertEqual(built, (self.source / change["path"]).read_text())


class EditorObjectCheckTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name).resolve()
        self.editor = self.root / "apps/editor"
        self.editor.mkdir(parents=True)
        self.build = self.root / "build"
        self.build.mkdir()
        self.source = Path("apps/editor/changed file.cpp")
        (self.root / self.source).write_text("int value;")
        self.git("init", "-q")
        self.git("add", ".")
        self.git("-c", "user.name=Test", "-c", "user.email=test@example.org", "commit", "-qm", "base")

    def git(self, *arguments):
        subprocess.run(["git", *arguments], cwd=self.root, check=True)

    def check(self):
        with patch.object(editor_web, "ROOT", self.root), patch("sys.argv", ["build-web-editor", "--check-changed", "HEAD"]):
            return editor_web.main()

    def test_unrelated_and_header_only_skip_before_bootstrap(self):
        (self.root / "README.md").write_text("docs")
        with patch.object(editor_web, "build_editor") as configure:
            self.assertEqual(self.check(), editor_web_check.UNRELATED)
            (self.editor / "only.h").write_text("// change")
            self.assertEqual(self.check(), editor_web_check.INCOMPLETE)
            configure.assert_not_called()

    def test_branch_diff_includes_staged_and_working_tree_edits(self):
        (self.root / self.source).write_text("int edited;")
        (self.editor / "extra.cpp").touch()
        self.git("add", "apps/editor/extra.cpp")
        with patch.object(editor_web, "build_editor", return_value=1) as build:
            self.assertEqual(self.check(), 1)
            _, directory, sources, count = build.call_args.args
            self.assertEqual(sources, [self.source, Path("apps/editor/extra.cpp")])
            self.assertEqual(count, 2)
            self.assertEqual(directory, self.root / "out/build/web-editor-check")

    def test_renames_and_untracked_files_leave_old_path_uncovered(self):
        self.git("mv", str(self.source), "apps/editor/new.cpp")
        (self.editor / "extra.cpp").touch()
        paths = editor_web_check.changed_paths(self.root, "HEAD")
        self.assertEqual(paths, [self.source, Path("apps/editor/extra.cpp"), Path("apps/editor/new.cpp")])
        self.assertEqual(editor_web_check.candidates(self.root, paths), paths[1:])

    def database(self, *outputs):
        records = [{"directory": str(self.build), "file": str(self.root / self.source),
                    "output": output} for output in outputs]
        (self.build / "compile_commands.json").write_text(json.dumps(records))

    def compile(self, *sources):
        return editor_web_check.compile_selected(self.root, self.build, Path("ninja"), {}, list(sources), len(sources))

    def test_absent_native_and_mixed_sources_do_not_pass(self):
        native = Path("apps/editor/native.cpp")
        outputs = ["apps/editor/a.o", "apps/editor/b.o"]
        self.database(*outputs)
        with patch("editor_web_check.subprocess.run") as ninja:
            self.assertEqual(self.compile(native), editor_web_check.INCOMPLETE)
            ninja.assert_not_called()
            ninja.return_value.returncode = 0
            with self.assertRaisesRegex(ValueError, "Missing expected object"):
                self.compile(self.source)
            (self.build / "apps/editor").mkdir(parents=True)

            def rebuild(*args, **kwargs):
                for output in outputs:
                    self.assertFalse((self.build / output).exists())
                    (self.build / output).touch()
                return subprocess.CompletedProcess(args, 0)

            for output in outputs:
                (self.build / output).touch()
            ninja.side_effect = rebuild
            self.assertEqual(self.compile(self.source, native), editor_web_check.INCOMPLETE)
            self.assertEqual(ninja.call_args.args[0][-2:], outputs)
            ninja.side_effect = None
            ninja.return_value.returncode = 1
            self.assertEqual(self.compile(self.source, native), 1)

    def test_invalid_database_is_not_a_skip(self):
        with self.assertRaises(FileNotFoundError):
            self.compile(self.source)
        for output in ("", "../other.o", "apps/editor/link"):
            with self.subTest(output=output):
                self.database(output)
                with self.assertRaises(ValueError):
                    self.compile(self.source)

    def test_real_ninja_builds_generated_header_without_unrelated_object(self):
        tools = editor_web.ROOT / "out/host-tools/venv/bin"
        if not (tools / "cmake").is_file() or not (tools / "ninja").is_file() or not shutil.which("c++"):
            self.skipTest("requires managed CMake/Ninja and host C++")
        (self.root / "CMakeLists.txt").write_text(
            "cmake_minimum_required(VERSION 3.29)\nproject(check LANGUAGES CXX)\n"
            "set(CMAKE_EXPORT_COMPILE_COMMANDS ON)\nadd_subdirectory(apps/editor)\n")
        (self.editor / "CMakeLists.txt").write_text(
            'add_custom_command(OUTPUT generated.h COMMAND ${CMAKE_COMMAND} -E touch generated.h)\n'
            'add_library(app STATIC "changed file.cpp" unrelated.cpp generated.h)\n'
            'target_include_directories(app PRIVATE ${CMAKE_CURRENT_BINARY_DIR})\n')
        (self.root / self.source).write_text('#include "generated.h"\n')
        (self.editor / "unrelated.cpp").write_text('#error must not compile\n')
        subprocess.run([tools / "cmake", "-S", self.root, "-B", self.build, "-G", "Ninja",
                        f"-DCMAKE_MAKE_PROGRAM={tools / 'ninja'}"], check=True)
        self.assertEqual(editor_web_check.compile_selected(self.root, self.build, tools / "ninja",
                                                          os.environ.copy(), [self.source], 1), 0)
        self.assertTrue((self.build / "apps/editor/generated.h").is_file())


if __name__ == "__main__":
    unittest.main()
