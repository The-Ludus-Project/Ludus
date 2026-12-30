"""Copy regional terrain source credits into a game package and refuse restricted datasets.

`terrain-sources/` holds one or more `terrain.source.json` descriptors written by
`tools/terrain-import/import_dtm.py` (either directly in `terrain-sources/` or inside
immediate subdirectories such as `terrain-sources/<region>/`). Each entry's source,
licence, attribution and redistribution status are checked before copying credits into
`licenses/Terrain/` alongside the engine notices. See
docs/modules/content/terrain.md#import-a-regional-elevation-survey.
"""
from __future__ import annotations

import json
from pathlib import Path

from .release_model import fail

DIRECTORY = "terrain-sources"
DESCRIPTOR_FILE = "terrain.source.json"
DESCRIPTOR_VERSION = 1
MAX_DESCRIPTOR_BYTES = 1024 * 1024
MAX_REGIONS = 64
PACKAGE_DIRECTORY = "licenses/Terrain"
CREDITS_FILE = "CREDITS.txt"
NOTICE_FILE = "NOTICE.txt"
ALLOWED_REDISTRIBUTION = frozenset({"permitted", "with_notice"})
REQUIRED_TEXT_FIELDS = ("source", "licence", "attribution", "sha256")
REQUIRED_SOURCES = ("fine", "surroundings")
OPTIONAL_SOURCES = ("cliffTexture",)
REPAIR = "update terrain.source.json via tools/terrain-import/import_dtm.py or remove restricted terrain data"


def _is_nonempty_string(value: object) -> bool:
    return isinstance(value, str) and bool(value.strip())


def _discover_descriptors(directory: Path) -> list[tuple[str, Path]]:
    found: list[tuple[str, Path]] = []
    direct = directory / DESCRIPTOR_FILE
    if direct.exists() or direct.is_symlink():
        if direct.is_symlink() or not direct.is_file():
            fail(f"{DIRECTORY}/{DESCRIPTOR_FILE} must be a regular file; {REPAIR}", "InvalidPackage")
        found.append(("default", direct))
    for child in sorted(directory.iterdir(), key=lambda entry: entry.name):
        if child.name == DESCRIPTOR_FILE:
            continue
        if child.is_symlink():
            fail(f"{DIRECTORY}/{child.name} must not be a symlink; {REPAIR}", "InvalidPackage")
        if not child.is_dir():
            continue
        descriptor_path = child / DESCRIPTOR_FILE
        if descriptor_path.exists() or descriptor_path.is_symlink():
            if descriptor_path.is_symlink() or not descriptor_path.is_file():
                fail(f"{DIRECTORY}/{child.name}/{DESCRIPTOR_FILE} must be a regular file; {REPAIR}", "InvalidPackage")
            found.append((child.name, descriptor_path))
    if len(found) > MAX_REGIONS:
        fail(f"{DIRECTORY} contains more than {MAX_REGIONS} regional terrain descriptors; {REPAIR}", "InvalidPackage")
    return found


def _validate_entry(label: str, entry: object, region: str) -> dict:
    if not isinstance(entry, dict):
        fail(f"{region}: terrain source '{label}' must be an object; {REPAIR}", "InvalidPackage")
    for field in REQUIRED_TEXT_FIELDS:
        if not _is_nonempty_string(entry.get(field)):
            fail(f"{region}: terrain source '{label}' is missing '{field}'; {REPAIR}", "InvalidPackage")
    redistribution = entry.get("redistribution", "with_notice")
    if not isinstance(redistribution, str) or redistribution not in ALLOWED_REDISTRIBUTION:
        fail(
            f"{region}: terrain source '{label}' ({entry['source']}) may not be redistributed "
            f"(redistribution={redistribution!r}); {REPAIR}",
            "InvalidPackage",
        )
    return entry


