"""Read and publish a GameHost project's selected startup configuration."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import sys
from subprocess import SubprocessError

from .errors import ToolingError

MANIFEST = Path("config/startup.toml")
STARTUP = Path(".ludus/startup.config.json")
PREFERENCES = Path(".ludus/preferences.config.json")
MAX_BYTES = 262144  # FoundationConfig's MAX_BUNDLE_BYTES
MAX_INPUTS = 1 + 5 * 32  # Manifest and at most 32 selected TOML inputs per startup rank
SELECTION_NAME = re.compile(r"[a-zA-Z0-9][a-zA-Z0-9_-]{0,63}")
SHA256 = re.compile(r"[0-9a-f]{64}")
MANAGED_FLAGS = {"--config", "--startup-config", "--preferences"}


def is_present(path: Path) -> bool:
    return path.exists() or path.is_symlink()


def is_configured(root: Path) -> bool:
    return any(is_present(root / name) for name in (MANIFEST, STARTUP, PREFERENCES))


def read_file(root: Path, path: Path) -> bytes:
    if not path.resolve().is_relative_to(root) or path.is_symlink() or not stat.S_ISREG(path.stat().st_mode):
        raise ValueError(f"{path} must be a regular file inside the project")
    with path.open("rb") as stream:
        data = stream.read(MAX_BYTES + 1)
    if len(data) > MAX_BYTES:
        raise ValueError(f"{path} exceeds {MAX_BYTES} bytes")
    return data


def unique_fields(pairs):
    fields = dict(pairs)
    if len(fields) != len(pairs):
        raise ValueError("duplicate JSON field")
    return fields


class _ChangedSource(ValueError):
    """A well-formed selection needs fresh source bytes."""


def read_selection(root: Path, *, check_inputs: bool = True) -> dict | None:
    """Check a cooked selection without modifying the project or starting a tool."""
    if not is_configured(root):
        return None
    try:
        if (root / STARTUP.parent).is_symlink() or (root / MANIFEST.parent).is_symlink():
            raise ValueError("use project-owned regular config and .ludus directories")
        document = json.loads(read_file(root, root / STARTUP), object_pairs_hook=unique_fields)
        selection = document["selection"]
        if set(selection) != {"profile", "device", "quality", "inputs"}:
            raise ValueError("invalid cooked selection")
        for field in ("profile", "device", "quality"):
            value = selection[field]
            if value is None and field != "profile":
                continue
            if type(value) is not str or not SELECTION_NAME.fullmatch(value):
                raise ValueError(f"invalid cooked {field} selection")
        inputs = selection["inputs"]
        if type(inputs) is not dict or MANIFEST.as_posix() not in inputs or len(inputs) > MAX_INPUTS:
            raise ValueError("invalid cooked input list")
        if check_inputs:
            verify_inputs(root, inputs)
        return selection
    except (OSError, ValueError, KeyError, TypeError, RecursionError, RuntimeError) as error:
        raise ValueError(f"Project configuration is missing or stale ({error}). Open Configuration and Cook Startup.") from error


def verify_inputs(root: Path, inputs: dict) -> None:
    for name, digest in inputs.items():
        parts = name.split("/")
        if (parts[0] != MANIFEST.parts[0] or any(part in ("", ".", "..") for part in parts)
                or any(character in name for character in ("\\", ":", "\0"))
                or Path(name).suffix != ".toml" or type(digest) is not str or not SHA256.fullmatch(digest)):
            raise ValueError("invalid cooked source entry")
    # A new manifest can remove a previously selected file. Check it before opening old paths.
    for name in sorted(inputs, key=lambda entry: entry != MANIFEST.as_posix()):
        if hashlib.sha256(read_file(root, root / name)).hexdigest() != inputs[name]:
            raise _ChangedSource(f"{name} changed since cooking")


def launch_arguments(root: Path, arguments: list[str]) -> list[str]:
    """Keep authored argument order and append the project's checked GameHost inputs."""
    root = root.resolve()
    return _arguments(root, arguments, read_selection(root))


def _arguments(root: Path, arguments: list[str], selection: dict | None) -> list[str]:
    if selection is None:
        return arguments
    if any(argument.split("=", 1)[0] in MANAGED_FLAGS for argument in arguments):
        raise ValueError("Remove --config, --startup-config and --preferences from Project Settings → Arguments; "
                         "Configuration supplies these paths.")
    selected = [*arguments, "--startup-config", str(root / STARTUP)]
    preference = root / PREFERENCES
    if is_present(preference):
        try:
            read_file(root, preference)
        except (OSError, ValueError) as error:
            raise ValueError(f"Cannot read {PREFERENCES} ({error}). Repair the file and retry launch.") from error
        selected.extend(["--preferences", str(preference)])
    return selected


