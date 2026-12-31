"""RG0 bounded graph documents and deterministic, contract-only serial plans.

This offline backend has no Qt, engine, shader compiler or GPU dependency. It is
shared by the installed CLI and future editor. Plans are diagnostics, not RHI
commands or shader packages; RG1/RG2 own those integrations.

Thanks to Donald Revie, "Designing a Data-Driven Renderer", GPU Pro 3, V.4,
sections 4.4-4.8, and Arseny Kapoulkine, "Writing an Efficient Vulkan Renderer",
GPU Zen 2, IV.4, sections 4.4-4.6: separate representation/context and enumerate
complete authored techniques. This original implementation uses explicit ports,
resource versions and immutable build inputs, not their object/context stacks.
See docs/architecture/render-graph-authoring.md for contracts and departures.
"""

from __future__ import annotations

from dataclasses import dataclass, replace
import hashlib
import json
from pathlib import Path
import re
import sys

from .errors import ToolingError
from .render_graph_diagnostics import DiagnosticBatch, SourceLocations, make_error
from . import render_graph_options as options
from . import render_graph_endpoints as endpoints
from . import render_graph_pipeline as pipeline
from . import render_graph_buffers as buffers
from . import render_graph_scene as scene_bundle
from . import render_graph_domains as domains
from . import render_graph_ray as ray
from . import render_graph_compute as compute
from . import render_graph_upscale as upscale
from . import render_graph_quality as quality
from . import render_graph_sizes as sizes
from . import render_graph_layout as layout_policy

PLAN_VERSION = 1
MAX_ASSET_BYTES = 128 * 1024
MAX_TOTAL_BYTES = 2 * 1024 * 1024
MAX_ASSETS = 32
GRAPH_SOURCE_REPAIR = ("Remove Subgraph nodes whose library graphs the package no longer needs (in the editor, "
                       "right-click each one on the canvas and choose Delete Subgraph and Library, which also "
                       "deletes the library and the shaders only it uses) and try again.")
MAX_DEPTH = 8
MAX_CONFIGURATIONS = 8
MAX_NODES = 128
MAX_EDGES = 512
MAX_EXPANDED_NODES = 1024
MAX_PASSES = 256
MAX_TARGET_EXTENT = 16384
MAX_ACCUMULATION_SAMPLES = 4096
MAX_SWITCH_INPUTS = 8
MIN_TONE_MAPPING_EXPOSURE = 0.01
MAX_TONE_MAPPING_EXPOSURE = 64
# ToneMap display curves; mirrors render_graph_format::DisplayCurve. Absent selects Reinhard.
TONE_MAPPING_CURVES = ("Reinhard", "PbrNeutral")
# Antialias modes in code order; mirrors render_graph_format::SpatialAntialiasing and the viewport's SpatialAntialiasing.
ANTIALIASING_MODES = ("Off", "Fast", "Balanced")
TYPES = ("Scene", "View", "ColorTexture", "DepthTexture")
TEXTURES = TYPES[2:]
MODES = ("ColorAndDepth", "DepthOnly")
# Authored material families; each selects its own explicitly declared technique set.
MATERIALS = {"DefaultOpaque": "DefaultStaticOpaque", "DefaultMasked": "DefaultStaticMasked"}
FORMATS = {"ColorTexture": ("RGBA8Unorm", "RGBA16Float"), "DepthTexture": ("Depth32Float",)}
IDENTIFIER = re.compile(r"[A-Za-z][A-Za-z0-9_-]{0,62}\Z")


def _fail(code, where, message, **details):
    raise make_error(code, where, message, **details)


def _require(condition, code, where, message, **details):
    if not condition:
        _fail(code, where, message, **details)


def _keys(value, required, where, optional=()):
    _require(type(value) is dict, "Schema", where, "object required")
    _require(all(type(key) is str for key in value), "Schema", where, "field names must be strings")
    missing = set(required) - value.keys()
    unknown = value.keys() - set(required) - set(optional)
    _require(not missing and not unknown, "Schema", where,
             f"missing fields {sorted(missing)}; unknown fields {sorted(unknown)}")


def _identifier(value, where):
    _require(type(value) is str and IDENTIFIER.fullmatch(value) is not None,
             "Schema", where, "identifier must be 1..63 ASCII identifier characters")
    return value


def _enum(value, choices, where):
    _require(type(value) is str and value in choices, "Schema", where,
             f"expected one of {', '.join(choices)}")


def _boolean(value, where):
    _require(type(value) is bool, "Schema", where, "Boolean required")


def _integer(value, low, high, where):
    _require(type(value) is int and low <= value <= high, "Capacity", where,
             f"integer must be in [{low}, {high}]")


def _list(value, maximum, where):
    _require(type(value) is list and len(value) <= maximum, "Capacity", where,
             f"array with at most {maximum} entries required")


def _endpoint(value, where):
    _require(type(value) is str and value.count(".") == 1,
             "Schema", where, "endpoint must be node.port (input.port for an interface)")
    node, port = value.split(".")
    _identifier(node, where)
    # Derived members preserve every valid declared bundle ID, including 63-byte names.
    suffix = next(("_" + part for part in scene_bundle.PARTS if port.endswith("_" + part)), "")
    _identifier(port[:-len(suffix)] if suffix and len(port) > 63 else port, where)
    return node, port


def _ports(values, where, source, config_index, diagnostics, outputs=False, version=1):
    _list(values, 8, where)
    claimed = set()
    choices = TEXTURES if outputs else TYPES
    if version == 2:
        choices = ((*pipeline.RESOURCE_TYPES, 'RenderSize', 'Scene', *scene_bundle.TYPES.values())
                   if outputs else (*pipeline.INPUT_TYPES, 'RenderSize'))
    for port_index, port in enumerate(values):
        _keys(port, ("id", "type", "source", "required") if outputs else ("id", "type"), where)
        _identifier(port["id"], where)
        _require(port["id"] not in claimed, "DuplicateIdentity", where, port["id"])
        claimed.add(port["id"])
        if type(port['type']) is not str or port['type'] not in choices:
            field = 'outputs' if outputs else 'inputs'
            path = ('configurations', config_index, field, port_index, 'type')
            diagnostics.add(make_error('Schema', where, f"{field} port '{port['id']}' requires one of {', '.join(choices)}.",
                                       field=field, port=port['id'], expected=', '.join(choices),
                                       actual=port['type'] if isinstance(port['type'], str) else type(port['type']).__name__, repair='Choose a supported port type.',
                                       sites=[(source, path, 'Port type')], group=f'{field}[].type'))
        if outputs:
            _endpoint(port["source"], where)
            _boolean(port["required"], where)


def _validate_size(extent, where):
    if type(extent) is dict:
        _keys(extent, {'reference', 'scale'}, where)
        _enum(extent['reference'], ('View',), where)
        _validate_extent(extent['scale'], where)
    else:
        _validate_extent(extent, where)


def _validate_extent(extent, where):
    _require(type(extent) is list and len(extent) == 2,
             'Schema', where, 'extent must contain width and height in pixels')
    for size in extent:
        _integer(size, 1, MAX_TARGET_EXTENT, where)


def _validate_node(node, where):
    _require(type(node) is dict, "Schema", where, "node object required")
    kind = node.get("kind")
    if "enabled" in node:
        _boolean(node["enabled"], where)
        # The switch belongs to the graph, outside each kind's strict field schema.
        node = {key: value for key, value in node.items() if key != "enabled"}
    if kind in sizes.KINDS:
        sizes.validate(node, where, sys.modules[__name__])
        return
    if kind == 'Upscale':
        upscale.validate(node, where, sys.modules[__name__])
        return
    if kind == 'StructuredBuffer':
        buffers.validate_node(node, where, sys.modules[__name__])
        return
    if kind in pipeline.KINDS:
        pipeline.validate(node, where, sys.modules[__name__])
        return
    _enum(kind, ("Scene", "Camera", "Target", "Buffer", "Raster", "Switch", "Accumulate", "ToneMap", "Denoise", "Antialias", "Subgraph", "Export", "Present"), where)
    fields = {"id", "kind"}
    if kind == "Switch":
        fields |= {"input_count", "selected"}
    elif kind == "Denoise":
        fields.add("quality")
    elif kind == "Accumulate":
        fields.add("samples")
    elif kind == "ToneMap":
        fields.add("exposure")
        if "curve" in node:
            fields.add("curve")
    elif kind == "Antialias":
        fields.add("mode")
    elif kind == "Camera":
        fields |= {"active", "role", "target_type"}
    elif kind == "Buffer":
        if "shader_struct" in node:
            fields.add("shader_struct")
        else:
            fields |= ({"bytes_per_pixel", "extent"} if "bytes_per_pixel" in node else {"bytes"})
    elif kind == "Target":
        fields |= {"type", "format", "extent", "samples", "imported", "initialized", "presentation"}
    elif kind == "Raster":
        fields |= {"mode", "vertex_layout", "material", "depth_load", "depth_store"}
        if node.get("mode") == "ColorAndDepth":
            fields |= {"color_load", "color_store"}
    elif kind == "Subgraph":
        fields |= {"asset", "configuration"}
    elif kind == "Export":
        fields |= {"type"}
    _keys(node, fields, where, ("overrides",) if kind == "Subgraph" else ("domains",) if kind == "Scene" else ())
    _identifier(node["id"], where)
    _require(node["id"] != "input", "Schema", where, "input is reserved for interface ports")
    if kind == "Scene":
        if "domains" in node:
            domains.validate(node["domains"], where + "/domains", sys.modules[__name__])
    elif kind == "Switch":
        _integer(node["input_count"], 2, MAX_SWITCH_INPUTS, where + "/input_count")
        _integer(node["selected"], 1, node["input_count"], where + "/selected")
    elif kind == "Denoise":
        _enum(node["quality"], tuple(quality.QUALITY_CODES), where + "/quality")
    elif kind == "Accumulate":
        _integer(node["samples"], 1, MAX_ACCUMULATION_SAMPLES, where)
    elif kind == "ToneMap":
        exposure = node["exposure"]
        _require(type(exposure) in (int, float) and MIN_TONE_MAPPING_EXPOSURE <= exposure <= MAX_TONE_MAPPING_EXPOSURE,
                 "Capacity", where, f"exposure must be a finite multiplier in [{MIN_TONE_MAPPING_EXPOSURE}, {MAX_TONE_MAPPING_EXPOSURE}]")
        if "curve" in node:
            _enum(node["curve"], TONE_MAPPING_CURVES, where + "/curve")
    elif kind == "Antialias":
        _enum(node["mode"], ANTIALIASING_MODES, where + "/mode")
    elif kind == "Camera":
        _boolean(node["active"], where)
        _enum(node["role"], ("Presentation", "Offscreen"), where)
        _enum(node["target_type"], TEXTURES, where)
        _require(node["role"] != "Presentation" or node["target_type"] == "ColorTexture",
                 "TypeMismatch", where, "a presentation camera requires a color target")
    elif kind == "Buffer":
        if 'shader_struct' in node:
            record = node['shader_struct']
            _keys(record, ('source', 'type', 'count'), where, ('access', 'world_data', 'external_input'))
            if 'access' in record:
                _enum(record['access'], ('Structured', 'PackedWords'), where + '/shader_struct/access')
            source = record['source']
            _require(type(source) is str and source.endswith(('.slang', '.luslh')) and
                     not any(character in source for character in ('\\', ':', '"', '\0', '\n', '\r')),
                     'Source', where, 'select a package-relative .slang or .luslh file for the buffer struct')
            relative = Path(source)
            _require(not relative.is_absolute() and '..' not in relative.parts and relative.as_posix() == source,
                     'Source', where, 'the struct file must be inside the graph package')
            if 'world_data' in record:
                _boolean(record['world_data'], where + '/shader_struct/world_data')
                _require(not record['world_data'] or (source.endswith('.luslh') and not buffers.is_native_record(record)),
                         'Schema', where, 'World Data needs a shared .luslh record with PackedWords access.')
            if 'external_input' in record:
                buffers.validate_external_declaration(record, where + '/shader_struct', sys.modules[__name__])
            name = _identifier(record['type'], where)
            _require('-' not in name, 'Schema', where, 'enter a shader struct identifier')
            _integer(record['count'], 1, ray.MAX_BUFFER_BYTES, where)
        elif 'bytes_per_pixel' in node:
            _integer(node['bytes_per_pixel'], ray.BUFFER_WORD_BYTES, ray.MAX_BUFFER_PIXEL_BYTES, where)
            _require(node['bytes_per_pixel'] % ray.BUFFER_WORD_BYTES == 0 and node['extent'] == 'RenderSize',
                     'Capacity', where, 'pixel buffers require RenderSize and a stride multiple of 16')
        else:
            _integer(node['bytes'], ray.BUFFER_WORD_BYTES, ray.MAX_BUFFER_BYTES, where)
            _require(node['bytes'] % ray.BUFFER_WORD_BYTES == 0, 'Capacity', where,
                     'persistent buffer byte size must be a multiple of 16')
    elif kind == "Target":
        _enum(node["type"], TEXTURES, where)
        _enum(node["format"], FORMATS[node["type"]], where)
        if node['extent'] != 'RenderSize':
            _validate_extent(node['extent'], where)
        _integer(node["samples"], 1, 1, where)
        for flag in ("imported", "initialized", "presentation"):
            _boolean(node[flag], where)
        _require(not node["initialized"] or node["imported"], "Initialization", where,
                 "only an imported target may declare existing initialized contents")
        _require(not node["presentation"] or
                 (node["imported"] and node["type"] == "ColorTexture"),
                 "TypeMismatch", where, "presentation requires an imported color target")
    elif kind == "Raster":
        _enum(node["mode"], MODES, where)
        _enum(node["vertex_layout"], ("RendererStatic",), where)
        _enum(node["material"], tuple(MATERIALS), where)
        for aspect in ("depth", "color") if node["mode"] == "ColorAndDepth" else ("depth",):
            _enum(node[aspect + "_load"], ("Clear", "Load", "Discard"), where)
            _enum(node[aspect + "_store"], ("Store", "Discard"), where)
    elif kind == "Subgraph":
        _require(type(node["asset"]) is str and 0 < len(node["asset"]) <= 255,
                 "Schema", where, "package-relative asset path required")
        _identifier(node["configuration"], where)
    elif kind == "Export":
        _enum(node["type"], TEXTURES, where)


