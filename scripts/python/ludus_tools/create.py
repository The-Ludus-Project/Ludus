"""Project creation and explicit v1->v2 migration (P08/P09).

Creation stages a complete project (descriptor + unresolved/resolved lock +
rendered template) into a sibling directory and atomically publishes it to an
absent destination. Failure or cancellation leaves no partial project and never
overwrites unrelated files.

``create --engine <release>`` derives the engine requirement from the release and
writes an unresolved lock when no published release metadata is available yet.
``create --sdk <prefix>`` derives the requirement from a validated local SDK
manifest and records the local prefix ONLY in ignored ``.ludus/local.json`` — the
committed lock stays release-oriented (and unresolved until a release exists).

Migration is an explicit, failure-preserving command: it reads a v1 descriptor,
requires an engine selection, and stages BOTH the v2 descriptor and the lock
under a project lock, recovering safely from a partial multi-file commit. Open
never migrates silently.
"""

from __future__ import annotations

import hashlib
import json
from contextlib import ExitStack
from dataclasses import dataclass
from pathlib import Path
from typing import TYPE_CHECKING, Callable, Optional, Sequence

from . import descriptor as desc
from .buildlock import BuildTreeLock
from .errors import CONFLICT, INVALID_PROJECT, MIGRATION_FAILED, ToolingError
from .identity import SdkIdentity, load_prefix_manifest
from .lockfile import Lock, LocalSettings, unresolved_lock
from .templates import (ProjectInputs, Template, TemplateFile, get_template, publish_project, render_files,
                        stage_project)

if TYPE_CHECKING:
    from .sdkstore import SdkStore

DESCRIPTOR_NAME = "ludus.project.json"
LOCK_NAME = "ludus.lock.json"
LOCAL_SETTINGS_RELPATH = ".ludus/local.json"


@dataclass
class CreateResult:
    destination: Path
    descriptor: desc.Descriptor
    lock: Lock
    # Set when the SDK store could not record that the project uses its engine; names the repair.
    engine_warning: str = ""


def _canonical_descriptor_json(d: desc.Descriptor) -> str:
    obj: dict = {
        "version": 2,
        "name": d.name,
        "provider": d.provider,
        "source_dir": d.source_dir,
        "preset": d.preset,
        "target": d.target,
        "run": {"cwd": d.run_cwd, "args": list(d.run_args)},
    }
    if d.engine is not None:
        obj["engine"] = {
            "version": d.engine.version,
            "components": list(d.engine.components),
            "features": list(d.engine.features),
        }
    if d.template is not None:
        obj["template"] = {"id": d.template.id, "version": d.template.version}
    return json.dumps(obj, indent=2, ensure_ascii=False) + "\n"


