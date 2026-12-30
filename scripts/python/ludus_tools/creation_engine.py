"""Automatic engine selection for explicit project creation and repair.

Discovery reads only named locations. Only explicit setup operations may prepare the engine.
An explicit SDK/environment override is never silently replaced on failure.

The tooling checkout builds and installs its engine below ``out/install``, but a
project never records that location: the install is published into the shared
SDK store (``sdkstore.SdkStore.publish_prefix``) and the store entry is
selected. Deleting or cleaning the checkout, or rebuilding its install, then
leaves existing projects on the engine they were set up with.
"""
from __future__ import annotations

import hashlib
import json
import os
import re
import subprocess
from pathlib import Path

from .errors import INVALID_PROJECT, ToolingError
from .identity import load_manifest_file, load_prefix_manifest

from .native import PRESET_FLAVOR, default_profile, validate_target
from .sdkstore import ORIGIN_TOOLING, SdkStore, origin_of

PROFILE = default_profile()


def prepared_sdk_prefix(root: Path, profile: str | None = None) -> Path:
    profile = profile or PROFILE
    # Separate ABI variants without removing SDKs used by existing projects.
    # Hash the build's actual identity, never a guessed assertion/toolchain key.
    identity = load_manifest_file(root / "out/build" / profile / "cmake/LudusSdkManifest.json")
    key = json.dumps(identity.abi_key(), sort_keys=True).encode("utf-8")
    suffix = hashlib.sha256(key).hexdigest()[:16]
    return root / "out/install" / f"{profile}-{suffix}"


def validate_creation_sdk(prefix: Path, profile: str | None = None):
    identity = load_prefix_manifest(prefix)
    validate_target(identity, profile or PROFILE)
    if "FoundationBase" not in identity.components:
        raise ToolingError(INVALID_PROJECT, "Select a matching native SDK containing FoundationBase")
    return identity


def _packages_worlds(profile: str) -> bool:
    """Whether projects use ``profile``'s engine to package Worlds with the built-in player."""
    return profile.startswith("macos-") and PRESET_FLAVOR.get(profile) == "Release"


def lacks_world_player(identity, profile: str) -> bool:
    """True for a macOS Release engine built without the player that World packages copy."""
    from .world_release import SDK_FEATURE
    return _packages_worlds(profile) and SDK_FEATURE not in identity.features


def source_revision(root: Path) -> str:
    # Trusted editor/CLI tooling checkout, never a game-owned script or hook.
    try:
        result = subprocess.run(["git", "-C", str(root), "rev-parse", "HEAD"],
                                capture_output=True, text=True, timeout=10, check=False)
        return result.stdout.strip() if result.returncode == 0 else ""
    except (OSError, subprocess.TimeoutExpired):
        return ""


def publish_tooling_sdk(root: Path, prefix: Path, store: SdkStore | None = None) -> Path:
    """Publish an engine install prepared from the tooling checkout ``root``; return the store entry.

    Identical contents reuse the existing entry. The entry records that the
    tooling prepared it, so automatic repair may later select a newer one.
    """
    store = store or SdkStore()
    identity = load_prefix_manifest(Path(prefix))
    published = store.publish_prefix(Path(prefix), origin={
        "kind": ORIGIN_TOOLING,
        "checkout": str(Path(root).resolve()),
        "source_revision": identity.source_revision,
    })
    return published.prefix


def _current_store_sdk(store: SdkStore, root: Path, profile: str, version: str, revision: str) -> Path | None:
    """A store entry this checkout already published for ``profile`` at ``revision``, if any.

    When the checkout's build tree records its ABI identity, only an entry with
    that identity matches; the newest matching entry wins.
    """
    if not revision:
        return None
    try:
        built = load_manifest_file(root / "out/build" / profile / "cmake/LudusSdkManifest.json").abi_key()
    except ToolingError:
        built = None
    matches = []
    for installed in store.list_installed():
        identity = installed.identity
        if origin_of(installed.prefix).get("kind") != ORIGIN_TOOLING:
            continue  # Release SDKs and user-selected copies are chosen explicitly.
        try:
            validate_creation_sdk(installed.prefix, profile)
        except ToolingError:
            continue
        if lacks_world_player(identity, profile):
            continue
        if (identity.engine_version == version and identity.source_revision == revision
                and (built is None or identity.abi_key() == built)):
            matches.append(installed.prefix)
    return max(matches, key=lambda prefix: prefix.stat().st_mtime_ns) if matches else None


def checkout_engine_version(root: Path) -> str:
    """The engine version the tooling checkout ``root`` builds."""
    try:
        cmake = (root / "CMakeLists.txt").read_text()
    except OSError as exc:
        raise ToolingError("MissingTools", "Cannot identify the editor engine checkout") from exc
    version = re.search(r"project\([^\n]*\bVERSION\s+([0-9.]+)", cmake)
    if not version:
        raise ToolingError("MissingTools", "Cannot identify the editor engine version")
    return version.group(1)


def _find_current_checkout_install(root: Path, profile: str, version: str, revision: str) -> Path | None:
    """An install below the checkout's ``out/install`` built from its current revision, if any."""
    if not revision:
        return None
    candidates = [root / "out/install" / profile]
    if (root / "out/build" / profile / "cmake/LudusSdkManifest.json").is_file():
        candidates.insert(0, prepared_sdk_prefix(root, profile))
    for candidate in candidates:
        try:
            identity = validate_creation_sdk(candidate, profile)
        except ToolingError:
            continue  # A missing/stale editor-owned install is prepared automatically.
        if (identity.engine_version == version and identity.source_revision == revision
                and not lacks_world_player(identity, profile)):
            return candidate
    return None


