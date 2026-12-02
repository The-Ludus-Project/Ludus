"""Detached native artifact and shader generation controls for the installed CLI."""

import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

from ludus_tools import graphics_capture as capture
from ludus_tools.errors import ToolingError


class GraphicsCaptureTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)

    def producer(self, name, value, *, tool="RenderDoc", backend=None):
        root = self.root / name
        root.mkdir()
        default_backend, artifact_name, data_name = (
            ("Vulkan", "frame.renderdoc", "frame.rdc") if tool == "RenderDoc"
            else ("Metal", "frame.gputrace", "store0")
        )
        backend = backend or default_backend
        artifact = root / artifact_name
        artifact.mkdir()
        (artifact / data_name).write_bytes(b"native texture pixels:" + value)
        manifest = root / "frame.manifest.json"
        manifest.write_bytes(capture.encode({"format": "ludus-graphics-capture", "version": 2, "backend": backend,
                                             "tool": tool, "session": 1, "request": 1, "requestedFrame": 4,
                                             "capturedFrame": 5, "artifact": artifact_name}))
        files = []
        for kind, filename in (("artifact", "Shader.dxil"), ("debug", "Shader.pdb"), ("source", "Shader.lusl")):
            data = filename.encode() + value
            (root / filename).write_bytes(data)
            files.append({"kind": kind, "path": filename, "sha256": capture.digest(data)})
        receipt = root / "receipt.json"
        receipt.write_bytes(capture.encode({"format": capture.RECEIPT_FORMAT, "version": 1,
                                            "capture": capture.capture_binding(manifest),
                                            "producer": {"role": "Standalone", "revision": "fixed"}, "files": files,
                                            "shaders": [{"program": "Shader", "entry": "FragmentMain", "stage": "fragment",
                                                         "artifact": "Shader.dxil", "debug": "Shader.pdb", "source": "Shader.lusl"}]}))
        return manifest, receipt

    def test_old_frame_keeps_its_revision_after_relocation(self):
        manifest, receipt = self.producer("first", b"0.25")
        newer_manifest, newer_receipt = self.producer("second", b"0.5")
        first = capture.pack(manifest, self.root / "export", receipt_path=receipt)
        newer = capture.pack(newer_manifest, self.root / "later", receipt_path=newer_receipt)
        self.assertEqual(first["capture"], newer["capture"])
        self.assertNotEqual(first["id"], newer["id"])
        self.assertNotEqual(first["shaders"][0]["artifactSha256"], newer["shaders"][0]["artifactSha256"])
        # For the old source and the new source, the logical program, entry and filename are identical.
        shutil.rmtree(manifest.parent)
        relocated = self.root / "relocated"
        (self.root / "export").rename(relocated)
        self.assertEqual(capture.verify(relocated), first)
        self.assertEqual((relocated / "evidence/Shader.lusl").read_bytes(), b"Shader.lusl0.25")
        shutil.copyfile(newer_manifest.parent / "Shader.pdb", relocated / "evidence/Shader.pdb")
        with self.assertRaisesRegex(ToolingError, "Debug does not match the captured generation"):
            capture.verify(relocated)
        (relocated / "evidence/Shader.pdb").unlink()
        with self.assertRaisesRegex(ToolingError, "Missing evidence file Shader.pdb"):
            capture.verify(relocated)

    def test_direct3d12_renderdoc_bundle_can_be_packed_and_verified(self):
        manifest, receipt = self.producer("windows", b"d3d12", backend="Direct3D12")
        destination = self.root / "detached"
        packed = capture.pack(manifest, destination, receipt_path=receipt)
        self.assertEqual(capture.verify(destination), packed)
        self.assertTrue((destination / "native/frame.renderdoc/frame.rdc").is_file())

    def test_wrong_receipt_and_symlink_do_not_publish(self):
        manifest, receipt = self.producer("first", b"A")
        _, wrong_receipt = self.producer("second", b"B")
        destination = self.root / "export"
        with self.assertRaisesRegex(ToolingError, "receipt belongs to a different capture"):
            capture.pack(manifest, destination, receipt_path=wrong_receipt)
        self.assertFalse(destination.exists())
        (receipt.parent / "Shader.lusl").unlink()
        (receipt.parent / "Shader.lusl").symlink_to(wrong_receipt.parent / "Shader.lusl")
        with self.assertRaisesRegex(ToolingError, "crosses a symbolic link"):
            capture.pack(manifest, destination, receipt_path=receipt)
        self.assertFalse(destination.exists())

    def test_cli_reports_unavailable_mapping_and_preserves_existing_export(self):
        manifest, _ = self.producer("metal", b"A", tool="Metal")
        destination = self.root / "export"

        def run(*arguments):
            return subprocess.run([sys.executable, "-O", "-m", "ludus_tools", "--json", "capture", *map(str, arguments)],
                                  cwd=Path(__file__).parent, text=True, capture_output=True, check=False)

        packed = run("pack", manifest, destination)
        self.assertEqual(packed.returncode, 0, packed.stdout + packed.stderr)
        verified = run("verify", destination)
        self.assertEqual(verified.returncode, 0, verified.stdout + verified.stderr)
        self.assertEqual(verified.stdout, packed.stdout)
        payload = json.loads(verified.stdout)["bundle"]
        self.assertEqual(payload["mapping"], "unavailable")
        self.assertEqual(payload["viewerArtifact"], "native/frame.gputrace")
        conflict = run("pack", manifest, destination)
        self.assertEqual(conflict.returncode, 1)
        self.assertEqual(json.loads(conflict.stdout)["error"]["code"], "GraphicsCaptureDestination")
        self.assertEqual(run("verify", destination).stdout, verified.stdout)
        extra = destination / "native/unlisted-texture"
        extra.write_bytes(b"not declared")
        unlisted = run("verify", destination)
        self.assertEqual(unlisted.returncode, 1)
        self.assertIn("Unexpected files beside the recorded native artifact", unlisted.stdout)
        extra.unlink()
        (destination / "native/frame.gputrace/store0").write_bytes(b"mismatched texture")
        tampered = run("verify", destination)
        self.assertEqual(tampered.returncode, 1)
        self.assertEqual(json.loads(tampered.stdout)["error"]["code"], "GraphicsCaptureMismatch")

    @unittest.skipUnless(sys.platform != 'win32', 'Metal trace aliases require a filesystem with symbolic links')
    def test_metal_exports_only_regular_sibling_aliases(self):
        manifest, _ = self.producer('metal', b'A', tool='Metal')
        trace = manifest.parent / 'frame.gputrace'
        alias = trace / 'texture'
        alias.symlink_to('store0')
        exported = self.root / 'export'
        original = capture.pack(manifest, exported)
        packed_alias = exported / 'native/frame.gputrace/texture'
        self.assertTrue(packed_alias.is_symlink())
        self.assertEqual(packed_alias.read_bytes(), (trace / 'store0').read_bytes())
        self.assertEqual(capture.verify(exported), original)
        alias.unlink()
        alias.symlink_to(manifest)
        with self.assertRaisesRegex(ToolingError, 'portable relative path'):
            capture.pack(manifest, self.root / 'bad-export')

    def test_cli_launch_passes_literal_arguments_and_reads_the_producer_manifest(self):
        manifest, _ = self.producer("recorded", b"A")
        destination = self.root / "new capture"
        fixture = self.root / "app with spaces.py"
        fixture.write_text("from pathlib import Path\nimport shutil, sys\n"
                           "manifest, literal, flag, destination = sys.argv[1:]\n"
                           "if flag != '--capture-next-frame' or literal != 'shader; keep literal':\n"
                           "    sys.exit(7)\n"
                           "manifest = Path(manifest)\n"
                           "shutil.copyfile(manifest, Path(destination) / manifest.name)\n"
                           "shutil.copytree(manifest.parent / 'frame.renderdoc', Path(destination) / 'frame.renderdoc')\n")
        result = subprocess.run([sys.executable, "-m", "ludus_tools", "--json", "capture", "run", str(destination),
                                 sys.executable, str(fixture), str(manifest), "shader; keep literal"],
                                cwd=Path(__file__).parent, text=True, capture_output=True, check=False)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(json.loads(result.stdout)["manifest"], str(destination / manifest.name))


if __name__ == "__main__":
    unittest.main()