def create_project(
    destination: Path,
    *,
    name: str,
    template_id: str,
    engine_version: str,
    components: Optional[list[str]] = None,
    preset: Optional[str] = None,
    local_sdk_prefix: Optional[Path] = None,
    cancel_check: Optional[Callable[[], None]] = None,
    verify_staged: Optional[Callable[[Path], None]] = None,
    release: bool = False,
    itch_target: Optional[str] = None,
    ci: Optional[str] = None,
    tools_ref: Optional[str] = None,
    platforms: Optional[Sequence[str]] = None,
    store: Optional[SdkStore] = None,
) -> CreateResult:
    """Create a new version-2 project at an absent destination, atomically.

    ``store`` is the SDK store of the calling operation (default: the shared
    store). When ``local_sdk_prefix`` is one of its entries, the entry is
    recorded as the published project's engine; ``verify_staged`` must use the
    same store.

    ``platforms`` names the native target platforms recorded in
    ``ludus.platforms.json``; without it the project targets this host's
    platform only (none is recorded for a Windows host, whose platforms are
    outside this vocabulary).
    ``ci="github"`` also stages the build/test workflow, one job per recorded
    platform, pinned to ``tools_ref``; it is refused before any work when the
    destination is inside a Git work tree or a platform has no hosted runner
    toolchain.
    """
    destination = Path(destination)
    from .ci_setup import validate_creation_ci

    validate_creation_ci(destination, ci, tools_ref, platforms)
    components = components or ["FoundationBase"]
    template = get_template(template_id)

    # If a local SDK prefix is given, derive/confirm identity from its manifest.
    local_identity: Optional[SdkIdentity] = None
    if local_sdk_prefix is not None:
        local_identity = load_prefix_manifest(Path(local_sdk_prefix))
        # Derive the engine version from the validated local manifest (design:
        # "create --sdk derives the engine requirement from the validated local
        # manifest").
        engine_version = engine_version or local_identity.engine_version

    from .native import default_profile, profile_for_identity

    preset = preset or (profile_for_identity(local_identity) if local_identity else default_profile())
    if preset.startswith("windows-msvc-") and (release or ci is not None):
        raise ToolingError(INVALID_PROJECT, "Windows MSVC project creation requires local SDK setup; omit --release and --ci")
    target = _derive_target(name)
    from .ci_setup import platform_for_preset
    from .target_platforms import PLATFORMS_RELPATH, order_platforms, serialize_platforms

    if platforms:
        recorded: Optional[list[str]] = order_platforms(platforms)
    elif preset.startswith("windows-msvc-"):
        recorded = None
    else:
        recorded = [platform_for_preset(preset, local_identity.target_triple if local_identity else None)]

    descriptor = _new_descriptor(name, target, preset, engine_version, components, template)
    # Validate the descriptor we are about to write through the real parser.
    desc.parse_descriptor_bytes(_canonical_descriptor_json(descriptor).encode("utf-8"))

    # Lock: unresolved until a published release exists (never fabricate hashes).
    lock = unresolved_lock(engine_version, template.version)

    rendered = render_files(template, ProjectInputs(
        name=name, target=target, engine_version=engine_version, components=components, preset=preset,
    ))
    if itch_target is not None and not release:
        raise ToolingError(INVALID_PROJECT, "--itch-target requires --release")
    if release:
        from .release_template import release_files

        platform = "linux-x64"
        if preset.startswith("macos-"):
            from .native import target_for_profile
            triple = local_identity.target_triple if local_identity else target_for_profile(preset)
            platforms = {"arm64-apple-darwin": "macos-arm64", "x86_64-apple-darwin": "macos-x64"}
            if triple not in platforms:
                raise ToolingError(INVALID_PROJECT, "macOS release creation requires a macOS SDK")
            platform = platforms[triple]
        rendered.extend(release_files(target, itch_target, platform=platform))
        for file in rendered:
            if file.relpath == "CMakeLists.txt":
                file.content += '\ninclude(cmake/GameRelease.cmake)\n'
    if ci is not None:
        from .ci_setup import ci_files

        rendered.extend(ci_files(recorded, tools_ref, preset=preset))
    extra = [
        TemplateFile(DESCRIPTOR_NAME, _canonical_descriptor_json(descriptor)),
        TemplateFile(LOCK_NAME, lock.serialize().decode("utf-8")),
    ]
    if recorded is not None:
        extra.append(TemplateFile(PLATFORMS_RELPATH, serialize_platforms(recorded)))
    # If a local SDK was supplied, write it into the ignored local settings so a
    # build works immediately against the override. The committed lock stays
    # release-oriented and unresolved.
    if local_sdk_prefix is not None and local_identity is not None:
        settings = LocalSettings()
        settings.set_override(
            target=local_identity.target_triple or "linux-x64",
            flavor=local_identity.flavor,
            prefix=str(Path(local_sdk_prefix).resolve()),
        )
        extra.append(TemplateFile(LOCAL_SETTINGS_RELPATH, settings.serialize().decode("utf-8")))

    from .sdkstore import SdkStore
    from .templates import discard_staging

    store = store or SdkStore()
    staged = stage_project(rendered, destination, extra_files=extra, cancel_check=cancel_check)
    engine_warning = ""
    try:
        if verify_staged is not None:
            verify_staged(staged.staging)
            # Build trees and presets contain staging paths. Regenerate at
            # the published location on first configure, never reuse them.
            import shutil
            shutil.rmtree(staged.staging / "out", ignore_errors=True)
        if cancel_check is not None:
            cancel_check()
        if local_sdk_prefix is None:
            published = publish_project(staged)
        else:
            # The staged project already selects the engine: record its final path and
            # publish it together, so the engine cannot be removed in between.
            with store.select_engine(Path(local_sdk_prefix), destination):
                published = publish_project(staged)
            engine_warning = store.unrecorded_warning(Path(local_sdk_prefix), published)
    except BaseException:
        discard_staging(staged)
        raise
    finally:
        # Verification recorded the staging path, which protected the engine until now.
        if local_sdk_prefix is not None:
            store.forget_reference(Path(local_sdk_prefix), staged.staging)
    return CreateResult(destination=published, descriptor=descriptor, lock=lock, engine_warning=engine_warning)


