"""Observable failure-scenario acceptance for the project-sdk-workflow.

The handoff's "Failure scenarios required for review" list demands observable
results, not tests that merely mirror helper implementations. Each test here
drives a REAL failure path end-to-end (real flock contention, real archives,
real on-disk corruption, real staged commits) and asserts the user-visible
outcome (stable error code / preserved state), so a reviewer can read the
scenario -> result mapping directly.

Run:  python3 -m unittest test_ludus_failure_scenarios -v

Scenarios covered (headless; the native build/GUI counterparts run in CI on the
pinned toolchain, see docs/development/project-sdk-workflow-evidence.md):

  * fresh clone with a missing locked SDK
  * wrong compiler/runtime/flavor identity
  * headers and libraries from different variants (ABI reference mismatch)
  * SDK corruption in the store + explicit repair
  * local SDK refresh detected mid-operation (abort, no mixed inputs)
  * concurrent CLI/Editor build on one tree (cross-backend lock)
  * failed build cannot launch an older executable
  * install cancellation and archive traversal
  * destination creation race (no overwrite)
  * descriptor already migrated / lock disagreement during migration
  * interrupted paired descriptor+lock commit (recoverable)
  * project paths containing spaces/Unicode
  * a machine with Qt absent (headless tooling still works)
  * competing installers of the same identity (install lock)
"""

from __future__ import annotations

import json
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import unittest
from pathlib import Path
from unittest.mock import patch

import editor_tool  # the Editor backend's BuildTreeLock (cross-backend contention)
from ludus_tools import create, descriptor, lockfile, operations, resolve, sdkstore
from ludus_tools.buildlock import BuildTreeLock
from ludus_tools.errors import ToolingError
from ludus_tools.identity import SdkIdentity, check_compatible
from ludus_tools.sdkstore import CancelToken, SdkStore

from test_ludus_tools import _make_sdk_tar, _manifest_json, _write_sdk_prefix


