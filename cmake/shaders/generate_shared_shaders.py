"""Publish separately compiled LUSL libraries at the existing Slang include paths.

A library is a translation unit, not a textual LUSL include. Keep the compiler's
line mapping and qualify its private names: a ray wrapper can include many
independently lowered units, each of which starts numbering helpers at zero.
"""
from __future__ import annotations

import argparse
import difflib
import json
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
# Slang-only interop included in the published file itself. Existing isolated
# SDK clients capture math.slang as a single file.
INTEROP = {
    "renderer_dynamic_diffuse": ("probe_ray_query",),
    "renderer_gpu_preview": ("preview_bindings", "preview_ray_query"),
    "math": ("math_interop",),
    "double_float": ("double_float_target",),
    "metropolis": ("metropolis_precision",),
    "prepared_categorical": ("categorical_precision",),
    "ggx_albedo_table": ("ggx_albedo_table_binding",),
    "ltc_table": ("ltc_table_binding",),
    "ray_triangle_loop": ("ray_triangle_capture",),
    "stochastic_reuse": ("pairwise_buffer_reader",),
    "renderer_atmosphere_transport": ("atmosphere_sampler",),
    "visibility_buffer": ("visibility_bindings",),
    "scene_shader": ("scene_callbacks", "scene_weighted_index", "scene_word_atomics"),
    "scene_query": ("scene_stable_order",),
}

# These switches belong to the including Slang kernel. Compile every combination
# in isolation. Keep identical lines shared, including the compiler's #line map.
VARIANTS = {
    "renderer_gpu_preview": ("LUDUS_GPU_PREVIEW_CACHE_HIT",),
    "ray_shader": ("LUDUS_SCENE_RAY_INTERFACE",),
    "ray_line_visibility": ("LUDUS_SCENE_LINE_TRIANGLE_LOOP",),
    "renderer_atmosphere_surface": ("LUDUS_DEFERRED_SKIN", "LUDUS_DEFERRED_SKY_VISIBILITY_INPUT", "LUDUS_DXIL"),
    "renderer_atmosphere_transport": ("LUDUS_ATMOSPHERE_SURFACE",),
    "scene_query": ("LUDUS_SCENE_QUERY_BVH_PROVIDER", "LUDUS_SCENE_QUERY_TRIANGLE_SCAN",
                    "LUDUS_SCENE_QUERY_ANALYTIC_PROVIDER", "LUDUS_SCENE_QUERY_ANALYTIC_FIRST",
                    "LUDUS_SCENE_QUERY_VOXEL_PROVIDER", "LUDUS_SCENE_QUERY_FIELD_PROVIDER"),
    "scene_shader": ("LUDUS_ATMOSPHERE_SKY_BINDING", "LUDUS_AERIAL_PERSPECTIVE_BINDING"),
    "visibility_buffer": ("LUDUS_RENDER_GRAPH_VISIBILITY_INPUTS",),
}
# Outputs whose unprefixed name an input already takes, with the name Slang and SDK imports publish.
PUBLISHED_PARAMETERS = {
    "ClipPolygonToUpperHemisphere": {"clippedPositions": "outPositions"},
    "TryClipProjectedPolygonToUpperHemisphere": {"clippedPolygon": "inoutPolygon"},
    "TryPrepareProjectedSolidAnglePolygon": {"preparedPolygon": "outPolygon"},
    "TryPrepareLinearlyTransformedCosinePolygon": {"preparedPolygon": "outPolygon"},
}
FUNCTION = re.compile(r"\b(\w+)(?:<[^<>(){};]*>)?\(([^(){};]*)\)(?:\s*:\s*\w+)?\s*([{;])")
WRITTEN_PARAMETER = re.compile(r"\b(out|inout)\s+[\w:]+(?:<[^<>]*>)?\s+(\w+)")
TIMEOUT_SECONDS = 60


def publish_parameter_names(body: str, private_prefix: str) -> str:
    """Restore the direction prefix that Slang parameters carry and LUSL ones drop.

    The published names are also the labels of the SDK's LUSL imports and the signatures
    that the Editor's Shader API lists. Helpers the compiler generates keep their names.
    """
    output = []
    position = 0
    for match in FUNCTION.finditer(body):
        if match[1].startswith(private_prefix):
            continue
        names = {}
        for direction, name in WRITTEN_PARAMETER.findall(match[2]):
            published = PUBLISHED_PARAMETERS.get(match[1], {}).get(name)
            if published is None and re.match(r"(?:out|inout)[A-Z]|_?lusl", name) is None:
                published = direction + name[0].upper() + name[1:]
            if published is not None:
                names[name] = published
        if not names:
            continue
        end = match.end()
        if match[3] == "{":
            depth = 1
            while depth != 0:
                depth += {"{": 1, "}": -1}.get(body[end], 0)
                end += 1
        text = body[match.start():end]
        for name, published in names.items():
            if re.search(rf"\b{published}\b", text):
                raise ValueError(f"{match[1]}: {published} is already used beside parameter {name}")
            text = re.sub(rf"(?<!\.)\b{name}\b", published, text)
        output += [body[position:match.start()], text]
        position = end
    return "".join(output) + body[position:]


