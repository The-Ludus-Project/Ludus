"""World Data project code sees declared reads and a bounded output writer."""
import json
from pathlib import Path
import unittest

from ludus_tools.errors import ToolingError
from ludus_tools.world_data_producer import generate

FIXTURE = Path(__file__).resolve().parents[2] / "modules/runtime/world_data/tests"


class WorldProducerTests(unittest.TestCase):
    def setUp(self):
        self.spec = json.loads((FIXTURE / "distance.json").read_text(encoding="utf-8"))
        self.source = (FIXTURE / "distance.cpp").read_bytes()

    def test_source_edits_change_the_worker_handshake_without_changing_the_adapter(self):
        before = generate(self.spec, self.source)
        after = generate(self.spec, self.source.replace(b"distance * 2", b"distance * 3"))
        self.assertNotEqual(before["include/ludus_world/Distance.hpp"], after["include/ludus_world/Distance.hpp"])
        self.assertEqual(before["registry.cpp"], after["registry.cpp"])
        self.assertEqual(before["worker.cpp"], after["worker.cpp"])

    def test_reads_are_only_world_columns(self):
        for kind in ("Feedback", "Producer", "Device", "Luau", "Property"):
            with self.subTest(kind=kind):
                self.spec["reads"][0]["kind"] = kind
                with self.assertRaises(ToolingError):
                    generate(self.spec, self.source)

    def test_schema_and_frame_limits(self):
        for key, value in (("reads", []), ("outputs", []), ("input_capacity", 0), ("output_capacity", False),
                           ("input_capacity", 10000), ("output_capacity", 10000), ("name", "bad;name"),
                           ("mode", "Device"), ("previous", "Distance")):
            with self.subTest(field=key, value=value), self.assertRaises(ToolingError):
                generate({**self.spec, key: value}, self.source)
        self.spec["reads"][1]["name"] = "OriginWorld"
        with self.assertRaises(ToolingError):
            generate(self.spec, self.source)

    def test_records_cannot_expand(self):
        self.spec["mode"] = "Record"
        self.spec["output_capacity"] += 1
        with self.assertRaises(ToolingError):
            generate(self.spec, self.source)


if __name__ == "__main__":
    unittest.main()