def _read_descriptor(region: str, path: Path) -> tuple[dict, list[tuple[str, dict]]]:
    if path.stat().st_size > MAX_DESCRIPTOR_BYTES:
        fail(f"{DIRECTORY}: {region}/{DESCRIPTOR_FILE} exceeds {MAX_DESCRIPTOR_BYTES} bytes; {REPAIR}", "InvalidPackage")
    try:
        document = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as error:
        fail(f"{region}/{DESCRIPTOR_FILE} is unreadable or invalid JSON ({error}); {REPAIR}", "InvalidPackage")
    if (not isinstance(document, dict) or type(document.get("version")) is not int
            or document["version"] != DESCRIPTOR_VERSION or not _is_nonempty_string(document.get("crs"))
            or type(document.get("datumOffsetMetres")) not in (int, float)):
        fail(f"{region}/{DESCRIPTOR_FILE} does not match schema version {DESCRIPTOR_VERSION}; {REPAIR}",
             "InvalidPackage")
    entries: list[tuple[str, dict]] = []
    for name in REQUIRED_SOURCES:
        entries.append((name, _validate_entry(name, document.get(name), region)))
    for name in OPTIONAL_SOURCES:
        if name in document:
            entries.append((name, _validate_entry(name, document[name], region)))
    return document, entries


def _format_region_credits(region: str, document: dict, entries: list[tuple[str, dict]]) -> str:
    lines = [
        f"Region: {region}",
        f"CRS: {document['crs']}",
        f"Datum offset (m): {document['datumOffsetMetres']}",
    ]
    for label, entry in entries:
        lines.extend([
            "",
            f"[{label}]",
            f"Attribution: {entry['attribution'].strip()}",
            f"Licence: {entry['licence'].strip()}",
            f"Source: {entry['source'].strip()}",
            f"SHA-256: {entry['sha256'].strip()}",
        ])
    return "\n".join(lines) + "\n"


def stage_terrain_credits(project: Path, payload: Path) -> bool:
    """Copy regional terrain credits into a package payload; return whether the project defines terrain sources."""
    directory = project / DIRECTORY
    if not directory.exists() and not directory.is_symlink():
        return False
    if directory.is_symlink() or not directory.is_dir():
        fail(f"{DIRECTORY} must be a folder in the project; {REPAIR}", "InvalidPackage")
    descriptors = _discover_descriptors(directory)
    if not descriptors:
        return False
    destination = payload / PACKAGE_DIRECTORY
    if destination.exists():
        fail(f"the game's install rules already write {PACKAGE_DIRECTORY}; install that folder elsewhere",
             "InvalidPackage")
    sections: list[str] = []
    region_payloads: list[tuple[str, str, Path]] = []
    for region, descriptor_path in descriptors:
        document, entries = _read_descriptor(region, descriptor_path)
        rendered = _format_region_credits(region, document, entries)
        sections.append(rendered)
        region_payloads.append((region, rendered, descriptor_path))
    destination.mkdir(parents=True, exist_ok=False)
    combined = "\n---\n\n".join(sections)
    (destination / CREDITS_FILE).write_text(combined, encoding="utf-8")
    for region, rendered, descriptor_path in region_payloads:
        region_dir = destination / region if region != "default" else destination
        region_dir.mkdir(parents=True, exist_ok=True)
        (region_dir / "LICENSE.txt").write_text(rendered, encoding="utf-8")
        # Copy the clean descriptor without any host paths.
        (region_dir / DESCRIPTOR_FILE).write_text(
            descriptor_path.read_text(encoding="utf-8"),
            encoding="utf-8",
        )
    notice_path = payload / NOTICE_FILE
    pointer = f"Terrain survey attributions are listed in {PACKAGE_DIRECTORY}/{CREDITS_FILE}.\n"
    if notice_path.is_file() and not notice_path.is_symlink():
        existing = notice_path.read_text(encoding="utf-8")
        if f"{PACKAGE_DIRECTORY}/{CREDITS_FILE}" not in existing:
            separator = "" if not existing or existing.endswith("\n") else "\n"
            notice_path.write_text(existing + separator + pointer, encoding="utf-8")
    return True
