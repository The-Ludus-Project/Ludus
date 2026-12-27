"""Shared immutable SDK store: install, validate, resolve (P05/P06).

The store lives under an XDG user data directory (default
``~/.local/share/ludus``), overridable by ``--store`` / ``LUDUS_SDK_STORE`` for
CI and portable use. Each final SDK directory is addressed by its validated
identity + payload digest and is immutable; several projects reference the same
files.

Installation is deliberately strict and bounded:

* An SDK-specific cooperative lock serializes installers of the same identity.
* The archive is validated BEFORE extraction: compressed/expanded size and entry
  count bounds, rejection of path traversal, absolute names, escaping symlinks,
  and unsupported entry types.
* The payload digest and manifest identity are verified.
* Extraction goes to a sibling staging directory on the same filesystem and is
  then published by rename. During repair, store readers share the install
  lock while the previous directory is set aside and the candidate takes
  its place. Each rename is atomic; the pair is not.
* An existing verified-identical install is reused; a corrupt destination fails
  with an explicit repair operation rather than being silently overwritten.

Normal open/build/run never installs an SDK. Store access can finish rollback
or cleanup after an interrupted archive transaction (P05/P09).

An engine install that the tooling prepared from a checkout is published the
same way (``publish_prefix``): the installed tree is digested, copied to a
staging directory, re-digested and renamed into place. Projects then record the
store entry, not ``<checkout>/out/install``, so deleting or cleaning the
checkout, or rebuilding its install, never changes or removes their engine.
Projects that select an entry are recorded under ``references/`` and ``remove``
refuses to delete an entry a project still selects. ``prune`` removes the
entries no project selects, keeping release SDKs that a committed lock may
select by digest. Selecting an entry (``select_engine``) and removing it hold the
same per-entry lock, so a project never ends up selecting a deleted engine.

A project operation resolves its store once (``--store``, then
``LUDUS_SDK_STORE``, then the user data directory) and passes that store to every
step. A step that opened the default store instead would record the project in
the wrong place, and prune would treat the engine as unused.
"""

from __future__ import annotations

import hashlib
import json
import os
import stat
import shutil
import tarfile
import tempfile
from contextlib import ExitStack, contextmanager
from dataclasses import dataclass, field
from pathlib import Path
from typing import Iterator, Optional

from .errors import (
    ARCHIVE_INVALID,
    BUSY,
    DIGEST_MISMATCH,
    INSTALL_CANCELLED,
    SDK_CORRUPT,
    SDK_IN_USE,
    SDK_NOT_FOUND,
    ToolingError,
)
from .identity import SdkIdentity, load_prefix_manifest

# Conservative archive bounds. These guard against zip/tar bombs and runaway
# installs; they are generous for a real SDK but finite.
MAX_COMPRESSED_BYTES = 2 * 1024 * 1024 * 1024  # 2 GiB on-disk archive
MAX_EXPANDED_BYTES = 8 * 1024 * 1024 * 1024  # 8 GiB expanded
MAX_ENTRY_COUNT = 500_000
MAX_SINGLE_ENTRY_BYTES = 4 * 1024 * 1024 * 1024

DIGEST_PREFIX_LENGTH = 16
STAGING_SUFFIX = ".staging"
PREVIOUS_SUFFIX = ".previous"
CORRUPT_MARKER = ".ludus-corrupt"
DIGEST_FILE = ".ludus-digest"
# Where a published install came from (informational, plus the "kind" that says
# whether the tooling may replace the selection of a project that uses it).
ORIGIN_FILE = ".ludus-origin.json"
ORIGIN_SCHEMA_VERSION = 1
# The tooling prepared this engine from its checkout for a project that named no
# engine; automatic repair may select a newer entry for such projects.
ORIGIN_TOOLING = "tooling-checkout"
# A user's own selection copied into the store (``ludus project engine --to-store``).
ORIGIN_SELECTED = "selected-install"
# Store bookkeeping files that are not part of the published SDK contents.
STORE_METADATA_FILES = (DIGEST_FILE, ORIGIN_FILE, CORRUPT_MARKER)
REFERENCE_SCHEMA_VERSION = 1


