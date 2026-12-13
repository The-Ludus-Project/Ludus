"""Verify that saved Worlds can find their cooked assets in a project checkout."""
from __future__ import annotations

import os
from collections.abc import Iterator
from pathlib import Path

from .behavior_workspace import MAX_WORLD_PROBE_BYTES
from .errors import INVALID_PROJECT, ToolingError
from .operations import locate_project
from .package_verify import file_digest
from .release_model import DIGEST, json_bytes

CATALOG = "assets/catalog.json"
# SceneCook owns this encoded catalog limit in ludus/content/scene_cook/limits.h.
MAX_CATALOG_BYTES = 64 * 1024 * 1024
REPAIR = ("Restore the cooked catalog and object files from source control, or run the project's asset "
          "cook before this check. Keep required cooked files out of ignore rules when checking them in.")


def _read(root: Path, relative: str, limit: int) -> dict:
    path = (root / relative).resolve()
    if not path.is_relative_to(root) or not path.is_file():
        raise ValueError(f"Missing or external file {relative}")
    with path.open("rb") as stream:
        return json_bytes(stream.read(limit + 1), relative, maximum=limit)


def _world_paths(root: Path) -> Iterator[str]:
    # These are the same folder exclusions as Project Explorer. In generated CI,
    # this also skips the pinned engine checkout under out/.
    for directory, folders, files in os.walk(root, followlinks=False):
        folders[:] = sorted(name for name in folders if not name.startswith(".")
                            and name not in ("out", "build", "node_modules"))
        for name in sorted(files):
            path = Path(directory) / name
            if not name.startswith(".") and name.endswith(".world.json") and not path.is_symlink():
                yield path.relative_to(root).as_posix()


def _scene_slot(entity: dict):
    """An entity's imported mesh slot: a legacy `scene` member, or a default World's canonical Renderable whose
    mesh is an imported resource ID (World asset IDs contain no slash). None for any other entity."""
    placement = entity.get("scene")
    if placement is not None:
        return placement
    components = entity.get("components", {})
    renderable = components.get("renderable") if isinstance(components, dict) else None
    if isinstance(renderable, dict) and str(renderable.get("mesh", "")).startswith("mesh/"):
        return renderable
    return None


def _world_resources(world: dict) -> set[str]:
    scene = world.get("scene", {})
    imports = scene.get("imports", [])
    mappings = scene.get("material_mappings", {})
    if not isinstance(imports, list) or not isinstance(mappings, dict):
        raise ValueError("Invalid World scene imports or material mappings")
    resources = list(imports)
    for entity in world.get("entities", []):
        placement = _scene_slot(entity)
        if placement is None:
            continue
        mesh, material = placement["mesh"], placement["material"]
        provider = placement.get("project_brdf")
        resolved = provider["material"] if provider is not None else mappings.get(material, material)
        resources.extend((mesh, material, resolved))
    if any(not isinstance(resource, str) or not resource for resource in resources):
        raise ValueError("Invalid World scene resource ID")
    return set(resources)


def _check_artifacts(root: Path, required: set[str], resources: dict, verified: set[str]) -> None:
    pending = sorted(required, reverse=True)
    while pending:
        resource = pending.pop()
        if resource in verified:
            continue
        record = resources.get(resource)
        if not isinstance(record, dict):
            raise ValueError(f"Missing cooked resource {resource} in {CATALOG}")
        relative = record.get("path")
        if not isinstance(relative, str) or not relative:
            raise ValueError(f"Invalid cooked artifact path for {resource}")
        artifact = (root / relative).resolve()
        if not artifact.is_relative_to(root) or not artifact.is_file():
            raise ValueError(f"Missing or external cooked artifact for {resource} at {relative}")
        if artifact.stat().st_size != record.get("bytes") or file_digest(artifact) != record.get("sha256"):
            raise ValueError(f"Cooked artifact digest or size mismatch for {resource} at {relative}")
        dependencies = record.get("dependencies")
        keys = record.get("dependency_keys")
        if (not isinstance(dependencies, list) or not isinstance(keys, dict)
                or any(not isinstance(child, str) for child in dependencies)
                or set(dependencies) != keys.keys()):
            raise ValueError(f"Invalid cooked dependency bindings for {resource}")
        for child in dependencies:
            child_record = resources.get(child)
            if not isinstance(child_record, dict):
                raise ValueError(f"Missing cooked dependency {child} required by {resource}")
            key = keys[child]
            if not isinstance(key, str) or not DIGEST.fullmatch(key) or child_record.get("key") != key:
                raise ValueError(f"Cooked dependency revision mismatch for {child} required by {resource}")
        verified.add(resource)
        pending.extend(reversed(dependencies))


def check_world_assets(project: Path) -> list[str]:
    """Report missing or mismatched cooked scene artifacts without preparing a renderer or writing files."""
    root = locate_project(project).project_dir.resolve()
    worlds = list(_world_paths(root))
    resources = None
    errors = []
    verified = set()
    for world in worlds:
        try:
            required = _world_resources(_read(root, world, MAX_WORLD_PROBE_BYTES))
            if not required:
                continue
            if resources is None:
                catalog = _read(root, CATALOG, MAX_CATALOG_BYTES)
                resources = catalog.get("resources")
                if not isinstance(resources, dict):
                    resources = None
                    raise ValueError(f"Invalid cooked scene catalog at {CATALOG}")
            # Keep a failed World from leaving partially validated ancestors in the cache.
            candidate = verified.copy()
            _check_artifacts(root, required, resources, candidate)
            verified = candidate
        except ToolingError as error:
            errors.append(f"{world}: {error.message}")
        except (OSError, KeyError, AttributeError, TypeError, ValueError, RuntimeError) as error:
            errors.append(f"{world}: {error}")
    if errors:
        raise ToolingError(INVALID_PROJECT, "\n".join((*errors, REPAIR)))
    return worlds
