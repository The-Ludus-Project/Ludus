#!/usr/bin/env python3
"""The shared Slang adapter: cases every route runs, protections, failures and the command line.

`tests/slang_format/cases.json` is also run by the editor (code_document_tests.cpp) and against an
installed SDK (tests/sdk_consumer/verify_slang_format.py).
"""
from __future__ import annotations

import json
import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import unittest
import xml.etree.ElementTree as ElementTree

import engine
import formatting
from ludus_tools import slang_format

ROOT = Path(__file__).resolve().parents[2]
ADAPTER = ROOT / "scripts/python/ludus_tools/slang_format.py"
CLANG_FORMAT = shutil.which(engine.pinned_llvm_tool(ROOT, "clang-format"))
LUSLC = os.environ.get("LUDUS_LUSLC")
CASES = json.loads((ROOT / "tests/slang_format/cases.json").read_text(encoding="utf-8"))


def text_of(lines) -> str:
    return "".join(line + "\n" for line in lines)


def range_arguments(case: dict) -> list[str]:
    """`--range` for a case that formats the statement at `caret` or the text of `range`; none for a whole file."""
    text = case.get("caret", case.get("range"))
    if text is None:
        return []
    source = text_of(case["source"])
    offset = len(source[:source.index(text)].encode("utf-8"))
    return ["--range", f"{offset}:{0 if 'caret' in case else len(text.encode('utf-8'))}"]


def write_case(root: Path, case: dict) -> Path:
    for name, lines in case["files"].items():
        (root / name).write_text(text_of(lines), encoding="utf-8", newline="\n")
    source = root / "graphs/case.slang"
    source.parent.mkdir(exist_ok=True)
    source.write_text(text_of(case["source"]), encoding="utf-8", newline="\n")
    return source