def default_store_root() -> Path:
    env = os.environ.get("LUDUS_SDK_STORE")
    if env:
        return Path(env)
    xdg = os.environ.get("XDG_DATA_HOME")
    import platform
    if not xdg and platform.system() == "Darwin":
        return Path.home() / "Library/Application Support/Ludus"
    base = Path(xdg) if xdg else Path.home() / ".local" / "share"
    return base / "ludus"


@dataclass
class InstalledSdk:
    identity: SdkIdentity
    prefix: Path
    digest: str


def sha256_file(path: Path, *, chunk: int = 1024 * 1024) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        while True:
            block = fh.read(chunk)
            if not block:
                break
            h.update(block)
    return h.hexdigest()


class CancelToken:
    """Cooperative cancellation. Install checks it at coarse boundaries."""

    def __init__(self) -> None:
        self._cancelled = False

    def cancel(self) -> None:
        self._cancelled = True

    @property
    def cancelled(self) -> bool:
        return self._cancelled

    def check(self) -> None:
        if self._cancelled:
            raise ToolingError(INSTALL_CANCELLED, "installation cancelled")


class SdkStore:
    def __init__(self, root: Optional[Path] = None) -> None:
        self.root = Path(root) if root is not None else default_store_root()
        self.sdk_root = self.root / "sdks"
        self.tmp_root = self.root / "tmp"  # writable downloads/staging, separate from immutable SDKs
        self.lock_root = self.root / "locks"

    # --- Layout -------------------------------------------------------------
    @staticmethod
    def _slug(identity: SdkIdentity, digest: str) -> str:
        # Address by variant + short digest. Immutable and content-addressed so
        # two identical installs collapse to one directory.
        return f"{identity.flavor}-{identity.sdk_variant}-{digest[:DIGEST_PREFIX_LENGTH]}".replace("/", "_")

    def prefix_for(self, identity: SdkIdentity, digest: str) -> Path:
        return self.sdk_root / self._slug(identity, digest)

    # --- Listing ------------------------------------------------------------
    def list_installed(self) -> list[InstalledSdk]:
        return list(self._installed_entries())

    def _installed_entries(self, digest: Optional[str] = None) -> Iterator[InstalledSdk]:
        if not self.sdk_root.is_dir():
            return
        # Even between renames the transaction names identify the canonical
        # entry. Never hand a project a path to the backup or candidate.
        names = {path.name.removesuffix(STAGING_SUFFIX).removesuffix(PREVIOUS_SUFFIX)
                 for path in self.sdk_root.iterdir()}
        for name in sorted(names):
            if not _is_entry_name(name):
                continue
            if digest is not None and not name.endswith("-" + digest[:DIGEST_PREFIX_LENGTH]):
                continue  # No need to wait for a repair of an unrelated SDK.
            entry = self.sdk_root / name
            with self._read_entry(entry):
                installed = _read_installed(entry)
            if installed is not None and (digest is None or installed.digest == digest):
                yield installed

    def find_by_digest(self, digest: str) -> Optional[InstalledSdk]:
        return next(self._installed_entries(digest), None)

    # --- Cooperative lock ---------------------------------------------------
    @contextmanager
    def _read_entry(self, entry: Path) -> Iterator[None]:
        # Copied read-only stores can lack the original install locks.
        has_lock = (self.lock_root / f"{entry.name}.lock").exists()
        if not has_lock and not any(entry.with_name(entry.name + suffix).exists()
                                    for suffix in (PREVIOUS_SUFFIX, STAGING_SUFFIX)):
            yield
            return
        with self._install_lock(entry.name, wait=True, reading=has_lock):
            _recover_archive(entry)
            yield

    @contextmanager
    def read_prefix(self, prefix: Path) -> Iterator[None]:
        """Hold a selected store entry stable through validation and stamp calculation."""
        name = self._entry_name(prefix)
        if name is None:
            yield
            return
        if name.endswith((STAGING_SUFFIX, PREVIOUS_SUFFIX)):
            raise ToolingError(SDK_NOT_FOUND, "select the published SDK, not a repair directory")
        if not _is_entry_name(name):
            yield
            return
        entry = self.sdk_root / name
        with self._read_entry(entry):
            if os.path.lexists(entry / CORRUPT_MARKER):
                raise _corrupt_entry(entry)
            yield

    @contextmanager
    def _install_lock(self, slug: str, *, wait: bool = False, reading: bool = False) -> Iterator[None]:
        lock_path = self.lock_root / f"{slug}.lock"
        if not reading:
            self.lock_root.mkdir(parents=True, exist_ok=True)
        fh = open(lock_path, "rb" if reading else "a+b")
        try:
            try:
                fh.seek(0)  # Windows locks one byte at the current position.
                _lock_file(fh, wait)
            except OSError as exc:
                raise ToolingError(
                    BUSY, f"another operation is installing, selecting or removing {slug}; retry when it finishes"
                ) from exc
            try:
                yield
            finally:
                _unlock_file(fh)
        finally:
            fh.close()

    # --- Archive validation -------------------------------------------------
    def validate_archive(self, archive: Path) -> None:
        """Validate archive bounds/containment WITHOUT extracting (P05)."""
        if not archive.is_file():
            raise ToolingError(ARCHIVE_INVALID, f"archive not found: {archive}")
        compressed = archive.stat().st_size
        if compressed > MAX_COMPRESSED_BYTES:
            raise ToolingError(ARCHIVE_INVALID, "archive exceeds compressed-size bound")
        if not tarfile.is_tarfile(archive):
            raise ToolingError(ARCHIVE_INVALID, "archive is not a supported tar archive")
        total = 0
        count = 0
        with tarfile.open(archive, "r:*") as tf:
            for member in tf:
                count += 1
                if count > MAX_ENTRY_COUNT:
                    raise ToolingError(ARCHIVE_INVALID, "archive has too many entries")
                _check_member(member)
                if member.isreg():
                    if member.size > MAX_SINGLE_ENTRY_BYTES:
                        raise ToolingError(ARCHIVE_INVALID, "archive entry exceeds single-entry bound")
                    total += member.size
                    if total > MAX_EXPANDED_BYTES:
                        raise ToolingError(ARCHIVE_INVALID, "archive exceeds expanded-size bound")

    # --- Install ------------------------------------------------------------
    def install_archive(
        self,
        archive: Path,
        *,
        expected_digest: Optional[str] = None,
        cancel: Optional[CancelToken] = None,
        repair: bool = False,
    ) -> InstalledSdk:
        """Install a validated archive, requiring explicit consent to replace an entry."""
        cancel = cancel or CancelToken()
        archive = Path(archive)
        self.validate_archive(archive)
        cancel.check()

        digest = sha256_file(archive)
        if expected_digest is not None and digest.lower() != expected_digest.lower():
            raise ToolingError(
                DIGEST_MISMATCH,
                f"archive digest {digest} does not match expected {expected_digest}",
            )
        cancel.check()

        if not repair:
            existing = self.find_by_digest(digest)
            if existing is not None:
                return existing

        self.sdk_root.mkdir(parents=True, exist_ok=True)
        self.tmp_root.mkdir(parents=True, exist_ok=True)

        # Extract in private until the validated manifest identifies the entry.
        staging = Path(tempfile.mkdtemp(prefix="sdk-stage-", dir=str(self.tmp_root)))
        try:
            with tarfile.open(archive, "r:*") as tf:
                for member in tf:
                    _check_member(member)
                cancel.check()
                _safe_extractall(tf, staging, cancel)

            # Locate the prefix root inside the staging dir (archive may wrap a
            # single top-level directory).
            prefix_src = _locate_prefix(staging)
            identity = load_prefix_manifest(prefix_src)
            if any(os.path.lexists(prefix_src / name) for name in STORE_METADATA_FILES):
                raise ToolingError(ARCHIVE_INVALID, "SDK archive contains reserved store metadata")
            (prefix_src / DIGEST_FILE).write_text(digest + "\n")
            dest = self.prefix_for(identity, digest)
            with self._install_lock(dest.name):
                _recover_archive(dest)
                if dest.exists() and not repair:
                    # Another installer may have published while we extracted.
                    existing = _read_installed(dest)
                    if existing is not None and existing.digest == digest and existing.identity == identity:
                        return existing
                    marker = dest / CORRUPT_MARKER
                    if not os.path.lexists(marker):
                        marker.write_text("corrupt\n")
                    raise _corrupt_entry(dest)
                _publish_archive(prefix_src, staging, dest, cancel)
            return InstalledSdk(identity=identity, prefix=dest, digest=digest)
        finally:
            _remove_tree(staging)

    def publish_prefix(
        self,
        prefix: Path,
        *,
        origin: Optional[dict] = None,
        cancel: Optional[CancelToken] = None,
    ) -> InstalledSdk:
        """Publish an installed SDK directory (``cmake --install`` output) into the store.

        The entry is addressed by a digest of the installed tree, so publishing
        identical contents again reuses the existing entry and different
        contents (a newer revision, another ABI variant) become a new entry; an
        entry is never modified. The copy is staged under ``tmp/`` and renamed
        into place only after its digest matches the source, so a concurrent
        rebuild of the source fails the publish instead of producing a mixed SDK.
        ``origin`` is recorded in the new entry's ``.ludus-origin.json``.
        """
        cancel = cancel or CancelToken()
        source = Path(prefix).resolve()
        identity = load_prefix_manifest(source)
        digest = tree_digest(source)
        cancel.check()
        existing = self.find_by_digest(digest)
        if existing is not None:
            return existing
        self.sdk_root.mkdir(parents=True, exist_ok=True)
        self.tmp_root.mkdir(parents=True, exist_ok=True)
        staging = Path(tempfile.mkdtemp(prefix="sdk-publish-", dir=str(self.tmp_root)))
        copy = staging / "sdk"
        try:
            shutil.copytree(source, copy, symlinks=True,
                            ignore=lambda directory, names: _ignored_metadata(source, directory, names))
            cancel.check()
            if tree_digest(copy) != digest:
                raise ToolingError(
                    SDK_CORRUPT,
                    f"the engine install at {source} changed while it was being published; "
                    "wait for the engine build or install to finish and retry",
                )
            if load_prefix_manifest(copy).abi_key() != identity.abi_key():
                raise ToolingError(SDK_CORRUPT, f"the engine install at {source} changed identity while publishing")
            (copy / DIGEST_FILE).write_text(digest + "\n")
            record = {"schema_version": ORIGIN_SCHEMA_VERSION, "kind": ORIGIN_SELECTED, "install": str(source)}
            record.update(origin or {})
            (copy / ORIGIN_FILE).write_text(json.dumps(record, indent=2, sort_keys=True) + "\n")
            dest = self.prefix_for(identity, digest)
            with self._install_lock(dest.name, wait=True):
                if dest.exists():
                    try:
                        if (dest / CORRUPT_MARKER).exists():
                            raise ToolingError(SDK_CORRUPT, "marked corrupt")
                        load_prefix_manifest(dest)
                    except ToolingError:
                        raise ToolingError(
                            SDK_CORRUPT,
                            f"published SDK at {dest} is corrupt; remove it with "
                            f"'ludus sdk remove --digest {digest}' and retry",
                        )
                    return InstalledSdk(identity=identity, prefix=dest, digest=digest)
                cancel.check()
                os.rename(copy, dest)
            return InstalledSdk(identity=identity, prefix=dest, digest=digest)
        finally:
            _remove_tree(staging)

    def entry_for_prefix(self, prefix: Path) -> Optional[InstalledSdk]:
        """Return the published entry ``prefix`` names, or None outside this store."""
        try:
            resolved = Path(prefix).resolve()
            if resolved.parent != self.sdk_root.resolve():
                return None
        except OSError:
            return None
        return next((sdk for sdk in self.list_installed() if sdk.prefix.resolve() == resolved), None)

    # --- Project references -------------------------------------------------
    def _entry_name(self, prefix: Path) -> Optional[str]:
        """Name of the entry folder ``prefix`` denotes in this store, present or not, or None outside it."""
        try:
            resolved = Path(prefix).resolve()
            return resolved.name if resolved.parent == self.sdk_root.resolve() else None
        except OSError:
            return None

    def _reference_path(self, entry: str, project_dir: Path) -> Path:
        key = hashlib.sha256(str(Path(project_dir).resolve()).encode("utf-8")).hexdigest()[:16]
        return self.root / "references" / entry / f"{key}.json"

    def _is_recorded(self, entry: str, project_dir: Path) -> bool:
        try:
            record = json.loads(self._reference_path(entry, project_dir).read_text())
            return Path(record["project"]) == Path(project_dir).resolve()
        except (OSError, ValueError, KeyError, TypeError):
            return False

    @contextmanager
    def select_engine(self, prefix: Path, project_dir: Path) -> Iterator[None]:
        """Record that ``project_dir`` selects the entry at ``prefix`` while the body saves that selection.

        The body must make ``project_dir`` select ``prefix`` (write its
        ``.ludus/local.json``, or publish the staged project that contains it). The
        entry's lock is held around both writes and ``remove`` takes the same lock,
        so either the entry is kept for the project or, when it was removed first,
        this raises ``SdkNotFound`` before the body runs. A prefix outside this
        store needs no record; the body simply runs.

        A store this user cannot write (a shared read-only store, a full disk)
        does not fail the selection. ``unrecorded_warning`` then reports it.
        """
        entry = self._entry_name(prefix)
        if entry is None:
            yield
            return
        with ExitStack() as held:
            try:
                held.enter_context(self._install_lock(entry, wait=True))
            except OSError:
                pass  # This user cannot lock the store, so cannot remove its entries either.
            if not (self.sdk_root / entry).is_dir():
                raise ToolingError(
                    SDK_NOT_FOUND,
                    f"the engine {Path(prefix)} was removed from the SDK store before {project_dir} selected it; "
                    "retry to prepare it again, or select another engine",
                )
            was_recorded = self._is_recorded(entry, project_dir)
            if not was_recorded:
                record = self._reference_path(entry, project_dir)
                try:
                    record.parent.mkdir(parents=True, exist_ok=True)
                    record.write_text(json.dumps(
                        {"schema_version": REFERENCE_SCHEMA_VERSION, "project": str(Path(project_dir).resolve())},
                        indent=2) + "\n")
                except OSError:
                    pass
            try:
                yield
            except BaseException:
                if not was_recorded:
                    self.forget_reference(prefix, project_dir)
                raise

    def forget_reference(self, prefix: Path, project_dir: Path) -> None:
        """Drop the record of a project path that no longer exists, such as a staging folder."""
        entry = self._entry_name(prefix)
        if entry is None:
            return
        try:
            self._reference_path(entry, project_dir).unlink(missing_ok=True)
        except OSError:
            pass  # A record without a project is ignored by projects_using.

    def unrecorded_warning(self, prefix: Path, project_dir: Path) -> str:
        """Explain how to protect a selected entry this store has no record for, or "" when none is needed."""
        from .native import profile_for_identity

        entry = self._entry_name(prefix)
        if entry is None or self._is_recorded(entry, project_dir):
            return ""
        root = self.root.resolve()
        try:
            profile = f" --profile {profile_for_identity(load_prefix_manifest(Path(prefix)))}"
        except ToolingError:
            profile = ""  # The command then uses the project's own profile.
        return (f"Warning: the SDK store {root} has no record that this project uses its engine {entry}, so "
                "'ludus sdk prune --apply' or 'ludus sdk remove' can delete that engine. Make sure "
                f"{root / 'references'} is writable and has free space, then record it: "
                f'ludus --store "{root}" project engine "{project_dir}" --sdk "{prefix}"{profile}')

    def projects_using(self, sdk: InstalledSdk) -> list[Path]:
        """Projects whose ``.ludus/local.json`` still selects ``sdk``; stale records are ignored."""
        folder = self.root / "references" / sdk.prefix.name
        if not folder.is_dir():
            return []
        projects = []
        for record in sorted(folder.glob("*.json")):
            try:
                project = Path(json.loads(record.read_text())["project"])
                local = json.loads((project / ".ludus/local.json").read_text())
                prefixes = [Path(entry["prefix"]).resolve() for entry in local.get("sdk_overrides", [])]
            except (OSError, ValueError, KeyError, TypeError):
                continue
            if sdk.prefix.resolve() in prefixes:
                projects.append(project)
        return projects

    def resolve_installed(self, digest: str) -> InstalledSdk:
        sdk = self.find_by_digest(digest)
        if sdk is None:
            raise ToolingError(
                SDK_NOT_FOUND,
                f"no installed SDK with digest {digest[:DIGEST_PREFIX_LENGTH]}…; run 'ludus sdk install'",
            )
        return sdk

    def remove(self, digest: str, *, force: bool = False) -> bool:
        """Delete an entry; refuse while a recorded project still selects it unless ``force``."""
        sdk = self.find_by_digest(digest)
        if sdk is None:
            return False
        # A project that is selecting this entry right now holds the same lock.
        with self._install_lock(sdk.prefix.name, wait=True):
            if not sdk.prefix.is_dir():
                return False
            users = [] if force else self.projects_using(sdk)
            if users:
                names = ", ".join(str(project) for project in users)
                raise ToolingError(
                    SDK_IN_USE,
                    f"{sdk.prefix.name} is the engine of {names}. Select another engine for "
                    "those projects first ('ludus project engine <project> --sdk <install>' or "
                    "Project > Repair Project Setup), or pass --force to remove it anyway.",
                )
            _remove_tree(sdk.prefix)
            _remove_tree(self.root / "references" / sdk.prefix.name)
        return True

    def prune(self, *, apply: bool = False, force: bool = False) -> "PruneReport":
        """Find, and with ``apply`` delete, the entries no project selects.

        An entry is kept while a recorded project's ``.ludus/local.json`` selects
        it (``projects_using``). A release SDK (installed from an archive, so it
        has no origin record) is kept as well: a project's committed lock selects
        it by digest without a reference record. ``force`` removes both kinds.
        Without ``apply`` nothing changes. ``remove`` checks the references again
        under the entry's lock, so an entry a project selected meanwhile is kept.
        """
        report = PruneReport(applied=apply)
        for sdk in self.list_installed():
            users = self.projects_using(sdk)
            is_release = origin_of(sdk.prefix) == {}
            if not force and users:
                report.kept.append(PruneEntry(sdk, 0, "selected by " + ", ".join(str(p) for p in users)))
                continue
            if not force and is_release:
                report.kept.append(PruneEntry(sdk, 0, "release SDK; a project lock may select it by digest"))
                continue
            size = tree_size(sdk.prefix)
            if apply:
                try:
                    if not self.remove(sdk.digest, force=force):
                        continue
                except ToolingError as error:
                    report.kept.append(PruneEntry(sdk, 0, error.message))
                    continue
                except OSError as error:  # The store is read-only for this user.
                    report.kept.append(PruneEntry(sdk, 0, f"cannot be removed: {error}"))
                    continue
            report.removed.append(PruneEntry(sdk, size, "selected by no project"))
        return report


