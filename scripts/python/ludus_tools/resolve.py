"""SDK resolution and resolved-input stamps (P05/P06/P10).

Resolution precedence for a version-2 project operation is, in order:

1. an explicit per-operation local SDK prefix (``--sdk`` on this command),
2. the saved local override in ``.ludus/local.json`` for the target/flavor,
3. the exact locked release SDK in the shared store.

The resolved identity, path and override status are always reported. A missing
SDK stops with an install hint; configure/build/run never download, refresh the
lock or compile engine sources. A mutable local prefix is fingerprinted by a
*resolved-input stamp* (manifest + header/library digests), because path
equality alone cannot detect that a developer rebuilt the engine in place —
changing the stamp forces reconfigure/relink and a changed stamp observed during
an operation aborts rather than mixing inputs.
"""

from __future__ import annotations

import hashlib
import json
from dataclasses import dataclass
from pathlib import Path
from typing import Optional

from .errors import SDK_INCOMPATIBLE, SDK_NOT_FOUND, STAMP_CHANGED, UNRESOLVED_LOCK, ToolingError
from .engine_pin import describe_prefix_problem, validate_install_prefix
from .identity import SdkIdentity, load_prefix_manifest, require_compatible
from .lockfile import Lock, LocalSettings
from .sdkstore import SdkStore, sha256_file

# How the SDK was selected, for display/diagnostics.
SOURCE_OPTION = "command-line --sdk override"
SOURCE_LOCAL = "saved .ludus/local.json override"
SOURCE_LOCKED = "locked release in the shared store"


@dataclass
class Resolution:
    prefix: Path
    identity: SdkIdentity
    source: str
    is_override: bool
    stamp: str

    def describe(self) -> str:
        rev = self.identity.source_revision or "unknown"
        override = " [OVERRIDE]" if self.is_override else ""
        return (
            f"SDK {self.identity.flavor} rev={rev} variant={self.identity.sdk_variant}\n"
            f"  path:   {self.prefix}\n"
            f"  source: {self.source}{override}"
        )


def resolve_sdk(
    *,
    target: str,
    flavor: str,
    lock: Lock,
    local_settings: LocalSettings,
    store: SdkStore,
    cli_prefix: Optional[Path] = None,
    required_features: Optional[list[str]] = None,
    host: Optional[SdkIdentity] = None,
) -> Resolution:
    """Resolve the SDK for one operation following the documented precedence.

    ``host`` is the consuming toolchain's identity (compiler id/version, C++
    runtime ABI, target triple). When supplied, the resolved SDK's ABI fields are
    checked against it BEFORE configure, so a GCC-vs-Clang or libc++-vs-libstdc++
    mismatch is rejected with expected-vs-actual rather than failing opaquely at
    link time (requirement P03). The locked ``sdk_variant`` is always enforced:
    an installed SDK whose variant differs from the lock (e.g. headers and
    libraries from different variants) is rejected.
    """
    # 1) explicit per-operation override
    if cli_prefix is not None:
        prefix = Path(cli_prefix).resolve()
        with store.read_prefix(prefix):
            identity = validate_install_prefix(prefix)
            require_compatible(
                identity, required_flavor=flavor, required_features=required_features, reference=host
            )
            return Resolution(prefix, identity, SOURCE_OPTION, True, compute_stamp(prefix))

    # 2) saved local override
    override = local_settings.find(target, flavor)
    if override is not None:
        prefix = Path(override.prefix).resolve()
        with store.read_prefix(prefix):
            problem = describe_prefix_problem(prefix)
            if problem:
                # A hand-edited or moved .ludus/local.json entry: name the fix, not just the missing file.
                raise ToolingError(
                    SDK_NOT_FOUND,
                    f"saved engine selection in .ludus/local.json is unusable. {problem} "
                    + ("Automatic repair selects this editor's engine: Project > Repair Project Setup, or "
                       "'ludus project repair <project> --tools <Ludus checkout>'. To use another install, choose it "
                       "there or run 'ludus project engine <project> --sdk <install>'."
                       if not prefix.exists() else
                       "Select an install with Project > Repair Project Setup or "
                       "'ludus project engine <project> --sdk <install>'."),
                )
            identity = load_prefix_manifest(prefix)
            require_compatible(
                identity, required_flavor=flavor, required_features=required_features, reference=host
            )
            return Resolution(prefix, identity, SOURCE_LOCAL, True, compute_stamp(prefix))

    # 3) locked release in the store
    if not lock.resolved:
        raise ToolingError(
            UNRESOLVED_LOCK,
            "project lock is unresolved (no published release yet); select a local SDK with "
            "'ludus project engine --sdk <prefix>'. The project is not reproducible from a "
            "release until a release lock exists.",
        )
    entry = next((p for p in lock.packages if p.target == target and p.flavor == flavor), None)
    if entry is None:
        raise ToolingError(
            SDK_NOT_FOUND,
            f"lock has no package for target={target} flavor={flavor}; "
            "install the missing flavor or add an override",
        )
    installed = store.find_by_digest(entry.digest)
    if installed is None:
        raise ToolingError(
            SDK_NOT_FOUND,
            f"locked SDK (digest {entry.digest[:16]}…) is not installed; run "
            f"'ludus sdk install --version {lock.engine_version}'",
        )
    # The locked variant must match the installed SDK's variant: an SDK whose
    # headers/policy variant differs from what the lock recorded would mix inputs.
    if entry.sdk_variant and installed.identity.sdk_variant != entry.sdk_variant:
        raise ToolingError(
            SDK_INCOMPATIBLE,
            "installed SDK variant does not match the lock: expected "
            f"{entry.sdk_variant!r}, got {installed.identity.sdk_variant!r}",
        )
    require_compatible(
        installed.identity, required_flavor=flavor, required_features=required_features, reference=host
    )
    with store.read_prefix(installed.prefix):
        return Resolution(installed.prefix, installed.identity, SOURCE_LOCKED, False, compute_stamp(installed.prefix))


