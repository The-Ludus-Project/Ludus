"""Regression checks for formatting and preservation of partial staging."""
import contextlib
import io
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import engine
import formatting
from formatting import FormattingError, format_source, significant_tokens
import pre_commit
# CI runs this module by name; discovering it also runs the shared Slang adapter's cases.
from test_slang_format import (CancellationTests, FormatterTests, SharedCaseTests, StandInTests,  # noqa: F401
                               TranslationTests)


ROOT = Path(__file__).resolve().parents[2]
CLANG_FORMAT = shutil.which(engine.pinned_llvm_tool(ROOT, "clang-format"))


def comparable_tokens(source):
    """Return tokens without trailing commas, joining strings clang-format may split."""
    tokens = []
    for token in significant_tokens(source):
        if token.startswith('"') and tokens and tokens[-1].startswith('"'):
            tokens[-1] = tokens[-1][:-1] + token[1:]
        else:
            tokens.append(token)
    comparable = []
    for index, token in enumerate(tokens):
        following = next((other for other in tokens[index + 1:] if not other.startswith(('//', '/*'))), None)
        if token != ',' or following != '}':
            comparable.append(token)
    return comparable


@unittest.skipUnless(CLANG_FORMAT, f"requires pinned {engine.pinned_llvm_tool(ROOT, 'clang-format')}")
class FormattingTests(unittest.TestCase):
    def test_slang_noinline_preserves_function_boundaries_and_tokens(self):
        source = '''[noinline] float First(float value) { return value; }
// The next function must remain at file scope.
[noinline] float Second(float value) { return First(value); }
float Third(float value) { return Second(value); }
// [noinline] in comments is opaque.
const char* text = "[noinline] L00000";
'''
        filename = ROOT / "modules/graphics/renderer/shaders/renderer_output.slang"
        result = format_source(source, filename, CLANG_FORMAT)
        self.assertEqual(comparable_tokens(result), comparable_tokens(source))
        self.assertIn("[noinline] float First(float value)\n{", result)
        self.assertIn("\n// The next function", result)
        self.assertIn("\n[noinline] float Second(float value)\n{", result)
        self.assertIn("\nfloat Third(float value)\n{", result)
        self.assertEqual(format_source(result, filename, CLANG_FORMAT), result)

    def test_slang_noinline_keeps_wrapped_parameter_alignment(self):
        source = '''[noinline] float EvaluateSurfaceContribution(float firstSurfaceContribution,
float secondSurfaceContribution,
float thirdSurfaceContribution)
{
    return firstSurfaceContribution + secondSurfaceContribution + thirdSurfaceContribution;
}
'''
        filename = ROOT / "modules/graphics/renderer/shaders/renderer_output.slang"
        result = format_source(source, filename, CLANG_FORMAT)
        lines = result.splitlines()
        self.assertEqual(lines[1].index("float"), lines[0].index("(") + 1)
        self.assertEqual(lines[2].index("float"), lines[0].index("(") + 1)
        self.assertEqual(comparable_tokens(result), comparable_tokens(source))
        self.assertEqual(format_source(result, filename, CLANG_FORMAT), result)

    def formatted(self, source):
        result = format_source(source, ROOT / "apps/smoke/main.cpp", CLANG_FORMAT)
        # Formatting may change whitespace and add trailing commas, never other tokens.
        self.assertEqual(comparable_tokens(result), comparable_tokens(source))
        return result

    def test_designated_initializer_and_idempotence(self):
        source = 'void f() { const Info value = {.Name = "test", .Width = 800}; }\n'
        result = self.formatted(source)
        self.assertIn('const Info value = { .Name = "test", .Width = 800 };', result)
        self.assertEqual(self.formatted(result), result)

    def test_the_two_allowed_layouts_and_the_forbidden_layout(self):
        compact = 'Info str = { .a = 0, .b = 1 };\n'
        multiline = 'Info str =\n{\n    .a = 0,\n    .b = 1,\n};\n'
        mixed = 'Info str = {\n    .a = 0,\n    .b = 1,\n};\n'
        self.assertEqual(self.formatted(compact), compact)
        self.assertEqual(self.formatted(multiline), multiline)
        self.assertEqual(self.formatted(mixed), multiline)

    def test_multiline_initializer_brace_is_on_its_own_line(self):
        source = 'void f() { const Info value = {\n.Name = "test",\n.Width = 800\n}; }\n'
        result = self.formatted(source)
        self.assertIn('const Info value =\n    {\n        .Name = "test",\n        .Width = 800,\n    };', result)
        self.assertNotIn('value = {\n', result)
        self.assertEqual(self.formatted(result), result)

    def test_nested_and_direct_initializers(self):
        result = self.formatted('Info value{\n.Child = {\n.Value = 1\n},\n.Other = 2\n};\n')
        self.assertIn('Info value\n{', result)
        self.assertIn('.Child =\n    {\n        .Value = 1,\n    },', result)
        self.assertEqual(self.formatted(result), result)

    def test_literals_comments_macros_and_disabled_regions(self):
        source = '''// clang-format off
Info untouched = {.Value = 1};
const char* text = R"tag({.Fake = "text"})tag";
// {.Fake = 1}
#define VALUE {.Value = 1}
// clang-format on
Info value = {/* {.Fake = 2} */ .Value = 3};
'''
        result = self.formatted(source)
        self.assertTrue(result.startswith(source[:source.index('// clang-format on')]))
        self.assertIn('.Value = 3', result)
        self.assertEqual(self.formatted(result), result)

    def test_numeric_separator_and_ordinary_initializers(self):
        result = self.formatted("Info value = {.Value = 1'000};\nint a[] = {1, 2};\n")
        self.assertIn("{ .Value = 1'000 }", result)
        self.assertIn('int a[] = {1, 2};', result)

    def test_constructor_member_initializer_indentation(self):
        result = self.formatted('struct C { C() : first(1), info{\n.Width = 1,\n.Height = 2\n} {} };\n')
        self.assertIn('info\n        {\n            .Width = 1,\n            .Height = 2,\n        }', result)
        self.assertEqual(self.formatted(result), result)

    def test_long_compact_initializer_expands(self):
        name = 'x' * 130
        result = self.formatted('Info value = {.Name = "' + name + '", .Width = 800};\n')
        self.assertIn('Info value =\n{\n', result)
        self.assertIn('.Width = 800,\n};', result)
        self.assertEqual(self.formatted(result), result)

    def test_compact_spaces_respect_the_column_limit(self):
        for nested in (False, True):
            prefix = 'Info value = {.Child = {.Name = "' if nested else 'Info value = {.Name = "'
            suffix = '"}};\n' if nested else '"};\n'
            source = prefix + 'x' * (120 - len(prefix) - len(suffix.rstrip())) + suffix
            result = self.formatted(source)
            self.assertIn('Info value =\n{\n', result)
            self.assertEqual(self.formatted(result), result)

    def test_raw_string_contents_are_preserved(self):
        literal = 'R"tag(first\n    {.Fake = 2}\nlast)tag"'
        result = self.formatted('Info value{.Text = ' + literal + ', .Width = 1};\n')
        self.assertIn(literal, result)
        self.assertEqual(self.formatted(result), result)

    def test_macro_arguments_and_positional_outer_aggregate(self):
        result = self.formatted('void f() { REQUIRE(Create({.Name = "test"}, window)); '
                                'return {Kind::Signed, {.Signed = 1}}; }\n')
        self.assertEqual(self.formatted(result), result)

    def test_initializer_comments_are_preserved(self):
        for source in ('Info value = {.Value = 1 /* tail */};\n',
                       'Info value = {.Value = 1, /* tail */};\n',
                       'Info value = {/* tail */ .Value = 1};\n',
                       'Info value = {.Value = 1 // tail\n};\n'):
            with self.subTest(source=source):
                result = self.formatted(source)
                self.assertIn('/* tail */' if '/*' in source else '// tail', result)
                self.assertEqual(self.formatted(result), result)

    def test_closing_brace_after_last_member_keeps_every_member(self):
        # Clang-format 18 keeps a ternary operand's closing brace on its last member's line.
        source = '''struct Pair final { int First = 0; int Second = 0; };
Pair Choose(bool isFirst, int a, int b) noexcept
{
    const Pair other = isFirst == true ? Pair{ .First = a,
                                               .Second = b }
                                       : Pair{ .First = b,
                                               .Second = a };
    return other;
}
'''
        result = self.formatted(source)
        for member in ('.First = a', '.Second = b', '.First = b', '.Second = a'):
            self.assertIn(member, result)
        self.assertEqual(self.formatted(result), result)

    def test_token_changing_normalization_fails_loudly(self):
        source = 'Info value = {\n.Name = "test",\n.Width = 800\n};\n'
        with patch.object(formatting, 'significant_tokens', side_effect=[['before'], ['after']]):
            with self.assertRaises(FormattingError):
                self.formatted(source)

    def test_hook_formats_index_and_preserves_unstaged_edits(self):
        for partially_staged in (False, True):
            with self.subTest(partially_staged=partially_staged), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                def git(*args):
                    return subprocess.run(['git', *args], cwd=root, check=True, capture_output=True).stdout
                git('init', '-q')
                shutil.copy(ROOT / '.clang-format', root / '.clang-format')
                path = root / 'apps/example.cpp'
                path.parent.mkdir()
                staged = 'Info value = {.Value = 1};\n'
                path.write_text(staged)
                git('add', 'apps/example.cpp')
                working = staged + '// unstaged change\n' if partially_staged else staged
                path.write_text(working)
                previous = Path.cwd()
                try:
                    os.chdir(root)
                    with patch.object(pre_commit, 'repo_root', return_value=root), \
                            patch.object(pre_commit, 'load_tool_versions', return_value={}), \
                            patch.object(pre_commit, 'find_system_tool', return_value=CLANG_FORMAT):
                        pre_commit.main()
                finally:
                    os.chdir(previous)
                expected = format_source(staged, path, CLANG_FORMAT)
                self.assertEqual(git('show', ':apps/example.cpp').decode(), expected)
                self.assertEqual(path.read_text(), working if partially_staged else expected)