def has_current_engine(root: Path, profile: str, store: SdkStore) -> bool:
    """True when ``select_creation_sdk`` can select this checkout's engine without building it. Read-only."""
    root = root.resolve()
    version, revision = checkout_engine_version(root), source_revision(root)
    return (_find_current_checkout_install(root, profile, version, revision) is not None
            or _current_store_sdk(store, root, profile, version, revision) is not None)


def select_creation_sdk(root: Path, *, explicit: Path | None = None,
                        prepare=None, environ=None, profile: str | None = None,
                        store: SdkStore | None = None, required_version: str | None = None) -> Path:
    """Explicit > environment > current editor engine > prepare editor engine.

    An explicit prefix (``--sdk`` or ``LUDUS_SDK_PREFIX``) is returned as given,
    so an engine developer's in-place install keeps working. Otherwise the
    result is always an entry of the shared SDK store: a current install in the
    checkout is published, an entry already published at this revision is
    reused (even after ``out/install`` was removed), and only then is the engine
    prepared and published.

    ``required_version`` is the engine version an existing project requires. A
    checkout that builds another version is rejected before anything is built.

    ABI/compiler and real configure/build/test validation still run in repair;
    discovery alone never reports a project ready.
    """
    profile = profile or PROFILE
    env = os.environ if environ is None else environ
    override = env.get("LUDUS_SDK_PREFIX", "").strip()
    if explicit is not None or override:
        prefix = Path(explicit) if explicit is not None else Path(override)
        if explicit is None and not prefix.is_absolute():
            raise ToolingError(INVALID_PROJECT, "LUDUS_SDK_PREFIX must be an absolute SDK directory")
        prefix = prefix.resolve()
        validate_creation_sdk(prefix, profile)
        return prefix
    root = root.resolve()
    prefix = root / "out/install" / profile
    version = checkout_engine_version(root)
    if required_version is not None and version != required_version:
        raise ToolingError("SdkIncompatible", f"The project requires Ludus {required_version}, but the tooling checkout "
                                              f"{root} builds {version}. Use a checkout of Ludus {required_version}, or "
                                              f"select a matching install with --sdk <install>.")
    revision = source_revision(root)
    store = store or SdkStore()
    installed = _find_current_checkout_install(root, profile, version, revision)
    if installed is not None:
        return publish_tooling_sdk(root, installed, store)
    published = _current_store_sdk(store, root, profile, version, revision)
    if published is not None:
        return published
    if prepare is None:
        raise ToolingError("MissingTools", "The editor engine needs preparation; use Create with prepared tooling")
    prefix = prepare(prefix) or prefix
    identity = validate_creation_sdk(prefix, profile)
    if (identity.engine_version != version
            or (revision and identity.source_revision != revision)):
        raise ToolingError("SdkIncompatible", "Prepared engine does not match the editor tooling checkout")
    return publish_tooling_sdk(root, prefix, store)


def prepare_creation_sdk(root: Path, prefix: Path, *, runner, cancel_check=None,
                         profile: str | None = None, environ=None):
    """Prepare explicitly, using a caller-selected environment when supplied.

    The Editor supplies its managed Apple SDK policy; CLI callers retain their
    shell overrides. Copy the environment without changing the caller's mapping.
    No system installs or project hooks run.
    """
    profile = profile or PROFILE
    if profile.startswith("windows-msvc-"):
        raise ToolingError("MissingTools", "Install a matching Windows MSVC SDK and pass its prefix with --sdk")
    from .project_setup import environment
    env = environment(root) if environ is None else dict(environ)
    env["CI"] = "true"
    from .shader_tools import preparation_steps
    # Metal ray recipes may be configured while preparing the engine itself, before a
    # project or installed SDK exists. Use the trusted checkout's pinned bootstrap.
    rendering = ([command for _, command in preparation_steps(root, {"compiler", "spirv_cross"})]
                 if profile.startswith("macos-") else [])
    # The default Release configuration leaves out the player. It needs the shader worker, which needs Slang.
    player = ([[str(root / "out/host-tools/venv/bin/cmake"), "--preset", profile,
                f"-DLUDUS_SLANG_COMPILER={root / 'out/shader-tools/slang/bin/slangc'}",
                "-DLUDUS_BUILD_SHADER_WORKER=ON"]] if _packages_worlds(profile) else [])
    commands = ([str(root / "scripts/init"), profile, "--preset-only", "--cli", "--no-system-install"],
                *rendering, *player, [str(root / "scripts/build"), profile])
    for argv in commands:
        if cancel_check:
            cancel_check()
        runner(argv, cwd=root, env=env)
    if cancel_check:
        cancel_check()
    # Configuration can change the variant, so choose the installation only
    # after building. Keep the old profile prefix intact, including legacy SDKs.
    prefix = prepared_sdk_prefix(root, profile)
    runner([str(root / "out/host-tools/venv/bin/cmake"), "--install",
            str(root / "out/build" / profile), "--prefix", str(prefix)], cwd=root, env=env)
    if cancel_check:
        cancel_check()
    runner([str(root / "out/host-tools/venv/bin/python"), str(root / "scripts/python/engine.py"),
            "bundle-sdk-dependencies", profile, "--prefix", str(prefix)], cwd=root, env=env)
    if cancel_check:
        cancel_check()
    return prefix
