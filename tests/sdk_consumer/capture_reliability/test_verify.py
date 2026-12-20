"""Negative controls for the raw capture checks, also run with python -O."""
import struct
import unittest

import verify


def make_capture(*, flags=1, count=verify.SAMPLES, red=1):
    data = bytearray(verify.HEADER_BYTES)
    data[:8] = b"LUHDR01\0"
    struct.pack_into("<10I2Q", data, 8, 1, 8, 1, verify.HEADER_BYTES, 1, 1,
                     verify.SAMPLES, verify.DEPTH, 3, flags, verify.SEED, 1)
    struct.pack_into("<3f", data, 160, 0, 0, -80)
    data.extend(struct.pack("<3fI", red, 0, 0, count))
    return bytes(data)


class CaptureChecks(unittest.TestCase):
    def test_rejects_fallback_stale_revision_and_partial_or_invalid_pixels(self):
        complete = make_capture()
        verify.check_capture(complete, "cpu", 1, 1)
        with self.assertRaises(ValueError):
            verify.check_capture(complete, "gpu-compute", 1, 1)
        with self.assertRaises(ValueError):
            verify.check_capture(complete, "cpu", 1, 2)
        for bad in (make_capture(flags=33), make_capture(count=verify.SAMPLES - 1),
                    make_capture(count=verify.SAMPLES + 1), make_capture(red=float("nan"))):
            with self.assertRaises(ValueError):
                verify.check_capture(bad, "cpu", 1, 1)

    def test_checks_raw_radiance(self):
        correct = verify.compare_tracers(make_capture(), make_capture(flags=64))
        self.assertEqual(correct["different_pixels"], 0)
        with self.assertRaises(ValueError):
            verify.compare_tracers(make_capture(), make_capture(flags=64, red=0))


if __name__ == "__main__":
    unittest.main()
