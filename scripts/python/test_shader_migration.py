"""Directional argument migration of a graph package with the real luslc ($LUDUS_LUSLC)."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

from ludus_tools import render_graph as graph, render_graph_build as build, shader_migration
from ludus_tools.errors import ToolingError
from ludus_tools.shader_migration import migrate_arguments

HEADER = ('#pragma once\n'
          'void Split(in float32 value, out float32 outLow, inout float32 inoutTotal)\n'
          '{\n    outLow = value * 0.5;\n    inoutTotal = inoutTotal + value;\n}\n')
PROGRAM = ('#include "graph_schemas.luslh"\n#include "shared.luslh"\n'
           'float32x4 %s(in RasterVarying value)\n{\n'
           '    float32 half = 0.0;\n    float32 total = 1.0;\n'
           '    Split(2.0, out half, inout total); // keep\n    return float32x4(half + total);\n}\n')


@unittest.skipUnless(os.environ.get('LUDUS_LUSLC'), 'set LUDUS_LUSLC to migrate with the real luslc')
class ShaderMigrationTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.manifest = build.new_build_sources(graph.new_workspace(self.root / 'package'), profiles=('metal',))
        self.package = self.manifest.parent
        self.helper = self.root / 'helper'
        self.helper.mkdir()
        value = json.loads(self.manifest.read_text(encoding='utf-8'))
        self.sources = {}
        for program in value['programs']:
            if program['stage'] == 'fragment':
                program['source'] = program['source'].replace('.slang', '.lusl')
                self.sources[program['source']] = PROGRAM % program['function']
        self.manifest.write_text(json.dumps(value), encoding='utf-8')
        self.sources['main_shaders/shared.luslh'] = HEADER
        for relative, text in self.sources.items():
            (self.package / relative).write_text(text, encoding='utf-8')

    def read(self, relative):
        return (self.package / relative).read_text(encoding='utf-8')

    def migrate(self, **options):
        return migrate_arguments(self.manifest, helper=self.helper, **options)

    def test_preview_changes_nothing_and_write_publishes_the_previewed_text(self):
        self.assertGreater(len(self.sources), 2)
        preview = self.migrate()
        self.assertEqual((preview['files'], preview['written']), (sorted(self.sources), False), preview['notes'])
        self.assertIn('-    Split(2.0, out half, inout total); // keep\n'
                      '+    Split(value = 2.0, low => half, total <=> total); // keep\n', preview['diff'])
        self.assertEqual({path: self.read(path) for path in self.sources}, self.sources)
        written = self.migrate(should_write=True)
        self.assertEqual((written['diff'], written['written']), (preview['diff'], True))
        self.assertIn('out float32 low, inout float32 total)', self.read('main_shaders/shared.luslh'))
        self.assertEqual(self.migrate(should_write=True)['files'], [])

    def test_unchecked_modules_and_kept_names_leave_headers_alone(self):
        compatible = self.migrate(should_rename=False)
        self.assertNotIn('main_shaders/shared.luslh', compatible['files'])
        self.assertIn('+    Split(value = 2.0, outLow => half, inoutTotal <=> total); // keep\n', compatible['diff'])
        (self.package / 'main_shaders/unused.lusl').write_text('#include "shared.luslh"\n', encoding='utf-8')
        partial = self.migrate()
        self.assertEqual(partial['unchecked'], ['main_shaders/unused.lusl'])
        self.assertNotIn('main_shaders/shared.luslh', partial['files'])
        self.assertTrue(any('note unavailable-caller: ' in note for note in partial['notes']))

    def test_programs_share_equal_generated_headers(self):
        """A package with many programs stays within luslc's file limit."""
        staged = []
        real = subprocess.run

        def capture(command, **options):
            if 'migrate' in command:
                root = Path(command[command.index('--root') + 1])
                staged.extend((path.name, path.read_bytes()) for path in (root / '_ludus_graph').rglob('*.luslh'))
            return real(command, **options)

        with patch.object(shader_migration.subprocess, 'run', side_effect=capture):
            self.assertEqual(self.migrate()['files'], sorted(self.sources))
        self.assertTrue(staged)
        self.assertEqual(len(staged), len(set(staged)))

    def test_a_file_changed_during_the_migration_stops_publication(self):
        real = shader_migration._publish
        victim = sorted(self.sources)[-1]

        def change_then_publish(snapshot, changes):
            (self.package / victim).write_text('// edited elsewhere\n', encoding='utf-8')
            real(snapshot, changes)

        with patch.object(shader_migration, '_publish', change_then_publish):
            with self.assertRaisesRegex(ToolingError, 'changed during the migration'):
                self.migrate(should_write=True)
        self.assertEqual(self.read(victim), '// edited elsewhere\n')
        for path, text in self.sources.items():
            if path != victim:
                self.assertEqual(self.read(path), text)

    def test_a_package_luslc_cannot_read_is_an_error(self):
        names = [f'part{index}.luslh' for index in range(270)]
        for name in names:
            (self.package / 'main_shaders' / name).write_text('#pragma once\n', encoding='utf-8')
        (self.package / 'main_shaders/shared.luslh').write_text(
            HEADER + ''.join(f'#include "{name}"\n' for name in names), encoding='utf-8')
        with self.assertRaisesRegex(ToolingError, 'did not finish the migration; nothing was changed: luslc: .*limits'):
            self.migrate()

    def test_a_program_with_errors_is_reported_and_the_others_migrate(self):
        broken = sorted(path for path in self.sources if path.endswith('.lusl'))[0]
        (self.package / broken).write_text('float32 Broken(\n', encoding='utf-8')
        result = self.migrate()
        self.assertTrue(any('note program-errors: ' in note for note in result['notes']))
        self.assertNotIn(broken, result['files'])
        self.assertTrue(result['files'])

    def test_command_line_previews_and_reports(self):
        command = [sys.executable, '-c', 'import sys; from ludus_tools.cli import main; sys.exit(main())',
                   'render-graph', 'migrate-arguments', str(self.manifest), '--helper', str(self.helper),
                   '--compiler', 'unused']
        result = subprocess.run(command, capture_output=True, text=True, check=False, cwd=Path(__file__).parent)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('+    Split(value = 2.0, low => half, total <=> total); // keep\n', result.stdout)
        self.assertIn('files would change', result.stderr)


if __name__ == '__main__':
    unittest.main()