def combine(condition: str, enabled: str, disabled: str) -> str:
    # A directive must never split a conditional block emitted for an inner
    # switch. Treat the entire nested branch as a unit when factoring lines.
    def blocks(source: str) -> list[str]:
        result = []
        depth = 0
        for line in source.splitlines(keepends=True):
            if depth == 0:
                result.append(line)
            else:
                result[-1] += line
            if line.startswith("#if"):
                depth += 1
            elif line.startswith("#endif"):
                depth -= 1
        if depth != 0:
            raise ValueError("unbalanced generated conditional")
        return result

    left = blocks(enabled)
    right = blocks(disabled)
    output = []
    for tag, a, b, c, d in difflib.SequenceMatcher(None, left, right, autojunk=False).get_opcodes():
        if tag == "equal":
            output.extend(left[a:b])
            continue
        output.append(f"#if {condition}\n")
        output.extend(left[a:b])
        if c != d:
            output.append("#else\n")
            output.extend(right[c:d])
        output.append("#endif\n")
    return "".join(output)


def compile_variants(luslc: Path, directory: Path, name: str, source: str, switches: tuple[str, ...]) -> str:
    if switches:
        switch = switches[0]
        pattern = rf"^#(?:undef {switch}|define {switch} 0)$"
        active, count = re.subn(pattern, f"#define {switch} 1", source, flags=re.MULTILINE)
        if count != 1:
            raise ValueError(f"{name}: expected one default for {switch}")
        condition = f"defined({switch})"
        if f"#define {switch} 0" in source and switch != "LUDUS_SCENE_RAY_INTERFACE":
            condition += f" && {switch} != 0"
        return combine(condition,
                       compile_variants(luslc, directory, name, active, switches[1:]),
                       compile_variants(luslc, directory, name, source, switches[1:]))

    owner = directory / f"{name}.lusl"
    owner.write_text(source, encoding="utf-8")
    output = directory / "generated.slang"
    subprocess.run(
        [luslc, "lower", "--style", "strict", "--output", output, owner.name],
        cwd=directory, check=True, timeout=TIMEOUT_SECONDS,
    )
    return output.read_text(encoding="utf-8")