def _new_descriptor(name: str, target: str, preset: str, engine_version: str, components: list[str],
                    template: Template) -> desc.Descriptor:
    return desc.Descriptor(
        version=2,
        name=name,
        provider="cmake",
        source_dir=".",
        preset=preset,
        target=target,
        run_cwd=".",
        run_args=[],
        engine=desc.EngineRequirement(version=engine_version, components=list(components), features=[]),
        template=desc.TemplateRef(id=template.id, version=template.version),
    )


# --- Browser session template --------------------------------------------------
#
# The browser editor cannot run this tooling, so its build embeds the files
# create_project() would write, rendered with every value except the project's
# identity. The editor substitutes those two placeholders when the user creates
# a project (apps/editor/src/editor_files.cpp, CreateEditorProjectFromTemplate):
#
# * ``{{ TARGET }}`` becomes the name's target, derived exactly as _derive_target;
# * ``{{ NAME }}`` appears only inside a JSON string and becomes the name's JSON
#   string escape (json.dumps(name, ensure_ascii=False) without the quotes).
#
# The engine requirement is the editor build's own engine version. No SDK is
# selected, so no .ludus/local.json is written: the desktop editor's project
# setup selects an engine after the project is downloaded and reopened. No
# ludus.platforms.json is written either: the browser cannot know the desktop
# host, and a project without that file targets its preset's platform.

SESSION_TEMPLATE_ID = "minimal"
# The browser offers Linux-hosted samples; desktop setup repairs the preset per host.
SESSION_TEMPLATE_PRESET = "linux-clang-development"
SESSION_TEMPLATE_PLACEHOLDERS = frozenset({"NAME", "TARGET"})


def session_template_files(engine_version: str) -> list[TemplateFile]:
    """Return the session template: create_project's files with deferred NAME and TARGET."""
    template = get_template(SESSION_TEMPLATE_ID)
    components = ["FoundationBase"]
    name = "{{ NAME }}"
    target = "{{ TARGET }}"
    rendered = render_files(template, ProjectInputs(
        name=name, target=target, engine_version=engine_version, components=components,
        preset=SESSION_TEMPLATE_PRESET,
    ), placeholders=SESSION_TEMPLATE_PLACEHOLDERS)
    descriptor = _new_descriptor(name, target, SESSION_TEMPLATE_PRESET, engine_version, components, template)
    # Validate everything except the deferred identity through the real parser.
    sample = _canonical_descriptor_json(_new_descriptor("Session template", "session_template",
                                                        SESSION_TEMPLATE_PRESET, engine_version, components, template))
    desc.parse_descriptor_bytes(sample.encode("utf-8"))
    rendered.append(TemplateFile(DESCRIPTOR_NAME, _canonical_descriptor_json(descriptor)))
    lock = unresolved_lock(engine_version, template.version)
    rendered.append(TemplateFile(LOCK_NAME, lock.serialize().decode("utf-8")))
    for file in rendered:
        if file.executable:
            raise ToolingError(INVALID_PROJECT, f"session templates cannot carry executable files: {file.relpath}")
    return rendered


def write_session_template(directory: Path, engine_version: str) -> list[str]:
    """Write the session template below ``directory`` and return its relative paths.

    Unchanged files keep their timestamps and files no longer in the template
    are removed, so an unchanged template never forces the editor's resources to
    rebuild. The directory is a build output owned by this function.
    """
    directory = Path(directory)
    files = session_template_files(engine_version)
    wanted = {file.relpath for file in files}
    if directory.exists():
        for existing in sorted(directory.rglob("*"), reverse=True):
            relative = existing.relative_to(directory).as_posix()
            if existing.is_file() and relative not in wanted:
                existing.unlink()
            elif existing.is_dir() and not any(existing.iterdir()):
                existing.rmdir()
    for file in files:
        target = directory / file.relpath
        data = file.content.encode("utf-8")
        if target.is_file() and target.read_bytes() == data:
            continue
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(data)
    return sorted(wanted)


def _derive_target(name: str) -> str:
    # Produce a valid CMake target id (ASCII per TARGET_NAME_RE) from the human
    # name. Non-ASCII characters (e.g. Unicode project names) are replaced so the
    # derived target still matches [A-Za-z0-9_][A-Za-z0-9_.+-]*.
    cleaned = []
    for ch in name:
        if ("a" <= ch <= "z") or ("A" <= ch <= "Z") or ("0" <= ch <= "9") or ch in "_.+-":
            cleaned.append(ch)
        else:
            cleaned.append("_")
    token = "".join(cleaned).strip("._+-")
    if not token or not (("a" <= token[0] <= "z") or ("A" <= token[0] <= "Z")
                         or ("0" <= token[0] <= "9") or token[0] == "_"):
        token = f"app_{token}" if token else "app"
    return token[:128]