def _validate_document(value, where):
    _keys(value, ("version", "id", "default", "configurations"), where, ("light_transport",))
    _require(type(value["version"]) is int and value["version"] in (1, 2),
             "Version", where, "render graph document version 1 or 2 required")
    _identifier(value["id"], where)
    _identifier(value["default"], where)
    _list(value["configurations"], MAX_CONFIGURATIONS, where)
    claimed = set()
    diagnostics = DiagnosticBatch()
    for config_index, config in enumerate(value["configurations"]):
        _keys(config, ("id", "inputs", "outputs", "nodes", "edges"), where, ("layout", "options", "script_endpoints"))
        _identifier(config["id"], where)
        _require(config["id"] not in claimed, "DuplicateIdentity", where, config["id"])
        claimed.add(config["id"])
        location = where + "#" + config["id"]
        if "script_endpoints" in config:
            endpoints.validate(config["script_endpoints"], location, sys.modules[__name__])
        options.validate(config.get("options", []), {}, location, sys.modules[__name__])
        _ports(config["inputs"], location, where, config_index, diagnostics, version=value["version"])
        _ports(config["outputs"], location, where, config_index, diagnostics, outputs=True, version=value["version"])
        _list(config["nodes"], MAX_NODES, location)
        _list(config["edges"], MAX_EDGES, location)
        nodes = set()
        for node in config["nodes"]:
            _require(type(node) is dict, "Schema", location, "node object required")
            _require(value["version"] == 2 or node.get("kind") not in (*pipeline.KINDS, "StructuredBuffer", "Upscale"),
                     "Version", location, "pipeline, structured buffer and upscaling nodes require document version 2")
            _require(value['version'] == 2 or (node.get('kind') not in sizes.KINDS and node.get('extent') != 'RenderSize'),
                     'Version', location, 'shared render sizes require document version 2')
            _validate_node(node, location + "/" + str(node.get("id", "node"))
                           if node.get("kind") in (*pipeline.KINDS, *sizes.KINDS, 'Buffer', 'StructuredBuffer', 'Upscale') else location)
            _require(node["id"] not in nodes, "DuplicateIdentity", location, node["id"])
            nodes.add(node["id"])
        for edge in config["edges"]:
            _keys(edge, ("from", "to"), location)
            _endpoint(edge["from"], location)
            _endpoint(edge["to"], location)
        if "layout" in config:
            layout = config["layout"]
            _keys(layout, ("positions",), location, ("frames", "routes"))
            layout_policy.validate_frames(layout.get("frames", []), location, sys.modules[__name__])
            layout_policy.validate_routes(layout.get("routes", []), config, location, sys.modules[__name__])
            _list(layout["positions"], MAX_NODES, location)
            placed = set()
            for item in layout["positions"]:
                _keys(item, ("node", "x", "y"), location)
                _require(type(item["node"]) is str and item["node"] in nodes
                         and item["node"] not in placed, "Schema", location, "invalid layout node")
                placed.add(item["node"])
                for coordinate in ("x", "y"):
                    _integer(item[coordinate], -layout_policy.MAX_COORDINATE, layout_policy.MAX_COORDINATE, location)
    diagnostics.raise_if_any()
    _require(value["default"] in claimed, "Configuration", where, "default configuration is missing")
    if "light_transport" in value:
        location = where + ".light_transport"
        transport = value["light_transport"]
        _keys(transport, ("rgb", "wave"), location)
        for configuration in transport.values():
            _identifier(configuration, location)
        _require(transport["rgb"] != transport["wave"] and all(name in claimed for name in transport.values()),
                 "Configuration", location, "assign RGB and Wave to two distinct configurations in this graph")


def canonical_asset(value):
    """Serialize a locally schema-checked versioned asset; imports need closure validation.

    Returns UTF-8 bytes without mutating the caller's document. Rejects oversized
    sources and unknown fields. Does not write files or resolve resource bindings.
    """
    _validate_document(value, "document")
    data = (json.dumps(value, sort_keys=True, indent=2, ensure_ascii=True) + "\n").encode()
    _require(len(data) <= MAX_ASSET_BYTES, "Capacity", "document", "asset exceeds 128 KiB")
    return data


def _read(path):
    try:
        with path.open("rb") as stream:
            data = stream.read(MAX_ASSET_BYTES + 1)
    except (OSError, ValueError) as error:
        _fail("Source", str(path), str(error))
    _require(len(data) <= MAX_ASSET_BYTES, "Capacity", str(path), "asset exceeds 128 KiB")
    return data


def _resolve(path, where):
    try:
        return Path(path).resolve()
    except (OSError, RuntimeError, ValueError) as error:
        _fail("Source", where, str(error))


def _parse(data, where):
    def unique(pairs):
        result = {}
        for key, value in pairs:
            _require(key not in result, "Schema", where, f"duplicate JSON field {key}")
            result[key] = value
        return result

    def constant(value):
        _fail("Schema", where, f"nonfinite JSON constant {value}")

    try:
        value = json.loads(data.decode("utf-8"), object_pairs_hook=unique, parse_constant=constant)
    except (ValueError, UnicodeError, RecursionError) as error:
        _fail("Schema", where, str(error))
    _validate_document(value, where)
    return value


def _configuration(asset, identity, where):
    for config in asset["configurations"]:
        if config["id"] == identity:
            return config
    _fail("Configuration", where, f"configuration {identity} is not declared by {asset['id']}")


def _switch_input(node):
    return f"input{node['selected']}"


def _bypass_input(node, ports, output, consumer, where):
    """Select a declared pair, never another branch or the first connected wire."""
    inputs, outputs = ports
    kind = node['kind']
    if kind in pipeline.KINDS:
        return next(port['target'] for port in node['outputs'] if port['id'] == output)
    if kind == 'Upscale':
        # The destination is storage, not the image to display without scaling.
        return 'color'
    output_type = outputs[output]
    matches = [name for name, value in inputs.items() if value == output_type]
    if output in matches:
        return output
    if len(matches) == 1:
        return matches[0]
    reason = ('ambiguous inputs ' + ', '.join(matches)) if matches else 'no matching input'
    repair = f"Enable '{node['id']}' or reconnect {consumer} to another {output_type} output."
    _fail('UnboundOutput', where,
          f"Disabled node '{node['id']}' cannot supply {output} ({output_type}) to {consumer} "
          f"because it has {reason}. {repair}", port=output, direction='output',
          expected=f'one matching {output_type} input', actual=reason, repair=repair)


def _locate_one(error, library, instances=None):
    """Map a validator location to its authored package-relative owner.

    Locations are package-relative source labels optionally followed by
    `#configuration` and `/node`, or expanded instance paths recorded by the
    compiler. The result names the source, configuration, node and nested
    instance path when known; absolute machine paths are never returned.
    """
    if getattr(error, "location", None) is not None:
        return error
    where = getattr(error, "where", None)
    if type(where) is not str:
        return error
    location = {}
    labels = sorted({library.label(p) for p in library.attempted}, key=len, reverse=True)
    if instances:
        prefix = max((key for key in instances if where == key or where.startswith(key + "/")),
                     key=len, default=None)
        if prefix is not None:
            source, configuration, nodes = instances[prefix]
            location = {"source": source, "configuration": configuration, "instance": where}
            remainder = where[len(prefix) + 1:].split("/")[0] if where != prefix else ""
            if remainder in nodes:
                location["node"] = remainder
    if not location:
        candidate = where
        try:
            path = Path(where)
            if path.is_absolute() and path.resolve().is_relative_to(library.root):
                candidate = library.label(path.resolve())
        except (OSError, RuntimeError, ValueError):
            pass
        for label in labels:
            if candidate == label or candidate.startswith(label + "#") or candidate.startswith(label + "/"):
                location["source"] = label
                remainder = candidate[len(label):]
                if remainder.startswith("#"):
                    configuration, _, node = remainder[1:].partition("/")
                    location["configuration"] = configuration
                else:
                    node = remainder[1:]
                if node:
                    location["node"] = node.split("/")[0]
                break
    if location:
        error.location = location
    return error


def _locate(error, library, instances=None):
    records = []
    sources = {}
    for issue in getattr(error, 'issues', [error]):
        _locate_one(issue, library, instances)
        location = {**(issue.location or {}), **getattr(issue, 'target', {})}
        if location:
            issue.location = location
        sites = []
        for label, path, title in getattr(issue, 'sites', ()):
            if label not in sources:
                sources[label] = SourceLocations(library.bytes[library.root / label])
            sites.append(sources[label].site(label, path, title))
        record = {'code': issue.code, 'severity': getattr(issue, 'severity', 'error'), 'message': issue.message,
                  'location': location, **getattr(issue, 'details', {})}
        if sites:
            record['sites'] = sites
        if getattr(issue, 'group', None):
            record['group'] = issue.group
        records.append(record)
    error.diagnostics = records
    return error


def _lower_pipeline(node, where):
    if node['kind'] == 'ComputePipeline':
        if pipeline.is_scene_compute(node) and any(shader['stage'] in ray.STAGES for shader in node['shaders']):
            return compute.lower(node, where, sys.modules[__name__])
        _require(any(shader['stage'] == 'compute' for shader in node['shaders']),
                 'IncompletePipeline', where,
                 'ComputePipeline is missing its compute shader. Add that stage in Shaders and assign a build-manifest program ID.',
                 field='shaders', expected='compute shader', actual='no compute stage',
                 repair='Add a compute stage in Shaders and assign a build-manifest program ID.')
        if pipeline.is_scene_compute(node):
            return compute.lower(node, where, sys.modules[__name__])
        _fail('Capability', where, 'ComputePipeline execution without a Scene input is not supported by the current graph build profile. '
              'Add a Scene input for a scene compute pass, keep it as a saved draft, or use a GraphicsPipeline '
              'with supported vertex/fragment programs for preview.',
              expected='scene compute, supported graphics or triangle ray profile', actual='ComputePipeline without Scene input',
              repair='Add a Scene input for a scene compute pass, or keep this compute pipeline as an unused draft.')
    return (ray.lower(node, where, sys.modules[__name__]) if node['kind'] == 'RayTracingPipeline'
            else pipeline.lower_graphics(node, where, sys.modules[__name__]))