class TranslationTests(unittest.TestCase):
    """Style translation needs no formatter."""

    def rows(self, *extra):
        return [slang_format.StyleRow("Ludus", 0, "ColumnLimit", "120", "compatible"),
                slang_format.StyleRow("Ludus", 0, "Ludus.Wrapping.NestedCalls", "WrapOuterFirst", "compatible"), *extra]

    def test_minimum_version_mirrors_the_pin(self):
        versions = json.loads((ROOT / "config/tool_versions.json").read_text(encoding="utf-8"))
        self.assertEqual(slang_format.MINIMUM_CLANG_FORMAT, versions["minimum"]["clang-format"])

    def test_rows_round_trip_values_with_punctuation(self):
        rows = slang_format.parse_style_rows(
            "graphs/a.slang Ludus v1\nLudus:0: Ludus.Overrides.Disable = // lusl-format off\n"
            "C: odd:12: PackArguments.BinPack = OnePerLine [translated] Legacy BinPack flag.\n"
            "Ludus:0: Ludus.Declarations.LocalColumns = [QualifiedType, Name, Assignment]\n")
        self.assertEqual(rows[0].value, "// lusl-format off")
        self.assertEqual(rows[1], ("C: odd", 12, "PackArguments.BinPack", "OnePerLine", "translated"))
        self.assertEqual(rows[2].value, "[QualifiedType, Name, Assignment]")
        for text in ("", "header\n", "header\nnot a row\n"):
            with self.subTest(text=text), self.assertRaises(slang_format.SlangFormatError):
                slang_format.parse_style_rows(text)

    def test_protected_options_follow_every_project_option(self):
        style = slang_format.translate_style(self.rows(
            slang_format.StyleRow(".clang-format", 1, "InsertBraces", "true", "unsupported"),
            slang_format.StyleRow(".clang-format", 2, "SortIncludes", "CaseSensitive", "protected"),
            slang_format.StyleRow(".clang-format", 3, "CommentPragmas", "^ it's", "unsupported"),
            slang_format.StyleRow(".lusl-format", 4, "ColumnLimit", "90", "compatible"))).text
        self.assertIn("ColumnLimit: 90", style)
        self.assertIn("CommentPragmas: '^ it''s'", style)
        self.assertEqual(style.count("InsertBraces"), 1)
        self.assertIn("InsertBraces: false", style)
        self.assertIn("SortIncludes: {Enabled: false}", style)

    def test_only_requested_shader_rules_are_reported(self):
        self.assertEqual(slang_format.translate_style(self.rows()).warnings, ())
        requested = slang_format.StyleRow(".lusl-format", 3, "Ludus.Comments.ReflowDocumentation", "true", "compatible")
        warnings = slang_format.translate_style(self.rows(requested)).warnings
        self.assertEqual(len(warnings), 1)
        self.assertTrue(warnings[0].startswith(".lusl-format:3: "), warnings[0])
        self.assertIn("ReflowComments", warnings[0])
        policy = slang_format.StyleRow(".lusl-format", 4, slang_format.UNSUPPORTED_POLICY, "Ignore", "compatible")
        self.assertEqual(slang_format.translate_style(self.rows(requested, policy)).warnings, ())
        honored = slang_format.StyleRow(".lusl-format", 5, "Ludus.Declarations.PreserveStructFieldOrder", "true", "compatible")
        self.assertEqual(slang_format.translate_style(self.rows(honored)).warnings, ())

    def test_style_search_stops_at_the_project_root(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory) / "project"
            (root / "graphs").mkdir(parents=True)
            (Path(directory) / ".clang-format").write_text("IndentWidth: 7\n", encoding="utf-8")
            source = root / "graphs/a.slang"
            self.assertIsNone(slang_format.find_clang_style(source, root))
            self.assertIsNotNone(slang_format.find_clang_style(source))
            (root / ".clang-format").write_text("IndentWidth: 3\n", encoding="utf-8")
            self.assertEqual(slang_format.find_clang_style(source, root).parent, root)

    def test_ranges_keep_comments_under_every_style(self):
        inherited = slang_format.keep_comments(slang_format.clang_format_style()).text
        self.assertTrue(inherited.startswith("{BasedOnStyle: InheritParentConfig, "))
        self.assertTrue(inherited.endswith(", ReflowComments: Never}"))
        resolved = slang_format.keep_comments(slang_format.translate_style(self.rows(
            slang_format.StyleRow(".lusl-format", 1, "ReflowComments", "Always", "compatible")))).text
        self.assertEqual(resolved.count("ReflowComments"), 1)
        self.assertIn("ColumnLimit: 120", resolved)

    def test_other_languages_and_generated_sources_are_refused_or_kept(self):
        # No formatter exists at this path: reaching one would raise a different error.
        missing = "/missing/clang-format"
        for name in ("a.lusl", "a.luslh"):
            with self.subTest(name=name), self.assertRaisesRegex(slang_format.SlangFormatError, "luslc format"):
                slang_format.format_text("int  x;", name, missing)
        with self.assertRaisesRegex(slang_format.SlangFormatError, "not a Slang source"):
            slang_format.format_text("int  x;", "a.cpp", missing)
        for header in ("// Generated from math.lusl by the Ludus LUSL compiler; do not edit.\n", "\n// @generated\n",
                       "/*\n * GENERATED by a tool. Do not edit.\n */\n"):
            with self.subTest(header=header):
                self.assertEqual(slang_format.format_text(header + "int  x;", "a.slang", missing), header + "int  x;")
        authored = "// Generated per-pass dispatch to the authored source.\nint  x;"
        self.assertFalse(slang_format.is_generated(authored))
        self.assertFalse(slang_format.is_generated("int x;\n// generated; do not edit\n"))

    def test_unusable_tools_name_the_repair(self):
        with self.assertRaisesRegex(slang_format.SlangFormatError, "could not start.*choose its executable"):
            slang_format.read_version("/missing/clang-format")

    def test_replacement_offsets_count_utf8_bytes(self):
        source = "// 文字\r\nint  x;"
        start = source.index("  x")
        document = slang_format.replacements_xml(source, [slang_format.Edit(start, start + 2, "\r\n <&")])
        element = ElementTree.fromstring(document)[0]
        self.assertEqual(int(element.get("offset")), len(source[:start].encode("utf-8")))
        self.assertEqual((element.get("length"), element.text), ("2", "\r\n <&"))