# --- Migration ---------------------------------------------------------------


def migrate_v1_to_v2(
    project_dir: Path,
    *,
    engine_version: str,
    components: Optional[list[str]] = None,
    preset: str | None = None,
    expected_sha256: str | None = None,
) -> CreateResult:
    """Explicitly migrate a v1 project to v2, staging descriptor+lock together.

    Preserves relative paths and launch settings. Writes both files via a
    staged, recoverable paired commit: a crash mid-commit leaves recoverable
    ``.migrating`` artifacts rather than a half-migrated project.
    """
    project_dir = Path(project_dir)
    descriptor_path = project_dir / DESCRIPTOR_NAME
    if not descriptor_path.is_file():
        raise ToolingError(INVALID_PROJECT, f"no descriptor at {descriptor_path}")

    try:
        snapshot = descriptor_path.read_bytes()
    except OSError as exc:
        raise ToolingError(INVALID_PROJECT, f"cannot read descriptor: {exc}") from exc
    if expected_sha256 is not None and hashlib.sha256(snapshot).hexdigest() != expected_sha256:
        raise ToolingError(CONFLICT, "The project changed on disk. Reload it before updating.")
    current = desc.parse_descriptor_bytes(snapshot)
    if current.version == 2:
        raise ToolingError(MIGRATION_FAILED, "project is already version 2")
    if current.version != 1:
        raise ToolingError(MIGRATION_FAILED, f"cannot migrate version {current.version}")
    if not engine_version:
        raise ToolingError(MIGRATION_FAILED, "migration requires an engine selection (--engine)")

    components = components or ["FoundationBase"]
    # v1 provider "ludus" is the engine-developer workflow and never acquires a
    # downloaded engine dependency; refuse to attach an engine requirement to it.
    if current.provider == "ludus":
        raise ToolingError(
            MIGRATION_FAILED,
            "provider 'ludus' projects stay engine-developer projects and do not migrate to a "
            "release-locked v2 'cmake' project; convert the provider explicitly if intended",
        )

    engine_req = desc.EngineRequirement(version=engine_version, components=list(components), features=[])
    migrated = desc.Descriptor(
        version=2,
        name=current.name,
        provider=current.provider,
        source_dir=current.source_dir,
        preset=preset or current.preset,
        target=current.target,
        run_cwd=current.run_cwd,
        run_args=list(current.run_args),
        engine=engine_req,
        template=desc.TemplateRef(id="migrated", version=1),
    )
    desc.parse_descriptor_bytes(_canonical_descriptor_json(migrated).encode("utf-8"))
    lock = unresolved_lock(engine_version, template_version=1)

    # Lock the tree a v1 CLI/Editor operation would use and, when switching hosts,
    # the new tree that will become visible at the descriptor commit point.
    with ExitStack() as locks:
        for profile in sorted({current.preset, migrated.preset}):
            locks.enter_context(BuildTreeLock((project_dir / current.source_dir / "out/build" / profile).resolve()))
        if descriptor_path.read_bytes() != snapshot:
            raise ToolingError(CONFLICT, "The project changed on disk. Reload it before updating.")
        if expected_sha256 is not None:
            # The Editor offers to create a lock, never to replace one or a recovery journal.
            for name in (LOCK_NAME, DESCRIPTOR_NAME + _BACKUP_SUFFIX,
                         DESCRIPTOR_NAME + _MIGRATING_SUFFIX, LOCK_NAME + _MIGRATING_SUFFIX):
                path = project_dir / name
                if path.exists() or path.is_symlink():
                    raise ToolingError(CONFLICT, f"{name} already exists. Back up the project and "
                                       "resolve the previous migration before updating.")
        _paired_commit(
            project_dir,
            {
                DESCRIPTOR_NAME: _canonical_descriptor_json(migrated).encode("utf-8"),
                LOCK_NAME: lock.serialize(),
            },
        )
    return CreateResult(destination=project_dir, descriptor=migrated, lock=lock)


# Sentinel/journal file names used to make the paired descriptor+lock commit
# crash-recoverable. The backup preserves the pre-migration descriptor so an
# interrupted commit can be rolled back to a consistent v1 state.
_MIGRATING_SUFFIX = ".migrating"
_BACKUP_SUFFIX = ".premigrate"