@unittest.skipUnless(CLANG_FORMAT, f"requires pinned {engine.pinned_llvm_tool(ROOT, 'clang-format')}")
class RepositoryFormatCheckTests(unittest.TestCase):
    """The repository-wide check formats files in several processes."""

    FILE_COUNT = 24

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name).resolve()
        shutil.copy(ROOT / '.clang-format', self.root)
        self.files = [self.root / 'modules' / f'file_{index:02}.cpp' for index in range(self.FILE_COUNT)]
        self.files[0].parent.mkdir()
        for path in self.files:
            path.write_text('int value = 1;\n')

    def check(self, *, fix=False, clang_format=CLANG_FORMAT):
        output = io.StringIO()
        with patch.object(engine, 'load_tool_versions'), patch.object(engine, 'source_files', return_value=self.files), \
                patch.object(engine, 'find_system_tool', return_value=clang_format), \
                patch.object(engine.os, 'cpu_count', return_value=2), contextlib.redirect_stdout(output):
            try:
                engine.run_format_check(self.root, fix=fix)
            except engine.EngineError as error:
                return output.getvalue(), str(error)
        return output.getvalue(), None

    def test_failures_are_reported_in_file_order_and_fixed(self):
        self.assertEqual(self.check(), ('', None))
        for index in (17, 3):
            self.files[index].write_text('int   value=1;\n')
        output, error = self.check()
        self.assertIn('--format --fix', error)
        self.assertEqual([line for line in output.splitlines() if line.startswith('--- ')],
                         ['--- modules/file_03.cpp', '--- modules/file_17.cpp'])
        self.assertEqual(self.files[3].read_text(), 'int   value=1;\n')
        self.assertEqual(self.check(fix=True)[1], None)
        self.assertEqual({path.read_text() for path in self.files}, {'int value = 1;\n'})

    def test_a_formatter_failure_names_the_file(self):
        _, error = self.check(clang_format=shutil.which('false'))
        self.assertIn('file_00.cpp', error)


