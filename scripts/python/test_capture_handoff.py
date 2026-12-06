"""G4 handoff check: find one capture finding again after its bundles move.

Two captures of the same World with the same target name are taken across a producer replacement.
A fixture-owned handoff note cites one of them and a labeled pass; the bundles move to a new
directory and a fresh process resolves the note. The contract is in
docs/architecture/graphics-debugging.md, "Hand off a capture finding".
"""

import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

from ludus_tools import capture_handoff as handoff
from ludus_tools import graphics_capture as capture
from ludus_tools.errors import ToolingError

# The finding the fixture hands off: a reviewer reads it in the viewer without the original session.
FINDING = "The hosted game's Viewport/Scene pass draws the crate without its emissive patch."
PASS = "Viewport/Scene"
WORLD = "worlds/Crate.luworld"


class CaptureHandoffTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)

    def hosted_capture(self, name, *, producer, session, hosted_sequence, pixels):
        """A version 4 Metal manifest and trace, as a hosted game writes them."""
        directory = self.root / "out" / "captures" / name
        directory.mkdir(parents=True)
        artifact = directory / f"ludus-capture-{session}-1.gputrace"
        artifact.mkdir()
        (artifact / "store0").write_bytes(b"native frame:" + pixels)
        manifest = directory / f"ludus-capture-{session}-1.manifest.json"
        # The target name is the same for both games; only the producer and its frames differ.
        manifest.write_bytes(capture.encode({
            "format": "ludus-graphics-capture", "version": 4, "backend": "Metal", "tool": "Metal",
            "session": session, "request": 1, "requestedFrame": 40, "capturedFrame": 41,
            "artifact": artifact.name, "targetRole": "HostedProducer", "targetName": "Game playing in the viewport",
            "producerIdentity": producer, "surfaceGeneration": session, "world": WORLD,
            "hostedGeneration": 1, "hostedSequence": hosted_sequence,
        }))
        return manifest

    def make_handoff(self):
        """Pack both captures, write the note for the replacement game's capture, then move the bundles."""
        first = self.hosted_capture("first", producer=4242, session=1, hosted_sequence=41, pixels=b"before")
        second = self.hosted_capture("second", producer=4343, session=2, hosted_sequence=41, pixels=b"after")
        exports = self.root / "exports"
        exports.mkdir()
        capture.pack(first, exports / "crate-a")
        capture.pack(second, exports / "crate-b")
        note = self.root / "handoff.json"
        handoff.write_note(exports / "crate-b", note, FINDING, pass_name=PASS)
        # The reviewer gets the bundles somewhere else, without the original captures.
        shutil.rmtree(self.root / "out")
        moved = self.root / "review" / "moved"
        moved.parent.mkdir()
        exports.rename(moved)
        return note, moved

    def resolve_in_fresh_process(self, note, directory):
        result = subprocess.run([sys.executable, "-O", "-m", "ludus_tools", "--json", "capture", "resolve", note, directory],
                                cwd=Path(__file__).parent, text=True, capture_output=True, check=False)
        return result.returncode, json.loads(result.stdout)["handoff"]

    def test_note_finds_the_cited_capture_after_the_bundles_move(self):
        note, moved = self.make_handoff()
        code, result = self.resolve_in_fresh_process(note, moved)
        self.assertEqual(code, 0, result)
        self.assertEqual(result["status"], "resolved")
        self.assertEqual(result["bundle"], "crate-b")
        self.assertEqual(result["viewerArtifact"], "crate-b/native/ludus-capture-2-1.gputrace")
        self.assertEqual(result["finding"], FINDING)
        self.assertEqual(result["evidence"], {"pass": PASS})
        # The note records what tells the two games apart, and the other one is shown as a lookalike.
        self.assertEqual(result["cited"]["producerIdentity"], 4343)
        self.assertEqual(result["cited"]["surfaceGeneration"], 2)
        self.assertEqual([lookalike["bundle"] for lookalike in result["lookalikes"]], ["crate-a"])
        self.assertEqual(result["lookalikes"][0]["producerIdentity"], 4242)

    def test_missing_capture_never_resolves_to_the_same_named_one(self):
        note, moved = self.make_handoff()
        shutil.rmtree(moved / "crate-b")
        code, result = self.resolve_in_fresh_process(note, moved)
        self.assertNotEqual(code, 0)
        self.assertEqual(result["status"], "missing")
        self.assertNotIn("bundle", result)
        self.assertEqual(result["lookalikes"][0]["bundle"], "crate-a")
        self.assertNotEqual(result["lookalikes"][0]["id"], result["cited"]["id"])
        # Only fields that differ from the cited capture are named; equal counters such as the request are not.
        self.assertEqual(result["lookalikes"][0]["differs"], ["producerIdentity", "surfaceGeneration", "session"])
        text = subprocess.run([sys.executable, "-O", "-m", "ludus_tools", "capture", "resolve", note, moved],
                              cwd=Path(__file__).parent, text=True, capture_output=True, check=False)
        self.assertNotEqual(text.returncode, 0)
        self.assertIn("crate-a (process 4242, cited 4343, surface generation 1, cited 2, session 1, cited 2)",
                      text.stdout)
        self.assertNotIn("request", text.stdout)

    def test_changed_capture_is_reported_not_trusted(self):
        note, moved = self.make_handoff()
        (moved / "crate-b" / "native" / "ludus-capture-2-1.gputrace" / "store0").write_bytes(b"edited")
        code, result = self.resolve_in_fresh_process(note, moved)
        self.assertNotEqual(code, 0)
        self.assertEqual(result["status"], "unverifiable")
        self.assertEqual(result["bundle"], "crate-b")

    def test_copies_of_the_cited_bundle_resolve_to_one_capture(self):
        note, moved = self.make_handoff()
        shutil.copytree(moved / "crate-b", moved / "copy" / "crate-b")
        result = handoff.resolve(note, moved)
        self.assertEqual(result["status"], "resolved")
        self.assertEqual(result["copies"], ["copy/crate-b"])

    def test_note_must_cite_one_bundle_and_one_event_or_pass(self):
        note, moved = self.make_handoff()
        with self.assertRaises(ToolingError):
            handoff.write_note(moved / "crate-a", self.root / "both.json", FINDING, event=12, pass_name=PASS)
        with self.assertRaises(ToolingError):
            handoff.write_note(moved / "crate-a", note, FINDING, event=12)
        written = handoff.write_note(moved / "crate-a", self.root / "event.json", FINDING, event=12)
        self.assertEqual(written["evidence"], {"event": 12})
        # A note whose recorded fields disagree with the bundle it cites is refused, not resolved.
        edited = json.loads(note.read_text())
        edited["capture"]["producerIdentity"] = 4242
        tampered = self.root / "tampered.json"
        tampered.write_text(json.dumps(edited))
        with self.assertRaises(ToolingError):
            handoff.resolve(tampered, moved)


if __name__ == "__main__":
    unittest.main()
