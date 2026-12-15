"""Offline controls for the M5 packaged Release and consumer setup."""
from pathlib import Path
import tempfile
import unittest
import zipfile

from ludus_tools import project_setup as setup
from ludus_tools.errors import ToolingError
from mobile_timing import summarize
from mobile_apk import ABI, GAME, RUNTIME, inspect


class PackageChecks(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.sdk = Path(directory.name)
        (self.sdk / "ndk/r/toolchains/llvm/prebuilt/linux-x86_64").mkdir(parents=True)
        (self.sdk / "build-tools/b").mkdir(parents=True)
        self.apk = self.sdk / "fixture.apk"
        with zipfile.ZipFile(self.apk, "w") as package:
            for library in (GAME, RUNTIME):
                package.writestr(f"lib/{ABI}/{library}", b"")
        self.pins = {"buildTools": "b", "ndk": "r", "gameActivity": "1", "gameActivitySha256": "digest"}
        self.proof = {"resolved": {"version": "1", "sha256": "digest"}, "static": "wrong"}

    def check(self, abi=ABI, pin="1"):
        inspect(self.apk, abi, pin, self.pins, self.proof, self.sdk)

    def test_abi_repair(self):
        with self.assertRaisesRegex(ValueError, "Missing lib/x86_64/libludus_mobile.so.*Rebuild"):
            self.check("x86_64")

    def test_expected_and_resolved_versions(self):
        with self.assertRaisesRegex(ValueError, "expected 2, declared 1, resolved 1"):
            self.check(pin="2")
        self.proof["resolved"]["version"] = "2"
        with self.assertRaisesRegex(ValueError, "expected 1, declared 1, resolved 2"):
            self.check()

    def test_unexpected_linkage(self):
        with self.assertRaisesRegex(ValueError, "static link evidence"):
            self.check()
        with zipfile.ZipFile(self.apk, "a") as package:
            package.writestr(f"lib/{ABI}/libgame-activity.so", b"")
        with self.assertRaisesRegex(ValueError, "shared library inventory"):
            self.check()


class ConsumerRepair(unittest.TestCase):
    def test_missing_moved_repeated_and_custom_presets(self):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory)
            path = source / "CMakeUserPresets.json"
            ide = source / ".vscode/settings.json"
            profile = "android-clang-release"

            def prepare(sdk):
                return setup.prepare_local_presets(
                    source, {"cmake": source / sdk / "cmake"},
                    {profile: {"generator": "Ninja", "cacheVariables": {"CMAKE_PREFIX_PATH": sdk}}},
                    "Release", keep_web=True, standalone=True)

            fresh, _ = prepare("first")
            self.assertFalse(path.exists())
            fresh["configurePresets"].insert(0, {"name": "custom"})
            setup.write_object(path, fresh)
            setup.write_object(ide, {"editor.tabSize": 8})
            moved, settings = prepare("moved")
            self.assertEqual(settings["editor.tabSize"], 8)
            self.assertEqual(moved["configurePresets"][0]["name"], "custom")
            self.assertEqual(moved["configurePresets"][1]["cacheVariables"]["CMAKE_PREFIX_PATH"], "moved")
            self.assertEqual(moved["configurePresets"][1]["cmakeExecutable"], str(source / "moved/cmake"))
            setup.write_object(path, moved)
            self.assertEqual(prepare("moved")[0], moved)
            del moved["buildPresets"][0]["vendor"]
            setup.write_object(path, moved)
            with self.assertRaisesRegex(ToolingError, "Custom preset"):
                prepare("moved")


class PresentationTiming(unittest.TestCase):
    def test_actual_presentations_not_submissions(self):
        events = ["LudusM2 event=work window=1 swapchain=2 first=1 second=9 third=17 fourth=5"]
        display = ["16 1 1 0", "16 1 1 0", "16 2 0 0", "16 3 9223372036854775807 0", "16 4 40000001 0"]
        report = summarize(events, 30, display)
        self.assertEqual(report["presented"], 2)
        self.assertEqual(report["overTarget"], 1)
        self.assertEqual(report["display"]["p95Ms"], 40)
        self.assertEqual(report["gpu"], {"samples": 0})
        self.assertEqual(report["drawCounts"], {17: 1})

    def test_metal_memory_and_display_are_independent_of_render_extent(self):
        events = ["M5 display 1 1 1 1000000 0 0", "M5 display 1 1 2 11000000 0 0", "M5 gpu 1 1 1 500 17 0"]
        self.assertNotIn("memoryBytes", summarize(events, 30))
        events += ["LudusM2 event=screen window=1 swapchain=0 first=2420 second=1668 third=200 fourth=1",
                   "LudusM2 event=memory window=1 swapchain=0 first=100 second=120 third=40 fourth=20",
                   "LudusM2 event=memory window=1 swapchain=0 first=90 second=130 third=50 fourth=15"]
        report = summarize(events, 30)
        self.assertEqual(report["memoryBytes"], {"samples": 2, "initialResident": 100, "finalResident": 90,
                                               "peakResident": 130, "maxFootprint": 50, "maxMetalAllocated": 20})
        self.assertEqual(report["screens"][0]["nativeWidth"], 2420)
        self.assertTrue(report["screens"][0]["lowPower"])

    def test_metal_missing_samples_and_new_generation(self):
        events = ["M5 display 1 1 1 1000000 0 0", "M5 display 1 1 2 11000000 0 0",
                  "M5 gpu 1 1 1 0 3 0", "M5 gpu 1 1 2 500000 3 0", "M5 cpu 1 0 0 2000 2 4"]
        report = summarize(events, 60)
        self.assertEqual(report["display"]["p99Ms"], 10)
        self.assertEqual(report["gpu"]["samples"], 1)
        self.assertEqual(report["thermalStates"], {2: 1})
        with self.assertRaisesRegex(ValueError, "one surface"):
            summarize(events + ["M5 display 1 2 3 21000000 0 0"], 60)


if __name__ == "__main__":
    unittest.main()