@dataclass
class PruneEntry:
    sdk: InstalledSdk
    size: int  # bytes the entry occupies; 0 for kept entries
    reason: str


@dataclass
class PruneReport:
    """``removed`` lists the deleted entries, or with ``applied`` False the entries prune would delete."""

    applied: bool
    removed: list[PruneEntry] = field(default_factory=list)
    kept: list[PruneEntry] = field(default_factory=list)

    @property
    def freed_bytes(self) -> int:
        return sum(entry.size for entry in self.removed)


def tree_size(path: Path) -> int:
    """Bytes the files below ``path`` occupy, not following symbolic links."""
    total = 0
    for directory, _, files in os.walk(path, followlinks=False):
        for name in files:
            try:
                total += (Path(directory) / name).lstat().st_size
            except OSError:
                continue
    return total


def origin_of(prefix: Path) -> dict:
    """Read a store entry's origin record, or {} when absent or unreadable."""
    try:
        record = json.loads((Path(prefix) / ORIGIN_FILE).read_text())
    except (OSError, ValueError):
        return {}
    return record if isinstance(record, dict) else {}


def tree_digest(prefix: Path) -> str:
    """Digest an installed SDK tree: relative paths, entry types, executable bits,
    file contents and symlink targets. Store bookkeeping files are excluded, so a
    published entry digests the same as its source. Absolute or escaping symlinks
    and special files are rejected, like archive entries.
    """
    root = Path(prefix)
    digest = hashlib.sha256()
    count = 0
    total = 0
    for directory, names, files in os.walk(root, followlinks=False):
        names.sort()
        relative_directory = Path(directory).relative_to(root)
        for name in sorted(files + [n for n in names if (Path(directory) / n).is_symlink()]):
            relative = (relative_directory / name).as_posix()
            if relative_directory == Path(".") and name in STORE_METADATA_FILES:
                continue
            path = Path(directory) / name
            count += 1
            if count > MAX_ENTRY_COUNT:
                raise ToolingError(ARCHIVE_INVALID, f"engine install {root} has too many entries")
            info = path.lstat()
            if stat.S_ISLNK(info.st_mode):
                target = os.readlink(path)
                joined = os.path.normpath(os.path.join(os.path.dirname(relative), target))
                if os.path.isabs(target) or joined == ".." or joined.startswith("../"):
                    raise ToolingError(ARCHIVE_INVALID, f"engine install link escapes the install: {relative} -> {target}")
                digest.update(b"L" + relative.encode("utf-8") + b"\0" + target.encode("utf-8") + b"\0")
                continue
            if not stat.S_ISREG(info.st_mode):
                raise ToolingError(ARCHIVE_INVALID, f"unsupported file type in engine install: {relative}")
            total += info.st_size
            if total > MAX_EXPANDED_BYTES:
                raise ToolingError(ARCHIVE_INVALID, f"engine install {root} exceeds the SDK size bound")
            executable = b"x" if info.st_mode & stat.S_IXUSR else b"-"
            digest.update(b"F" + executable + relative.encode("utf-8") + b"\0")
            digest.update(sha256_file(path).encode("ascii"))
        names[:] = [n for n in names if not (Path(directory) / n).is_symlink()]
    return digest.hexdigest()


