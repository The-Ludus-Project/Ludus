"""Read-only project script metadata and explicit shared cook planning.

Loading never configures, builds, cooks, downloads or rewrites project settings.
The Editor adapter owns subprocess cancellation; this module supplies only paths.
"""
import json
import os
from pathlib import Path
import re
from . import behavior_cook as cook


# Installed host tools carry the host executable suffix (.exe on Windows).
TOOL_SUFFIX = '.exe' if os.name == 'nt' else ''
MAX_WORLD_PROBE_BYTES = 8 * 1024 * 1024


def has_world_bindings(root, relative_world, world_file=None):
    """Detect the opt-in before cooking; native World preparation owns document validation."""
    if world_file is not None:
        path = Path(world_file)
        if path.is_symlink() or not path.is_file():
            return False
    else:
        root = Path(root).resolve()
        path = (root / relative_world).resolve()
        if not path.is_relative_to(root):
            return False
    try:
        with path.open('rb') as world:
            data = world.read(MAX_WORLD_PROBE_BYTES + 1)
        if len(data) > MAX_WORLD_PROBE_BYTES:
            return False
        entities = json.loads(data).get('entities', [])
        return any(isinstance(entity, dict) and isinstance(entity.get('components'), dict)
                   and ('interactBehavior' in entity['components'] or 'flashlight' in entity['components']) for entity in entities)
    except (OSError, ValueError, TypeError, AttributeError, RecursionError):
        return False


def load(project):
    root = Path(project).resolve()
    path = root/'ludus.scripts.json'
    cook.require(path.is_file() and path.stat().st_size <= 65536, 'missing or oversized ludus.scripts.json')
    value = cook.read_json(path)
    cook.closed(value, ('version', 'name', 'contract', 'package'))
    cook.integer(value['version'], 1, 1)
    cook.require(type(value['name']) is str and re.fullmatch('[A-Za-z][A-Za-z0-9_]{0,63}',value['name']), 'invalid cook target name')
    for key in ('contract', 'package'):
        relative = value[key]
        cook.require(type(relative) is str and not Path(relative).is_absolute(), 'project-relative script metadata required')
        selected = (root/relative).resolve()
        cook.require(selected.is_relative_to(root) and selected.is_file() and selected.stat().st_size <= 131072, 'script metadata escapes project or is missing')
        value[key] = selected
    return value


def arguments(project, build, sdk):
    value = load(project)
    resource = Path(sdk)/'share/Ludus/behavior'
    tools = {'contract':value['contract'],'package':value['package'],'output':Path(build)/value['name'],
             'profile':resource/'profile.json','compiler':resource/('bin/luau-compile'+TOOL_SUFFIX),
             'analyzer':resource/('bin/luau-analyze'+TOOL_SUFFIX)}
    cook.require((resource/'behavior_cook.py').is_file() and (resource/'behavior_graph.py').is_file(), 'Behavior SDK cook modules missing')
    for key in ('profile','compiler','analyzer'):
        cook.require(tools[key].is_file(), 'Behavior SDK host tools missing; explicitly install/prepare the optional component')
    # Pass the catalog only to a contract that names assets: the cook of an earlier project SDK has no such option.
    if b'"AssetRef"' in value['contract'].read_bytes():
        tools['catalog'] = Path(project).resolve()/'assets/catalog.json'
    return [argument for key,value in tools.items() for argument in ('--'+key,str(value))]


def cooked_package(output):
    """Return the paired cook's current package within its immutable output directory."""
    output = Path(output).resolve()
    pointer = cook.read_json(output / 'current.json')
    key = pointer.get('key', '')
    cook.require(isinstance(key, str) and re.fullmatch('[0-9a-f]{64}', key), 'invalid current script cook')
    artifact = output / key / 'behavior.lupack'
    cook.require(artifact.is_file() and artifact.resolve().is_relative_to(output), 'cooked Behavior package is missing')
    return artifact