def prepare_editor_launch(root: Path, arguments: list[str], validator: str) -> tuple[list[str], bool]:
    """Repair changed TOML only on explicit Editor launch. Never infer a missing selection."""
    root = root.resolve()
    selection = read_selection(root, check_inputs=False)
    result = _arguments(root, arguments, selection)
    if selection is None:
        return result, False
    try:
        verify_inputs(root, selection["inputs"])
    except _ChangedSource:
        if sys.version_info < (3, 11):
            raise ValueError("Restart the Editor with Python 3.11+ to recook config/startup.toml.")
        tool = Path(validator)
        if not tool.is_absolute() or not tool.is_file() or not os.access(tool, os.X_OK):
            raise ValueError("Build or install ludus-config from the matching SDK, then select it in "
                             "Configuration → Cook Startup and retry launch.")
        try:
            cook_project(root, tool, selection["profile"], selection["device"], selection["quality"],
                         expected=selection)
        except (OSError, ValueError, SubprocessError, ToolingError, RuntimeError, ImportError) as error:
            raise ValueError(f"Cannot recook config/startup.toml: {error}. Repair the input and retry launch.") from error
        return launch_arguments(root, arguments), True
    except (OSError, ValueError, RuntimeError) as error:
        raise ValueError(f"Cannot check startup inputs: {error}. Repair the file and retry launch.") from error
    return result, False


def _cooker():
    directory = str(Path(__file__).resolve().parents[3] / "tools/configuration")
    if directory not in sys.path:
        sys.path.insert(0, directory)
    import cook
    return cook


def manifest_choices(root: Path) -> dict[str, list[str]]:
    """Read names before the first cook, without starting a validator or touching .ludus."""
    manifest = root / MANIFEST
    if manifest.parent.is_symlink() or manifest.is_symlink() or not manifest.is_file():
        raise ValueError("Use a regular project file at config/startup.toml.")
    document = _cooker().read_manifest(manifest)
    return {name: list(document.get(name, {})) for name in ("profiles", "devices", "qualities")}


def cook_project(root: Path, validator: Path, profile: str, device: str | None, quality: str | None,
                 *, expected: dict | None = None) -> None:
    cooker = _cooker()
    from .buildlock import BuildTreeLock

    destination = root / STARTUP
    if any(path.is_symlink() for path in
           (destination, destination.parent, root / MANIFEST.parent, destination.parent / "configuration")):
        raise ValueError("Replace links at config, .ludus or the cooked destination with project-owned paths.")
    observed: dict[Path, str] = {}
    manifest = root / MANIFEST
    with BuildTreeLock(destination.parent / "configuration"):
        if expected is not None and read_selection(root, check_inputs=False) != expected:
            raise ValueError("The saved startup selection changed. Reload Saved Inputs and retry.")
        document = json.loads(cooker.cook_startup(manifest, destination, validator, profile, device, quality,
                                                  observed=observed))
        inputs = {source.relative_to(root).as_posix(): digest for source, digest in sorted(observed.items())}
        document["selection"] = {"profile": profile, "device": device, "quality": quality, "inputs": inputs}
        cooker.publish(destination, cooker.encode(document), lambda: verify_inputs(root, inputs))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("project", type=Path)
    parser.add_argument("--choices", action="store_true")
    actions = parser.add_subparsers(dest="action", required=True)
    actions.add_parser("check")
    cook = actions.add_parser("cook")
    cook.add_argument("--validator", type=Path, required=True)
    cook.add_argument("--profile", required=True)
    cook.add_argument("--device")
    cook.add_argument("--quality")
    arguments = parser.parse_args()
    try:
        root = arguments.project.resolve(strict=True)
        if arguments.choices and sys.version_info >= (3, 11):
            print(json.dumps(manifest_choices(root)))
        if arguments.action == "cook":
            cook_project(root, arguments.validator.resolve(), arguments.profile, arguments.device, arguments.quality)
        selection = read_selection(root)
        if not arguments.choices:
            print(json.dumps(selection, ensure_ascii=False))
    except (OSError, ValueError, SubprocessError, ToolingError, ImportError, RuntimeError) as error:
        print(str(error), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