class _Library:
    def __init__(self, root):
        self.root = _resolve(root, str(root))
        self.assets = {}
        self.bytes = {}
        self.identities = {}
        self.active = []
        self.attempted = set()
        self.total = 0
        self.effects = {}

    def inside(self, relative, where):
        _require(type(relative) is str and relative and "\\" not in relative and ":" not in relative,
                 "Source", where, "imports must use package-relative POSIX paths")
        path = Path(relative)
        _require(not path.is_absolute() and ".." not in path.parts,
                 "Source", where, "import escapes the graph package")
        resolved = _resolve(self.root / path, where)
        _require(resolved.is_relative_to(self.root), "Source", where, "import symlink escapes the package")
        return resolved

    def label(self, path):
        return path.relative_to(self.root).as_posix()

    def load(self, path):
        _require(path.is_relative_to(self.root), "Source", str(path), "source must be inside the package")
        where = self.label(path)
        _require(path not in self.active, "Recursion", where,
                 "recursive graph import: " + " -> ".join(self.label(p) for p in [*self.active, path]))
        if path in self.assets:
            return self.assets[path]
        _require(len(self.active) < MAX_DEPTH, "Capacity", where,
                 f"subgraphs nest {len(self.active) + 1} levels deep, more than the {MAX_DEPTH} levels one graph may "
                 "import. Flatten a nested Subgraph by moving its nodes into its parent configuration.")
        _require(len(self.assets) < MAX_ASSETS, "Capacity", where,
                 f"the graph already imports {len(self.assets)} graph documents, the most one package may "
                 f"({MAX_ASSETS}). {GRAPH_SOURCE_REPAIR}")
        self.attempted.add(path)
        data = _read(path)
        self.total += len(data)
        _require(self.total <= MAX_TOTAL_BYTES, "Capacity", where,
                 f"the imported graph documents total {self.total} bytes, more than one package may "
                 f"({MAX_TOTAL_BYTES}). {GRAPH_SOURCE_REPAIR}")
        # Keep the authored graph intact for structural checks and instance options.
        self.bytes[path] = data
        asset = _parse(data, where)
        _require(asset["id"] not in self.identities, "DuplicateIdentity", where,
                 f"asset identity {asset['id']} is already owned by another file")
        self.identities[asset["id"]] = path
        self.assets[path] = asset
        self.active.append(path)
        try:
            for config in asset["configurations"]:
                for node in config["nodes"]:
                    if node["kind"] == "Subgraph":
                        child = self.load(self.inside(node["asset"], where))
                        _configuration(child, node["configuration"], where + "/" + node["id"])
        finally:
            self.active.pop()
        return asset

    def reachable(self, path):
        """Return {file label: [configuration ids]} for the root configurations of the
        loaded asset at path and every configuration their Subgraph nodes import.

        load() validates every configuration of an imported file, but only these are
        planned; an imported file's unreferenced configurations are absent.
        """
        reached = {}
        pending = [(path, config["id"]) for config in self.assets[path]["configurations"]]
        while pending:
            source, identity = pending.pop()
            label = self.label(source)
            if identity in reached.setdefault(label, []):
                continue
            reached[label].append(identity)
            for node in _configuration(self.assets[source], identity, label)["nodes"]:
                if node["kind"] == "Subgraph":
                    pending.append((self.inside(node["asset"], label), node["configuration"]))
        return {label: sorted(identities) for label, identities in sorted(reached.items())}

    def node_ports(self, node):
        kind = node["kind"]
        if kind == "Upscale":
            return upscale.input_ports(node), {"color": "ColorTexture"}
        if kind in pipeline.KINDS:
            return (scene_bundle.ports({p["id"]: p["type"] for p in node["inputs"]}),
                    {p["id"]: p["type"] for p in node["outputs"]})
        if kind == "Switch":
            return ({f"input{i}": "ColorTexture" for i in range(1, node["input_count"] + 1)},
                    {"color": "ColorTexture"})
        if kind in ("Accumulate", "ToneMap", "Denoise", "Antialias"):
            return {"color": "ColorTexture"}, {"color": "ColorTexture"}
        if kind == "Scene":
            return {}, {"scene": "Scene", **scene_bundle.TYPES, "bakedLighting": scene_bundle.BAKED_LIGHTING}
        if kind == "Camera":
            return {"target": node["target_type"]}, {"view": "View"}
        if kind in ("Buffer", "StructuredBuffer"):
            return ({'size': 'RenderSize'} if 'bytes_per_pixel' in node else {}), {'buffer': 'Buffer'}
        if kind == "Target":
            return ({'size': 'RenderSize'} if node['extent'] == 'RenderSize' else {}), {"texture": node["type"]}
        if kind in sizes.KINDS:
            return sizes.input_ports(node), {'size': 'RenderSize'}
        if kind == "Raster":
            inputs = {"scene": "Scene", "view": "View", "depth": "DepthTexture"}
            outputs = {"depth": "DepthTexture"}
            if node["mode"] == "ColorAndDepth":
                inputs["color"] = "ColorTexture"
                outputs["color"] = "ColorTexture"
            return inputs, outputs
        if kind == "Subgraph":
            path = self.inside(node["asset"], node["id"])
            config = _configuration(self.assets[path], node["configuration"], node["id"])
            return ({p["id"]: p["type"] for p in config["inputs"]},
                    {p["id"]: p["type"] for p in config["outputs"]})
        return {"texture" if kind == "Export" else "color":
                node["type"] if kind == "Export" else "ColorTexture"}, {}

    # Thanks to Luo, Weng et al., "RuleScope", TVCG 32(8), Fig. 3 and section V
    # (https://dwe.ng/pdf/rulescope.pdf). Tie the fixed compatibility rule to its specific inputs.
    def connection_sites(self, path, configuration, edge_index, producer, actual_type):
        """Identify both ends of an authored wire before execution bypasses are applied."""
        configs = self.assets[path]['configurations']
        config_index = next(i for i, item in enumerate(configs) if item['id'] == configuration)
        config = configs[config_index]
        prefix = ('configurations', config_index)
        label = self.label(path)
        sites = [(label, (*prefix, 'edges', edge_index, 'from'), 'Producer assignment'),
                 (label, (*prefix, 'edges', edge_index, 'to'), 'Consumer input')]
        owner, port = producer.split('.')
        if owner == 'input':
            declarations = config['inputs']
            prefix += ('inputs',)
        else:
            node_index, node = next((i, item) for i, item in enumerate(config['nodes']) if item['id'] == owner)
            if node['kind'] == 'Target':
                sites.append((label, (*prefix, 'nodes', node_index, 'type'), 'Producer declaration'))
                return sites
            if node['kind'] == 'Subgraph':
                child = self.inside(node['asset'], label)
                configs = self.assets[child]['configurations']
                index = next(i for i, item in enumerate(configs) if item['id'] == node['configuration'])
                declarations = configs[index]['outputs']
                label = self.label(child)
                prefix = ('configurations', index, 'outputs')
            else:
                declarations = node.get('outputs', [])
                prefix += ('nodes', node_index, 'outputs')
        for index, declaration in enumerate(declarations):
            if declaration['id'] == port and declaration['type'] == actual_type:
                sites.append((label, (*prefix, index, 'type'), 'Producer declaration'))
                break
        return sites

    def order(self, path, config):
        where = self.label(path) + "#" + config["id"]
        nodes = {n["id"]: n for n in config["nodes"]}
        ports = {key: self.node_ports(node) for key, node in nodes.items()}
        sources = {"input": {p["id"]: p["type"] for p in config["inputs"]}}
        sources.update({key: value[1] for key, value in ports.items()})
        incoming = {key: {} for key in nodes}

        diagnostics = DiagnosticBatch()

        def source(endpoint):
            key, port = _endpoint(endpoint, where)
            _require(key in sources and port in sources[key], "Port", where + "/" + key,
                     f"Output '{endpoint}' does not exist. Reconnect from a declared output port or restore that port in Edit Node.",
                     port=port, direction='output', expected='declared output port', actual=endpoint,
                     repair='Reconnect from an existing output, or restore the output declaration.')
            return sources[key][port]

        for edge_index, edge in enumerate(config["edges"]):
            with diagnostics.capture():
                kind = source(edge["from"])
                key, port = _endpoint(edge["to"], where)
                target = where + '/' + key
                _require(key in ports and port in ports[key][0], "Port", target,
                         f"Input '{edge['to']}' does not exist. Reconnect to a declared input port or restore that port in Edit Node.",
                         port=port, direction='input', expected='declared input port', actual=edge['to'],
                         repair='Reconnect to an existing input, or restore the input declaration.')
                _require(port not in incoming[key], "MultipleWriters", target,
                         f"Input '{edge['to']}' has multiple connections, including '{edge['from']}'. Disconnect all but one incoming wire.",
                         port=port, direction='input', expected='one incoming connection', actual='multiple connections',
                         repair='Disconnect all but one incoming wire, or replace its current connection.')
                expected = ports[key][0][port]
                if kind != expected and not (expected == 'Texture' and kind in TEXTURES):
                    accepted = 'ColorTexture or DepthTexture' if expected == 'Texture' else expected
                    repair = f'Connect a {accepted} output to {edge["to"]}.'
                    _fail('TypeMismatch', target,
                          f"{edge['from']} supplies {kind}. {edge['to']} accepts {accepted}. {repair}",
                          port=port, direction='input', expected=expected, actual=kind, repair=repair,
                          sites=self.connection_sites(path, config['id'], edge_index, edge['from'], kind))
                incoming[key][port] = edge["from"]
        for key, node in nodes.items():
            if node['kind'] in pipeline.KINDS:
                with diagnostics.capture():
                    scene_bundle.check_connections(node, incoming[key], where + '/' + key, sys.modules[__name__])
        for output in config["outputs"]:
            with diagnostics.capture():
                actual = source(output["source"])
                _require(actual == output["type"], "TypeMismatch", where,
                         f"Configuration output '{output['id']}' expects {output['type']}, but source '{output['source']}' has type {actual}. "
                         'Choose a matching source in Edit Inputs / Outputs, or change the output type.',
                         port=output['id'], direction='output', field='outputs', expected=output['type'], actual=actual,
                         repair='Choose a matching source or change this output type in Edit Inputs / Outputs.')
        # Broken wiring invalidates dependency ordering; do not emit cycles or execution cascades.
        diagnostics.raise_if_any()
        dependencies = {key: {_endpoint(e, where)[0] for e in values.values()} - {"input"}
                        for key, values in incoming.items()}
        ordered, done = [], set()
        while len(done) < len(nodes):
            ready = next((key for key in nodes if key not in done and dependencies[key] <= done), None)
            _require(ready is not None, "Cycle", where, "Within-frame dependency cycle. Remove a feedback wire and connect passes in forward execution order.")
            ordered.append(nodes[ready])
            done.add(ready)
        return ordered, incoming

    def has_effects(self, path, config):
        """Explicit sinks and active-camera obligations survive unused output culling."""
        identity = (path, config['id'])
        if identity not in self.effects:
            self.effects[identity] = any(self.is_effect(node) for node in config['nodes'])
        return self.effects[identity]

    def is_effect(self, node):
        if node.get('enabled') is False:
            return False
        if node['kind'] == 'Subgraph':
            path = self.inside(node['asset'], node['id'])
            return self.has_effects(path, _configuration(self.assets[path], node['configuration'], node['id']))
        return node['kind'] in ('Export', 'Present') or (node['kind'] == 'Camera' and node['active'])

    def execution_order(self, path, config, requested_outputs, diagnostics=None):
        """Select observable dependencies before checking execution-only requirements.

        A retained subgraph keeps its declared input contract. Only the requested
        output branches and explicit effects inside that subgraph are expanded.
        Structural validation still covers every saved node and wire in order().
        """
        own_diagnostics = diagnostics is None
        diagnostics = DiagnosticBatch() if own_diagnostics else diagnostics
        ordered, incoming = self.order(path, config)
        where = self.label(path) + '#' + config['id']
        disabled = {node['id']: node for node in ordered if node.get('enabled') is False}
        selected = {node['id'] for node in ordered if self.is_effect(node)}
        used = set()
        bypasses = {}

        def require_source(endpoint, consumer):
            # order() has already checked types, single writers and acyclicity.
            # Follow only requested outputs, including those exposed by a library.
            if endpoint in used or endpoint in bypasses:
                return
            original = endpoint
            key, port = endpoint.split('.')
            while key in disabled:
                node = disabled[key]
                location = where + '/' + key
                name = _bypass_input(node, self.node_ports(node), port, consumer, location)
                repair = f"Connect {key}.{name}, enable '{key}', or reconnect {consumer}."
                _require(name in incoming[key], 'UnboundInput', location,
                         f"Disabled node '{key}' would pass its {name} input to {consumer}, but that "
                         f"input is unconnected. {repair}", port=name, direction='input',
                         expected='connected input of a disabled node', actual='unconnected', repair=repair)
                paired_output = endpoint
                endpoint = incoming[key][name]
                key, port = endpoint.split('.')
            if original != endpoint:
                bypasses[original] = (endpoint, paired_output, consumer)
            used.add(endpoint)
            selected.add(key)

        for output in config['outputs']:
            if output['id'] in requested_outputs:
                with diagnostics.capture():
                    require_source(output['source'], 'output ' + output['id'])
        # Reverse topological order visits each newly selected producer later.
        for node in reversed(ordered):
            if node['id'] in selected:
                key = node['id']
                if node['kind'] == 'Switch':
                    # order() checked every wire. Only the chosen branch supplies a value to expand().
                    name = _switch_input(node)
                    incoming[key] = {name: incoming[key][name]} if name in incoming[key] else {}
                for port, endpoint in incoming[key].items():
                    with diagnostics.capture():
                        require_source(endpoint, node['id'] + '.' + port)
        ordered = [node for node in ordered if node['id'] in selected]
        for node in ordered:
            key = node['id']
            ports = self.node_ports(node)
            required = ({p["id"] for p in node["inputs"] if p["required"]}
                        if node["kind"] in pipeline.KINDS else set(ports[0]))
            if node['kind'] == 'Switch':
                required = {_switch_input(node)}
            if node['kind'] == 'Subgraph':
                required -= {identity for identity, kind in ports[0].items() if kind == scene_bundle.BAKED_LIGHTING}
            if node["kind"] == "Camera" and not node["active"]:
                required.clear()
            if node['kind'] in pipeline.KINDS:
                required.update(port['target'] for port in node['outputs'])
            if node["kind"] in pipeline.KINDS:
                required -= {p["id"] for p in node["inputs"] if p["type"] == "Scene" and
                             any(p["id"] + "_" + part in incoming[key] for part in scene_bundle.PARTS)}
            missing = sorted(required - incoming[key].keys())
            for port in missing:
                with diagnostics.capture():
                    if node['kind'] == 'Switch':
                        repair = f"Connect a rendered color to {key}.{port} or select another input on {key}."
                        _fail("UnboundInput", where + "/" + key,
                              f"Selected Switch input {key}.{port} is disconnected. {repair}",
                              port=port, direction="input", expected="ColorTexture", actual="unconnected", repair=repair)
                    _fail("UnboundInput", where + "/" + key,
                          f"Unconnected inputs: '{key}.{port}' ({ports[0][port]}). Connect a matching output; "
                          'writable resource inputs must be connected even when Load is Clear or Discard.',
                          port=port, direction='input', expected=ports[0][port], actual='unconnected',
                          repair=f'Connect a {ports[0][port]} output to {key}.{port}.')
            if node["kind"] == "Subgraph":
                child = self.assets[self.inside(node["asset"], where)]
                selected = _configuration(child, node["configuration"], where)
                for output in selected["outputs"]:
                    with diagnostics.capture():
                        _require(not output["required"] or key + "." + output["id"] in used,
                                 "UnusedRequiredOutput", where + "/" + key,
                                 f"output {output['id']} requires a consumer",
                                 port=output['id'], direction='output', expected='connected consumer', actual='unused',
                                 repair='Connect this required output, or make it optional in the subgraph interface.')
        if own_diagnostics:
            diagnostics.raise_if_any()
        return ordered, incoming, used, bypasses

    def validate_execution(self, path, config, requested_outputs, diagnostics, depth=0, budget=None, prefix=None, overrides=None):
        config = options.resolve_configuration(config, overrides or {}, self.label(path) + "#" + config["id"], sys.modules[__name__], self)
        if budget is None:
            budget = [0]
        _require(depth < MAX_DEPTH, 'Capacity', self.label(path), 'expanded subgraph depth exceeded')
        prefix = self.assets[path]['id'] if prefix is None else prefix
        first_issue = len(diagnostics.errors)
        ordered, incoming, used, _ = self.execution_order(path, config, requested_outputs, diagnostics)
        for issue in diagnostics.errors[first_issue:]:
            issue.target['instance'] = prefix + '/' + issue.where.rsplit('/', 1)[-1]
        for node in ordered:
            budget[0] += 1
            _require(budget[0] <= MAX_EXPANDED_NODES, 'Capacity', self.label(path), 'expanded node capacity exceeded')
            where = self.label(path) + '#' + config['id'] + '/' + node['id']
            if node['kind'] == 'Upscale':
                first_issue = len(diagnostics.errors)
                with diagnostics.capture():
                    upscale.reject_execution(node, where, sys.modules[__name__])
                for issue in diagnostics.errors[first_issue:]:
                    issue.target['instance'] = prefix + '/' + node['id']
            # Pipeline profile checks depend on declarations, not resource versions.
            # Check independent retained nodes before starting transactional lowering.
            if node['kind'] in pipeline.KINDS:
                required = {port['id'] for port in node['inputs'] if port['required']}
                required.update(port['target'] for port in node['outputs'])
                if required <= incoming[node['id']].keys():
                    first_issue = len(diagnostics.errors)
                    with diagnostics.capture():
                        _lower_pipeline(node, where)
                    for issue in diagnostics.errors[first_issue:]:
                        issue.target['instance'] = prefix + '/' + node['id']
            if node['kind'] == 'Subgraph':
                child_path = self.inside(node['asset'], node['id'])
                child = _configuration(self.assets[child_path], node['configuration'], node['id'])
                outputs = {port['id'] for port in child['outputs'] if node['id'] + '.' + port['id'] in used}
                self.validate_execution(child_path, child, outputs, diagnostics, depth + 1, budget, prefix + '/' + node['id'], node.get('overrides', {}))

    def verify_snapshot(self):
        for path, data in self.bytes.items():
            _require(_read(path) == data, "SourceChanged", self.label(path),
                     "graph source changed during validation; retry with a consistent snapshot")