def lower(luslc: Path, directory: Path, name: str) -> str:
    owner = directory / f"{name}.lusl"
    authored = owner.read_text(encoding="utf-8")
    source = compile_variants(luslc, directory, name, authored, VARIANTS.get(name, ()))
    banner, body = source.split("\n", 1)
    prefix = "Ludus" + "".join(word.capitalize() for word in name.split("_"))
    body = re.sub(r"\b_luslParameter", "luslParameter", body)
    body = re.sub(r"\b_lusl", prefix, body)
    body = publish_parameter_names(body, prefix)
    # The polygon import declares two private extents, shared with its owner
    # at LUSL compile time but local to each separately compiled Slang unit.
    body = re.sub(r"\bLTC_(INPUT|CLIPPED)_CAPACITY\b", prefix + r"\1Capacity", body)
    if name == "scene_payload":
        # The flat payload grammar only permits the struct and a once guard.
        body = re.sub(r'^#line .*\n', '', body, flags=re.MULTILINE)
    if name == "renderer_deferred_fullscreen":
        # Keep the public RHI location and native POSITION semantic of the
        # deferred quad. Standalone LUSL would assign TEXCOORD0.
        body = '#include "raster_bindings.slang"\n' + body.replace(
            "[[vk::location(0)]] float4 PositionUv : TEXCOORD0;",
            "LUDUS_SHADER_LOCATION(0) float4 PositionUv : POSITION;")
    if name == "visibility_buffer" or name.startswith("wave_"):
        # SM 6.0 forbids vector IR across call boundaries. These libraries also compile standalone,
        # without the RHI macros, so guard the attribute in the published Slang.
        body = body.replace("[noinline]\n", "#if !defined(LUDUS_DXIL)\n[noinline]\n#elif LUDUS_DXIL == 0\n[noinline]\n#endif\n")
    if name == "renderer_gpu_preview":
        # DXC rejects this out-of-line vector signature at shader model 6.0.
        body = body.replace("[noinline]\nfloat4 Texture(", "LUDUS_SHADER_NOINLINE_WHEN_SUPPORTED\nfloat4 Texture(")
        # Graphs call ComputeMain from their own annotated entry. Standalone
        # recipes use the dimensions in the public layout (or variant override).
        entry = ("#ifndef LUDUS_RENDER_GRAPH_RAY_PIPELINE\n"
                 "[numthreads(LUDUS_GPU_PREVIEW_TRANSPORT_GROUP_WIDTH, "
                 "LUDUS_GPU_PREVIEW_TRANSPORT_GROUP_HEIGHT, 1)]\n#endif")
        body, count = re.subn(r'\[shader\("compute"\)\]\n\[numthreads\(\d+, \d+, 1\)\]', entry, body)
        if count != 1:
            raise ValueError("expected one preview entry")
    elif name.startswith("renderer_gpu_preview_"):
        # Forward workgroup and traversal switches to the imported kernel.
        defines = re.findall(r"^#define LUDUS_\w+ \d+$", authored, flags=re.MULTILINE)
        if not defines or '#include "renderer_gpu_preview.slang"' not in body:
            raise ValueError(f"{owner.name}: incomplete preview variant")
        body = "\n".join(defines) + "\n" + body
    if name == "coated_diffuse":
        # Preserve the published CoatingSample field spelling for both caller languages.
        body = re.sub(r"\bIsAccepted\b", "Accepted", body)
    # A library may call a provider implemented in its including kernel.
    # Slang reflection compiles the library in isolation and needs its prototype.
    if name == "ray_bvh_traversal":
        body = "bool IsBvhCandidateAccepted(uint triangle, float2 barycentric);\n" + body
    if name == "reference_strand_scene":
        body = "uint4 ReadReferenceStrandWord(uint index);\n" + body
    for adapter in INTEROP.get(name, ()):
        include = f'#include "{adapter}.slang"'
        if body.count(include) != 1:
            raise ValueError(f"{owner.name}: expected one {include}")
        bridge = (directory / f"{adapter}.slang").read_text(encoding="utf-8")
        body = body.replace(include, bridge.removeprefix("#pragma once\n").rstrip())
    # Retain the license and reference notices with the distributable module.
    comments = [line for line in authored.splitlines()
                if line.startswith("//") and not line.startswith("///")]
    notices = "\n".join(comments)
    return f"{banner}\n#pragma once\n// clang-format off\n{notices}\n{body}// clang-format on\n"


def generate(luslc: Path, root: Path, check: bool) -> bool:
    configuration = json.loads((root / "config/lusl_migration.json").read_text(encoding="utf-8"))
    modules = [Path(name) for name in configuration["generated"]]
    outputs = {}
    with tempfile.TemporaryDirectory(prefix="ludus-libraries-") as temporary:
        directory = Path(temporary)
        for library in sorted({module.parent for module in modules}):
            for path in (root / library).glob("*"):
                if path.suffix in {".lusl", ".luslh", ".slang", ".h", ".inc"}:
                    shutil.copyfile(path, directory / path.name)
            for path in (root / library.parent / "include").rglob("*"):
                if path.suffix in {".h", ".inc", ".luslh"}:
                    shutil.copyfile(path, directory / path.name)
        for include in ("modules/content/scene_format/include", "modules/content/render_graph_format/include",
                        "modules/graphics/rhi/shaders"):
            for path in (root / include).rglob("*"):
                if path.suffix in {".h", ".luslh", ".slang"}:
                    shutil.copyfile(path, directory / path.name)
        for module in modules:
            text = lower(luslc, directory, module.stem)
            (directory / module.name).write_text(text, encoding="utf-8")
            outputs[root / module] = text
    success = True
    for output, text in outputs.items():
        if output.exists() and output.read_text(encoding="utf-8") == text:
            continue
        if check:
            print(f"{output}: stale shared module, build ludus_generate_shared_shaders")
            success = False
        else:
            output.write_text(text, encoding="utf-8")
    return success


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--luslc", required=True, type=Path)
    parser.add_argument("--root", type=Path, default=ROOT)
    parser.add_argument("--check", action="store_true")
    options = parser.parse_args()
    raise SystemExit(0 if generate(options.luslc.resolve(), options.root, options.check) else 1)
