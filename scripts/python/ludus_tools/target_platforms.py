"""A project's recorded native target platforms: ``ludus.platforms.json``.

New projects record the platforms their creator chose (by default only the
host's) in this committed file beside ``ludus.project.json``. Generated CI
builds each one, and ``ludus project platforms`` and the Editor's Project
Settings change the list.

The choice lives in its own file, not in the descriptor, because readers of
``ludus.project.json`` reject unknown fields. A generated workflow runs the
project's pinned Ludus revision against the descriptor, and older Editors open
it, so a descriptor field would break both until every pin moved. A project
without this file predates it: tooling infers the platform from the preset.

The file is one bounded JSON object, version 1, with a nonempty ``platforms``
array in ``PLATFORMS`` order without repeats. Unknown fields are rejected. The
Editor's reader (``apps/editor/src/target_platforms.cpp``) gives the same
verdicts, except that Qt keeps the last of repeated field names.
"""
from __future__ import annotations

import json
from pathlib import Path
from typing import Any, Iterable, Optional

from .errors import INVALID_PROJECT, ToolingError

PLATFORMS_RELPATH = "ludus.platforms.json"
# Native target platforms in canonical order. Generated CI shares this vocabulary.
PLATFORMS = ("linux-x64", "macos-arm64", "macos-x64")
FORMAT_VERSION = 1
MAX_FILE_BYTES = 4 * 1024


def order_platforms(values: Iterable[str]) -> list[str]:
    """Return known ``values`` once each in ``PLATFORMS`` order; fail with ``InvalidProject`` on an unknown one."""
    values = list(values)
    for value in values:
        if value not in PLATFORMS:
            raise ToolingError(INVALID_PROJECT, f"unknown platform {value!r}; choose from {', '.join(PLATFORMS)}")
    return [platform for platform in PLATFORMS if platform in values]


def _invalid(message: str) -> ToolingError:
    return ToolingError(INVALID_PROJECT, f"{PLATFORMS_RELPATH}: {message}; correct it, choose the platforms "
                                         f"again in Project Settings, or delete the file to target the build "
                                         f"profile's platform")


def parse_platforms_bytes(data: bytes) -> list[str]:
    """Validate the file's bytes and return its platforms."""
    if len(data) > MAX_FILE_BYTES:
        raise _invalid(f"the file exceeds {MAX_FILE_BYTES} bytes")
    try:
        root: Any = json.loads(data.decode("utf-8"), object_pairs_hook=_unique_object)
    except (UnicodeDecodeError, ValueError) as exc:
        raise _invalid(f"not valid UTF-8 JSON with unique field names ({exc})") from exc
    if not isinstance(root, dict):
        raise _invalid("expected a JSON object")
    for key in root:
        if key not in ("version", "platforms"):
            raise _invalid(f"unknown field {key!r}")
    version = root.get("version")
    if isinstance(version, bool) or version != FORMAT_VERSION:
        raise _invalid(f"'version' must be {FORMAT_VERSION}")
    platforms = root.get("platforms")
    if (not isinstance(platforms, list) or len(platforms) == 0
            or any(not isinstance(item, str) for item in platforms)
            or platforms != [platform for platform in PLATFORMS if platform in platforms]):
        raise _invalid(f"'platforms' must list one or more of {', '.join(PLATFORMS)} once each, in that order")
    return list(platforms)


def _unique_object(pairs: list[tuple[str, Any]]) -> dict:
    result: dict = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"duplicate field {key!r}")
        result[key] = value
    return result


def serialize_platforms(platforms: Iterable[str]) -> str:
    """Return the file's canonical text for ``platforms`` (validated and put in order)."""
    ordered = order_platforms(platforms)
    if len(ordered) == 0:
        raise ToolingError(INVALID_PROJECT, "choose at least one target platform")
    return json.dumps({"version": FORMAT_VERSION, "platforms": ordered}, indent=2) + "\n"


def read_recorded_platforms(project_dir: Path) -> Optional[list[str]]:
    """Return the project's recorded platforms, or ``None`` when it has no ``ludus.platforms.json``."""
    path = Path(project_dir) / PLATFORMS_RELPATH
    if path.is_symlink() is False and path.exists() is False:
        return None
    if path.is_symlink() or path.is_file() is False:
        raise _invalid("expected a regular file")
    try:
        return parse_platforms_bytes(path.read_bytes())
    except OSError as exc:
        raise _invalid(f"cannot read the file ({exc})") from exc