class StandInTests(unittest.TestCase):
    """The validation, against formatters that misbehave."""

    def edits(self, source, output):
        units = slang_format.scan(source)
        shown, _ = slang_format._present_as_cpp(source, units)
        return slang_format._layout_edits(source, shown, output)

    def test_only_layout_can_change(self):
        source = "int  x = a>>2; // keep\n"
        self.assertEqual(slang_format.apply_edits(source, self.edits(source, "int x = a >> 2; // keep\n")),
                         "int x = a >> 2; // keep\n")
        for output in ("int x = a > > 2; // keep\n", "int y = a >> 2; // keep\n", "int x = a >> 2 // keep\n",
                       "int x = (a >> 2); // keep\n", "int x = a >> 2; // kept\n", "int x = a >> 2;\n", ""):
            with self.subTest(output=output), self.assertRaisesRegex(slang_format.SlangFormatError, "Line 1: .*clang-format off"):
                self.edits(source, output)

    def test_directives_keep_their_lines(self):
        source = "#if A\nint x;\n#endif\n"
        for output in ("#if A int x;\n#endif\n", "#if A\nint x; #endif\n"):
            with self.subTest(output=output), self.assertRaises(slang_format.SlangFormatError):
                self.edits(source, output)

    def test_reflowed_comments_keep_their_words(self):
        source = "// one two three\nint x;\n"
        self.assertTrue(self.edits(source, "// one two\n// three\nint x;\n"))
        source = "/* one\n two */ int x;\n"
        self.assertTrue(self.edits(source, "/* one\n * two */\nint x;\n"))

    def test_disabled_regions_ignore_the_formatter(self):
        source = "// clang-format off\nint   x;\n// clang-format on\nint   y;\n"
        output = "// clang-format off\nint x;\n// clang-format on\nint y;\n"
        self.assertEqual(slang_format.apply_edits(source, self.edits(source, output)),
                         "// clang-format off\nint   x;\n// clang-format on\nint y;\n")


