"""Check the paired opacity report with deterministic benchmark records."""
from pathlib import Path
import struct
import tempfile
import unittest
from unittest.mock import patch

import compare_ray_opacity as opacity


def write_run(directory, start):
    directory.mkdir()
    # Descending intervals distinguish a ranked sample from a frame index.
    frames = range(start + 39, start - 1, -1)
    (directory / 'mixed.gpu.bin').write_bytes(struct.pack('<40d', *(frame * 1e6 for frame in frames)))
    (directory / 'mixed.wall.bin').write_bytes(struct.pack('<40Q', *(frame * 2_000_000 for frame in frames)))
    (directory / 'mixed.setup.bin').write_bytes(struct.pack('<Q', 500_000_000))
    (directory / 'mixed.rgba').write_bytes(bytes(4))
    (directory / 'mixed.linear.bin').write_bytes(bytes(32))
    return directory


class OpacityReportTests(unittest.TestCase):
    @patch.object(opacity, 'SCENES', ('mixed',))
    @patch.object(opacity, 'PIXEL_BYTES', 4)
    def test_warm_percentiles_pool_frames_and_keep_layouts_separate(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            before = [write_run(root / 'first', 1), write_run(root / 'second', 41)]
            after = [write_run(root / 'third', 1), write_run(root / 'fourth', 1)]
            result = opacity.compare(before, after)['mixed']

        gpu = result['gpu']
        self.assertEqual(gpu['before']['run_p95_ms'], [38, 78])
        self.assertEqual(gpu['before']['p95_ms'], 76)
        self.assertEqual(gpu['after']['p95_ms'], 38)
        self.assertEqual(result['wall']['before']['run_p95_ms'], [76, 156])
        self.assertEqual(result['wall']['before']['p95_ms'], 152)
        self.assertEqual(result['wall']['after']['p95_ms'], 76)
        self.assertEqual(result['setup']['before'], {'median_ms': 500, 'run_medians_ms': [500, 500]})
        self.assertEqual(gpu['before']['run_medians_ms'], [20.5, 60.5])
        self.assertEqual(gpu['speedup'], 40.5 / 20.5)
        self.assertEqual(result['changed_channels'], 0)
        self.assertEqual(result['linear']['maximum_absolute_error'], 0)


if __name__ == '__main__':
    unittest.main()
