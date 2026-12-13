"""The captured player image, rather than a matching package name, selects the symbols."""

from pathlib import Path
import struct
import tempfile
import unittest
from unittest.mock import patch
from uuid import UUID

from macos_world_symbols import read_crash, resolve

IMAGE = UUID("7d4c17dc-b17b-3c37-87d3-9d99940a404e")
OTHER = UUID("35decfe3-99bf-3a77-b46f-c018dbae2bd2")


def fixture():
    # One player and two threads. Only the second thread owns the exception.
    data = bytearray(1200)
    struct.pack_into("<4sIII", data, 0, b"MDMP", 0, 3, 32)
    struct.pack_into("<III", data, 32, 4, 112, 80)
    struct.pack_into("<III", data, 44, 3, 100, 200)
    struct.pack_into("<III", data, 56, 6, 168, 300)
    struct.pack_into("<I", data, 80, 1)
    struct.pack_into("<QI", data, 84, 0x100000000, 0x1000)
    struct.pack_into("<I", data, 104, 500)
    struct.pack_into("<II", data, 160, 24, 600)
    name = "/app/ludus_world_demo".encode("utf-16-le")
    struct.pack_into("<I", data, 500, len(name))
    data[504:504 + len(name)] = name
    data[600:620] = b"RSDS" + IMAGE.bytes_le
    struct.pack_into("<II", data, 200, 2, 42)
    struct.pack_into("<I", data, 252, 43)
    struct.pack_into("<QII", data, 276, 0x8000, 32, 1100)
    struct.pack_into("<I", data, 300, 43)
    struct.pack_into("<II", data, 460, 272, 700)
    struct.pack_into("<I", data, 700, 0x00400003)
    struct.pack_into("<Q", data, 940, 0x8000)
    struct.pack_into("<QQQQ", data, 1100, 0x8010, 0x9000, 0x8010, 0xAE00000100000104)
    return bytes(data)


class WorldSymbolsTests(unittest.TestCase):
    def test_crashing_thread_arm64_return_address(self):
        self.assertEqual(read_crash(fixture()), (IMAGE, 0x100000000, [0x100000100]))

    def test_truncated_stack(self):
        with self.assertRaisesRegex(ValueError, "Truncated"):
            read_crash(fixture()[:1110])

    def test_missing_and_wrong_same_name_artifacts_do_not_symbolize(self):
        with tempfile.TemporaryDirectory() as directory:
            package = Path(directory)
            dump = package / "report.dmp"
            dump.write_bytes(fixture())
            executable = package / "ludus_world_demo.app/Contents/MacOS/ludus_world_demo"
            symbols = package / "ludus_world_demo.app.dSYM"
            dwarf = symbols / "Contents/Resources/DWARF/ludus_world_demo"
            executable.parent.mkdir(parents=True)
            executable.touch()
            with patch("macos_world_symbols.macho_uuids", return_value={"arm64": IMAGE}):
                with self.assertRaisesRegex(ValueError, f"Unresolved: retrieve .*{IMAGE}"):
                    resolve(dump, package, symbols)
            dwarf.parent.mkdir(parents=True)
            dwarf.touch()
            for pair in ((IMAGE, OTHER), (OTHER, IMAGE)):
                with patch("macos_world_symbols.macho_uuids", side_effect=[{"arm64": item} for item in pair]):
                    with self.assertRaisesRegex(ValueError, f"has {OTHER}, need arm64 UUID {IMAGE}"):
                        resolve(dump, package, symbols)


if __name__ == "__main__":
    unittest.main()