@dataclass(frozen=True)
class _Value:
    type: str
    origin: str | None = None
    resource: str | None = None
    version: int = 0
    defined: bool = False
    producer: str | None = None
    cameras: tuple[str, ...] = ()
    extent: tuple[int, ...] = ()
    scale: tuple[int, ...] = ()
    scene_data: int = scene_bundle.ALL_DATA


def resolve_resource_extent(resource, view):
    """Return texture dimensions or a fixed Buffer byte extent. View-scaled buffers resolve to pixels."""
    if 'view_scale' not in resource:
        return resource['extent']
    numerator, denominator = resource['view_scale']
    return tuple(max(1, (axis * numerator + denominator - 1) // denominator) for axis in view)


def resolve_structured_buffer_bytes(resources, operation, resource, view=None):
    """A ColorTarget count follows the owning pass's color attachment, at build or view size."""
    count = resource['count']
    if count == 'ColorTarget':
        color = resources[operation['attachments']['color']['resource']]
        width, height = color['extent'] if view is None else resolve_resource_extent(color, view)
        count = width * height
    return resource['stride'] * count


def resolved_buffer_bytes(resource, width, height):
    """Fixed buffers already carry the total byte capacity, including per-pixel records."""
    return width * height * resource['bytes_per_pixel'] if 'view_scale' in resource else width


def _operation_resource_uses(operation):
    """Yield resource ID, read version, write version and write definedness."""
    for use in operation.get('attachments', {}).values():
        read = use['input_version'] if use['load'] == 'Load' else None
        yield use['resource'], read, use['output_version'], use['defined']
    for use in operation.get('buffers', {}).values():
        writes = use['access'] == 'ReadWrite'
        yield use['resource'], use['input_version'], use['output_version'] if writes else None, True if writes else None
    for use in operation.get('persistent_buffers', ()):
        yield use['resource'], use['input_version'], use['output_version'], True if use['output_version'] is not None else None
    for use in operation.get('storage_textures', ()):
        yield use['resource'], use['input_version'], use['output_version'], True
    for use in operation.get('sampled_textures', ()):
        yield use['resource'], use['input_version'], None, None
    for use in operation.get('external_inputs', ()):
        yield use['resource'], 0, None, None
    for field in ('visibility', 'visibility_depth', 'source_color'):
        if field in operation:
            use = operation[field]
            yield use['resource'], use['input_version'], None, None


class _Compiler:
    def __init__(self, library):
        self.library = library
        self.passes = []
        # Declared domains by Scene origin, which every value of that Scene carries through subgraph interfaces.
        self.scene_domains = {}
        self.resources = {}
        self.writers = set()
        self.latest = {}
        self.roots = []
        self.cameras = []
        self.techniques = set()
        self.expanded = 0
        self.instances = {}
        self.activity = []
        self.script_outputs = {}
        self.captures_script_outputs = False
        self.disabled_nodes = set()

    def add_pass(self, entry):
        _require(len(self.passes) < MAX_PASSES, "Capacity", entry["id"], "serial pass capacity exceeded")
        self.passes.append(entry)

    def write(self, value, node, aspect, where, camera, *, port=None, field=None):
        load, store = node[aspect + "_load"], node[aspect + "_store"]
        _require(load != "Load" or value.defined, "Initialization", where,
                 f"{aspect} Load reads undefined {value.resource}@{value.version}. Choose Clear, or connect a preceding pass that stores initialized contents.",
                 port=port or aspect, direction='input', field=field,
                 expected='initialized resource version', actual=f'undefined {value.resource}@{value.version}',
                 repair='Choose Clear for the writable resource, or connect a preceding pass that stores initialized contents.')
        key = (value.resource, value.version)
        _require(key not in self.writers, "MultipleWriters", where,
                 f"multiple writes branch from {value.resource}@{value.version}; connect the preceding version")
        self.writers.add(key)
        defined = store == "Store" and (load == "Clear" or (load == "Load" and value.defined))
        cameras = tuple(sorted(set((*value.cameras, *camera)))) if load == "Load" else camera
        result = replace(value, version=value.version + 1, defined=defined, producer=where, cameras=cameras)
        self.latest[value.resource] = result.version
        return result

    def expand(self, path, config, prefix, bindings, depth=0, requested_outputs=None, overrides=None):
        config = options.resolve_configuration(config, overrides or {}, prefix, sys.modules[__name__], self.library)
        _require(depth < MAX_DEPTH, "Capacity", prefix, "expanded subgraph depth exceeded")
        self.instances[prefix] = (self.library.label(path), config["id"], {n["id"] for n in config["nodes"]})
        self.disabled_nodes.update(f"{prefix}/{node['id']}" for node in config["nodes"] if node.get("enabled") is False)
        if requested_outputs is None:
            requested_outputs = {port['id'] for port in config['outputs']}
        # Permissions belong to the selected root only. Imported libraries cannot grant access.
        if depth == 0 and "script_endpoints" in config and not self.captures_script_outputs:
            self.script_outputs = {(port["producer"], port["port"]): None
                                   for port in config["script_endpoints"]["ports"] if port["kind"] != "Input"}
        order, incoming, used, bypasses = self.library.execution_order(path, config, requested_outputs)
        # Authoritative activity for this exact caller/output/override context. Retained IDs
        # share the existing expanded-node budget; no second graph walk or runtime schedule.
        retained = [node['id'] for node in order]
        activity = {'instance': prefix, 'source': self.library.label(path),
                    'configuration': config['id'], 'retained': retained}
        # A pruned subgraph has no expanded children. Report only the instance we actually know.
        omitted = sorted(node['id'] for node in config['nodes']
                         if node['kind'] in ('Raster', 'Subgraph') and node.get('enabled', True)
                         and node['id'] not in retained)
        if omitted:
            activity['omitted_passes'] = omitted
        self.activity.append(activity)
        values = {"input." + key: value for key, value in bindings.items()}
        optional_inputs = {"input." + port['id'] for port in config['inputs']
                           if port['type'] == scene_bundle.BAKED_LIGHTING}

        def read(endpoint):
            if endpoint not in bypasses:
                return values[endpoint]
            source, paired_output, consumer = bypasses[endpoint]
            value = values.get(source)
            key, port = paired_output.split('.')
            repair = f"Enable '{key}' or reconnect {consumer} to an output that supplies initialized data."
            _require(value is not None and (value.type not in TEXTURES or value.defined),
                     'Initialization', prefix + '/' + key,
                     f"Disabled {paired_output} cannot forward {source} to {consumer}. "
                     f"The source is missing or uninitialized. {repair}", port=port, direction='output',
                     expected='initialized bypass source', actual=source, repair=repair)
            return value

        for node in order:
            self.expanded += 1
            where = prefix + "/" + node["id"]
            _require(self.expanded <= MAX_EXPANDED_NODES, "Capacity", where, "expanded node capacity exceeded")
            inputs = {key: read(endpoint) for key, endpoint in incoming[node["id"]].items()
                      if endpoint in values or endpoint not in optional_inputs}
            outputs = {}
            kind = node["kind"]
            authored_pipeline = None
            output_mapping = None
            if kind == 'Upscale':
                upscale.reject_execution(node, where, sys.modules[__name__])
            if kind in pipeline.KINDS:
                inputs = scene_bundle.resolve(node, inputs, where, sys.modules[__name__])
                authored_pipeline = node
                node, input_mapping, output_mapping = _lower_pipeline(node, where)
                _require(all(port in inputs or name == 'baked_lighting' for name, port in input_mapping.items()),
                         'UnboundInput', where, 'the selected graphics invocation requires all mapped inputs')
                inputs = {name: inputs[port] for name, port in input_mapping.items() if port in inputs}
                kind = node['kind']
            if kind == "Scene":
                if "domains" in node:
                    self.scene_domains[where] = {"id": where, "source": self.library.label(path),
                                                 "configuration": config["id"], "node": node["id"],
                                                 "domains": node["domains"]}
                outputs["scene"] = _Value("Scene", origin=where)
                outputs["bakedLighting"] = _Value(scene_bundle.BAKED_LIGHTING, origin=where)
                outputs.update({part: _Value(kind, origin=where, scene_data=1 << scene_bundle.PARTS.index(part))
                                for part, kind in scene_bundle.TYPES.items()})
            elif kind == 'StructuredBuffer':
                self.resources[where] = {'type': 'Buffer', 'stride': node['stride'], 'count': node['count']}
                self.latest[where] = 0
                outputs['buffer'] = _Value('Buffer', origin=where, resource=where, defined=True)
            elif kind == "Buffer":
                capacity = node.get('bytes', 0)
                if 'bytes_per_pixel' in node:
                    capacity = inputs['size'].extent[0] * inputs['size'].extent[1] * node['bytes_per_pixel']
                    _require(capacity <= ray.MAX_BUFFER_BYTES, 'Capacity', where,
                             'pixel buffer exceeds storage capacity; reduce the connected RenderSize scale')
                self.resources[where] = {'type': 'Buffer', 'format': 'Bytes', 'extent': [capacity, 1],
                                         'samples': 1, 'imported': False, 'initialized': True, 'presentation': False}
                if 'shader_struct' in node:
                    self.resources[where]['shader_struct'] = node['shader_struct']
                    # The host supplies the publication, so the graph never allocates or clears this storage.
                    self.resources[where]['imported'] = buffers.is_external_input(node['shader_struct'])
                if 'bytes_per_pixel' in node:
                    self.resources[where]['bytes_per_pixel'] = node['bytes_per_pixel']
                    if inputs['size'].scale:
                        self.resources[where]['view_scale'] = list(inputs['size'].scale)
                self.latest[where] = 0
                outputs['buffer'] = _Value('Buffer', origin=where, resource=where, defined=True)
            elif kind == "Target":
                self.resources[where] = {key: node[key] for key in
                    ("type", "format", "extent", "samples", "imported", "initialized", "presentation")}
                if node['extent'] == 'RenderSize':
                    self.resources[where]['extent'] = list(inputs['size'].extent)
                    if inputs['size'].scale:
                        self.resources[where]['view_scale'] = list(inputs['size'].scale)
                self.latest[where] = 0
                outputs["texture"] = _Value(node["type"], origin=where, resource=where, defined=node["initialized"])
            elif kind in sizes.KINDS:
                extent, scale = sizes.resolve(node, inputs, self.resources, where, sys.modules[__name__])
                outputs['size'] = _Value('RenderSize', origin=where, extent=extent, scale=scale)
            elif kind == "Camera":
                camera = {"id": where, "active": node["active"], "role": node["role"],
                          "target": inputs["target"].resource if "target" in inputs else None}
                if node["active"]:
                    target = self.resources[camera["target"]]
                    _require(target["presentation"] == (node["role"] == "Presentation"),
                             "CameraTarget", where, "camera role does not match its designated target")
                self.cameras.append(camera)
                outputs["view"] = _Value("View", origin=where, cameras=(where,) if node["active"] else ())
            elif kind == "RayTracing":
                is_compute = authored_pipeline['kind'] == compute.SOURCE_KIND
                invocation = authored_pipeline['invocation']
                work_items = invocation.get('work_items', 0)
                is_storage_texture = invocation.get('storage_texture', False)
                dimensions = invocation.get('dimensions')
                label = 'scene compute pass' if is_compute else 'ray pipeline'
                if work_items == 0:
                    _require(inputs['view'].cameras, 'CameraTarget', where, f'{label} requires an active camera',
                             port=input_mapping['view'], direction='input', expected='active camera View', actual='inactive camera View',
                             repair='Enable Active on the connected camera and give it a route to Export or Present.')
                launch_dimensions = dimensions
                if 'color' in inputs:
                    target = self.resources[inputs['color'].resource]
                    _require(target['format'] == 'RGBA8Unorm' and target['samples'] == 1 and not target['presentation'],
                             'Capability', where, f'{label} requires an offscreen single-sample RGBA8Unorm target',
                             port=input_mapping['color'], direction='input', expected='offscreen RGBA8Unorm, samples=1',
                             actual=f"{target['format']}, samples={target['samples']}, presentation={target['presentation']}",
                             repair='Connect an offscreen single-sample RGBA8Unorm color target.')
                    launch_dimensions = [*target['extent'], 1] if dimensions == 'ColorTarget' else dimensions
                    if is_storage_texture:
                        _require(not target['imported'] and inputs['color'].version == 0 and
                                 not target.get('storage_texture') and 'visibility' not in inputs,
                                 'Capability', where,
                                 'storage texture dispatch needs its own graph-owned Target and an ordinary View',
                                 port=input_mapping['color'], direction='input',
                                 repair='Connect a dedicated offscreen Target and remove any visibility/depth inputs.')
                        target['storage_texture'] = True
                        target['initialized'] = True
                texture_reads = {}
                if 'visibility' in inputs:
                    visibility = self.resources[inputs['visibility'].resource]
                    _require(dimensions == 'ColorTarget' or
                             (not visibility.get('view_scale') and dimensions == [*visibility['extent'], 1]),
                             'AttachmentMismatch', where, 'visibility reconstruction needs one invocation per visibility texel',
                             field='invocation.dimensions',
                             repair='Choose Match color target, or match a fixed visibility texture extent.')
                    for aspect in ('visibility', 'visibility_depth'):
                        source_value = inputs[aspect]
                        resource = self.resources[source_value.resource]
                        _require(source_value.defined and resource['extent'] == target['extent'] and
                                 resource.get('view_scale') == target.get('view_scale') and resource['samples'] == 1,
                                 'AttachmentMismatch', where, 'visibility/depth must be initialized and match the ray extent')
                        texture_reads[aspect] = {'resource': source_value.resource, 'input_version': source_value.version}
                sampled_textures = []
                for key, port in input_mapping.items():
                    if not key.startswith('sampled:') or key not in inputs:
                        continue
                    source_value = inputs[key]
                    resource = self.resources[source_value.resource]
                    _require(source_value.defined and
                             ('color' not in inputs or source_value.resource != inputs['color'].resource) and
                             resource['format'] == 'RGBA8Unorm' and resource['samples'] == 1 and
                             not resource['presentation'], 'AttachmentMismatch', where,
                             'scene compute color input requires a defined, separate, offscreen RGBA8Unorm texture',
                             port=port, direction='input',
                             repair='Connect the color output of an upstream scene compute or ray pass.')
                    sampled_textures.append({'port': port, 'resource': source_value.resource,
                                             'input_version': source_value.version})
                structured = [port['id'] for port in authored_pipeline['inputs'] if port['type'] == 'Buffer' and
                              'stride' in self.resources[inputs['buffer:' + port['id']].resource]]
                _require(not is_compute or not structured, 'Capability', where,
                         f"Scene compute input '{structured[0] if structured else ''}' is connected to a StructuredBuffer. "
                         'Scene compute passes share render-graph Buffer nodes through named Resources fields; '
                         'replace the StructuredBuffer with a Buffer node (bytes or bytes_per_pixel).',
                         port=structured[0] if structured else None, direction='input', expected='Buffer', actual='StructuredBuffer',
                         repair='Connect a Buffer node instead of a StructuredBuffer.')
                external_uses, local_ports = buffers.plan_external_inputs(
                    authored_pipeline, inputs, self.resources, where, sys.modules[__name__])
                buffer_uses = []
                buffer_outputs = {}
                for slot, port in enumerate(local_ports):
                    identity = 'buffer:' + port['id']
                    resource = self.resources[inputs[identity].resource]
                    if 'stride' in resource:
                        continue
                    output = next((row for row in authored_pipeline['outputs'] if row['target'] == input_mapping[identity]), None)
                    _require(output is not None or 'shader_struct' in resource, 'Capability', where,
                             'raw persistent Buffer inputs require a paired Load/Store output',
                             port=port['id'], direction='input',
                             repair='Add a paired Writable Resource or choose From shader struct for read-only access.')
                    source = inputs[identity]
                    version = None
                    if output is not None:
                        written = self.write(source, {identity + '_load': 'Load', identity + '_store': 'Store'},
                                             identity, where, ())
                        version = written.version
                        buffer_outputs[output['id']] = written
                    use = {'resource': source.resource, 'slot': slot,
                           'input_version': source.version, 'output_version': version}
                    if buffers.is_native_record(resource.get('shader_struct')):
                        use['binding_slot'] = buffers.NATIVE_RECORD_SLOT
                    buffer_uses.append(use)
                _require(len({use['resource'] for use in buffer_uses}) == len(buffer_uses), 'MultipleWriters', where,
                         'one physical buffer cannot occupy both buffer inputs of a pass')
                _require(len({use.get('binding_slot', use['slot']) for use in buffer_uses}) == len(buffer_uses),
                         'Capability', where, 'the native structured Buffer reserves the second graph binding. '
                         'Put the other Buffer input first or use Packed words for this configuration.')
                attachments = {}
                color_outputs = {}
                if 'color' in inputs:
                    source = replace(inputs['color'], defined=True) if is_storage_texture else inputs['color']
                    value = self.write(source, node, 'color', where, inputs['view'].cameras)
                    attachments['color'] = {'resource': value.resource, 'input_version': inputs['color'].version,
                                            'output_version': value.version, 'defined': value.defined,
                                            'load': node['color_load'], 'store': 'Store'}
                    color_outputs[output_mapping['color']] = value
                if work_items == 0:
                    launch = {'view': inputs['view'].origin, 'cameras': list(inputs['view'].cameras),
                              'dimensions': launch_dimensions}
                else:
                    launch = {'work_items': work_items}
                storage_textures = []
                occupied_textures = {inputs[key].resource for key in ('color', 'visibility', 'visibility_depth')
                                     if key in inputs}
                occupied_textures.update(use['resource'] for use in sampled_textures)
                output_ports = {port['id']: port for port in authored_pipeline['outputs']}
                for key, port in input_mapping.items():
                    if not key.startswith('texture:'):
                        continue
                    source = inputs[key]
                    texture = self.resources[source.resource]
                    _require(source.resource not in occupied_textures, 'MultipleWriters', where,
                             'a shader texture must use its own allocation within this pass',
                             port=port, direction='input', repair='Connect a different Target or remove the duplicate port.')
                    occupied_textures.add(source.resource)
                    _require(texture['format'] == 'RGBA8Unorm' and texture['samples'] == 1 and
                             not texture['presentation'] and not texture['imported'],
                             'Capability', where, 'shader read/write requires a graph-owned, single-sample RGBA8Unorm Target',
                             port=port, direction='input', repair='Connect a dedicated offscreen Target.')
                    _require(source.version == self.latest[source.resource], 'StaleVersion', where,
                             'shader read/write must consume the current texture version',
                             port=port, direction='input', repair='Connect the previous writer’s output.')
                    if source.version == 0:
                        texture['initialized'] = True
                    texture['storage_texture'] = True
                    output_port = output_ports[output_mapping[key]]
                    load = output_port['load']
                    value = self.write(replace(source, defined=True) if source.version == 0 else source,
                                       {'texture_load': load, 'texture_store': 'Store'}, 'texture', where,
                                       inputs['view'].cameras if 'view' in inputs else (), port=port)
                    color_outputs[output_port['id']] = value
                    storage_textures.append({'port': port, 'resource': value.resource,
                                             'input_version': source.version, 'output_version': value.version,
                                             **({'load': 'Clear'} if load == 'Clear' else {})})
                storage = {}
                storage_outputs = {}
                for name in sorted(set(inputs) - {'scene', 'view', 'color', 'visibility', 'visibility_depth'}):
                    if name.startswith(('texture:', 'sampled:')):
                        continue
                    buffer = inputs[name]
                    if 'stride' not in self.resources[buffer.resource]:
                        continue
                    _require(buffer.defined, 'Initialization', where, 'storage reads require defined input contents')
                    _require(buffer.resource not in {use['resource'] for use in storage.values()},
                             'MultipleWriters', where, 'one physical buffer cannot occupy two shader ports')
                    writable = name in output_mapping
                    updated = buffer
                    if writable:
                        _require(self.latest[buffer.resource] == buffer.version, 'ResourceVersion', where,
                                 'storage write must consume the latest buffer version')
                        self.latest[buffer.resource] += 1
                        updated = _Value('Buffer', origin=where, resource=buffer.resource,
                                         version=self.latest[buffer.resource], defined=True, producer=where)
                        storage_outputs[output_mapping[name]] = updated
                    storage[input_mapping[name]] = {'resource': buffer.resource, 'input_version': buffer.version,
                                     'output_version': updated.version, 'access': 'ReadWrite' if writable else 'Read'}
                _require(not buffer_uses or not storage, 'Capability', where, 'Buffer and StructuredBuffer storage profiles cannot share a pass')
                self.techniques.add(ray.TECHNIQUE)
                self.add_pass({'id': where, 'kind': 'RayTracing', 'configuration': 'RayTracing',
                    'technique': ray.TECHNIQUE, 'source': self.library.label(path), 'asset': self.library.assets[path]['id'],
                    'asset_configuration': config['id'], 'vertex_layout': 'RendererStatic', 'material': 'DefaultOpaque',
                    'scene': inputs['scene'].origin, 'scene_data': inputs['scene'].scene_data, **launch,
                    **({'storage_texture': True} if is_storage_texture else {}),
                    'dependencies': sorted({v.producer for v in inputs.values() if v.producer}), 'pipeline': authored_pipeline,
                    'persistent_buffers': buffer_uses, 'buffers': storage, **texture_reads,
                    **({'storage_textures': storage_textures} if storage_textures else {}),
                    **({'sampled_textures': sampled_textures} if sampled_textures else {}),
                    **({'external_inputs': external_uses} if external_uses else {}),
                    'attachments': attachments})
                if is_compute:
                    # Only the offline plan names the source; the numeric pass record stays RayTracing (design D1).
                    self.passes[-1]['source_kind'] = compute.SOURCE_KIND
                outputs = {**color_outputs, **buffer_outputs, **storage_outputs}
            elif kind == "Upscale":
                source = inputs['color']
                destination = inputs['destination']
                label = upscale.ALGORITHMS[node['algorithm']][0]
                _require(source.defined, 'Initialization', where,
                         f'{label} color must be produced by a preceding pass that stores initialized contents.',
                         port='color', direction='input')
                _require(source.version == self.latest[source.resource], 'StaleVersion', where,
                         f'{label} color must consume the latest stored source version.', port='color', direction='input')
                _require(source.resource != destination.resource, 'AttachmentMismatch', where,
                         f'{label} color and destination must be distinct textures.', port='destination', direction='input')
                _require(len(source.cameras) == 1, 'Capability', where,
                         f'{label} requires one rendered camera route on its color input.')
                for port, value in inputs.items():
                    target = self.resources[value.resource]
                    _require(target['format'] == 'RGBA8Unorm' and target['samples'] == 1 and
                             (port != 'color' or not target['presentation']), 'Capability', where,
                             f'{label} supports single-sample RGBA8 color; its source must be offscreen.',
                             port=port, direction='input')
                if node['algorithm'] == 'metalfx-spatial':
                    source_extent = self.resources[source.resource]['extent']
                    output_extent = self.resources[destination.resource]['extent']
                    _require(all(output >= render for output, render in zip(output_extent, source_extent)),
                             'Capability', where, 'MetalFX Spatial output dimensions must be at least the render dimensions.')
                value = self.write(destination, {'color_load': 'Clear', 'color_store': 'Store'},
                                   'color', where, source.cameras)
                self.add_pass({'id': where, 'kind': 'Upscale', 'algorithm': node['algorithm'],
                    'color_processing': node.get('color_processing', 'Linear'),
                    'source': self.library.label(path), 'asset': self.library.assets[path]['id'],
                    'asset_configuration': config['id'], 'view': source.cameras[0], 'cameras': list(source.cameras),
                    'dependencies': sorted({v.producer for v in inputs.values() if v.producer}),
                    'source_color': {'resource': source.resource, 'input_version': source.version},
                    'attachments': {'color': {'resource': value.resource, 'input_version': destination.version,
                        'output_version': value.version, 'defined': value.defined, 'load': 'Clear', 'store': 'Store'}}})
                outputs['color'] = value
            elif kind == "Switch":
                name = _switch_input(node)
                source = inputs[name]
                repair = f"Connect a rendered color to {node['id']}.{name} or select another input."
                _require(source.defined, "Initialization", where,
                         f"Selected Switch input {node['id']}.{name} is uninitialized. {repair}",
                         port=name, direction="input", expected="initialized color", actual=incoming[node["id"]][name],
                         repair=repair)
                # Preserve the exact producer, version and camera lineage for downstream fusion.
                outputs["color"] = source
            elif kind == "Accumulate":
                source = inputs['color']
                producer = next((operation for operation in self.passes if operation['id'] == source.producer), None)
                # A second mean would reweight earlier frames, so name the first one and how to keep one.
                _require(producer is None or producer['kind'] != 'Accumulate', 'Capability', where,
                         f"Accumulate color is already accumulated by {producer and producer['id']}; "
                         'a second running mean would overweight early frames.',
                         port='color', direction='input', actual=producer and producer['id'],
                         repair=f"Clear Enabled on this Accumulate, or remove {producer and producer['id']} so a "
                                'ray color output reaches this node.')
                _require(producer is not None and producer['kind'] == 'RayTracing', 'Capability', where,
                         'Accumulate requires a ray color output. Connect a RayTracingPipeline or scene compute color output; raster and already accumulated images are unsupported.',
                         port='color', direction='input', actual=producer and producer['kind'],
                         repair='Connect the color output of a RayTracingPipeline or scene compute pass.')
                _require('accumulation' not in producer, 'MultipleWriters', where,
                         'A ray output can feed only one Accumulate node. Chain consumers after its color output.')
                value = self.write(source, {'color_load': 'Load', 'color_store': 'Store'}, 'color', where, source.cameras)
                producer['accumulation'] = {'id': where, 'samples': node['samples']}
                self.add_pass({'id': where, 'kind': 'Accumulate', 'samples': node['samples'],
                    'source': self.library.label(path), 'asset': self.library.assets[path]['id'],
                    'asset_configuration': config['id'], 'dependencies': [source.producer],
                    'attachments': {'color': {'resource': value.resource, 'input_version': source.version,
                        'output_version': value.version, 'defined': value.defined, 'load': 'Load', 'store': 'Store'}}})
                outputs['color'] = value
            elif kind == "Denoise":
                source = inputs['color']
                producer = next((operation for operation in self.passes if operation['id'] == source.producer), None)
                if producer is not None and producer['kind'] == 'Accumulate':
                    producer = next(operation for operation in self.passes if operation['id'] == producer['dependencies'][0])
                _require(producer is not None and producer['kind'] == 'RayTracing', 'Capability', where,
                         'Denoise requires linear ray color from a RayTracingPipeline or scene compute pass, optionally through Accumulate, before ToneMap. Raster, already denoised and display-encoded inputs are unsupported.')
                _require('denoising' not in producer, 'MultipleWriters', where,
                         'A ray output can feed only one Denoise node. Chain consumers after its color output.')
                value = self.write(source, {'color_load': 'Load', 'color_store': 'Store'}, 'color', where, source.cameras)
                producer['denoising'] = {'id': where, 'quality': node['quality']}
                self.add_pass({'id': where, 'kind': 'Denoise', 'quality': node['quality'],
                    'source': self.library.label(path), 'asset': self.library.assets[path]['id'],
                    'asset_configuration': config['id'], 'dependencies': [source.producer],
                    'attachments': {'color': {'resource': value.resource, 'input_version': source.version,
                        'output_version': value.version, 'defined': value.defined, 'load': 'Load', 'store': 'Store'}}})
                outputs['color'] = value
            elif kind == "ToneMap":
                source = inputs['color']
                producer = next((operation for operation in self.passes if operation['id'] == source.producer), None)
                while producer is not None and producer['kind'] in ('Accumulate', 'Denoise'):
                    producer = next(operation for operation in self.passes if operation['id'] == producer['dependencies'][0])
                _require(producer is None or producer['kind'] != 'Antialias', 'Capability', where,
                         f"ToneMap input is already antialiased by {producer and producer['id']}, whose edge test needs "
                         'the display image.',
                         port='color', direction='input', actual=producer and producer['id'],
                         repair=f"Connect this ToneMap before {producer and producer['id']}.")
                curve = node.get('curve', 'Reinhard')
                # A raster producer is admitted when its color attachment is this exact version; the package build
                # then requires the clustered deferred profile, whose lighting resolve applies the conversion.
                is_raster = (producer is not None and producer['kind'] == 'Raster' and
                             producer['configuration'] == 'ColorAndDepth' and
                             producer['attachments'].get('color', {}).get('output_version') == source.version and
                             producer['attachments']['color']['resource'] == source.resource)
                _require(producer is not None and (producer['kind'] == 'RayTracing' or is_raster), 'Capability', where,
                         'ToneMap requires a ray color output from a RayTracingPipeline or scene compute pass, optionally through Accumulate, or the color output of a ColorAndDepth raster pass; already tone-mapped images are unsupported.')
                _require('tone_mapping' not in producer, 'MultipleWriters', where,
                         'A ray or raster output can feed only one ToneMap node. Chain consumers after its color output.')
                value = self.write(source, {'color_load': 'Load', 'color_store': 'Store'}, 'color', where, source.cameras)
                producer['tone_mapping'] = {'id': where, 'exposure': node['exposure'], 'curve': curve}
                self.add_pass({'id': where, 'kind': 'ToneMap', 'exposure': node['exposure'], 'curve': curve,
                    'source': self.library.label(path), 'asset': self.library.assets[path]['id'],
                    'asset_configuration': config['id'], 'dependencies': [source.producer],
                    'attachments': {'color': {'resource': value.resource, 'input_version': source.version,
                        'output_version': value.version, 'defined': value.defined, 'load': 'Load', 'store': 'Store'}}})
                outputs['color'] = value
            elif kind == "Antialias":
                source = inputs['color']
                producer = next((operation for operation in self.passes if operation['id'] == source.producer), None)
                _require(producer is None or producer['kind'] != 'Antialias', 'MultipleWriters', where,
                         f"Antialias input is already filtered by {producer and producer['id']}; a second filter only "
                         'blurs the image.',
                         port='color', direction='input', actual=producer and producer['id'],
                         repair=f"Clear Enabled on this Antialias, or remove {producer and producer['id']}.")
                while producer is not None and producer['kind'] in ('Accumulate', 'Denoise', 'ToneMap'):
                    producer = next(operation for operation in self.passes if operation['id'] == producer['dependencies'][0])
                # Ray and scene compute images average jittered samples instead. Passing them through keeps a graph
                # that replaces its raster pass with a ray subgraph valid without editing this node.
                if producer is not None and producer['kind'] == 'RayTracing':
                    outputs['color'] = source
                else:
                    # Like ToneMap, the filter is fused into the raster pass that drew the image; the package build then
                    # requires the clustered deferred profile.
                    _require(producer is not None and producer['kind'] == 'Raster' and
                             producer['configuration'] == 'ColorAndDepth' and
                             producer['attachments'].get('color', {}).get('resource') == source.resource,
                             'Capability', where,
                             'Antialias requires the color output of a ColorAndDepth raster pass, optionally through ToneMap.',
                             port='color', direction='input', actual=producer and producer['kind'],
                             repair='Connect the ToneMap that follows a clustered deferred raster pass, or remove Antialias.')
                    value = self.write(source, {'color_load': 'Load', 'color_store': 'Store'}, 'color', where, source.cameras)
                    producer['antialiasing'] = {'id': where, 'mode': node['mode']}
                    self.add_pass({'id': where, 'kind': 'Antialias', 'mode': node['mode'],
                        'source': self.library.label(path), 'asset': self.library.assets[path]['id'],
                        'asset_configuration': config['id'], 'dependencies': [source.producer],
                        'attachments': {'color': {'resource': value.resource, 'input_version': source.version,
                            'output_version': value.version, 'defined': value.defined, 'load': 'Load', 'store': 'Store'}}})
                    outputs['color'] = value
            elif kind == "Raster":
                _require(inputs["view"].cameras, "CameraTarget", where, "raster requires an active camera",
                         port=input_mapping['view'] if authored_pipeline is not None else 'view', direction='input',
                         expected='active camera View', actual='inactive camera View',
                         repair='Enable Active on the connected camera and give it a route to Export or Present.')
                if node["mode"] == "ColorAndDepth":
                    color, depth_target = (self.resources[inputs[aspect].resource] for aspect in ("color", "depth"))
                    _require((color['extent'], color['samples'], color.get('view_scale')) == (depth_target['extent'], depth_target['samples'], depth_target.get('view_scale')),
                             "AttachmentMismatch", where,
                             f"Color target '{inputs['color'].resource}' has extent {color['extent']} and {color['samples']} samples; "
                             f"depth target '{inputs['depth'].resource}' has extent {depth_target['extent']} and {depth_target['samples']} samples. "
                             f"Size policies: color {color.get('view_scale', 'Fixed')}, depth {depth_target.get('view_scale', 'Fixed')}. "
                             'This raster operation requires equal attachment extents and samples. Connect both targets to the same RenderSize, or use matching fixed sizes.',
                             port=input_mapping['depth'] if authored_pipeline is not None else 'depth', direction='input',
                             expected=f"extent={color['extent']}, samples={color['samples']}, size policy={color.get('view_scale', 'Fixed')}",
                             actual=f"extent={depth_target['extent']}, samples={depth_target['samples']}, size policy={depth_target.get('view_scale', 'Fixed')}",
                             repair='Connect both attachments to the same RenderSize, or use matching fixed sizes and samples.')
                for aspect in ("depth", "color") if node["mode"] == "ColorAndDepth" else ("depth",):
                    outputs[aspect] = self.write(inputs[aspect], node, aspect, where, inputs["view"].cameras,
                        port=input_mapping[aspect] if authored_pipeline is not None else aspect,
                        field=None if authored_pipeline is not None else aspect + '_load')
                technique = MATERIALS[node["material"]] + "." + node["mode"]
                self.techniques.add(technique)
                entry = {"id": where, "kind": "Raster", "configuration": node["mode"],
                         "technique": technique, "source": self.library.label(path), "asset": self.library.assets[path]["id"],
                         "asset_configuration": config["id"], "vertex_layout": node["vertex_layout"],
                         "material": node["material"], "scene": inputs["scene"].origin,
                         "scene_data": inputs["scene"].scene_data,
                         "view": inputs["view"].origin, "cameras": list(inputs["view"].cameras),
                         "dependencies": sorted({v.producer for v in inputs.values() if v.producer}),
                         "attachments": {aspect: {"resource": value.resource, "input_version": inputs[aspect].version,
                            "output_version": value.version, "defined": value.defined,
                            "load": node[aspect + "_load"], "store": node[aspect + "_store"]}
                            for aspect, value in outputs.items()}}
                if 'baked_lighting' in inputs:
                    _require(inputs['baked_lighting'].origin == inputs['scene'].origin, 'SceneBundle', where,
                             'Connect Baked Lighting from the same Scene that supplies the raster geometry.')
                    entry['baked_lighting'] = True
                if authored_pipeline is not None:
                    for port in authored_pipeline['outputs']:
                        resource = self.resources[inputs[next(aspect for aspect, name in output_mapping.items() if name == port['id'])].resource]
                        _require(resource['format'] == port['format'] and
                                 resource['samples'] == authored_pipeline['state']['samples'],
                                 'AttachmentMismatch', where,
                                 f"Output '{port['id']}' declares {port['format']}/{authored_pipeline['state']['samples']} samples, "
                                 f"but input '{port['target']}' supplies {resource['format']}/{resource['samples']} samples. "
                                 'Make the writable resource Format and Pipeline State samples match the connected target, or connect a matching target.')
                    entry['pipeline'] = authored_pipeline
                    outputs = {output_mapping[aspect]: value for aspect, value in outputs.items()}
                self.add_pass(entry)
            elif kind == "Subgraph":
                child_path = self.library.inside(node["asset"], where)
                child = self.library.assets[child_path]
                selected = _configuration(child, node["configuration"], where)
                requested = {port['id'] for port in selected['outputs'] if node['id'] + '.' + port['id'] in used}
                outputs = self.expand(child_path, selected, where, inputs, depth + 1, requested, node.get("overrides", {}))
            else:
                value = inputs["texture" if kind == "Export" else "color"]
                self.root(where, kind, value)
                self.add_pass({"id": where, "kind": kind, "source": self.library.label(path),
                               "asset": self.library.assets[path]["id"], "asset_configuration": config["id"],
                               "dependencies": [value.producer] if value.producer else [],
                               "resource": value.resource, "version": value.version})
            if (self.script_outputs or self.captures_script_outputs) and kind != "Subgraph":
                for key, value in outputs.items():
                    if self.captures_script_outputs or (where, key) in self.script_outputs:
                        self.script_outputs[where, key] = value
            values.update({node["id"] + "." + key: value for key, value in outputs.items()})
        return {p["id"]: read(p["source"]) for p in config["outputs"] if p['id'] in requested_outputs}

    def root(self, where, kind, value):
        _require(value.type in TEXTURES, 'TypeMismatch', where,
                 f'{kind} requires a texture; {value.type} is a graph value. Expose RenderSize through a subgraph interface and export a rendered texture.')
        _require(value.defined, "Initialization", where,
                 f"{kind} reads undefined {value.resource}@{value.version}")
        if kind == "Present":
            _require(self.resources[value.resource]["presentation"], "CameraTarget", where,
                     "Present requires the written version of an imported presentation target")
            _require(not any(r["kind"] == "Present" and r["resource"] == value.resource for r in self.roots),
                     "MultipleWriters", where, "presentation target has multiple Present operations")
        self.roots.append({"id": where, "kind": kind, "resource": value.resource,
                           "version": value.version, "cameras": list(value.cameras)})

    def finish(self):
        for average in (operation for operation in self.passes if operation['kind'] in ('Accumulate', 'ToneMap', 'Denoise', 'Antialias')):
            source = average['attachments']['color']
            for operation in self.passes:
                if operation['id'] == average['id']:
                    continue
                reads = [*operation.get('attachments', {}).values(), *operation.get('sampled_textures', ()),
                         *(operation[key] for key in ('visibility', 'visibility_depth', 'source_color') if key in operation)]
                _require(not any(read['resource'] == source['resource'] and
                                 read['input_version'] == source['input_version'] for read in reads),
                         'Capability', average['id'],
                         f"{average['kind']} owns its producer's color version. Connect other readers after its output, or use a separate target for raw output.")
        for root in self.roots:
            _require(root["version"] == self.latest[root["resource"]], "StaleVersion", root["id"],
                     "export/presentation must consume the final physical resource version")
        for camera in self.cameras:
            if camera["active"]:
                kind = "Present" if camera["role"] == "Presentation" else "Export"
                _require(any(root["kind"] == kind and root["resource"] == camera["target"] and
                             camera["id"] in root["cameras"] for root in self.roots),
                         "CameraRouteMissing", camera["id"],
                         f"active camera has no rendered route to {kind} on {camera['target']}. "
                         f"Enable or reconnect its {kind} route, or deactivate the camera.",
                         repair=f"Enable or reconnect its {kind} route, or deactivate the camera.")
        _require(self.roots, "UnboundOutput", "root graph",
                 "an execution graph needs an enabled Export or Present root",
                 expected='enabled Export or Present root', actual='none',
                 repair='Enable or connect an Export or Present node.')
        # A target consulted only for sizing supplies metadata, not a GPU allocation.
        used_resources = {root['resource'] for root in self.roots}
        used_resources.update(resource for operation in self.passes
                              for resource, _, _, _ in _operation_resource_uses(operation))
        self.resources = {identity: resource for identity, resource in self.resources.items() if identity in used_resources}


def _library(path, root):
    path = _resolve(path, str(path))
    library = _Library(Path(root) if root is not None else path.parent)
    try:
        library.load(path)
        diagnostics = DiagnosticBatch()
        for source, asset in library.assets.items():
            for config in asset['configurations']:
                with diagnostics.capture():
                    resolved = options.resolve_configuration(config, {}, library.label(source) + "#" + config["id"], sys.modules[__name__], library)
                    library.order(source, resolved)
        diagnostics.raise_if_any()
    except ToolingError as error:
        raise _locate(error, library)
    return library, path


def load_library(path, *, root=None):
    """Validate all declared interfaces/configurations and recursive imports.

    Reads only package-contained bounded UTF-8 JSON files and verifies the source
    snapshot before returning an interface report. Resource initialization and
    camera routes require concrete root bindings and are checked by compile_graph.
    Failure raises a stable ToolingError; no files or prior plans are modified.
    """
    library, path = _library(path, root)
    asset = library.assets[path]
    try:
        library.verify_snapshot()
    except ToolingError as error:
        raise _locate(error, library)
    return {"version": 1, "stage": "RG0", "asset": asset["id"], "default": asset["default"],
            "validation": "InterfacesOnly", "configurations": [
                {"id": c["id"], "inputs": c["inputs"], "outputs": c["outputs"]}
                for c in asset["configurations"]]}


def compile_graph(path, *, configuration=None, root=None):
    """Validate/lower one closed root graph into a deterministic RG0 plan.

    Root interface inputs must be bound by a containing graph, so a root execution
    configuration has no inputs. Imports select explicit authored configurations.
    The plan validates initialization, versions and active camera routes; it does
    not compile shaders, check scene coverage/device capabilities or submit GPU
    work. Returns copied diagnostic records only after all checks/source snapshots
    succeed. Failures leave sources and previously returned plans unchanged.
    """
    return _compile_graph(path, configuration, root)[0]


def compile_script_candidates(path, *, configuration=None, root=None):
    """Compile a root graph without linking its script endpoints, for authoring and repair.

    Returns the plan, the finished compiler holding every node output in script_outputs, and the
    root's endpoint declaration (or None). A stale endpoint therefore stays inspectable instead of
    hiding the graph; compile_graph still rejects it before a build.
    """
    return _compile_graph(path, configuration, root, links_scripts=False)


def _plan_scene_domains(compiler):
    """The declared domains of the one Scene the plan's passes read; empty when undeclared."""
    origins = {entry["scene"] for entry in compiler.passes if "scene" in entry}
    declared = [compiler.scene_domains[origin] for origin in sorted(origins) if origin in compiler.scene_domains]
    return {"scene_domains": declared[0]} if len(origins) == 1 and declared else {}


def _compile_graph(path, configuration, root, *, links_scripts=True):
    library, path = _library(path, root)
    asset = library.assets[path]
    selected = asset["default"] if configuration is None else configuration
    compiler = _Compiler(library)
    compiler.captures_script_outputs = not links_scripts
    try:
        _identifier(selected, library.label(path))
        config = _configuration(asset, selected, library.label(path))
        _require(not config["inputs"], "UnboundInput", library.label(path),
                 "root interface inputs require a containing graph; use --library to inspect the interface")
        diagnostics = DiagnosticBatch()
        library.validate_execution(path, config, {port['id'] for port in config['outputs']}, diagnostics)
        diagnostics.raise_if_any()
        outputs = compiler.expand(path, config, asset["id"], {})
        for key, value in outputs.items():
            compiler.root(asset["id"] + "/output/" + key, "Export", value)
        compiler.finish()
        if links_scripts and "script_endpoints" in config:
            endpoints.link(config["script_endpoints"], library.label(path) + "#" + selected, compiler)
        library.verify_snapshot()
    except ToolingError as error:
        raise _locate(error, library, compiler.instances)
    semantic = []
    for source in sorted(library.assets, key=library.label):
        document = library.assets[source]
        semantic.append({"source": library.label(source), "document": {
            **document, "configurations": [{k: v for k, v in c.items() if k != "layout"}
                                          for c in document["configurations"]]}})
    identity = {"documents": semantic, "configuration": selected}
    plan = {"version": PLAN_VERSION, "stage": "RG0", "execution": "ContractOnly", "asset": asset["id"],
            "configuration": selected, "selection": "Default" if configuration is None else "Explicit",
            "semantic_digest": hashlib.sha256(json.dumps(identity, sort_keys=True, separators=(",", ":")).encode()).hexdigest(),
            "dependencies": [{"source": library.label(p), "sha256": hashlib.sha256(library.bytes[p]).hexdigest()}
                             for p in sorted(library.bytes, key=library.label)],
            "source": library.label(path), "activity": compiler.activity,
            **({"script_endpoints": config["script_endpoints"]} if "script_endpoints" in config else {}),
            **_plan_scene_domains(compiler),
            "passes": compiler.passes, "resources": compiler.resources, "roots": compiler.roots,
            "cameras": compiler.cameras, "techniques": sorted(compiler.techniques),
            "checks_pending": ["ShaderBuild", "DeviceCapabilities", "SceneCoverage", "GpuExecution"]}
    return plan, compiler, config.get("script_endpoints")


# Thanks to Yuriy O'Donnell, "FrameGraph: Extensible Rendering Architecture in
# Frostbite", GDC 2017, PDF pp. 17-18 and 26-27, for reporting first and last
# uses from ordered passes, and to Zhenglong Zhou and Huabin Ling, "Render Graph,
# a Data Oriented Approach", GDC 2023, slides 15-19, for deriving a dependency
# view from rendering data. Thanks also to Hans-Kristian Arntzen, "Render graphs
# and Vulkan — a deep dive", Render target aliasing, for tracking reads and
# writes separately. Unlike Granite, this report stops at offline logical uses;
# RHI owns physical allocation and retirement.
# https://www.gdcvault.com/play/1024045/FrameGraph-Extensible-Rendering-Architecture-in
# https://forum.cocos.org/uploads/short-url/sw7bwJFORQLAJ2p5ezFZQJwOgs3.pdf
# https://themaister.net/blog/2017/08/15/render-graphs-and-vulkan-a-deep-dive/#render-target-aliasing
def describe_resource_uses(plan):
    """Group declared version reads/writes by resource in serial plan order.

    Operation numbers are zero-based indexes into plan['passes']. Roots are
    separate observations, including direct roots with no producer pass.
    """
    uses = {resource: [] for resource in plan['resources']}
    for ordinal, operation in enumerate(plan['passes']):
        for resource, read, write, defined in _operation_resource_uses(operation):
            record = {'operation': ordinal}
            if read is not None:
                record['read'] = read
            if write is not None:
                record.update(write=write, defined=defined)
            uses[resource].append(record)

    roots = {}
    for root in plan['roots']:
        roots.setdefault(root['resource'], []).append({key: root[key] for key in ('id', 'kind', 'version')})
    return [{'resource': resource, 'type': description['type'], 'uses': uses[resource],
             'roots': roots.get(resource, [])} for resource, description in sorted(plan['resources'].items())]


def _dump_resource_uses(plan):
    yield "Logical resource uses (serial operation numbers):"
    for row in describe_resource_uses(plan):
        uses = row['uses']
        span = f"{uses[0]['operation']:03}..{uses[-1]['operation']:03}" if uses else "no pass use"
        summary = f"    {row['resource']} [{row['type']}] {span}"
        if row['roots']:
            summary += " | " + ", ".join(f"{root['kind']} {root['id']} reads @{root['version']}" for root in row['roots'])
        yield summary
        for use in uses:
            ordinal = use['operation']
            access = []
            if 'read' in use:
                access.append(f"reads @{use['read']}")
            if 'write' in use:
                defined = "" if use['defined'] else " (undefined)"
                access.append(f"writes @{use['write']}{defined}")
            yield f"        {ordinal:03} {plan['passes'][ordinal]['id']}: " + ", ".join(access)


def dump_plan(plan):
    """Format the validated plan as readable text; includes source/instance IDs."""
    lines = [f"RG0 serial plan {plan['asset']}#{plan['configuration']} (contract only)"]
    if 'scene_domains' in plan:
        lines.append(f"Scene domains of {plan['scene_domains']['id']}:")
        lines += ['    ' + line for line in domains.describe(plan['scene_domains']['domains'])]
    for ordinal, entry in enumerate(plan["passes"]):
        detail = " " + entry["configuration"] if entry["kind"] == "Raster" else ""
        lines.append(f"{ordinal:03} {entry['id']} {entry['kind']}{detail} [{entry['source']}#{entry['asset_configuration']}]")
        if entry["kind"] == "Raster":
            lines.append(f"    scene: {entry['scene']}; view: {entry['view']}; technique: {entry['technique']}")
        if entry['kind'] == 'Upscale':
            source = entry['source_color']
            lines.append(f"    bilinear source: {source['resource']}@{source['input_version']}")
        if entry['kind'] == 'Accumulate':
            lines.append(f"    compensated linear RGB mean; samples: {entry['samples']}; reset: camera/scene/extent/shaders")
        if entry['kind'] == 'Denoise':
            lines.append(f"    OIDN RT HDR; quality: {entry['quality']}; before display conversion")
        if entry['kind'] == 'ToneMap':
            lines.append(f"    {entry.get('curve', 'Reinhard')} + sRGB; exposure multiplier: {entry['exposure']}")
        if entry['kind'] == 'Antialias':
            lines.append(f"    FXAA; mode: {entry['mode']}")
        if entry['kind'] == 'RayTracing':
            if 'work_items' in entry:
                lines.append(f"    launch: {entry['work_items']} scene work items")
            elif 'color' in entry['attachments']:
                target = entry['attachments']['color']['resource']
                target_kind = 'storage texture' if entry.get('storage_texture') else 'color target'
                lines.append(f"    launch: {entry['dimensions']}; {target_kind}: {target}")
            else:
                lines.append(f"    launch: {entry['dimensions']}; shader-writable textures")
            if 'source_kind' in entry:
                lines.append(f"    source: {entry['source_kind']} (scene compute pass in the ray sequence)")
            for source in buffers.get_sampled_textures(entry):
                lines.append(f"    sampled color: {source['resource']}@{source['input_version']}")
        for name, use in entry.get('buffers', {}).items():
            lines.append(f"    {name}: {use['resource']}@{use['input_version']} -> @{use['output_version']} ({use['access']})")
        for aspect, attachment in entry.get("attachments", {}).items():
            lines.append(f"    {aspect}: {attachment['resource']}@{attachment['input_version']} -> "
                         f"@{attachment['output_version']} {attachment['load']}/{attachment['store']} "
                         f"defined={str(attachment['defined']).lower()}")
        if "resource" in entry:
            lines.append(f"    {entry['resource']}@{entry['version']}")
        if entry["dependencies"]:
            lines.append("    after: " + ", ".join(entry["dependencies"]))
    for root in plan["roots"]:
        lines.append(f"Root {root['id']}: {root['kind']} {root['resource']}@{root['version']}")
    lines.extend(_dump_resource_uses(plan))
    for identity, resource in plan['resources'].items():
        if 'shader_struct' in resource:
            record = resource['shader_struct']
            size = (f"{record['stride']} bytes per element, {resource['extent'][0]} bytes allocated"
                    if 'stride' in record else 'size resolved by Build Graph')
            lines.append(f"{identity}: {record['count']} × {record['type']} from {record['source']} ({size})")
    lines.append("Authored techniques: " + ", ".join(plan["techniques"]))
    lines.append("Pending: " + ", ".join(plan["checks_pending"]))
    return "\n".join(lines)


def _target(identity, kind, presentation=False):
    return {"id": identity, "kind": "Target", "type": kind, "format": FORMATS[kind][0],
            "extent": [640, 480], "samples": 1, "imported": presentation,
            "initialized": False, "presentation": presentation}


def _raster_asset():
    configs = []
    for mode in MODES:
        node = {"id": "draw", "kind": "Raster", "mode": mode, "vertex_layout": "RendererStatic",
                "material": "DefaultOpaque", "depth_load": "Clear", "depth_store": "Store"}
        inputs = [{"id": "scene", "type": "Scene"}, {"id": "view", "type": "View"},
                  {"id": "depth", "type": "DepthTexture"}]
        outputs = [{"id": "depth", "type": "DepthTexture", "source": "draw.depth", "required": mode == "DepthOnly"}]
        if mode == "ColorAndDepth":
            node.update(color_load="Clear", color_store="Store")
            inputs.append({"id": "color", "type": "ColorTexture"})
            outputs.append({"id": "color", "type": "ColorTexture", "source": "draw.color", "required": False})
        configs.append({"id": mode, "inputs": inputs, "outputs": outputs, "nodes": [node],
                        "edges": [{"from": "input." + p["id"], "to": "draw." + p["id"]} for p in inputs]})
    return {"version": 1, "id": "RasterizeGraph", "default": "ColorAndDepth", "configurations": configs}


def _root_asset(output):
    depth_only = output == "depth"
    presentation = output == "presentation"
    kind = "DepthTexture" if depth_only else "ColorTexture"
    nodes = [{"id": "scene", "kind": "Scene"},
             {"id": "camera", "kind": "Camera", "active": True,
              "role": "Presentation" if presentation else "Offscreen", "target_type": kind},
             _target("depth", "DepthTexture"),
             {"id": "raster", "kind": "Subgraph", "asset": "rasterize.lurender.json",
              "configuration": "DepthOnly" if depth_only else "ColorAndDepth"},
             {"id": "output", "kind": "Present"} if presentation else
             {"id": "output", "kind": "Export", "type": kind}]
    edges = [{"from": "scene.scene", "to": "raster.scene"},
             {"from": "camera.view", "to": "raster.view"},
             {"from": "depth.texture", "to": "raster.depth"}]
    if not depth_only:
        nodes.insert(2, _target("color", "ColorTexture", presentation))
        edges.append({"from": "color.texture", "to": "raster.color"})
    aspect = "depth" if depth_only else "color"
    edges += [{"from": aspect + ".texture", "to": "camera.target"},
              {"from": "raster." + aspect, "to": "output.color" if presentation else "output.texture"}]
    return {"version": 1, "id": "Main", "default": "Default", "configurations": [
        {"id": "Default", "inputs": [], "outputs": [], "nodes": nodes, "edges": edges}]}


def new_workspace(destination, *, output="presentation", renderer_static=False, profiles=None, template="raster"):
    """Publish an editable built-in render graph template in a new directory.

    template selects raster (the default), forward-lit, restir-di, visibility-buffer,
    secondary-ray-starter, visibility-secondary-rays, hybrid-shadows, hybrid-reflections, hybrid-indirect-diffuse, tiled-vbuffer-nee,
    compute-ray-tracing,
    mixed-geometry, virtual-detector, simple-compute-ray-tracing,
    veach-guibas-mis, line-sampling, ris-projected-solid-angle, salesin-jarosz-lines,
    polygonal-light-sampling, slice-sampling-luminaire, rough-pair-slice, steinberg-plt, steinberg-physical-optics,
    wave-tracing, wave-ray-tracing, restir-gi,
    rao-blackwell-mh, conditional-restir or one-more-vertex-nee. Offscreen
    Renderer raster creation copies the engine default package, including its shaders and shared
    view-relative RenderSize controls. Other Renderer templates also use offscreen output.
    output is presentation, offscreen or depth. Creation never overwrites an
    existing directory; staged files are validated before publication and cleaned
    up on failure. This is graph source creation, not game-project/SDK setup.
    renderer_static also stages the Renderer-compatible manifest and editable
    shader functions for explicitly selected profiles in the same transaction.
    Returns the saved root path; performs no downloads, shader builds or GPU work.
    """
    from .templates import TemplateFile, stage_project, publish_project, discard_staging

    _enum(output, ("presentation", "offscreen", "depth"), "new graph")
    _require(renderer_static == (profiles is not None), "Schema", "new graph",
             "Renderer sources require --renderer-static and explicit --profiles together")
    from .render_graph_templates import TEMPLATES, template_files
    _enum(template, TEMPLATES, "new graph template")
    destination = Path(destination).absolute()
    files = [TemplateFile("rasterize.lurender.json", canonical_asset(_raster_asset()).decode()),
             TemplateFile("main.lurender.json", canonical_asset(_root_asset(output)).decode())]
    should_copy_template = template != "raster" or (renderer_static and output == "offscreen")
    if should_copy_template:
        _require(renderer_static and output == "offscreen", "Capability", template,
                 "this template creates an offscreen Renderer graph; select --renderer-static --output offscreen and explicit --profiles")
        files = [TemplateFile(path, text) for path, text in template_files(template, profiles, sys.modules[__name__]).items()]
    staged = stage_project(files, destination)
    try:
        compile_graph(staged.staging / "main.lurender.json")
        if renderer_static and not should_copy_template:
            from .render_graph_build import new_build_sources
            new_build_sources(staged.staging / "main.lurender.json",
                              renderer_static=True, profiles=profiles)
        publish_project(staged)
    except BaseException:
        discard_staging(staged)
        raise
    return destination / "main.lurender.json"
