"""Check the wave probe producer independently of the native reader."""
import io
import math
import struct
import unittest

from wave_power import box_probes, scalar_probes, write_probes


class WavePowerTests(unittest.TestCase):
    def setUp(self):
        self.options = dict(center=(1, 2, 3), extent=(8, 16, 24), grid=8, wavelength=0.005)
        self.output = io.BytesIO()

    def test_oriented_midpoints_and_derivatives(self):
        probes = list(box_probes((1, 2, 3), (8, 16, 24), 8))
        self.assertEqual(len(probes), 384)
        self.assertEqual(probes[0], ((-3, -5, -7.5), (-1, 0, 0)))
        self.assertEqual(probes[-1], ((4.5, 9, 15), (0, 0, 1)))
        sample = scalar_probes(lambda point: point[0] + 2j * point[1] - point[2], 0.125)
        self.assertEqual([sample(*probe)[1] for probe in probes[::64]], [-1, 1, -2j, 2j, 1, -1])

    def test_paired_scalar_records(self):
        write_probes(self.output, lambda p, n: (1j, 2), independent=lambda p, n: (3, -4j), **self.options)
        data = self.output.getvalue()
        self.assertEqual(len(data), 60 + 384 * 64)
        self.assertEqual(struct.unpack_from("<8siii5d", data), (b"LUWAVE01", 1, 2, 8, 0.005, 1, 8, 16, 24))
        self.assertEqual(struct.unpack_from("<8d", data, 60), (0, 1, 2, 0, 3, 0, 0, -4))

    def test_vector_records(self):
        write_probes(self.output, lambda p, n: (p, n), electromagnetic=True, **self.options)
        data = self.output.getvalue()
        self.assertEqual(len(data), 60 + 384 * 96)
        self.assertEqual(struct.unpack_from("<12d", data, 60), (-3, 0, -5, 0, -7.5, 0, -1, 0, 0, 0, 0, 0))

    def test_invalid_controls(self):
        with self.assertRaises(ValueError):
            write_probes(self.output, lambda p, n: (math.nan, 0), **self.options)
        with self.assertRaises(ValueError):
            scalar_probes(None, 0)
        with self.assertRaises(ValueError):
            list(box_probes((0, 0, 0), (1, 0, 1), 16))


if __name__ == "__main__":
    unittest.main()