def _ignored_metadata(root: Path, directory: str, names: list[str]) -> list[str]:
    return [name for name in names if Path(directory) == root and name in STORE_METADATA_FILES]


# --- Archive publication (caller holds the entry lock) -------------------------


def _is_entry_name(name: str) -> bool:
    # Only store-generated names may own transaction siblings.
    prefix, _, suffix = name.rpartition("-")
    return bool(prefix) and len(suffix) == DIGEST_PREFIX_LENGTH and all(c in "0123456789abcdef" for c in suffix)


def _read_installed(entry: Path) -> Optional[InstalledSdk]:
    if os.path.lexists(entry / CORRUPT_MARKER):
        return None
    try:
        identity = load_prefix_manifest(entry)
        digest = (entry / DIGEST_FILE).read_text().strip()
    except (OSError, ToolingError, TypeError, ValueError):
        return None
    if len(digest) != hashlib.sha256().digest_size * 2 or entry.name != SdkStore._slug(identity, digest):
        return None
    return InstalledSdk(identity=identity, prefix=entry, digest=digest)


def _corrupt_entry(entry: Path) -> ToolingError:
    return ToolingError(SDK_CORRUPT, f"published SDK at {entry} is corrupt; "
                        "rerun 'ludus sdk install' with the original archive and --repair")