def _paired_commit(project_dir: Path, files: dict[str, bytes]) -> None:
    """Commit descriptor+lock as a crash-recoverable paired write.

    Protocol:
      1. Write each new file to ``<name>.migrating``.
      2. Back up the current descriptor to ``<descriptor>.premigrate`` (so a
         crash mid-commit can be rolled back to the original v1 state).
      3. ``os.replace`` the lock first, then the descriptor LAST. The descriptor
         is the commit point: a reader treats a v2 descriptor as authoritative,
         so the lock must already be in place when the descriptor flips.
      4. On success remove the temporaries and the backup.

    If the process dies between steps, ``recover_partial_migration`` restores a
    consistent state: a surviving backup + an un-flipped descriptor means roll
    back; a flipped v2 descriptor with its lock present means roll forward
    (just clean the journal).
    """
    import os as _os

    descriptor_path = project_dir / DESCRIPTOR_NAME
    lock_path = project_dir / LOCK_NAME
    descriptor_tmp = project_dir / f"{DESCRIPTOR_NAME}{_MIGRATING_SUFFIX}"
    lock_tmp = project_dir / f"{LOCK_NAME}{_MIGRATING_SUFFIX}"
    backup = project_dir / f"{DESCRIPTOR_NAME}{_BACKUP_SUFFIX}"

    original = descriptor_path.read_bytes() if descriptor_path.is_file() else None
    try:
        descriptor_tmp.write_bytes(files[DESCRIPTOR_NAME])
        lock_tmp.write_bytes(files[LOCK_NAME])
        if original is not None:
            backup.write_bytes(original)
        # Lock first, descriptor (commit point) last.
        _os.replace(lock_tmp, lock_path)
        _os.replace(descriptor_tmp, descriptor_path)
    except OSError as exc:
        # Roll back: restore the original descriptor if we had flipped nothing,
        # and remove the journal artifacts.
        if original is not None and backup.is_file():
            try:
                _os.replace(backup, descriptor_path)
            except OSError:
                pass
        for tmp in (descriptor_tmp, lock_tmp):
            try:
                if tmp.exists():
                    tmp.unlink()
            except OSError:
                pass
        raise ToolingError(MIGRATION_FAILED, f"migration commit failed: {exc}") from exc

    # Success: clear the journal.
    for artifact in (descriptor_tmp, lock_tmp, backup):
        try:
            if artifact.exists():
                artifact.unlink()
        except OSError:
            pass


def recover_partial_migration(project_dir: Path) -> list[str]:
    """Restore a consistent state after an interrupted migration.

    Returns a list of human-readable actions taken. Logic:

    * If a ``<descriptor>.premigrate`` backup exists, a commit was interrupted.
      Decide roll-forward vs roll-back by whether the migration actually
      completed: a committed v2 descriptor WITH its lock present is complete
      (roll forward — just clear the journal); otherwise restore the original
      descriptor from the backup (roll back) and remove any partial lock.
    * Always discard leftover ``.migrating`` temporaries.
    """
    import os as _os

    project_dir = Path(project_dir)
    actions: list[str] = []
    descriptor_path = project_dir / DESCRIPTOR_NAME
    lock_path = project_dir / LOCK_NAME
    backup = project_dir / f"{DESCRIPTOR_NAME}{_BACKUP_SUFFIX}"

    if backup.is_file():
        committed_v2 = False
        if descriptor_path.is_file():
            try:
                parsed = desc.parse_descriptor_file(descriptor_path)
                committed_v2 = parsed.version == 2 and lock_path.is_file()
            except ToolingError:
                committed_v2 = False
        if committed_v2:
            # Roll forward: the descriptor flipped to v2 and the lock is present.
            try:
                backup.unlink()
                actions.append("completed migration confirmed; cleared backup")
            except OSError:
                pass
        else:
            # Roll back to the pre-migration descriptor and drop a partial lock.
            try:
                _os.replace(backup, descriptor_path)
                actions.append("rolled back descriptor to pre-migration state")
            except OSError:
                pass
            if lock_path.is_file():
                try:
                    lock_path.unlink()
                    actions.append("removed partially written lock")
                except OSError:
                    pass

    for tmp in project_dir.glob(f"*{_MIGRATING_SUFFIX}"):
        try:
            tmp.unlink()
            actions.append(f"discarded {tmp.name}")
        except OSError:
            pass
    return actions