class LayoutRegenerationHookTests(unittest.TestCase):
    """The hook stages the generated LUSL view of a staged layout owner (generate_lusl_layouts.py)."""

    OWNER = 'modules/graphics/renderer/shaders/probe_volume_layout.h'
    VIEW = 'modules/graphics/renderer/shaders/probe_volume_layout.luslh'

    def run_hook(self, root):
        previous = Path.cwd()
        try:
            os.chdir(root)
            with patch.object(pre_commit, 'repo_root', return_value=root), \
                    patch.object(pre_commit, 'format_staged'):
                pre_commit.main()
        finally:
            os.chdir(previous)

    def make_repository(self, directory):
        root = Path(directory)

        def git(*args):
            return subprocess.run(['git', *args], cwd=root, check=True, capture_output=True).stdout.decode()

        git('init', '-q')
        git('config', 'user.name', 'Hook test')
        git('config', 'user.email', 'hook@example.invalid')
        (root / 'cmake/shaders').mkdir(parents=True)
        shutil.copy(ROOT / pre_commit.LAYOUT_GENERATOR, root / pre_commit.LAYOUT_GENERATOR)
        (root / self.OWNER).parent.mkdir(parents=True)
        (root / self.OWNER).write_text('#pragma once\n#define LUDUS_DDGI_RAYS 128\n')
        generator = pre_commit.load_layout_generator(root)
        (root / self.VIEW).write_text(generator.render((root / self.OWNER).read_text(), Path(self.OWNER), ()))
        git('add', '.')
        git('commit', '-qm', 'fixture')
        return root, git

    def test_staged_owner_change_stages_its_regenerated_view(self):
        for case in ('synced', 'unstaged owner edit', 'unstaged view edit'):
            with self.subTest(case=case), tempfile.TemporaryDirectory() as directory:
                root, git = self.make_repository(directory)
                owner = root / self.OWNER
                view = root / self.VIEW
                original_view = view.read_text()
                owner.write_text('#pragma once\n#define LUDUS_DDGI_RAYS 256.0F\n')
                git('add', self.OWNER)
                if case == 'unstaged owner edit':
                    owner.write_text(owner.read_text() + '#define LUDUS_DDGI_EXTRA 1\n')
                if case == 'unstaged view edit':
                    view.write_text(original_view + '// local note\n')
                working_view = view.read_text()
                self.run_hook(root)
                staged_view = git('show', f':{self.VIEW}')
                self.assertIn('#define LUDUS_DDGI_RAYS 256.0\n', staged_view)
                self.assertNotIn('LUDUS_DDGI_EXTRA', staged_view)
                # The work tree follows only when that loses no unstaged work.
                self.assertEqual(view.read_text(), staged_view if case == 'synced' else working_view)

    def test_unchanged_owners_and_trees_without_the_generator_are_left_alone(self):
        with tempfile.TemporaryDirectory() as directory:
            root, git = self.make_repository(directory)
            view = root / self.VIEW
            view.write_text(view.read_text() + '// hand edit\n')
            git('add', self.VIEW)
            self.run_hook(root)
            # A hand edit of the view alone is the generated-source check's to reject, not the hook's to revert.
            self.assertIn('// hand edit', git('show', f':{self.VIEW}'))
            (root / pre_commit.LAYOUT_GENERATOR).unlink()
            (root / self.OWNER).write_text('#define LUDUS_DDGI_RAYS 64\n')
            git('add', self.OWNER)
            self.run_hook(root)
            self.assertIn('// hand edit', git('show', f':{self.VIEW}'))

    def test_owner_outside_the_generated_forms_fails_the_commit(self):
        with tempfile.TemporaryDirectory() as directory:
            root, git = self.make_repository(directory)
            (root / self.OWNER).write_text('#pragma once\nstruct NotALayout {};\n')
            git('add', self.OWNER)
            with self.assertRaises(engine.EngineError):
                self.run_hook(root)


if __name__ == '__main__':
    unittest.main()
