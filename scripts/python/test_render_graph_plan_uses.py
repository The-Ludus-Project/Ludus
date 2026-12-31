"""Acceptance answer keys for comparing exact logical uses across two accepted plans."""
import contextlib
import importlib.util
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest

from ludus_tools import cli, render_graph as graph


def load_fixture(name):
    source = Path(__file__).resolve().parents[2] / "tests" / "fixtures" / (name + ".py")
    specification = importlib.util.spec_from_file_location(name, source)
    module = importlib.util.module_from_spec(specification)
    sys.modules[name] = module
    specification.loader.exec_module(module)
    return module


fixture = load_fixture("render_graph_plan_uses")
report = load_fixture("render_graph_plan_use_diff")


class AcceptedPlanUsesTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.path = fixture.create(Path(temporary.name) / "graph")
        self.document = json.loads(self.path.read_text())
        self.config = self.document["configurations"][0]
        result, self.before = self.dump()
        self.assertEqual(0, result)

    def dump(self):
        output = io.StringIO()
        with contextlib.redirect_stdout(output), contextlib.redirect_stderr(io.StringIO()):
            result = cli.main(["--json", "render-graph", "dump", str(self.path), "--resource-uses"])
        return result, json.loads(output.getvalue())

    def save(self):
        self.path.write_bytes(graph.canonical_asset(self.document))

    def reroute(self, instance, source):
        next(edge for edge in self.config["edges"] if edge["to"] == instance + ".color")["from"] = source

    def test_reroute_changes_one_consumer_and_ignores_renumbering_and_rejected_candidate(self):
        broken = next(edge for edge in self.config["edges"] if edge["to"] == "readerB.color")
        self.config["edges"].remove(broken)
        self.save()
        result, rejected = self.dump()
        self.assertNotEqual(0, result)
        self.assertNotIn("plan", rejected)
        with self.assertRaises(KeyError):
            report.compare(self.before, rejected)

        self.config["edges"].append(broken)
        self.reroute("readerB", "otherLighting.visibility")
        direct = next(node for node in self.config["nodes"] if node["id"] == "direct")
        self.config["nodes"].remove(direct)
        self.config["nodes"][:0] = [direct, {"id": "early", "kind": "Export", "type": "ColorTexture"}]
        self.config["edges"].insert(0, {"from": "direct.texture", "to": "early.texture"})
        self.save()
        result, after = self.dump()
        self.assertEqual(0, result)
        old_orders, new_orders = report.Snapshot(self.before).orders, report.Snapshot(after).orders
        self.assertNotEqual(old_orders["Main/readerA/sample"], new_orders["Main/readerA/sample"])
        comparison = report.compare(self.before, after)
        self.assertIn("Main/readerB/sample Read Main/lighting/visibility@1 (writer Main/lighting/raster)", comparison)
        self.assertIn("Main/readerB/sample Read Main/otherLighting/visibility@1 (writer Main/otherLighting/raster)", comparison)
        self.assertIn("Main/early Export Main/direct@0", comparison)
        changes = [line for line in comparison.splitlines() if line.startswith(("Added", "Removed"))]
        self.assertEqual(3, len(changes), comparison)

    def test_recreated_operation_stays_unresolved_until_pair_scoped_confirmation(self):
        library_path = self.path.with_name("sample.lurender.json")
        library = json.loads(library_path.read_text())
        recreated = json.loads(json.dumps(library["configurations"][0]))
        recreated["id"] = "Recreated"
        # Recreate the pass with the same local label and shape in the new scope.
        recreated["nodes"] = [{"id": "sample", "kind": "Upscale", "algorithm": "bilinear"}]
        library["configurations"].append(recreated)
        library_path.write_bytes(graph.canonical_asset(library))
        next(node for node in self.config["nodes"] if node["id"] == "readerB")["configuration"] = "Recreated"
        self.reroute("readerA", "otherLighting.visibility")
        self.save()
        result, after = self.dump()
        self.assertEqual(0, result)
        unresolved = report.compare(self.before, after)
        self.assertIn("Unresolved Main/readerB/sample", unresolved)
        self.assertIn("Candidate Main/readerB/sample [sample.lurender.json#Recreated]", unresolved)
        self.assertIn("Already matched Main/readerA/sample", unresolved)
        self.assertIn("dependencies: Main/lighting/raster", unresolved)
        self.assertIn("Main/readerA/sample Read Main/otherLighting/visibility@1", unresolved)
        self.assertFalse(any("readerB" in line for line in unresolved.splitlines()
                             if line.startswith(("Added", "Removed"))), unresolved)
        confirmation = {"before": self.before["plan"]["semantic_digest"], "after": after["plan"]["semantic_digest"],
                        "before_operation": "Main/readerB/sample", "after_operation": "Main/readerB/sample"}
        confirmed = report.compare(self.before, after, confirmation)
        self.assertIn("Confirmed Main/readerB/sample -> Main/readerB/sample", confirmed)
        self.assertIn("Main/readerB/sample Write Main/readerBColor@1", confirmed)
        self.assertIn("Main/readerB/sample Read Main/lighting/visibility@1 (writer Main/lighting/raster)", confirmed)
        self.assertNotIn("Unresolved", confirmed)
        self.assertEqual(2, sum(line.startswith(("Added", "Removed")) for line in confirmed.splitlines()), confirmed)
        stale = report.compare(self.before, after, dict(confirmation, after="another plan"))
        self.assertIn("Confirmation ignored", stale)
        self.assertIn("Unresolved Main/readerB/sample", stale)

    def test_last_sampled_reader_tracks_the_live_exports(self):
        def last_reader(document):
            snapshot = report.Snapshot(document)
            readers = [name for name in snapshot.orders
                       if any(use.access == "Read" and use.resource == "Main/lighting/visibility" and use.version == 1
                              for use in snapshot.uses.get(name, ()))]
            return max(readers, key=snapshot.orders.get)

        self.assertEqual(last_reader(self.before), "Main/readerB/sample")
        node = next(node for node in self.config["nodes"] if node["id"] == "readerBOutput")
        edge = next(edge for edge in self.config["edges"] if edge["to"] == "readerBOutput.texture")
        self.config["nodes"].remove(node)
        self.config["edges"].remove(edge)
        self.save()
        result, pruned = self.dump()
        self.assertEqual(result, 0)
        self.assertNotIn("Main/readerB/sample", report.Snapshot(pruned).orders)
        self.assertEqual(last_reader(pruned), "Main/readerA/sample")
        self.config["nodes"].append(node)
        self.config["edges"].append(edge)
        self.save()
        result, restored = self.dump()
        self.assertEqual(result, 0)
        self.assertEqual(last_reader(restored), "Main/readerB/sample")

    def test_shared_and_exclusive_reads_use_qualified_versions_and_exact_operation(self):
        snapshot = report.Snapshot(self.before)

        def reads(operation):
            return {(use.resource, use.version) for use in snapshot.uses[operation] if use.access == "Read"}

        tiles = reads("Main/lighting/tiles")
        prefix = reads("Main/lighting/prefix")
        self.assertEqual({("Main/lighting/visibility", 1), ("Main/lighting/depth", 1)}, tiles & prefix)
        self.assertEqual({("Main/lighting/table", 0)}, tiles - prefix)
        self.assertEqual({("Main/lighting/table", 1)}, prefix - tiles)
        self.assertFalse(prefix & reads("Main/otherLighting/prefix"))
        self.assertEqual({("Main/lighting/visibility", 1)}, reads("Main/readerA/sample") & prefix)
        self.assertNotIn(("Main/lighting/table", 1), tiles)


if __name__ == "__main__":
    unittest.main()