# --- Resolved-input stamp -----------------------------------------------------

_STAMP_VERSION = 2


def compute_stamp(prefix: Path) -> str:
    """Fingerprint installed compile/link inputs, independent of size and mtime."""
    prefix = Path(prefix)
    digest = hashlib.sha256()
    manifest = prefix / "share/Ludus/LudusSdkManifest.json"
    inputs = [manifest] if manifest.is_file() else []
    # Include generated policy and extensionless headers. The installed CMake
    # package also contains nested exports and bundled dependency archives.
    inputs.extend(path for path in (prefix / "include").rglob("*") if path.is_file())
    inputs.extend(path for path in (prefix / "lib").rglob("*")
                  if path.suffix.lower() in (".cmake", ".a", ".lib") and path.is_file())
    for path in sorted(inputs):
        # Frame each relative name followed by a fixed-width content digest.
        digest.update(path.relative_to(prefix).as_posix().encode("utf-8"))
        digest.update(b"\0")
        digest.update(sha256_file(path).encode("ascii"))
    return digest.hexdigest()


def stamp_path(build_dir: Path) -> Path:
    return Path(build_dir) / ".cmake" / ".ludus-sdk-stamp.json"


def read_stamp(build_dir: Path) -> dict:
    p = stamp_path(build_dir)
    try:
        record = json.loads(p.read_text(encoding="utf-8"))
    except (ValueError, OSError):
        return {}
    if not isinstance(record, dict) or record.get("version") != _STAMP_VERSION:
        return {}
    return record


def write_stamp(build_dir: Path, resolution: Resolution, *, clean_required: bool = False) -> None:
    p = stamp_path(build_dir)
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(
        json.dumps(
            {
                "version": _STAMP_VERSION,
                "stamp": resolution.stamp,
                "prefix": str(resolution.prefix.resolve()),
                "clean_required": clean_required,
                "sdk_variant": resolution.identity.sdk_variant,
                "source": resolution.source,
            },
            indent=2,
        )
        + "\n"
    )


def needs_reconfigure(build_dir: Path, resolution: Resolution) -> bool:
    """True when the SDK inputs changed since the last configure of this tree."""
    record = read_stamp(build_dir)
    return (record.get("stamp") != resolution.stamp
            or record.get("prefix") != str(resolution.prefix.resolve())
            or record.get("sdk_variant") != resolution.identity.sdk_variant)


def assert_stamp_unchanged(build_dir: Path, resolution: Resolution) -> None:
    """Fail if the SDK prefix content changed during an operation (P10)."""
    try:
        current = compute_stamp(resolution.prefix)
    except OSError as exc:
        stamp_path(build_dir).unlink(missing_ok=True)
        raise ToolingError(STAMP_CHANGED, f"Cannot read SDK inputs: {exc}. Check the install and rebuild.") from exc
    if current != resolution.stamp:
        stamp_path(build_dir).unlink(missing_ok=True)
        raise ToolingError(
            STAMP_CHANGED,
            "the resolved SDK changed on disk during this operation; aborting to avoid mixing "
            "inputs. Reconfigure and rebuild.",
        )