def _recover_archive(dest: Path) -> None:
    """The destination's presence distinguishes a committed switch from an interrupted one."""
    previous = dest.with_name(dest.name + PREVIOUS_SUFFIX)
    if previous.exists():
        if not dest.exists():
            os.rename(previous, dest)
        else:
            _remove_tree(previous)
    _remove_tree(dest.with_name(dest.name + STAGING_SUFFIX))


def _publish_archive(source: Path, scratch: Path, dest: Path, cancel: CancelToken) -> None:
    candidate = dest.with_name(dest.name + STAGING_SUFFIX)
    previous = dest.with_name(dest.name + PREVIOUS_SUFFIX)
    if os.path.lexists(candidate) or os.path.lexists(previous):
        raise ToolingError(
            BUSY, f"cannot clean up the previous repair of {dest}; close SDK users, check store permissions and retry"
        )
    cancel.check()
    try:
        shutil.move(str(source), str(candidate))
        # A wrapped archive leaves a private directory with no entry name.
        # Discard it before the switch so restart only needs the two siblings.
        if source != scratch:
            _remove_tree(scratch)
        cancel.check()
        # From here on, finish or roll back without another cancellation point.
        if dest.exists():
            os.rename(dest, previous)
        os.rename(candidate, dest)
    finally:
        # If rollback itself fails, leave the previous copy for the next reader.
        _recover_archive(dest)


