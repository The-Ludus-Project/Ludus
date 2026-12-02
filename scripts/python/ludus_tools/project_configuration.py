"""Read and publish a GameHost project's selected startup configuration."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import stat
import sys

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


def read_selection(root: Path) -> dict | None:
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
        if hashlib.sha256(read_file(root, root / name)).hexdigest() != digest:
            raise ValueError(f"{name} changed since cooking")


def launch_arguments(root: Path, arguments: list[str]) -> list[str]:
    """Keep authored argument order and append the project's checked GameHost inputs."""
    root = root.resolve()
    if read_selection(root) is None:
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


def cook_project(root: Path, validator: Path, profile: str, device: str | None, quality: str | None) -> None:
    # Only explicit Cook needs tomllib, the cooker or the matching native validator.
    sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools/configuration"))
    from cook import cook_startup, encode, publish
    from .buildlock import BuildTreeLock

    destination = root / STARTUP
    if any(path.is_symlink() for path in
           (destination, destination.parent, root / MANIFEST.parent, destination.parent / "configuration")):
        raise ValueError("Replace links at config, .ludus or the cooked destination with project-owned paths.")
    observed: dict[Path, str] = {}
    manifest = root / MANIFEST
    with BuildTreeLock(destination.parent / "configuration"):
        document = json.loads(cook_startup(manifest, destination, validator, profile, device, quality,
                                          observed=observed))
        inputs = {source.relative_to(root).as_posix(): digest for source, digest in sorted(observed.items())}
        document["selection"] = {"profile": profile, "device": device, "quality": quality, "inputs": inputs}
        publish(destination, encode(document), lambda: verify_inputs(root, inputs))


def main() -> int:
    from subprocess import SubprocessError
    from .errors import ToolingError

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("project", type=Path)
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
        if arguments.action == "cook":
            cook_project(root, arguments.validator.resolve(), arguments.profile, arguments.device, arguments.quality)
        selection = read_selection(root)
        print(json.dumps(selection, ensure_ascii=False))
    except (OSError, ValueError, SubprocessError, ToolingError) as error:
        print(str(error), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