class CancellationTests(unittest.TestCase):
    """Stopping the adapter stops its clang-format on every host, in both processes the editor starts."""

    def is_beating(self, heartbeat: Path) -> bool:
        before = heartbeat.stat().st_size
        time.sleep(0.5)
        return heartbeat.stat().st_size != before

    def test_stopping_the_adapter_stops_its_formatter(self):
        for mode in (["--version"], ["--assume-filename", "a.slang", "--style-bytes", "0"]):
            with self.subTest(mode=mode[0]), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                heartbeat = root / "heartbeat"
                script = root / "stuck.py"
                # It stops by itself in the end, so a failure leaves nothing behind.
                script.write_text("import pathlib, sys, time\nfor _ in range(600):\n"
                                  "    with pathlib.Path(sys.argv[1]).open('a') as stream:\n        stream.write('x')\n"
                                  "    time.sleep(0.02)\n", encoding="utf-8")
                tool = root / ("clang-format.bat" if os.name == "nt" else "clang-format")
                tool.write_text(f'@"{sys.executable}" "{script}" "{heartbeat}"\n' if os.name == "nt" else
                                f"#!/bin/sh\nexec '{sys.executable}' '{script}' '{heartbeat}'\n", encoding="utf-8")
                tool.chmod(0o755)
                rows = "Ludus v2\nLudus:0: ColumnLimit = 120\n"
                arguments = [str(len(rows)) if argument == "0" else argument for argument in mode]
                process = subprocess.Popen([sys.executable, "-I", "-S", "-B", str(ADAPTER), "--clang-format", str(tool),
                                            "--root", str(root), *arguments], stdin=subprocess.PIPE,
                                           stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
                process.stdin.write((rows + "int  x;\n").encode("utf-8"))
                process.stdin.close()
                deadline = time.monotonic() + 20
                while not (heartbeat.is_file() and heartbeat.stat().st_size > 0):
                    self.assertIsNone(process.poll(), "the adapter stopped first")
                    self.assertLess(time.monotonic(), deadline)
                    time.sleep(0.02)
                self.assertTrue(self.is_beating(heartbeat))
                if os.name == "nt":
                    process.kill()
                else:
                    os.killpg(process.pid, signal.SIGKILL)
                process.wait(timeout=10)
                process.stderr.close()
                self.assertFalse(self.is_beating(heartbeat), "clang-format outlived its adapter")


@unittest.skipUnless(CLANG_FORMAT, f"requires pinned {engine.pinned_llvm_tool(ROOT, 'clang-format')}")
class FormatterTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        (self.root / ".clang-format").write_bytes((ROOT / ".clang-format").read_bytes())
        self.path = self.root / "a.slang"

    def format(self, source):
        result = slang_format.format_text(source, self.path, CLANG_FORMAT)
        self.assertEqual(slang_format.format_text(result, self.path, CLANG_FORMAT), result, "second pass differs")
        return result

    def test_automatic_editor_request_returns_verified_source(self):
        rows = b"Ludus v1\nLudus:0: ColumnLimit = 120\n"
        result = subprocess.run(
            [sys.executable, "-I", "-S", str(ADAPTER), "--clang-format", CLANG_FORMAT,
             "--verified-layout", "--keep-comments", "--root", str(self.root),
             "--assume-filename", str(self.path), "--style-bytes", str(len(rows))],
            input=rows + b"int x=2; // keep\n", capture_output=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, b"int x = 2; // keep\n")

    def test_functions_after_any_attribute_break_normally(self):
        for attribute in ("[noinline]", "[ForceInline]", "[Differentiable]", "[require(spirv)]",
                          '[shader("compute")][numthreads(8, 8, 1)]', "[mutating] [noinline]"):
            with self.subTest(attribute=attribute):
                self.assertEqual(self.format(f"float A() {{ return 1; }} {attribute} float B() {{ return 2; }}\n"),
                                 f"float A()\n{{\n    return 1;\n}}\n{attribute} float B()\n{{\n    return 2;\n}}\n")

    def test_long_attributes_keep_wrapped_columns(self):
        parameters = ", ".join(f"in float parameterNumber{index}" for index in range(8))
        lines = self.format(f"[ForceInline] float Combine({parameters});\n").splitlines()
        self.assertGreater(len(lines), 1)
        self.assertTrue(all(len(line) <= 120 for line in lines), lines)
        self.assertEqual(len(lines[1]) - len(lines[1].lstrip()), lines[0].index("(") + 1)

    def test_line_endings_and_unicode_survive(self):
        self.assertEqual(self.format("\ufeffint  文字; // 😀  ok\r\n\r\nint  y;\r\n"),
                         "\ufeffint 文字; // 😀  ok\r\n\r\nint y;\r\n")
        for source in ("", "\n", "// only  a comment\n"):
            with self.subTest(source=source):
                self.assertEqual(self.format(source), source)

    def test_conditional_branches_balance_separately(self):
        source = "#if A\nvoid F() {\n#else\nvoid G() {\n#endif\nx=1;\n}\n"
        self.assertIn("x = 1;", self.format(source))
        with self.assertRaisesRegex(slang_format.SlangFormatError, "Line 1: '}' has no matching"):
            self.format("}\n")

    def test_repository_checks_use_the_adapter(self):
        source = "[ForceInline] float F() { return 1; }\nstruct A { float X; } \nfloat G();\n"
        self.assertEqual(formatting.format_source(source, self.path, CLANG_FORMAT), self.format(source))
        with self.assertRaisesRegex(formatting.FormattingError, "a.slang: Line 1"):
            formatting.format_source("void F() {", self.path, CLANG_FORMAT)

    def test_repository_style_ignores_a_shader_style_only_when_it_says_so(self):
        # The repository checks run without luslc and read .clang-format. If a .lusl-format appears above
        # repository Slang it must hand Slang back, or the editor would format those files differently.
        listed = subprocess.run(["git", "ls-files", "*.lusl-format"], cwd=ROOT, text=True, capture_output=True, check=False)
        slang = subprocess.run(["git", "ls-files", "*.slang", "*.slangh"], cwd=ROOT, text=True, capture_output=True,
                               check=False).stdout.split()
        for name in listed.stdout.split():
            directory = Path(name).parent
            text = (ROOT / name).read_text(encoding="utf-8")
            if any(directory == Path(".") or directory in Path(source).parents for source in slang):
                self.assertIn("StyleSource: ClangFormat", text,
                              f"{name} governs repository Slang. Add 'Ludus: {{Slang: {{StyleSource: ClangFormat}}}}'.")

    def run_adapter(self, *arguments, **options):
        return subprocess.run([sys.executable, "-I", "-S", "-B", str(ADAPTER), "--clang-format", CLANG_FORMAT, *arguments],
                              capture_output=True, check=False, **options)

    def test_command_line_checks_and_writes(self):
        self.path.write_bytes(b"int  x;\r\n")
        generated = self.root / "generated.slang"
        generated.write_text("// Generated by a tool; do not edit.\nint  x;\n", encoding="utf-8")
        environment = {name: value for name, value in os.environ.items() if name != "LUDUS_LUSLC"}
        run = lambda *arguments: self.run_adapter("--root", str(self.root), *arguments, env=environment)
        checked = run("--check", "a.slang", "generated.slang")
        self.assertEqual(checked.returncode, 1)
        self.assertIn(b"a.slang: not formatted", checked.stderr)
        self.assertIn(b"generated.slang: skipped", checked.stderr)
        self.assertEqual(run("--write", "a.slang", "generated.slang").returncode, 0)
        self.assertEqual(self.path.read_bytes(), b"int x;\r\n")
        self.assertIn(b"int  x;", generated.read_bytes())
        self.assertEqual(run("--check", "a.slang").returncode, 0)
        (self.root / "b.lusl").write_text("int  x;\n", encoding="utf-8")
        refused = run("--write", "b.lusl")
        self.assertEqual((refused.returncode, b"luslc format" in refused.stderr), (1, True))
        self.assertEqual((self.root / "b.lusl").read_text(encoding="utf-8"), "int  x;\n")
        (self.root / ".lusl-format").write_text("IndentWidth: 2\n", encoding="utf-8")
        self.assertIn(b"Pass --luslc", run("--check", "a.slang").stderr)

    @unittest.skipIf(os.name == "nt", "the stand-in formatters are POSIX scripts")
    def test_bad_versions_failures_and_deadlines_leave_the_source(self):
        self.path.write_text("int  x;\n", encoding="utf-8")
        scripts = {
            "old": ("echo 'clang-format version 18.1.8'", "18.1.8.*not a supported formatter.*choose its executable"),
            "other": ("echo 'gofmt 1'", "not a supported formatter"),
            "crash": ("[ \"$1\" = --version ] && echo 'clang-format version 23.1.8' && exit 0; echo boom >&2; exit 4", "boom"),
            "slow": ("[ \"$1\" = --version ] && echo 'clang-format version 23.1.8' && exit 0; exec sleep 30",
                     "did not finish in 1 seconds"),
        }
        for name, (body, message) in scripts.items():
            with self.subTest(tool=name):
                tool = self.root / f"{name}-format"
                tool.write_text(f"#!/bin/sh\n{body}\n", encoding="utf-8")
                tool.chmod(0o755)
                started = time.monotonic()
                result = subprocess.run([sys.executable, str(ADAPTER), "--clang-format", str(tool), "--timeout", "1",
                                         "--root", str(self.root), "--write", "a.slang"], capture_output=True, text=True, check=False)
                self.assertEqual(result.returncode, 1)
                self.assertRegex(result.stderr, message)
                self.assertLess(time.monotonic() - started, 20)
                self.assertEqual(self.path.read_text(encoding="utf-8"), "int  x;\n")


@unittest.skipUnless(CLANG_FORMAT and LUSLC, "requires the pinned clang-format and LUDUS_LUSLC")
class SharedCaseTests(unittest.TestCase):
    def test_cases(self):
        for case in CASES:
            with self.subTest(case=case["name"]), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                source = write_case(root, case)
                command = [sys.executable, "-I", "-S", "-B", str(ADAPTER), "--clang-format", CLANG_FORMAT,
                           "--luslc", LUSLC, "--root", str(root), *range_arguments(case), "graphs/case.slang"]
                result = subprocess.run(command, capture_output=True, text=True, encoding="utf-8", check=False)
                if "error" in case:
                    self.assertIn(case["error"], result.stderr)
                    self.assertEqual(result.stdout, "")
                    continue
                self.assertEqual((result.returncode, result.stdout), (0, text_of(case["expected"])), result.stderr)
                self.assertIn(case.get("warning", ""), result.stderr)
                if "range" in case:
                    continue
                source.write_text(result.stdout, encoding="utf-8")
                again = subprocess.run(command, capture_output=True, text=True, encoding="utf-8", check=False)
                self.assertEqual(again.stdout, result.stdout, "second pass differs")

    def test_ranges_check_write_and_need_one_source(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / "a.slang"
            original = "int  a;\r\nint  b;\r\n"
            source.write_bytes(original.encode("utf-8"))

            def run(*options, luslc=LUSLC):
                return subprocess.run([sys.executable, "-I", "-S", "-B", str(ADAPTER), "--clang-format", CLANG_FORMAT,
                                       "--luslc", luslc, "--root", str(root), *options], capture_output=True, text=True,
                                      encoding="utf-8", check=False)

            self.assertEqual(run("--check", "--range", "0:0", "a.slang").returncode, 1)
            self.assertEqual(source.read_bytes(), original.encode("utf-8"))
            self.assertEqual(run("--write", "--range", "0:0", "a.slang").returncode, 0)
            self.assertEqual(source.read_bytes(), b"int a;\r\nint  b;\r\n")
            self.assertEqual(run("--check", "--range", "0:0", "a.slang").returncode, 0)
            self.assertEqual(run("--write", "--range", "0:0", "--range", "8:0", "a.slang").returncode, 0)
            self.assertEqual(source.read_bytes(), b"int a;\r\nint b;\r\n")
            outside = run("--range", "99:0", "a.slang")
            self.assertEqual(outside.returncode, 1)
            self.assertIn("outside the file", outside.stderr)
            with self.assertRaisesRegex(slang_format.SlangFormatError, "could not select the ranges.*--luslc"):
                slang_format.select_ranges(root / "missing", root, source, ["0:0"], "int a;\n", 1.0)
            self.assertEqual(run("--range", "0:0", "a.slang", "b.slang").returncode, 2)


if __name__ == "__main__":
    unittest.main()