# --- Cross-platform advisory lock -----------------------------------------------


def _lock_file(handle, wait: bool) -> None:
    if os.name == "nt":
        import msvcrt

        msvcrt.locking(handle.fileno(), msvcrt.LK_LOCK if wait else msvcrt.LK_NBLCK, 1)
        return
    import fcntl

    fcntl.flock(handle.fileno(), fcntl.LOCK_EX if wait else fcntl.LOCK_EX | fcntl.LOCK_NB)


def _unlock_file(handle) -> None:
    if os.name == "nt":
        import msvcrt

        handle.seek(0)
        msvcrt.locking(handle.fileno(), msvcrt.LK_UNLCK, 1)
        return
    import fcntl

    fcntl.flock(handle.fileno(), fcntl.LOCK_UN)


# --- Archive member safety ----------------------------------------------------


def _check_member(member: tarfile.TarInfo) -> None:
    name = member.name
    if name in ("", ".") or name.startswith("/") or name.startswith("\\"):
        raise ToolingError(ARCHIVE_INVALID, f"archive entry has an absolute/empty name: {name!r}")
    # Reject traversal in any normalized segment.
    norm = os.path.normpath(name)
    if norm.startswith("..") or norm.startswith("/") or (".." in Path(norm).parts):
        raise ToolingError(ARCHIVE_INVALID, f"archive entry escapes the destination: {name!r}")
    if member.isdev() or member.ischr() or member.isblk() or member.isfifo():
        raise ToolingError(ARCHIVE_INVALID, f"unsupported archive entry type: {name!r}")
    if member.issym() or member.islnk():
        target = member.linkname
        # Links must resolve inside the archive root; reject absolute/escaping.
        if os.path.isabs(target):
            raise ToolingError(ARCHIVE_INVALID, f"archive link is absolute: {name!r} -> {target!r}")
        joined = os.path.normpath(os.path.join(os.path.dirname(name), target))
        if joined.startswith("..") or joined.startswith("/"):
            raise ToolingError(
                ARCHIVE_INVALID, f"archive link escapes the destination: {name!r} -> {target!r}"
            )


