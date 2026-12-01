"""Offline capture review and negative controls, independent of GPU availability."""

import json
import math
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

from ludus_tools import capture_evidence as evidence
from ludus_tools import graphics_capture as capture
from ludus_tools.errors import ToolingError


class DetachedEvidenceTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.path = Path(temporary.name)
        self.producer = self.path / 'producer'
        self.producer.mkdir()
        self.review = self.path / 'review'
        self.review.mkdir()

    def make_bundle(self, name, camera, exposure, *, omit_recipe_exposure=False, extent=(3, 2), transform='sRGB'):
        directory = self.producer / name
        directory.mkdir()
        trace = directory / 'frame.gputrace'
        trace.mkdir()
        (trace / 'store').write_bytes(name.encode())
        manifest = directory / 'frame.manifest.json'
        manifest.write_bytes(capture.encode({'format': 'ludus-graphics-capture', 'version': 2, 'backend': 'Metal',
                              'tool': 'Metal', 'session': 1, 'request': 1, 'requestedFrame': 0,
                              'capturedFrame': 1, 'artifact': trace.name}))
        files = []

        def add(path, kind, value):
            (directory / path).write_bytes(value)
            files.append({'path': path, 'kind': kind, 'sha256': capture.digest(value)})
            return path

        width, height = extent
        values = (0.25, 0.028, 0.15, 0, math.nan, 0.4)[:width * height]
        linear = add('linear.f32le', 'output', struct.pack(f'<{len(values)}f', *(v * exposure for v in values)))
        display_value = round(40 * exposure) + (10 if camera == 'side' else 0)
        display = add('display.rgb8', 'output', bytes([display_value] * (3 * len(values))))
        intermediate = add('intermediate.f32le', 'resource', struct.pack(f'<{len(values)}f', *values))
        world = add('world.json', 'world', b'{"world":"fixed"}\n')
        graph = add('graph.lurgrt', 'graph', str(exposure).encode())
        graph_family = add('graph.json', 'graph', b'{"graph":"fixed"}\n')
        camera_input = add('camera.json', 'recipe', capture.encode({'camera': camera}))
        recipe_data = {'tolerance': 0.025, 'intermediate': intermediate, 'camera': camera}
        if not omit_recipe_exposure:
            recipe_data['exposure'] = exposure
        recipe = add('recipe.json', 'recipe', capture.encode(recipe_data))
        add('output.json', 'output', capture.encode({'format': evidence.OUTPUT_FORMAT, 'version': 1,
            'camera': camera, 'exposure': exposure, 'extent': list(extent), 'stage': 'Resolve',
            'colorTransform': transform, 'encoding': evidence.LINEAR, 'cameraInput': camera_input,
            'world': world, 'graph': graph, 'graphFamily': graph_family, 'linear': linear,
            'display': display, 'recipe': recipe}))
        receipt = directory / 'producer.json'
        receipt.write_bytes(capture.encode({'format': capture.RECEIPT_FORMAT, 'version': 1,
            'capture': capture.capture_binding(manifest), 'producer': {'role': 'Standalone', 'revision': 'fixture'},
            'files': files, 'shaders': []}))
        capture.pack(manifest, self.review / name, receipt_path=receipt)
        return evidence.Output(self.review / name, 'output.json')

    def test_still_resolves_after_move_and_rejects_other_capture(self):
        first = self.make_bundle('first', 'front', 1)
        second = self.make_bundle('second', 'front', 2)
        still = self.review / 'share.ppm'
        reference = evidence.export_still(self.review, 'first', 'output.json', still)
        sidecar = self.review / 'reference.json'
        sidecar.write_bytes(capture.encode(reference))
        stripped = self.review / 'stripped.ppm'
        prefix, _, pixels = still.read_bytes().split(b'\n', 2)
        stripped.write_bytes(prefix + b'\n' + pixels)
        moved = self.path / 'moved'
        shutil.rmtree(self.producer)
        self.review.rename(moved)
        self.assertEqual(evidence.inspect_still(moved, moved / still.name)['captureId'], first.capture['id'])
        self.assertEqual(evidence.inspect_still(moved, moved / stripped.name, moved / sidecar.name)['reference'], 'sidecar')
        with self.assertRaisesRegex(ToolingError, 'provenance is missing'):
            evidence.inspect_still(moved, moved / stripped.name)
        (moved / sidecar.name).write_bytes(capture.encode(second.reference('second')))
        with self.assertRaisesRegex(ToolingError, 'pixels, output identity or capture identity'):
            evidence.inspect_still(moved, moved / stripped.name, moved / sidecar.name)

    def test_index_queries_keep_missing_cell_explicit_and_reject_relabeling(self):
        outputs = {(camera, exposure): self.make_bundle(f'{camera}-{exposure}', camera, exposure)
                   for camera in ('front', 'side') for exposure in (1, 2)}
        entries = [{**output.reference(f'{camera}-{exposure}'), 'camera': camera, 'exposure': exposure}
                   for (camera, exposure), output in outputs.items()]
        index = self.review / 'index.json'
        first = outputs['front', 1]
        contents = {'format': evidence.INDEX_FORMAT, 'version': 1, 'cameras': ['front', 'side'], 'exposures': [1, 2],
                    'worldSha256': first.inputs['world'], 'graphFamilySha256': first.inputs['graphFamily'],
                    'entries': entries}
        index.write_bytes(capture.encode(contents))
        self.assertEqual([entry['exposure'] for entry in evidence.lookup(index, camera='front')], [1, 2])
        self.assertEqual([entry['camera'] for entry in evidence.lookup(index, exposure=1)], ['front', 'side'])
        contents['entries'] = entries[:-1]
        index.write_bytes(capture.encode(contents))
        self.assertEqual([entry['status'] for entry in evidence.lookup(index, camera='side')], ['verified', 'missing'])
        result = subprocess.run([sys.executable, '-O', '-m', 'ludus_tools', '--json', 'capture', 'lookup', str(index)],
                                cwd=Path(__file__).parent, text=True, capture_output=True, check=False)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(json.loads(result.stdout)['evidence'][-1]['status'], 'missing')
        shutil.rmtree(self.review / 'side-2')
        contents['entries'] = entries
        index.write_bytes(capture.encode(contents))
        self.assertEqual([entry['status'] for entry in evidence.lookup(index, camera='side')], ['verified', 'missing'])
        entries[0]['outputSha256'] = entries[1]['outputSha256']
        index.write_bytes(capture.encode(contents))
        with self.assertRaisesRegex(ToolingError, 'different captured output'):
            evidence.lookup(index)

    def test_signed_view_keeps_scale_zero_and_mask_and_rejects_incompatible_pairs(self):
        before = self.make_bundle('before', 'front', 1)
        after = self.make_bundle('after', 'front', 2)
        html = self.review / 'comparison.html'
        forward = evidence.compare(before, after, (1, 0), report=html)
        reverse = evidence.compare(after, before, (1, 0))
        zero = evidence.compare(before, before, (1, 0))
        self.assertAlmostEqual(forward['difference'], 0.028)
        self.assertEqual(forward['difference'], -reverse['difference'])
        self.assertEqual(zero['difference'], 0)
        self.assertEqual(forward['scale'], reverse['scale'])
        self.assertEqual(forward['counts'], {'positive': 4, 'negative': 0, 'zero': 1, 'masked': 1, 'clipped': 3})
        self.assertIn('Grey checkerboard', html.read_text())
        colors = {evidence.signed_color(value, 1, 3, forward['scale']) for value in (0, math.nan, 0.028, 0.4, -0.4)}
        self.assertEqual(len(colors), 5)
        self.assertNotEqual(evidence.signed_color(0.4, 0, 3, forward['scale']),
                            evidence.signed_color(forward['scale'], 0, 3, forward['scale']))
        side = self.make_bundle('side', 'side', 1)
        smaller = self.make_bundle('smaller', 'front', 1, extent=(3, 1))
        transformed = self.make_bundle('transformed', 'front', 1, transform='linear')
        for other, field in ((side, 'camera'), (smaller, 'extent'), (transformed, 'colorTransform')):
            with self.assertRaisesRegex(ToolingError, f'different {field}'):
                evidence.compare(before, other, (1, 0))

    def test_investigation_needs_recapture_input_correct_ids_and_observation(self):
        before = self.make_bundle('before', 'front', 1)
        after = self.make_bundle('after', 'front', 2)
        note = self.review / 'note.json'
        content = {'format': evidence.NOTE_FORMAT, 'version': 1, 'captureIds': [before.capture['id'], after.capture['id']],
                   'explanation': 'Exposure increased.', 'alternative': 'Raw radiance changed.',
                   'observation': 'The green patch brightened.', 'sample': [0, 0]}
        note.write_bytes(capture.encode(content))
        self.assertEqual(evidence.check_note(before, after, note)['verifiedObservation']['expected'], [0.25, 0.5])
        with self.assertRaisesRegex(ToolingError, 'different capture generation'):
            evidence.check_note(after, before, note)
        del content['sample']
        note.write_bytes(capture.encode(content))
        with self.assertRaisesRegex(ToolingError, 'explanation remains unresolved'):
            evidence.check_note(before, after, note)
        missing = self.make_bundle('missing', 'front', 2, omit_recipe_exposure=True)
        self.assertEqual(capture.verify(missing.bundle)['id'], missing.capture['id'])
        with self.assertRaisesRegex(ToolingError, 'recapture recipe is missing'):
            evidence.reproduce(before, missing, (0, 0))


if __name__ == '__main__':
    unittest.main()
