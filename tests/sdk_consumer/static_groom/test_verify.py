"""Exercise the raw capture gates, including when Python disables assertions."""
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from verify import HEIGHT, PIXEL, SEEDS, WIDTH

ROOT = Path(__file__).resolve().parent


def frame(single: float = 0.125, cross: float = 0.25) -> bytes:
    return PIXEL.pack(*([single + cross] * 3 + [0.0] * 3 + [single] * 3 + [cross] * 3)) * (WIDTH * HEIGHT)


class CaptureGates(unittest.TestCase):
    def setUp(self) -> None:
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.directory = Path(temporary.name)
        for name in ("lock", "saved"):
            shutil.copyfile(ROOT / "lock.world.json", self.directory / f"{name}.world.json")
        for driver in ("sdk", "editor"):
            for backend in ("cpu", "gpu"):
                for seed in SEEDS:
                    (self.directory / f"{driver}-{backend}-{seed}.raw").write_bytes(frame())

    def check_result(self, failure: str = "") -> None:
        run = subprocess.run([sys.executable, "-OB", str(ROOT / "verify.py")], cwd=self.directory,
                             capture_output=True, text=True, check=False)
        if failure:
            self.assertNotEqual(run.returncode, 0)
            self.assertIn(failure, run.stderr)
        else:
            self.assertEqual(run.returncode, 0, run.stderr)

    def test_rejects_damaged_or_mismatched_seed(self) -> None:
        self.check_result()
        seed = self.directory / "sdk-gpu-7.raw"
        seed.write_bytes(frame()[:-1])
        self.check_result("recapture the complete")
        seed.write_bytes(frame(float("nan")))
        self.check_result("invalid radiance")
        seed.write_bytes(PIXEL.pack(*([1.0] * 12)) * WIDTH * HEIGHT)
        self.check_result("do not sum")
        seed.write_bytes(frame(cross=0.3))
        self.check_result("SDK and Editor disagree")

    def test_rejects_backend_divergence_and_missing_signal(self) -> None:
        for path in self.directory.glob("*-gpu-*.raw"):
            path.write_bytes(frame(single=0.25, cross=0.125))
        self.check_result("CPU/GPU mismatch in single")
        for path in self.directory.glob("*.raw"):
            path.write_bytes(frame(cross=0.0))
        self.check_result("Missing single- or multiple-strand signal")

    def test_rejects_changed_world(self) -> None:
        (self.directory / "saved.world.json").write_text("{}")
        self.check_result("reopened World differs")
        (self.directory / "lock.world.json").write_text("{}")
        self.check_result("Restore the Hair Curls comparison World")


if __name__ == "__main__":
    unittest.main()