def _safe_extractall(tf: tarfile.TarFile, dest: Path, cancel: CancelToken) -> None:
    dest = dest.resolve()
    members = tf.getmembers()
    for member in members:
        cancel.check()
        _check_member(member)
        target = (dest / member.name).resolve()
        if not str(target).startswith(str(dest) + os.sep) and target != dest:
            raise ToolingError(ARCHIVE_INVALID, f"archive entry escapes destination: {member.name!r}")

    # Prefer the hardened tar data filter when available (Python 3.12+). On
    # 3.10/3.11 that keyword is absent, so extract member-by-member ourselves
    # with a guard that re-checks each materialized target does not escape via a
    # symlink/parent created earlier in the SAME extraction (static pre-checks
    # above cannot see runtime-materialized links). This keeps containment equal
    # across all supported Pythons rather than trusting unfiltered extractall.
    try:
        tf.extractall(dest, filter="data")  # type: ignore[call-arg]
        return
    except TypeError:
        pass

    for member in members:
        cancel.check()
        # Resolve the parent WITHOUT following into an escaping symlink: the
        # realpath of the destination of this member must stay within dest.
        member_path = (dest / member.name)
        parent = member_path.parent
        real_parent = os.path.realpath(parent)
        if real_parent != str(dest) and not real_parent.startswith(str(dest) + os.sep):
            raise ToolingError(
                ARCHIVE_INVALID,
                f"archive entry's parent escapes the destination at extraction time: {member.name!r}",
            )
        tf.extract(member, dest)


def _locate_prefix(staging: Path) -> Path:
    """Find the install prefix inside a staging dir.

    An SDK archive may wrap its prefix in a single top-level directory. The
    prefix is the directory that contains ``share/Ludus/LudusSdkManifest.json``.
    """
    from .identity import MANIFEST_RELPATH

    if (staging / MANIFEST_RELPATH).is_file():
        return staging
    entries = [p for p in staging.iterdir() if p.is_dir()]
    if len(entries) == 1 and (entries[0] / MANIFEST_RELPATH).is_file():
        return entries[0]
    raise ToolingError(ARCHIVE_INVALID, "archive does not contain an SDK manifest at a known location")


def _remove_tree(path: Path) -> None:
    try:
        if path.is_dir():
            shutil.rmtree(path, ignore_errors=True)
        elif path.exists():
            path.unlink()
    except OSError:
        pass