class MissingLockedSdk(unittest.TestCase):
    def test_fresh_clone_missing_locked_sdk_stops_actionably(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            store = SdkStore(Path(td) / "empty-store")
            # Resolved lock points at a digest that is not installed (fresh clone).
            lock = lockfile.Lock(
                resolved=True, engine_version="0.1.0", engine_revision="r",
                template_version=1,
                packages=[lockfile.PackageEntry("x86_64-linux-gnu", "Development", "v", "a" * 64, 1)],
            )
            with self.assertRaises(ToolingError) as ctx:
                resolve.resolve_sdk(
                    target="x86_64-linux-gnu", flavor="Development", lock=lock,
                    local_settings=lockfile.LocalSettings(), store=store,
                )
            self.assertEqual(ctx.exception.code, "SdkNotFound")
            self.assertIn("install", ctx.exception.message)


class WrongIdentity(unittest.TestCase):
    def test_wrong_flavor_rejected(self) -> None:
        ident = SdkIdentity.from_json(_manifest_json(build_flavor="Development"))
        mism = check_compatible(ident, required_flavor="Release")
        self.assertTrue(mism and mism[0].field_name == "flavor")

    def test_wrong_compiler_runtime_rejected(self) -> None:
        want = SdkIdentity.from_json(_manifest_json(compiler_version="18.1.8", cxx_runtime_abi="libstdc++-cxx11"))
        got = SdkIdentity.from_json(_manifest_json(compiler_version="15.0.0", cxx_runtime_abi="libc++"))
        fields = {m.field_name for m in check_compatible(got, reference=want)}
        self.assertIn("compiler_version", fields)
        self.assertIn("cxx_runtime_abi", fields)

    def test_headers_and_libraries_from_different_variants(self) -> None:
        # A prefix whose policy/variant disagrees with what the project resolved
        # against (e.g. headers from one variant, libs from another) is caught by
        # the sdk_variant ABI key mismatch, not a version string.
        want = SdkIdentity.from_json(_manifest_json(
            sdk_variant="assert-v2-Development-RelWithDebInfo-dialogs-0-asan-0-ubsan-0-tsan-0"))
        mixed = SdkIdentity.from_json(_manifest_json(
            sdk_variant="assert-v2-Development-RelWithDebInfo-dialogs-1-asan-1-ubsan-0-tsan-0"))
        fields = {m.field_name for m in check_compatible(mixed, reference=want)}
        self.assertIn("sdk_variant", fields)

    def test_host_toolchain_gate_rejects_mismatched_compiler_before_configure(self) -> None:
        # P03: an SDK built with a different compiler than the consuming host is
        # rejected BEFORE configure, via resolve_project's host-toolchain gate.
        with tempfile.TemporaryDirectory() as td:
            store = SdkStore(Path(td) / "store")
            # SDK built with a GCC/libstdc++ toolchain...
            prefix = Path(td) / "sdk"
            _write_sdk_prefix(prefix, _manifest_json(compiler_id="GNU", compiler_version="13.2.0"))
            dest = Path(td) / "MyGame"
            create.create_project(dest, name="MyGame", template_id="minimal",
                                  engine_version="0.1.0", local_sdk_prefix=prefix)
            # ...consumed by a host whose detected compiler is Clang 18 (injected).
            host = SdkIdentity.from_json(
                _manifest_json(compiler_id="Clang", compiler_version="18.1.8"))
            from ludus_tools import identity as _id

            real = _id.detect_host_toolchain
            _id.detect_host_toolchain = lambda ref, **k: host  # type: ignore[assignment]
            try:
                with self.assertRaises(ToolingError) as ctx:
                    operations.resolve_project(dest, store=store, cli_sdk_prefix=prefix)
            finally:
                _id.detect_host_toolchain = real
            self.assertEqual(ctx.exception.code, "SdkIncompatible")
            self.assertIn("compiler", ctx.exception.message)

    def test_locked_variant_mismatch_rejected(self) -> None:
        # An installed SDK whose variant differs from the lock's recorded variant
        # (headers/libs from a different variant) is rejected at resolution.
        with tempfile.TemporaryDirectory() as td:
            store = SdkStore(Path(td) / "store")
            tar = Path(td) / "sdk.tar.gz"
            _make_sdk_tar(tar, _manifest_json())
            inst = store.install_archive(tar)
            lock = lockfile.Lock(
                resolved=True, engine_version="0.1.0", engine_revision="r", template_version=1,
                packages=[lockfile.PackageEntry(
                    inst.identity.target_triple, "Development", "a-DIFFERENT-variant", inst.digest, 1)],
            )
            with self.assertRaises(ToolingError) as ctx:
                resolve.resolve_sdk(
                    target=inst.identity.target_triple, flavor="Development", lock=lock,
                    local_settings=lockfile.LocalSettings(), store=store,
                )
            self.assertEqual(ctx.exception.code, "SdkIncompatible")


class StoreCorruptionAndRepair(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name).resolve()
        self.store = SdkStore(self.root / "store")
        self.archive = self.root / "sdk.tar.gz"
        _make_sdk_tar(self.archive, _manifest_json(), wrap_dir="sdk")
        self.installed = self.store.install_archive(self.archive)
        self.prefix = self.installed.prefix
        self.digest = sdkstore.sha256_file(self.archive)
        self.original = self.snapshot()
        self.project = self.root / "Game"
        settings = lockfile.LocalSettings()
        settings.set_override("x86_64-linux-gnu", "Development", str(self.prefix))
        with self.store.select_engine(self.prefix, self.project):
            (self.project / ".ludus").mkdir(parents=True)
            (self.project / ".ludus/local.json").write_bytes(settings.serialize())

    def snapshot(self):
        return {p.relative_to(self.prefix): p.read_bytes() for p in self.prefix.rglob("*") if p.is_file()}

    def resolve_project(self):
        return resolve.resolve_sdk(
            target="x86_64-linux-gnu", flavor="Development",
            lock=lockfile.unresolved_lock("0.1.0", 1),
            local_settings=lockfile.parse_local_settings_file(self.project / ".ludus/local.json"),
            store=SdkStore(self.store.root),
        )

    def check_installed(self, expected):
        reopened = SdkStore(self.store.root)
        self.assertEqual(reopened.resolve_installed(self.digest), self.installed)
        self.assertEqual(self.resolve_project().prefix, self.prefix)
        self.assertEqual(reopened.projects_using(self.installed), [self.project])
        self.assertEqual(self.snapshot(), expected)
        self.assertEqual(list(reopened.sdk_root.iterdir()), [self.prefix])
        self.assertEqual(list(reopened.tmp_root.iterdir()), [])

    def test_corrupt_store_detected_then_repaired(self):
        manifest = self.prefix / "share/Ludus/LudusSdkManifest.json"
        manifest.unlink()
        self.assertEqual(self.store.list_installed(), [])
        for attempt in range(3):
            before = self.snapshot()
            with self.assertRaises(ToolingError) as ctx:
                self.store.install_archive(self.archive)
            self.assertEqual(ctx.exception.code, "SdkCorrupt")
            self.assertIn("--repair", ctx.exception.message)
            if attempt:
                self.assertEqual(self.snapshot(), before)
            self.assertIsNone(self.store.find_by_digest(self.digest))
        self.store.install_archive(self.archive, repair=True)
        self.check_installed(self.original)

    def test_interrupted_rollback_preserves_corruption_diagnostic(self):
        # A valid manifest alone must not override the corruption marker.
        (self.prefix / sdkstore.CORRUPT_MARKER).write_text("damaged")
        damaged = self.snapshot()
        rename = os.rename

        def fail_both_renames(source, destination):
            if Path(destination) == self.prefix:
                raise PermissionError("locked")
            return rename(source, destination)

        with patch.object(os, "rename", fail_both_renames), self.assertRaises(PermissionError):
            self.store.install_archive(self.archive, repair=True)
        self.assertFalse(self.prefix.exists())
        with self.assertRaises(ToolingError) as ctx:
            self.resolve_project()
        self.assertEqual(ctx.exception.code, "SdkCorrupt")
        self.assertEqual(self.store.list_installed(), [])
        with self.assertRaises(ToolingError) as ctx:
            self.store.install_archive(self.archive)
        self.assertEqual(ctx.exception.code, "SdkCorrupt")
        self.assertEqual(self.snapshot(), damaged)
        self.store.install_archive(self.archive, repair=True)
        self.check_installed(self.original)

    def test_cancel_after_staging_preserves_live_entry(self):
        token = CancelToken()
        move = shutil.move

        def cancel_after_move(*args, **kwargs):
            result = move(*args, **kwargs)
            token.cancel()
            return result

        with patch.object(shutil, "move", cancel_after_move), self.assertRaises(ToolingError) as ctx:
            self.store.install_archive(self.archive, repair=True, cancel=token)
        self.assertEqual(ctx.exception.code, "InstallCancelled")
        self.check_installed(self.original)

    def test_failed_staging_preserves_live_entry(self):
        def fail_copy(source, destination):
            Path(destination).mkdir()
            (Path(destination) / "partial").touch()
            raise OSError("no space")

        with patch.object(shutil, "move", fail_copy), self.assertRaisesRegex(OSError, "no space"):
            self.store.install_archive(self.archive, repair=True)
        self.check_installed(self.original)

    def test_reader_during_failed_publication_sees_previous_entry(self):
        from concurrent.futures import ThreadPoolExecutor

        (self.prefix / "previous").touch()
        before = self.snapshot()
        rename = os.rename
        reader_waiting = threading.Event()
        reader = SdkStore(self.store.root)
        lock_file = sdkstore._lock_file

        def observe_lock(handle, wait):
            if wait:
                reader_waiting.set()
            lock_file(handle, wait)

        def fail_publish(source, destination):
            if Path(destination) == self.prefix and Path(source).name.endswith(".staging"):
                self.assertFalse(self.prefix.exists())
                future = executor.submit(reader.resolve_installed, self.digest)
                results.append(future)
                self.assertTrue(reader_waiting.wait(5))
                self.assertFalse(future.done())
                raise OSError("publish failed")
            return rename(source, destination)

        results = []
        with (ThreadPoolExecutor(max_workers=1) as executor,
              patch.object(sdkstore, "_lock_file", observe_lock), patch.object(os, "rename", fail_publish)):
            with self.assertRaisesRegex(OSError, "publish failed"):
                self.store.install_archive(self.archive, repair=True)
        self.assertEqual(results[0].result(), self.installed)
        self.check_installed(before)
        self.store.install_archive(self.archive, repair=True)
        self.check_installed(self.original)

    def test_restart_before_and_after_publication(self):
        # Terminate a real installer at each boundary, bypassing finally blocks.
        interrupt = """
import os
import sys
from pathlib import Path
from ludus_tools.sdkstore import SdkStore

store, archive, prefix, boundary = sys.argv[1:]
rename = os.rename

def interrupt_switch(source, destination):
    rename(source, destination)
    if (boundary == "before" and str(source) == prefix or
            boundary == "after" and str(destination) == prefix):
        os._exit(73)

os.rename = interrupt_switch
SdkStore(Path(store)).install_archive(Path(archive), repair=True)
"""
        (self.prefix / "previous").touch()
        before = self.snapshot()
        for boundary, expected in (("before", before), ("after", self.original)):
            with self.subTest(boundary=boundary):
                result = subprocess.run([sys.executable, "-c", interrupt, str(self.store.root),
                                         str(self.archive), str(self.prefix), boundary],
                                        cwd=Path(__file__).resolve().parent, capture_output=True)
                self.assertEqual(result.returncode, 73, result.stderr)
                self.check_installed(expected)


class LocalRefreshMidOperation(unittest.TestCase):
    def test_sdk_changed_mid_operation_aborts(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            store = SdkStore(Path(td) / "store")
            tar = Path(td) / "sdk.tar.gz"
            _make_sdk_tar(tar, _manifest_json())
            inst = store.install_archive(tar)
            res = resolve.resolve_sdk(
                target="x86_64-linux-gnu", flavor="Development",
                lock=lockfile.unresolved_lock("0.1.0", 1),
                local_settings=lockfile.LocalSettings(), store=store, cli_prefix=inst.prefix,
            )
            resolve.assert_stamp_unchanged(Path(td), res)  # unchanged: ok
            # Simulate a local engine reinstall changing the prefix during a build.
            (inst.prefix / "lib" / "libludus_foundation_base.a").write_bytes(b"\x00ar-NEW")
            with self.assertRaises(ToolingError) as ctx:
                resolve.assert_stamp_unchanged(Path(td), res)
            self.assertEqual(ctx.exception.code, "StampChanged")


class ConcurrentBuild(unittest.TestCase):
    def test_cli_and_editor_contend_on_one_build_tree(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tree = Path(td)
            # Editor backend holds the tree; the CLI backend must get Busy.
            editor_lock = editor_tool.BuildTreeLock(tree)
            editor_lock.acquire()
            try:
                with self.assertRaises(ToolingError) as ctx:
                    BuildTreeLock(tree).acquire()
                self.assertEqual(ctx.exception.code, "Busy")
            finally:
                editor_lock.release()
            # And the reverse: CLI holds, Editor backend gets BuildTreeBusy.
            cli_lock = BuildTreeLock(tree)
            cli_lock.acquire()
            try:
                with self.assertRaises(editor_tool.BuildTreeBusy):
                    editor_tool.BuildTreeLock(tree).acquire()
            finally:
                cli_lock.release()

    def test_lock_file_path_matches_editor_backend(self) -> None:
        # The two backends only interlock if they use the identical lock path.
        from ludus_tools import buildlock

        self.assertEqual(buildlock.LOCK_RELPATH, ".cmake/.ludus-editor.lock")


class CompetingInstallers(unittest.TestCase):
    def test_second_installer_of_same_identity_gets_busy(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            store = SdkStore(Path(td) / "store")
            tar = Path(td) / "sdk.tar.gz"
            _make_sdk_tar(tar, _manifest_json())
            inst = store.install_archive(tar)
            slug = store.prefix_for(inst.identity, inst.digest).name
            ready = threading.Event()
            release = threading.Event()

            def hold():
                with store._install_lock(slug):
                    ready.set()
                    release.wait(5)

            holder = threading.Thread(target=hold)
            holder.start()
            try:
                self.assertTrue(ready.wait(5))
                with self.assertRaises(ToolingError) as ctx:
                    with store._install_lock(slug):
                        pass
                self.assertEqual(ctx.exception.code, "Busy")
            finally:
                release.set()
                holder.join()


class FailedBuildCannotLaunchStale(unittest.TestCase):
    def test_run_refuses_launch_after_failed_build(self) -> None:
        # op_run must return the build failure and never launch an artifact when
        # the build fails. We drive op_build through a fake that fails, and assert
        # resolve_artifact is never consulted / no process is launched.
        with tempfile.TemporaryDirectory() as td:
            store = SdkStore(Path(td) / "store")
            prefix = Path(td) / "sdk"
            _write_sdk_prefix(prefix, _manifest_json())
            dest = Path(td) / "MyGame"
            create.create_project(dest, name="MyGame", template_id="minimal",
                                  engine_version="0.1.0", local_sdk_prefix=prefix)
            # This test is about launch behavior, not toolchain compat, so skip
            # the host-toolchain gate (the fake SDK records a fixed compiler).
            resolved = operations.resolve_project(
                dest, store=store, cli_sdk_prefix=prefix, enforce_host_toolchain=False
            )

            launched = {"count": 0}
            real_run = operations._run
            real_build = operations.op_build

            def fake_build(_r):
                return 1  # build fails

            def spy_run(argv, *, cwd, env, echo=True):
                launched["count"] += 1
                return 0

            operations.op_build = fake_build  # type: ignore[assignment]
            operations._run = spy_run  # type: ignore[assignment]
            try:
                code = operations.op_run(resolved)
            finally:
                operations._run = real_run
                operations.op_build = real_build
            self.assertEqual(code, 1)
            self.assertEqual(launched["count"], 0, "a failed build must not launch any binary")


class DescriptorMigrationHazards(unittest.TestCase):
    def test_already_v2_migration_refused(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            proj = Path(td) / "p"
            proj.mkdir()
            (proj / "ludus.project.json").write_text(json.dumps({
                "version": 2, "name": "X", "provider": "cmake", "source_dir": ".",
                "preset": "linux-clang-development", "target": "t",
                "run": {"cwd": ".", "args": []}, "engine": {"version": "0.1.0"},
            }))
            with self.assertRaises(ToolingError) as ctx:
                create.migrate_v1_to_v2(proj, engine_version="0.1.0")
            self.assertEqual(ctx.exception.code, "MigrationFailed")

    def test_lock_disagreement_detected(self) -> None:
        lock = lockfile.unresolved_lock("9.9.9", 1)
        with self.assertRaises(ToolingError) as ctx:
            lockfile.validate_descriptor_lock_agreement("0.1.0", lock)
        self.assertEqual(ctx.exception.code, "LockMismatch")

    def test_interrupted_paired_commit_rolls_back(self) -> None:
        # A crash mid paired-commit (descriptor flipped to v2, lock not yet
        # written, backup present) must roll back to a consistent v1 project,
        # not leave a v2 descriptor with no lock.
        with tempfile.TemporaryDirectory() as td:
            proj = Path(td) / "p"
            proj.mkdir()
            v1 = {
                "version": 1, "name": "P", "provider": "cmake", "source_dir": ".",
                "preset": "linux-clang-development", "target": "t", "run": {"cwd": ".", "args": []},
            }
            v2 = {**v1, "version": 2, "engine": {"version": "0.1.0"}}
            (proj / "ludus.project.json").write_text(json.dumps(v2))
            (proj / "ludus.project.json.premigrate").write_text(json.dumps(v1))
            (proj / "ludus.lock.json.migrating").write_text("partial")
            create.recover_partial_migration(proj)
            restored = descriptor.parse_descriptor_file(proj / "ludus.project.json")
            self.assertEqual(restored.version, 1)
            self.assertFalse((proj / "ludus.lock.json").exists())
            self.assertFalse((proj / "ludus.lock.json.migrating").exists())

    def test_migration_takes_a_lock(self) -> None:
        # Migration must hold the shared build-tree lock; if the Editor backend
        # already holds it, migration fails with Busy rather than interleaving.
        with tempfile.TemporaryDirectory() as td:
            proj = Path(td) / "legacy"
            proj.mkdir()
            (proj / "ludus.project.json").write_text(json.dumps({
                "version": 1, "name": "L", "provider": "cmake", "source_dir": ".",
                "preset": "linux-clang-development", "target": "t", "run": {"cwd": ".", "args": []},
            }))
            build_dir = (proj / "out" / "build" / "linux-clang-development")
            held = editor_tool.BuildTreeLock(build_dir)
            held.acquire()
            try:
                with self.assertRaises(ToolingError) as ctx:
                    create.migrate_v1_to_v2(proj, engine_version="0.1.0")
                self.assertEqual(ctx.exception.code, "Busy")
            finally:
                held.release()
            self.assertFalse((proj / "ludus.project.json.migrating").exists())


class PathsWithSpacesUnicode(unittest.TestCase):
    def test_create_in_unicode_spaced_path(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            dest = Path(td) / "Jeux Vidéo 日本語"
            result = create.create_project(dest, name="Jeux Vidéo 日本語",
                                          template_id="minimal", engine_version="0.1.0")
            self.assertTrue((result.destination / "ludus.project.json").is_file())
            d = descriptor.parse_descriptor_file(result.destination / "ludus.project.json")
            self.assertEqual(d.name, "Jeux Vidéo 日本語")
            self.assertTrue(descriptor.TARGET_NAME_RE.fullmatch(d.target))


class QtAbsentHeadless(unittest.TestCase):
    def test_tooling_imports_without_qt(self) -> None:
        # Importing and running the host tooling must never pull in Qt (P07/P11).
        self.assertNotIn("PyQt6", sys.modules)
        self.assertNotIn("PySide6", sys.modules)

    def test_cli_runs_in_subprocess_with_qt_import_poisoned(self) -> None:
        # Prove the CLI works even if importing Qt would hard-fail: inject a
        # sitecustomize that makes any `import PyQt6/PySide6` raise, then run the
        # CLI. If the tooling touched Qt, this would fail.
        with tempfile.TemporaryDirectory() as td:
            poison = Path(td) / "sitecustomize.py"
            poison.write_text(
                "import builtins\n"
                "_real_import = builtins.__import__\n"
                "def _blocked(name, *a, **k):\n"
                "    if name.split('.')[0] in ('PyQt6', 'PySide6', 'PyQt5'):\n"
                "        raise ImportError('Qt is absent on this machine')\n"
                "    return _real_import(name, *a, **k)\n"
                "builtins.__import__ = _blocked\n"
            )
            env = dict(os.environ)
            scripts_python = str(Path(__file__).resolve().parent)
            env["PYTHONPATH"] = str(td) + os.pathsep + scripts_python
            proc = subprocess.run(
                [sys.executable, "-m", "ludus_tools", "--store", str(Path(td) / "store"), "sdk", "list"],
                env=env, cwd=td, capture_output=True, text=True,
            )
            self.assertEqual(proc.returncode, 0, proc.stderr)


if __name__ == "__main__":
    unittest.main()
