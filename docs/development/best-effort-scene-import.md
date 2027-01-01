# Best-effort scene import (pbrt-v4, glTF 2.0, OBJ, voxel files)

Status: glTF 2.0/GLB and Wavefront OBJ/MTL front-ends, October 18, 2026, on top
of the authored-lighting pbrt import of October 13, 2026. Importer ids
`pbrt-best-effort-v1`, `gltf-best-effort-v1`, `obj-best-effort-v1` and, from
December 24, 2026, `voxel-chunk-mesh-v1`; report schema `1`. October 30, 2026: exact vertex compaction retains the supplied PBRT
Bistro's complete triangle geometry within the encoded bundle budget.

`Ludus::SceneCook` has two pbrt paths. `pbrt-reference-v1` is the frozen,
byte-identical cooker for the recorded goldens; it rejects anything it does
not model exactly. The best-effort importers accept general pbrt-v4, glTF 2.0
(JSON or GLB) and Wavefront OBJ scenes, approximate what the runtime cannot
represent, fit the result into the LUSCN01 v7 import profile and explain every
compromise in a versioned JSON report. All of them are native C++; neither the
cook nor its tests run Python.

The four best-effort front-ends only parse: each builds the same
format-neutral intermediate representation (SceneIR,
`modules/content/scene_cook/src/importers/scene_ir.h`) and hands it to one
shared budget planner, texture cook, bake and report writer. The IR keeps the
complete source data a front-end can express, not the LUSCN capacities, so a
later cooked-format revision can lift the limits without touching the parsers
(see [what the import profile cannot carry](#what-the-import-profile-cannot-carry-yet)).

## Running it

```sh
ludus-cook pbrt   path/to/scene.pbrt out/scene-dir    # writes scene.luscn, import-report.json, LICENSE.txt
ludus-cook gltf   path/to/scene.glb  out/scene-dir    # .gltf or .glb
ludus-cook obj    path/to/scene.obj  out/scene-dir
ludus-cook import path/to/any-entry  out/scene-dir    # importer chosen from the file's content
ludus-cook import path/to/any-entry  --dry-run        # parses and plans; prints the report only
ludus-cook gltf   path/to/scene.gltf out/scene-dir --workers 4  # decodes textures on 4 workers + the caller
```

A dry run reads geometry (so counts and budgets are real) but decodes no
images and packs no bundle. The same entry points are public API in
`ludus/content/scene_cook/best_effort_import.h`: `ImportPbrtBestEffort`,
`ImportGltfBestEffort`, `ImportObjBestEffort`, `ImportVoxelAsset` and the detecting
`ImportSceneBestEffort`.

**Format detection** looks at the first 4 KiB, not the extension: the `VOX `
magic or a `"ludus.voxel-source"` format value selects a
[voxel file](#voxel-files), the GLB magic or another leading `{` selects glTF, an OBJ record keyword (`v`, `vt`, `f`, `mtllib`,
…) selects OBJ, and a capitalised pbrt directive selects pbrt. Only a
comment-only prefix falls back to the `.pbrt`, `.gltf`/`.glb` or `.obj`
extension; anything else is reported as unsupported.

The entry file's directory is the import root. Every dependency (pbrt
includes, PLY meshes, MTL libraries, external glTF buffers and images) must
resolve inside it; parsers receive dependencies through a bounded resolver and
never perform file or network I/O themselves. Remote URIs are not fetched.

**On Windows** `ludus-cook` and the scene cooker run the same imports and cooks
as on Linux and macOS. Paths given on the command line may use `\` or `/` and
any Unicode characters. Resolved paths are reported with `/` separators, such as
`C:/scenes/staircase/scene-v4.pbrt`. Dependency names inside a scene are
relative paths with `/` separators everywhere. On Windows a name that holds `\`,
a drive or another `:` is rejected as escaping the import root. Immutable
release files are published as hard links, so the project and release
directories must be on an NTFS volume.

## What is read

- A streaming, locale-free tokenizer (64 KiB window, 4096-byte token limit)
  with `file:line` on every diagnostic.
- Graphics state: every transform directive, `AttributeBegin`/`End`,
  `TransformBegin`/`End`, `CoordinateSystem`/`CoordSysTransform`,
  `ReverseOrientation`, named materials, textures and media.
- `Include` and `Import`, contained in the entry file's directory, limited to
  a depth of 32 and with cycle detection. A failed include is a warning; a
  syntax error stops only the file that contains it.
- `ObjectBegin`/`ObjectInstance` are kept as objects and instances in the IR
  and expanded when meshes are baked.
- Shapes: `plymesh` (ASCII, binary little- and big-endian; cached per file),
  `trianglemesh`, `bilinearmesh`, `disk` and `sphere` (tessellated) and the
  `loopsubdiv` control cage. Curves and other shapes are skipped and counted.
- Images: see [texture and environment decoding](#texture-and-environment-decoding).
  An unreadable surface texture falls back to a swatch with `TEXTURE_UNREADABLE`,
  while an unreadable lighting environment rejects the import rather than
  discarding illumination.

PBRT material `string normalmap` images use linear RGB data, the engine's
MikkTSpace tangent frames and the existing v6 surface-map packing. Image rows
and green values are preserved; the mesh UV conversion supplies the image's
vertical orientation. This retains the authored detail under the engine's tangent
convention, rather than establishing pixel parity with PBRT's shading frames.
Triangle meshes and PLY triangles without stored UVs receive PBRT's per-triangle
(0,0), (1,0), (1,1) defaults before tangent generation; corners split where the
implicit coordinates differ. Other unavailable mappings are reported with
`TANGENTS_GENERATED`.
Normal image paths must remain inside the import root and join the input digest
closure, including when declared in an included material file.

Shape `float alpha` and `texture alpha` use independent material variants, cached
per source material and coverage source. They do not mutate named materials or
other instances. Constants and float `constant` textures are retained; float
`imagemap` sources follow PBRT's scalar selection: non-opaque image alpha wins,
otherwise the decoded RGB mean is used. PNG defaults to sRGB decoding, other
containers to linear, with explicit `encoding`, `scale` and `invert` honored.
The declared encoding also decodes alpha, matching PBRT's image-channel access.
The resulting linear coverage is quantized to RGBA8 and tested
at 0.5; fractional/stochastic transparency is approximated by this binary mask
(`ALPHA_APPROXIMATED`, informational). The base image's alpha does not multiply
PBRT shape coverage. Undefined or unreadable masks fall back to opaque with a
diagnostic. Procedural float textures retain their reported constant fallback.

These conventions follow Matt Pharr, Wenzel Jakob and Greg Humphreys's
[pbrt-v4 input format](https://www.pbrt.org/fileformat-v4),
[normal-image loading](https://github.com/mmp/pbrt-v4/blob/master/src/pbrt/scene.cpp)
and [scalar image selection](https://github.com/mmp/pbrt-v4/blob/master/src/pbrt/util/mipmap.cpp).

## glTF 2.0 / GLB profile (`gltf-best-effort-v1`)

The static triangle-mesh subset of the
[glTF 2.0 specification](https://registry.khronos.org/glTF/specs/2.0/glTF-2.0.html).
JSON is read through the strict FoundationParsing facade (duplicate keys,
invalid UTF-8 and over-limit documents fail); positions in the report are file
names only, because JSON values carry no line numbers.

| Feature | Support |
| --- | --- |
| Containers | `.gltf` JSON, `.glb` (JSON + BIN chunks; unknown chunks skipped); `asset.version` 2.x |
| Buffers | GLB BIN chunk, base64 `data:` URIs, external files (percent-decoded, inside the import root) |
| Buffer views and accessors | offsets, interleaved `byteStride`, every component type, `normalized`, accessors without a buffer view (zeros); bounds checked before any allocation |
| Primitives | `TRIANGLES`; `TRIANGLE_STRIP`/`TRIANGLE_FAN` converted to lists; indexed (`uint8/16/32`) and non-indexed; points/lines skipped (`PRIMITIVE_SKIPPED`) |
| Attributes | `POSITION`, `NORMAL`, `TEXCOORD_0`, `TANGENT`; others (`TEXCOORD_1+`, `COLOR_0`, joints, weights) reported (`ATTRIBUTE_IGNORED`). Without `NORMAL` every triangle corner gets its own vertex so generated normals are flat, as the specification requires |
| Nodes | hierarchy of `matrix` or TRS (unit quaternion) transforms, default `scene` (or all root nodes without scenes); cycles, multiple parents and non-finite transforms fail |
| Instancing | a mesh placed by several nodes stays one IR object with one instance per node; mirrored placements flip winding |
| Materials | `baseColorFactor`/`baseColorTexture`, metallic/roughness factors and `metallicRoughnessTexture` (blue/green, repacked into the surface map), `emissiveFactor` (+ `KHR_materials_emissive_strength`), `normalTexture`, `emissiveTexture`, `alphaMode`, `alphaCutoff`, `doubleSided`; the glTF default material (white, metallic 1, roughness 1) |
| Samplers | repeat, clamp and [mirrored repeat](#gltf-mirrored-repeat); a clamp on one axis only, or beside a mirrored texture, is approximated (`TEXTURE_APPROXIMATED`) |
| Images | PNG and JPEG by URI, data URI or buffer view |
| Cameras | the first perspective camera in scene order (`yfov`, `aspectRatio`, `znear`, `zfar`); orthographic is approximated |
| Lights | `KHR_lights_punctual` directional (lux), point and spot (candela) with colour, intensity and cone angles; `range` reported |
| Extensions | `KHR_lights_punctual`, `KHR_materials_emissive_strength` and `KHR_mesh_quantization` are implemented. [`KHR_texture_transform`](#gltf-texture-transforms) is implemented for one transform per material. The [scalar anisotropy profile](#gltf-anisotropy) admits an optional subset of `KHR_materials_anisotropy`. The importer rejects other required extensions with `EXTENSION_REQUIRED` and reports ignored optional extensions with `EXTENSION_IGNORED`. |
| Not imported (reported) | ambient occlusion textures (`TEXTURE_DROPPED`), skins and animation (`ANIMATION_IGNORED`, undeformed mesh with static node transforms), morph targets, sparse accessors, Draco/meshopt without an uncompressed fallback, `KHR_texture_basisu`/WebP images, `KHR_materials_*` beyond emissive strength and the scalar anisotropy profile |

For `ATTRIBUTE_IGNORED`, check the severity in the World import report.

- **Info** identifies a vertex attribute outside the supported set. If a
  texture needs a second UV set, bake the mapping onto `TEXCOORD_0` and update
  the texture binding in a separate export. For custom data such as a pivot,
  bake the desired static pose into the mesh. Keep the original source if you
  need the extra data or animation.
- **Warning** about a count mismatch means the importer dropped the named
  attribute and kept the primitive without it. Re-export one value for each
  `POSITION` vertex in that primitive. For example, a seam that splits a vertex
  needs corresponding UVs for both copies.

When `PRIMITIVE_SKIPPED` names points or lines, the importer keeps supported
triangles and omits those primitives. To keep a point scan, reconstruct a
surface in the source tool. For a line, give it width and convert it to a
mesh. Export the resulting faces and check the World preview again. Changing
the primitive mode alone can join unrelated vertices. If the report names an
unknown mode, validate the source and re-export it as triangles.

For an optional `KHR_texture_basisu` or `EXT_texture_webp` image, Ludus reads
the core PNG or JPEG fallback. If `TEXTURE_UNREADABLE` names
`textures[2].source`, the third texture lacks a usable core image index.
Re-export with the fallback enabled and verify the texture in **Albedo** after
a full import. If the asset requires the compressed extension, disable it on
export so the asset can load without it. See the
[Khronos fallback examples](https://github.com/KhronosGroup/glTF/blob/main/extensions/2.0/Khronos/KHR_texture_basisu/README.md).

If the asset requires Draco, the CLI and World import preview reject it with
`EXTENSION_REQUIRED`. Re-export with **Draco mesh compression** disabled. If
Draco is optional, the importer uses ordinary accessors. It skips a
Draco-tagged primitive whose POSITION accessor lacks an uncompressed buffer
view and reports `PRIMITIVE_SKIPPED` with the same repair.

### glTF mirrored repeat

A mirrored-repeat sampler reflects every second copy of a texture, so one cell of
a symmetric tile, panel or ornament can cover a surface without broken joints.
Cooked materials store only repeat or clamp. When a material's `TEXCOORD_0`
leaves the 0 to 1 tile, the importer bakes the cell and its reflection into the
cooked texture, halves that coordinate in the material's meshes and repeats the
result. It does this only on the mirrored axis. The other textures of the
material are duplicated to match, because they share its coordinates.

![The same tiled panel imported twice. On the left every cell repeats unreflected and the stars break at each joint. On the right the reflected cells join into complete stars.](images/gltf-mirrored-repeat.png)

*One quarter-star cell with mirrored repeat on both axes, imported as plain repeat
(left) and with the reflection baked in (right).*

- Each mirrored axis doubles the cooked texture. A 1024 x 1024 cell mirrored on
  both axes cooks as 2048 x 2048, the largest square texture a bundle stores. A
  larger cell is halved to fit and reported as `TEXTURE_DOWNSCALED`.
- Coordinates inside the tile never show the reflection. That texture keeps its
  size and cooks as repeat, which can blend opposite borders in the outermost
  half texel.
- A replacement for a baked texture must also hold the cell and its reflection.
  To change one cell, edit the source image and import again.
- If another texture of the material clamps, the importer drops the reflection
  and names the material in a `TEXTURE_APPROXIMATED` warning. Use a repeating
  wrap mode for every texture of the material and export again.

### glTF texture transforms

`KHR_texture_transform` scales, turns or moves a texture on a surface, for
example to repeat a floor tile many times or to select one part of an atlas.
Cooked materials have no such field. The importer applies the transform to the
texture coordinates of each mesh that uses the material, so the size of the
cooked textures does not change.

![The Khronos texture transform test imported twice. On the left the top row repeats one "not supported" quadrant and no arrow ends at its check mark. On the right the top row shows three different quadrants labelled U, V and UV, and every arrow ends at its check mark.](images/gltf-texture-transform.png)

*The Khronos
[TextureTransformTest](https://github.com/KhronosGroup/glTF-Sample-Assets/tree/main/Models/TextureTransformTest)
model (Microsoft, CC0 1.0), imported without the transform (left) and with it
(right). Unlit view of the cooked textures.*

- All stored textures of a material share one set of coordinates. If their
  transforms differ, every texture follows the first one present, in the order
  base color, metallic-roughness, normal, emissive. A `TEXTURE_APPROXIMATED`
  warning names the material. To keep each texture correct, export again with the
  same transform on all of them. A texture without a transform counts as different.
- The importer reads only `TEXCOORD_0`. If a transform selects another set and
  the texture itself uses `TEXCOORD_0`, the importer keeps that untransformed
  mapping, which exporters can supply as a fallback, and names the material in a
  `TEXTURE_APPROXIMATED` warning.
- A transform that turns or reflects a normal map also turns its lighting
  direction. The importer then replaces the authored tangents of that mesh with
  [generated ones](#tangents) and reports `TANGENTS_GENERATED`.
  [Brushed metals](#gltf-anisotropy) need the authored tangents for their
  highlight, so a brushed metal with such a normal map takes the isotropic
  fallback and is named in a `MATERIAL_APPROXIMATED` warning.
- [Mirrored cells](#gltf-mirrored-repeat) are baked from the transformed
  coordinates.

glTF is right-handed with +Y up and metres, matching the engine's world
convention, so nodes are not converted. glTF texture coordinates already have a
top-left origin.

If the World Import Report shows `TEXTURE_DROPPED` for a glTF
`occlusionTexture`, LUSCN v6 omits the texture and its strength. The World
viewport and apps that load the cooked scene shade the material without that
map. Check the cooked appearance under the project's lighting before packaging.
Storing the map, and an optional direct-light micro-shadow derived from it,
is tracked in [#3738](https://github.com/The-Ludus-Project/Ludus/issues/3738).

A model can name its creator in
[`asset.copyright`](https://registry.khronos.org/glTF/specs/2.0/glTF-2.0.html#reference-asset).
Import keeps that text as the `author` in the scene manifest. If no `LICENSE.txt`
or `LICENSE.md` sits beside the file, the cooked licence record also contains the
credit and says that no licence file was found. A credit names the creator but
does not grant permission to use the model. Before you ship it, check its licence,
put the licence file beside the source and reimport. A licence file you supply is
kept word for word.

For a file without a `scenes` array, Ludus imports every root node. A cyclic
group of nodes cannot reach a root, so the import fails with `MALFORMED_INPUT`
even if another root has drawable geometry. If the report says a node is
unreachable from any root, fix the cyclic parenting in the source scene and
re-export the asset.

When an optional material extension is skipped, the World Import Report names
the material by its position in the source file's `materials` array. For
example, this warning is about the second material:

```text
materials[1]: Re-export with core metallic-roughness inputs. KHR_materials_pbrSpecularGlossiness was skipped. The imported material uses the base metallic-roughness inputs.
```

The code is `TRANSMISSION_DROPPED` for `KHR_materials_transmission`,
`KHR_materials_volume` and `KHR_materials_diffuse_transmission`, and
`MATERIAL_APPROXIMATED` for the others. To repair the material:

1. Find that entry in the `materials` array. Counting starts at zero. Its
   `name` usually matches the material in your source tool.
2. Set the look with base colour, metalness and roughness in the source tool.
   Those inputs cannot store transmission or a clear coat, so choose an opaque
   look that works without them.
3. Re-export and preview the import again.

[`KHR_materials_pbrSpecularGlossiness`](https://github.com/KhronosGroup/glTF/tree/main/extensions/2.0/Archived/KHR_materials_pbrSpecularGlossiness)
stores a specular tint and gloss separately from the core inputs. Ludus does not
convert them. If the material has no `pbrMetallicRoughness` values, it imports
with the glTF defaults: white, fully metallic and fully rough. The viewport and
games that load the cooked scene show the same core inputs, so correct the
source before packaging.

A report lists up to 16 different messages for each code. Any more only add to
the `count` of the first message with that code. If you see 16 messages for one
code, fix the listed materials and preview again to find the rest.

If a material uses optional [`KHR_materials_iridescence`](https://github.com/KhronosGroup/glTF/tree/main/extensions/2.0/Khronos/KHR_materials_iridescence),
the World Import Report shows `MATERIAL_APPROXIMATED`. The cooked scene
retains the base metallic-roughness material, so both the viewport and a game
that loads the bundle show the base appearance without the film's angle-dependent
colour. Review that appearance before using the cooked asset.

An optional [`KHR_materials_unlit`](https://github.com/KhronosGroup/glTF/tree/main/extensions/2.0/Khronos/KHR_materials_unlit)
material produces `MATERIAL_APPROXIMATED` with the source material index. The
cooked metallic-roughness material responds to scene lighting in the viewport
and in games that load the bundle. For a supported export, use a
metallic-roughness material in the source scene (for example, Principled BSDF
in Blender) and re-export. An asset that requires the unlit extension fails
with `EXTENSION_REQUIRED`.

### glTF anisotropy

Ludus cooks the scalar subset of optional
[`KHR_materials_anisotropy`](https://github.com/KhronosGroup/glTF/tree/main/extensions/2.0/Khronos/KHR_materials_anisotropy)
on opaque pure metals with constant metallic and roughness factors. Every
primitive using the material needs authored `NORMAL` and `TANGENT` attributes.
Base-color and normal textures remain usable; a normal map tilts the frame in
which the authored tangent is projected. The cook resolves the tangent width as
`mix(alpha, 1, strength²)` and the bitangent width as `alpha`, where
`alpha` is perceptual roughness squared with the engine's positive GGX floor.
The scalar inputs always put the wider axis on the rotated tangent. The
width-swap equivalence check uses the typed reference material, whose two
widths can be set independently.
LUSCN v17 preserves the widths, authored tangent handedness and rotation
modulo a full turn. The [reference material contract](../architecture/renderer-systems.md#typed-diffuse-and-conductor-reference-materials)
describes the ray-traced appearance. Raster lighting uses the isotropic
metallic-roughness approximation, as shown in the Import Report.

Anisotropy textures, metallic-roughness textures on an anisotropic material,
non-opaque materials, fractional metalness, missing tangents and a normal map
that a [texture transform](#gltf-texture-transforms) turns or reflects take the
isotropic fallback with `MATERIAL_APPROXIMATED`. Re-export with scalar inputs
and authored normals and tangents to use directional GGX. Assets that declare
the extension as required fail with `EXTENSION_REQUIRED`. The Khronos
[Anisotropy Rotation Test](https://github.com/KhronosGroup/glTF-Sample-Assets/tree/main/Models/AnisotropyRotationTest)
contains two scalar cases and two anisotropy-texture cases, so importing it
exercises both paths. Cooking the
[unmodified GLB](https://github.com/KhronosGroup/glTF-Sample-Assets/blob/5bad5aaa0bbb5d0f9cdc934e626f27d0df1e79b8/Models/AnisotropyRotationTest/glTF-Binary/AnisotropyRotationTest.glb)
produces six materials in LUSCN v17. **Aniso Tangents** and **Aniso Tan +
Rotation** retain their scalar input profile. **Aniso Tan + Texture** and
**Aniso Tan + Rotation + Texture** emit one fallback warning each.

To compare the World and installed SDK, build the native Editor tests and
install the SDK. Run the [standalone capture driver](project-sdk-workflow.md#run-the-standalone-qualification)
with the Khronos GLB on a device that supports compute storage. The default
uses the compute ray-tracing template’s `ComputeBvh` configuration:

```bash
python3 tests/sdk_consumer/project_brdf_world/verify.py \
    --anisotropy /path/to/AnisotropyRotationTest.glb \
    --editor out/build/macos-clang-development/apps/editor/ludus_editor_tests \
    --sdk out/install/macos-clang-development \
    --evidence out/anisotropy-world
```

Use `--preset linux-clang-development` with the corresponding Linux Editor
and SDK paths. Add `--anisotropy-traversal Default` to test the template's
native inline-ray configuration on a device that supports it.

The Editor imports the asset, authors two directional lights, saves and
reopens the World, and exports one cooked scene with the saved camera and an
oblique view. The standalone app loads the exact scene bytes and traces the
same two views with the same lights. For each view and light pair, the
standalone and Editor graphs must agree within 3% summed per-pixel linear
RGB error relative to the Editor graph. The export also saves paired CPU and
GPU RT1 captures and requires the GPU and both graphs to agree with the CPU
reference within the same relative pixel tolerance. The paths share the
seed and camera sample dimensions so they sample the narrow highlights
at the same subpixel positions.

#### Controlled brushed surfaces

The Khronos scene shows that two implementations agree. To compare the same
path with a known answer, run the driver with `--anisotropy-surfaces` instead
of `--anisotropy`:

```bash
python3 tests/sdk_consumer/project_brdf_world/verify.py \
    --anisotropy-surfaces \
    --editor out/build/macos-clang-development/apps/editor/ludus_editor_tests \
    --sdk out/install/macos-clang-development \
    --evidence out/anisotropy-surfaces
```

`controlled_surfaces.py` beside the driver writes three GLB files and evaluates
their direct response without calling Ludus:

- `cylinder` has an axial brush on its lower half and a circumferential brush on
  its upper half, both authored as tangents.
- `cylinder-turned-chart` is the same mesh with turned, stretched and mirrored
  texture coordinates. Its image must match the first one.
- `patch` has brushes at 0° and 90° and an isotropic control. One row adds a
  smooth normal map, the other has none.

Every material is a white pure metal with perceptual roughness 0.5, and the
brushed ones have strength 0.5. The Editor export, both views, both lights and
the 3% pixel tolerance are those of the Khronos run. In addition, the SDK,
World graph, CPU and GPU images must each match the analytic image within 3%,
over the whole image and within each brush region. The brush angle that best
explains a region's pixels must lie within 0.5° of the authored one. A pixel
that touches another region counts only toward the whole image.
`comparison.json` lists each error.

![Six panels. The upper row shows a cylinder with a broad highlight above and a vertical streak below. The lower row shows six flat cells with different highlights. The left and middle columns look the same, and the right column shows faint noise with brighter borders.](images/controlled-brushed-surfaces.png)

*Installed SDK capture, analytic image and their difference scaled by 20, from
left to right, for the saved view and second light. Upper row: `cylinder`. Lower
row: `patch`, with the normal-mapped cells above the flat ones.*

Largest errors on an Apple M5 with Metal over both views and both lights. The
`ComputeBvh` and `Default` configurations agree to the digits shown:

| Surface | SDK from World graph | GPU, World and SDK from CPU | Whole image from analytic | One region from analytic | Brush angle |
| --- | ---: | ---: | ---: | ---: | ---: |
| `cylinder` | 0 | < 0.0001% | 1.25% | 0.49% | 0.04° |
| `cylinder-turned-chart` | 0 | < 0.0001% | 1.25% | 0.49% | 0.04° |
| `patch` | 0 | < 0.0001% | 0.97% | 0.46% | 0.06° |

The two cylinders produce identical SDK images. The whole-image error is mostly
partly covered pixels along borders. The
[renderer contract](../architecture/renderer-systems.md#controlled-anisotropic-surfaces)
describes the frames and the separate highlight-moment tests.

### Export static 3D art for Ludus

Prefer glTF 2.0 for static 3D art from a modelling tool. It carries the scene
hierarchy, mesh data and metallic-roughness materials together under fixed
axis and unit conventions. Ludus cooks those inputs into its LUSCN scene bundle.

1. Export as **glTF Binary (.glb)** for a single-file handoff. In Blender, use
   **File → Export → glTF 2.0** and choose that format. If you use **glTF Separate**
   to inspect the JSON or edit images separately, keep the `.bin` and textures
   with the `.gltf`, preserving their relative paths below the entry file's
   directory. See the [Blender glTF export guide](https://docs.blender.org/manual/en/4.0/addons/import_export/scene_gltf2.html#file-format-variations).
2. Export UVs and metallic-roughness materials with PNG or JPEG textures.
   Disable Draco or meshopt compression for the handoff. If the asset depends
   on a rig or morph target for its shape, bake the desired pose to a static
   mesh before export.
3. To check the export independently, run the [Khronos glTF Validator](https://github.com/KhronosGroup/glTF-Validator)
   on the GLB or the glTF entry with its resources. Open the same export in the
   [Khronos glTF Sample Viewer](https://github.khronos.org/glTF-Sample-Viewer-Release/)
   and check placement, textures and material appearance. The validator checks
   glTF conformance. Use the Ludus report to check support for this import
   profile.
4. Select the file in World **Import scene…** and inspect the preview. From
   the command line, run `ludus-cook gltf path/to/scene.glb --dry-run` to check
   geometry and planned counts in the JSON report printed to standard output.
   A full import is needed to check texture decoding. After confirming the
   import, use **Import report** and **Albedo** to check the cooked binding and
   texture. `TEXTURE_UNREADABLE` means a fallback swatch may have been accepted.
   Check `materials[].texture` in the full CLI report for the texture URI,
   restore that file at its original relative path, and verify the corrected
   full import before handing off the World. If the fallback is already in the
   World, undo that import before confirming the repaired export. If the report
   contains `EXTENSION_REQUIRED`, re-export with the named feature disabled or
   baked into supported geometry or textures. Removing the name from the JSON alone
   leaves the data that depends on the extension.

To give an object World components on import, see
[Declare World components in the source](#declare-world-components-in-the-source).

This workflow applies the exchange-format argument in Juan Linietsky's
[Why we should all support glTF 2.0 as THE standard asset exchange format for game engines](https://godotengine.org/article/we-should-all-use-gltf-20-export-3d-assets-game-engines/)
(Godot Engine, August 2017) to Ludus's static import profile. The independent
viewer check follows Don McCurdy's
[*State of glTF 2.0 for WebVR Devs*, Testing](https://gist.github.com/donmccurdy/de7ff6c44ecd76fddf1ecad170a114a8#testing)
(September 2017).

### Record a base-color paint revision

When a project needs a repaint, keep the artist’s ordinary UV workflow. Record
the project, artist, tool and version, mesh source and license, material slot,
texture resolution and the intended appearance before and after the change.
Mark which edges should look continuous and which should show a color break.

Time each step in seconds, pausing for interruptions. For each step, report
both the total and the portion spent on UV layout or seam repair. Count each
correction once, within the step where it happened.

| Step | Start and stop | What to keep |
| --- | --- | --- |
| UV layout | From the first seam or unwrap operation to a paintable layout | Mesh and UVs. If the artist reused a layout, record that and leave the original unwrap time unknown. |
| Initial paint | From the first mark to the accepted base color | Original texture and a view of the painted area |
| Revision | From the first edit to acceptance of the requested change | Revised texture and the same view |

If a stroke crosses a seam, identify the edge and record the brush settings.
Capture the edge before and after the stroke from the same camera. If the
artist repairs it, keep the faulty view and the corrected view. Describe each
fix and how many seconds it took. Record zero repair time if the artist needed
no repair and leave unobserved times unknown. Keep export, import and preview
waits separate. The [Blender fixture](#replay-the-blender-static-fixture)
generates both stripe patterns automatically, so its timings measure only
export and World operations.

Keep the editable source or reproducible export with both textures, views
and times. Check each export in World **Albedo** from the same camera and
record whether UV work delayed the change and why.

### Replay the Blender static fixture

The bracket fixture contains original Ludus geometry and a procedural PNG, both
covered by the project’s MIT license. Download the [generation script](fixtures/blender-static/export_fixture.py)
and its [license](fixtures/blender-static/LICENSE.txt) together.
The fixture was exported with Blender 4.5.17 LTS (build `2f5ec98689b8`) and
Khronos glTF Blender I/O 4.5.51. The script saves an editable `.blend` with its
image packed, exports Y-up meshes in metres with UVs, normals and Principled BSDF
materials, and disables Draco compression, GPU instancing, animation, skins and
morph targets. `GLTF_SEPARATE` places the image under `textures/`. Blender is
needed only to generate or revise the fixture.

From the Ludus repository root, generate both exports at the same paths for
both passes. Preserve the first cook in its own staging directory.

```sh
work=out/blender-static
fixture=docs/development/fixtures/blender-static/export_fixture.py
mkdir -p "$work/evidence"
for revision in initial revision; do
  blender --background --factory-startup --python-exit-code 1 --python "$fixture" -- "$work/source" "$revision"
  for entry in "$work/source/GLB/scene.glb" "$work/source/GLTF_SEPARATE/scene.gltf"; do
    label="$revision-${entry##*.}"
    ludus-cook import "$entry" --dry-run > "$work/evidence/$label-dry.json"
    ludus-cook import "$entry" "$work/evidence/$label-first"
    ludus-cook import "$entry" "$work/evidence/$label-repeat"
    for artifact in import-report.json scene.luscn; do
      cmp "$work/evidence/$label-first/$artifact" "$work/evidence/$label-repeat/$artifact"
    done
  done
done
```

Run the recipe with `variant` and a fresh output directory for the independent
handoff exercise. It uses a wider, shallower asymmetric prism and a purple PNG.
For a missing-buffer check, make a disposable copy of the separate export
without `scene.bin`. The CLI exits unsuccessfully. Its JSON report includes
`DEPENDENCY_UNREADABLE` and `cannot read an external buffer`. The top-level CLI
error starts with `the glTF scene places no triangle meshes` and asks you to
check the buffers and exported mesh. For the separate
missing-texture check, keep the buffer and omit `textures/enamel.png`. The dry
run still plans the source material. Full cook succeeds with
`TEXTURE_UNREADABLE` and a 4 × 4 fallback swatch. Restore the PNG and repeat the
full cook to see the 16 × 16 authored texture again.

The [Khronos glTF Validator](https://github.com/KhronosGroup/glTF-Validator)
2.0.0-dev.3.10 reported zero errors and warnings with resources checked in all
six exports. The [Khronos glTF Sample Viewer](https://github.khronos.org/glTF-Sample-Viewer-Release/)
showed identical captures for the two containers at each revision with the
same camera and lighting. The initial export shows two orange-striped prisms.
The revision shows blue and green stripes, a raised nested prism and a new small
prism. Base colour uses `enamel.png` (embedded image 0 in the GLB), metallic is
0.35 and roughness is 0.55. The reference captures show the
[initial scene](images/blender-static-initial.png) and the
[revised scene](images/blender-static-revision.png). Use the placement
coordinates below to compare the bounds in World independently of the viewer’s
camera.

| Source node | Initial node index and world origin in glTF metres | Revision node index and world origin |
| --- | --- | --- |
| `Rotated Stand` | 1, `(1, 0.5, 2)` | 2, unchanged |
| `Z Nested Bracket` | 0, `(1, 0.5, 0.5)` | 1, `(0.25, 1.25, 0.5)` |
| `Root Bracket` → `Renamed Bracket` | 2, `(-1.5, 0.25, -0.5)` | 3, unchanged origin |
| `A Added Bracket` | — | 0, `(2.2, 0.5, 2)` |

Initially both bracket nodes reference glTF mesh 0. In the revision both
reference mesh 1, while the new sibling references mesh 0. The CLI cook reports
2 → 3 source placements and 1 → 2 source meshes. It bakes those transforms
into one material-grouped mesh and one cooked object in both passes, with
36 → 54 vertices and 48 → 72 indices. Identical inputs produced byte-identical
reports and bundles across two staged cooks. Source file digests were unchanged
by the CLI, and the GLB and glTF produced the same bundle for each revision.
The recorded SHA-256 prefixes identify the replayed artifacts.

| Revision | `scene.luscn` in both forms | GLB `import-report.json` | Separate glTF `import-report.json` |
| --- | --- | --- | --- |
| Initial | `1dc4ef88e003c209` | `d1a191a273aa67a` | `4a2641232e64e5f` |
| Revision | `b0e3bbc50e089556` | `db205a86562d1da` | `3b8c770dd7e7b93` |
| Variant | `55102c3b537d5cc` | `d1a191a273aa67a` | `4a2641232e64e5f` |

#### What World saves on reimport

A reimport updates the entities of the earlier import in place; see
[Match nodes on reimport](#match-nodes-on-reimport). The run below was recorded
before Ludus matched source nodes. Its timings and byte comparisons still
describe that run, but a reimport no longer adds a second `Enamel` entity.

Open a fresh World for each container. Import the initial file, rename the
`Enamel` entity locally, add an unrelated entity and save. Replace the initial
export with the revision at the same entry path. In the preview the placement
count rises from two to three. The preview shows the entry and aggregate counts
without source node names or indices. It counts one source texture and zero
cooked textures during the dry run. The full report shows one cooked texture
with 1024 bytes of base-colour pixels. The confirmation status says it will
“add it to this World.” The native Editor rendered both separate and GLB
exports on Metal. The [initial Albedo capture](images/blender-static-world-initial.png)
shows both shared-mesh placements. Bounds of each prism in the presented mesh
matched the expected transformed bounds within 0.00001 m.

The first import creates one editable `Enamel` entity with the transforms
baked into its mesh. The stand, both original bracket nodes and the new
sibling have no separate World IDs in the imported document. Reimport retains
the original entity’s ID, local name and bindings, and the unrelated player
entity’s ID and fields. In that run it added a second `Enamel` entity with a
fresh ID. Both imported entities referenced the same logical mesh and material IDs. The
mesh and base-colour texture publish new cooked bytes under their previous
logical IDs, so the original entity now shows the revised geometry and texture
too. The edit remained on the original World entity. The broader asset lifecycle
qualification is tracked in [#1270](https://github.com/The-Ludus-Project/Ludus/issues/1270).

One replay on Apple silicon, macOS 26.6, measured the Blender export call, the
Editor’s preview request through the visible plan, and import confirmation
through publication and a presented frame. The recipe exports GLB first in
each Blender process, so the first call includes exporter startup.

| Container and source revision | Blender export | World preview | World publication and first frame |
| --- | ---: | ---: | ---: |
| GLB initial | 1.940 s | 113 ms | 303 ms |
| GLB revision | 1.242 s | 32 ms | 275 ms |
| Separate glTF initial | 0.006 s | 91 ms | 295 ms |
| Separate glTF revision | 0.377 s | 31 ms | 284 ms |

With `scene.bin` missing at the same source path, the World preview reports
that the glTF scene places no triangle meshes. The already saved World, active
catalog and last presented scene remain available. The Albedo capture before
and after the failed preview was byte-identical. Restore the buffer beside the
`.gltf` and preview again.

For the browser handoff, the revised separate export was imported as a small
ZIP. The [browser guide](../wiki/guides/browser-editor.md#import-a-static-gltf-scene-and-hand-it-off)
records the save-then-download sequence. The archive contained the saved World,
asset catalog and all six cooked blobs, including the mesh, material and texture.
Desktop World reopened the extracted project with the same single `Enamel`
entity ID and cooked bindings from the archive. Its source ZIP stays outside the
project. The [desktop Albedo capture](images/blender-static-world-handoff.png)
shows all three revised placements and their blue-green texture. In the reverse
check, Chromium opened the saved desktop project folder using a browser file
system handle and presented the edited World on WebGPU. The downloaded copy
contained the same World bytes as the desktop save.

### Declare World components in the source

An artist can declare on a glTF node which World components its entity gets.
The import reads these properties from the node's `extras`:

| Property | Value | Effect |
| --- | --- | --- |
| `ludus_static_collider` | `true` or `false` | Add **Static Collider**, so the mesh is solid in **Explore as Player**. |
| `ludus_always_loaded` | `true` or `false` | Add **Always Loaded**, so the entity stays outside the World's cells. |
| `ludus_id` | Text of 1 to 64 bytes, unique in the file | Keep the node's identity when it is renamed or moved in the source hierarchy. |
| `ludus_version` | `1` | Optional version of these properties. |

The numbers `1` and `0` also mean `true` and `false`. For example:

```json
{ "name": "Floor", "mesh": 0, "extras": { "ludus_static_collider": true } }
```

In Blender:

1. Select the object. In **Object Properties → Custom Properties**, choose
   **New**, then open the property's settings. Set the type to **Boolean** and
   the name to `ludus_static_collider`, and turn the value on. Put the property
   on the object. Ludus ignores properties of the mesh data or material and
   warns about them.
2. In **File → Export → glTF 2.0**, turn on **Include → Data → Custom
   Properties**. It is off by default, and without it the file has no metadata.
3. Preview the import in World. **Components from the source** lists what each
   entity gets. If the list says **none**, check step 2.

The property names were checked against files exported by Blender 5.3.1, with
the export option off and on.

A mesh node with at least one of these properties becomes its own World entity,
named after the node. Other nodes are still merged by material. A file can
place at most 256 meshes, so set properties only on nodes that need them.
Interaction components such as **On Interact** refer to other World entities.
Add those in the World, where a reimport keeps them.

The preview and **Import report** warn about metadata that Ludus cannot use.
Each warning names the node and the repair. `METADATA_INVALID` means a value has
the wrong type, a `ludus_id` is repeated, or the version is unknown.
`METADATA_IGNORED` means a `ludus_` property has an unknown name or is on
something that is not a mesh node. The rest of the scene can still be imported,
without that component. The World does not change until you confirm the import.

### Match nodes on reimport

Each entity imported from glTF records the source object it came from, in the
`source_node` member of its scene record. Importing the same source again
updates those entities. To place a second copy of an asset, duplicate its
entity in the World instead of importing the file twice.

The key is `ludus_id` when the node has one, and otherwise the node's name and
the names of its parents. Siblings with the same name are numbered in file
order, and nodes without a name use their position in the file. Give such nodes
unique names or a `ludus_id`; `NODE_IDENTITY_UNSTABLE` in the preview points
them out. Nodes merged by material share one entity, matched by material name.

| Change in the source | Effect on the World |
| --- | --- |
| Mesh, material or placement of a node | The entity shows the new version. Its ID stays. |
| Node added | A new entity is added. |
| Node removed | Its entity stays unchanged, and the preview lists it. Delete it if you no longer want it. |
| Node renamed or moved to another parent, with a `ludus_id` | The same entity is updated. It keeps its World name. |
| Node renamed or moved to another parent, without a `ludus_id` | The old entity stays and a new one is added, as for a removal and an addition. |
| `ludus_id` added to a node that keeps its name | The same entity is updated. |

Ludus bakes a node's source placement into its mesh. If you moved the entity in
the World, that move still applies on top of the new source placement.

Renaming an entity in the World never affects matching. Copies of an imported
entity all follow the same node. If you delete an entity whose node is still in
the source, the next import adds it again; hide it to keep it out of the game.
Worlds saved before these records existed are matched by material the first
time they are reimported.

### Precedence of World edits

A reimport refreshes only an entity's mesh, its source material and its source
record. Its name, placement, visibility, material overrides and components stay
as the author left them. For components that the source declares, the preview
states one of these results for each entity:

| Source | Entity | Result |
| --- | --- | --- |
| Declared, new since the last import | Component absent | Add it. |
| Declared | Component present | Keep it. |
| Declared before and now | Component removed in the World | Leave it off. |
| No longer declared | Component present | Keep it. Remove it in the World if it is unwanted. |
| Value invalid | Either | Leave it as it is. |

![World import preview of a changed source, listing one added, three updated and one removed entity and the result for each component](images/gltf-reimport-preview.png)

*Reimport preview after the author renamed **Floor** to **Dance floor**, removed
the collider of **Wall** and hid **Attic**, and the source dropped **Lamp** and
added **Door**.*

**Static Collider** is not added to a **Fluid Surface**, and a World whose own
component schema lacks a component is imported without it. The preview says so
in both cases. The whole import is one edit, so one **Undo** removes the added
entities and components and restores the updated ones.

Declaring gameplay setup in the modelling tool follows Linda Kruse (the Good
Evil GmbH), *Perfecting Workflows: tool development to empower designers*, GDC
2019, slides 65–71 and 85. The talk configures objects through naming
conventions. Ludus reads explicit properties instead, so that a typo gives a
warning, and it keeps entity identity across reimports. The talk reports no
timings.

## Wavefront OBJ/MTL profile (`obj-best-effort-v1`)

Following the Wavefront/Alias [OBJ](https://paulbourke.net/dataformats/obj/) and
[MTL](https://paulbourke.net/dataformats/mtl/) descriptions. The entry is
streamed; every diagnostic carries `file:line`.

| Feature | Support |
| --- | --- |
| Records | `v` (extra colour components reported), `vt` (v flipped to the top-down convention), `vn`, `f`, `o`, `g`, `s`, `usemtl`, `mtllib`; `\` line continuations |
| Indices | positive one-based and negative relative indices for `v`, `vt`, `vn`; zero, malformed or out-of-range indices fail with `MALFORMED_INPUT` |
| Faces | polygons up to 64 corners fan-triangulated (exact for convex polygons); larger polygons skipped; degenerate triangles removed (`GEOMETRY_REPAIRED`) |
| Grouping | one IR mesh per (object/group, material) pair (at most 2^18 pairs); equal corner tuples are welded |
| Smoothing | When normals are generated, `s off`/`s 0` faces keep their own corners so they stay flat, and numbered groups share them. Faces with an explicit `vn` on every corner weld equal `v/vt/vn` corners whatever the group |
| Missing data | missing `vn` → area-weighted normals; a group mixing faces with and without `vt`/`vn` is made uniform with `ATTRIBUTE_IGNORED` |
| Not imported (reported) | `l`/`p`, free-form curves and surfaces, display attributes |
| MTL statements | `newmtl`, `Kd`, `Ks`, `Ke`, `Ns`, `d` (incl. `-halo`), `Tr`, `illum`, `Pr`, `Pm`; `Ka`, `Ni`, `Tf`, sheen/clearcoat keys reported or ignored |
| MTL maps | `map_Kd`, `map_Ks`, `map_Ns`, `map_d`, `map_Ke`, `map_Pr`, `map_Pm`, `bump`/`map_Bump`/`map_bump` (height), `norm` (tangent space) with `-clamp`, `-bm`, `-imfchan`, `-o/-s/-t` (ignored, reported); `\` path separators are normalised |

If the report skips `p` or `l` records, create mesh faces for the points or
lines you need in the source tool and re-export the OBJ with `f` records.
Without faces, the import fails. Preview the corrected file before replacing
an existing import.

OBJ has no units or handedness declaration; coordinates are read as metres in
the engine's right-handed, +Y-up convention.

**Phong to metallic-roughness (deterministic):**

- When `Pr`, `Pm`, `map_Pr` or `map_Pm` is present the PBR extension wins:
  base colour `Kd`, roughness `Pr` (default 1), metallic `Pm` (default 0).
- Otherwise base colour is `Kd` (default 0.5 grey), metallic 0, and roughness is
  `(2 / (Ns + 2))^(1/4)`: Walter et al.'s Phong-to-Beckmann relation
  `alpha = sqrt(2 / (Ns + 2))`, with the Beckmann width taken as the GGX alpha
  (= roughness²). `illum 0/1` (no specular) gives roughness 1.
- A material with no diffuse term (`max(Kd) < 0.04`), a strong specular colour
  (`max(Ks) > 0.5`), a specular illumination model and no `map_Kd` becomes a
  conductor with base colour `Ks` (mirrors and polished metals).
- `map_d` is a cut-out: the material cooks as a LUSCN v5 alpha mask with a 0.5
  cutoff (MTL defines none; this is glTF's default), reported as
  `ALPHA_APPROXIMATED` (info). The mask comes from `-imfchan` when given, otherwise
  from the image's alpha if it has any, otherwise from its red (grey) channel;
  `d`/`Tr` scale it. A constant `d < 1` or `Tr > 0` without `map_d` is blended
  transparency, which LUSCN cannot store: it cooks opaque (`ALPHA_APPROXIMATED`
  warning). Refractive `illum` models report `TRANSMISSION_DROPPED`.

## Voxel files

The front-end with importer id `voxel-chunk-mesh-v1` reads a MagicaVoxel `.vox`
file or a [voxel source](../modules/content/voxel.md#write-a-voxel-source)
(`.luvox.json`) and emits the
[exposed faces](../modules/content/voxel.md#build-chunk-meshes) of its cells.

| Input | Result |
| --- | --- |
| Palette entry with an exposed face | One material, mesh and placement named `Palette <index>` |
| Base color, roughness, metallic | The metallic-roughness material, with the sRGB color decoded to linear |
| Emission in nits | Emitted radiance tinted by the base color; a black entry emits white |
| Cell size | Scale of the placement; the grid's minimum corner is the origin |
| `.vox` without a cell size | 0.1 m cells (`DEFAULT_MAGICA_VOXEL_CELL_SIZE_MICROMETRES`), reported as `VOXEL_SCALE_ASSUMED` |
| `.vox` material settings and transparency | Ignored; the palette color alone is kept, reported as `MATERIAL_APPROXIMATED` |

The report adds a `voxels` object: `size`, `cell_size_micrometres`, `chunks`,
`chunks_with_faces` and `faces`. A malformed file, a file with several models, a
grid without a filled cell and a grid whose faces exceed the bundle limit fail
with an error that names the cause and, where there is one, the fix. No face is
dropped to fit a budget. A palette with more used entries than an import has
material slots follows the [budget planner](#budget-planner): the entries that
cover the least area take the closest kept material (`MATERIALS_MERGED`).

## Texture and environment decoding

| Format | Decoder | Notes |
| --- | --- | --- |
| PNG | vendored stb_image | 8-bit; 16-bit samples are reduced by stb |
| JPEG | vendored stb_image | baseline and progressive; EXIF orientation and ICC profiles ignored; [damaged files are rejected](#stb_image-revision) |
| Radiance RGBE (`.hdr`) | vendored stb_image | linear float; colour textures clamp and sRGB-encode |
| OpenEXR | private subset reader | single-part scanline or tiled (level 0), HALF/FLOAT/UINT channels, NONE/RLE/ZIPS/ZIP; R/G/B or Y. PIZ, PXR24, B44(A), DWAA/DWAB, deep and multi-part files are `Unsupported` |
| TGA, PFM | private readers | unchanged |

Formats are detected from magic bytes before the extension. Every decoder checks
the declared raster from the header first and rejects images above 8192 × 8192
pixels (sides up to 16384), so a few bytes cannot declare an enormous decode. The stb
configuration is private (`third_party/stb/stb_image_config.h`); every stb heap
allocation goes through a bounded per-thread allocator, so an oversized decode
reports out-of-memory instead of exhausting the process. Radiance and OpenEXR
environments keep linear energy and are box-halved (preserving mean radiance)
until they fit 4096 texels and the bundle budget; values beyond the profile's
radiance bound still reject the import as before.

Reimport a Radiance `.hdr` to apply the [Radiance RGBE midpoint rule](https://github.com/NREL/Radiance/blob/master/src/common/color.c#L283-L298).
An exponent byte of zero means black. Otherwise each channel uses the center of
its quantization interval, including a channel with a zero mantissa. Earlier
imports used the lower edge. Existing cooked assets keep their previous values
until the next import. This applies before environment reduction or texture
clamping and sRGB conversion.

### stb_image revision

Ludus compiles stb_image unchanged at upstream commit
[593e3c23](https://github.com/nothings/stb/commit/593e3c23f6853a141e304628fa5f71e13a781013)
(2026-12-07), which follows the tagged 2.34. Do not pin the tagged 2.34: its
[progressive end-of-data test](https://github.com/nothings/stb/commit/3f9200aa)
ignores bits that are still buffered, so it rejects or corrupts valid progressive
JPEGs. Upstream [fixed that](https://github.com/nothings/stb/commit/f6021840) before
the pinned commit. Thanks to Sean Barrett, Fabian Giesen and the stb contributors.

Compared with the earlier 2.30 pin:

- **Valid images keep their pixels.** 2.34 adopted the
  [RGBE midpoint rule](https://github.com/nothings/stb/commit/ade8b911) that Ludus
  used to patch in, so the linear values are unchanged and the patch is gone.
- **Damaged JPEGs are rejected.** 2.30 filled the missing part of a truncated
  JPEG and accepted invalid markers and tables between scans. Now these files
  fail to decode, including a file that lacks only its end-of-image marker. A
  material texture then imports as a flat color with a `TEXTURE_UNREADABLE` warning.
  Open the image in an editor, check it, and export it again.
- **Invalid PNGs are rejected** when they combine a color type with a bit depth
  that PNG does not define, such as 4-bit RGB.
- **Radiance files that mix RLE and flat scanlines decode correctly.** 2.30 wrote
  the flat scanlines over the first rows.
- **Progressive JPEGs with many empty scans decode faster.** Each scan still
  visits the whole image, so decode time grows with the number of scans.

To roll back, restore the `previous` entry of
[`third_party/stb/SOURCE-LOCK.json`](../../third_party/stb/SOURCE-LOCK.json) in the
header, the CMake hash and the SDK identity. Also restore the generated
`stb_image_radiance.h` step in `third_party/stb/CMakeLists.txt`; without it, 2.30
decodes RGBE at the lower edge of each interval. Revert the decoder tests that
describe the changes above.

When you update the pin, run `ludus_scene_import_tests`. Its progressive cases
compare every pixel with a baseline encoding of the same image, and its
Radiance cases check the midpoint rule for flat and RLE data.

### Parallel texture decoding

Decoding the texture images (for example inflating Main Sponza's 4K PNGs) is
most of a textured import's time. `BestEffortOptions::JobsOrNull` (and
`AssetOptions::JobsOrNull` for the scene asset operations) takes an optional,
caller-owned `JobSystem`; there is no hidden pool
([threading architecture](../architecture/threading.md#scene-import-texture-decoding)).
Without one, images are decoded one at a time on the calling thread.

The cook first lists its decodes in the order it consumes them, that is the
base textures and opacity maps slot by slot, then the surface and emission maps.
Each batch of up to `min(workers + 1, 8)` images is read on the calling thread,
because job callbacks do no I/O. The batch is then decoded in jobs that each
write only their own slot, with the caller helping in `Wait`. Each job also
hashes the file bytes it decodes; the import's input digests reuse those
digests, so a decoded image file is read once (only images the cook never decodes
are hashed separately). The cook consumes the results in the same order as
before, so diagnostics, input digests and the cooked bytes are identical for
every worker count, zero and none. A decode taken out of that order, for example
after a failed map changes how many maps fit the texture count, is decoded
inline. Cancellation is polled before each image is read. The batch bounds the
extra memory to that many decoded images (64 MiB each at 4096 × 4096). A system
that is busy with another graph makes the import decode serially. One glTF
`metallicRoughnessTexture` (or an MTL file named by both `map_Pr` and `map_Pm`)
is decoded once for both terms.

The same system runs the texture work that follows decoding. Each surface map is
repacked in row bands, `4 × (workers + 1)` of them, and each band writes only its
own rows. The budget's halvings (step 8 below) are planned from the texture sizes
alone, in the order of the serial rule, so each texture is then halved its planned
number of times in its own job. These tasks have disjoint outputs and the cook
merges them in texture order, so they keep every worker count byte-identical too.

The scene asset operations then check that no source changed while it was
converted: after the cook, and again before the catalog is published, every
recorded input is hashed again (about 2.2 GB for Main Sponza). With workers in
`AssetOptions::JobsOrNull`, the calling thread reads the inputs in order into a
buffer of at most 256 MiB and the system hashes the batch, one job per file; a
file larger than the buffer continues in the next batch. The first failure in
input order is reported, so the result and its message (for example "Source
changed during conversion") are the same for every worker count. Without
workers each input is streamed on the calling thread.

`ludus-cook ... --workers N` (0 to 64; the default 0 decodes serially) and the
Editor, which keeps its own four-worker import system, use this option. Browser
builds decode serially.

## Tangents

When a material has a tangent-space normal map and a mesh has texture
coordinates but no tangents, MikkTSpace tangents are generated with the
reference implementation by Morten S. Mikkelsen (vendored, unmodified, in
`third_party/mikktspace`), using the OpenGL texture convention (v up) that
glTF and common bakers assume. Corners whose frames differ get their own
vertices. LUSCN v6 vertices store them (and authored glTF `TANGENT`s), baked
to world space, orthogonalized against the vertex normal and normalized; a
tangent with no part perpendicular to its normal is stored as absent (all zero),
and the renderer then derives that vertex's frame from its texture coordinates.
The report counts generated tangents (`TANGENTS_GENERATED`); meshes without
texture coordinates are reported instead.

<a id="what-luscn-v3-cannot-carry-yet"></a>
<a id="what-luscn-v4-cannot-carry-yet"></a>
<a id="what-luscn-v5-cannot-carry-yet"></a>

<a id="what-luscn-v6-cannot-carry-yet"></a>

## What the import profile cannot carry yet

The planner fits the IR into the LUSCN v7 import profile (256 meshes, materials
and textures, 1,024 objects, 256 MiB of textures and a 384 MiB bundle,
flattened instancing; see
[the import profile](../architecture/content-resources.md#import-profile-and-alpha-masks-luscn-v5)
and [surface maps](../architecture/content-resources.md#surface-maps-emission-maps-and-tangents-luscn-v6)).
Materials carry a linear base-color multiplier, a base colour texture with an alpha mask, a linear surface map
(tangent-space normal, roughness and metallic) and an emission map; vertices carry
tangents. Every source material keeps its slot, so Khronos Sponza (262k triangles,
25 materials) cooks whole with full-resolution base-colour textures, normal maps
and per-texel roughness. The IR already holds, and the cook reports dropping:

- height (bump) maps (`NORMALMAP_DROPPED`); tangent-space normal maps are stored;
- occlusion and specular textures (`TEXTURE_DROPPED`);
- surface and emission maps beyond the 256-texture count: roughness/metallic
  textures are then averaged into the scalar terms (`TEXTURE_APPROXIMATED`), and
  the normal map (`NORMALMAP_DROPPED`) or emission map (`EMISSION_APPROXIMATED`)
  is dropped;
- blended transparency (glTF `BLEND`, constant MTL dissolve) cooks opaque
  (`ALPHA_APPROXIMATED`), and double-sidedness is not stored (`SIDEDNESS_IGNORED`);
- camera aspect ratio and clip planes, and glTF light ranges;
- instancing (objects and instances are expanded into world-space meshes).

## How it is approximated

| pbrt | Ludus |
| --- | --- |
| `diffuse` | typed Lambertian `Diffuse` with the base colour; raster and render graphs shade it as roughness 1 |
| `coateddiffuse` | base colour and roughness from the coat. A rough, isotropic, non-scattering coat (GGX alpha at least 0.001, scalar `eta` of at least 1, zero `albedo`, default `maxdepth` 10) keeps the typed `CoatedDiffuse` layer with its alpha, `eta` and `thickness`, which the [reference tracers](../architecture/renderer-systems.md#non-scattering-coated-diffuse-reference) evaluate; `nsamples` only changes their variance. Other coats, including pbrt's default smooth one, keep the legacy GGX/Lambert terms with `MATERIAL_APPROXIMATED`; those ignore the layer's internal reflection and shade brighter |
| `conductor` | metallic, colour from the named eta/k table |
| `coatedconductor` | metallic, with the conductor's colour (`reflectance`, the named eta/k table, or the normal-incidence reflectance of RGB `conductor.eta` and `conductor.k`) and `conductor.roughness`. A rough, isotropic, non-scattering layer (interface GGX alpha at least 0.001, isotropic conductor roughness, scalar `interface.eta` of at least 1, zero `albedo`, default `maxdepth` 10) keeps the typed `CoatedConductor` layer, which the [reference tracers](../architecture/renderer-systems.md#coated-conductor-layer) evaluate. RGB `conductor.eta`/`conductor.k` are kept as they are. A `reflectance` or a named metal spectrum (pbrt's default is copper) becomes index 1 and extinction `2√r/√(1−r)`, pbrt-v4's reflectance parameterization; the named spectrum's fixed reflectance reports `SPECTRUM_APPROXIMATED`. A smooth conductor takes the smallest GGX alpha, 0.0001. Other layers, including pbrt's default smooth interface, keep the metallic terms. Each input that keeps the approximation, or that the typed layer approximates, reports `MATERIAL_APPROXIMATED` with the material and the input, for example `Paint: interface.roughness is smooth; a coat below GGX alpha 0.001 needs a delta interface` |
| `dielectric`, `thindielectric` | typed `Dielectric`/`ThinDielectric` with scalar `eta` (default 1.5). A `"spectrum eta"` naming a pbrt-v4 glass (`glass-BK7` ... `glass-F11`) or tabulating (wavelength nm, index) pairs across 486–656 nm declares its [dispersion](../architecture/renderer-systems.md#dispersive-dielectrics) as `n_d` and an Abbe number; another spectrum keeps 1.5 with `SPECTRUM_APPROXIMATED`; solid glass retains constant isotropic GGX widths. Unsupported widths and rough thin slabs import smooth with `ROUGH_TRANSMISSION_APPROXIMATED`. The [reference tracers](../architecture/renderer-systems.md#smooth-dielectric-reference) render the transmission; raster and render graphs shade the legacy fallback, a smooth reflector with base colour 0.04 |
| `interface` | omits boundary-only shapes from the cooked scene and reports `SHAPE_SKIPPED`. This applies to inline and named materials, including PBRT's legacy `none` and explicit empty type. PBRT also ignores area-light assignments on these shapes |
| `mix` | the first material |
| other materials | named unsupported models keep their identity as an unresolved material, with any `reflectance` (colour or texture) and `roughness` they declare. World shows them in purple and offers a [shared material mapping or a material created from these values](editor-workspace.md#repair-an-unsupported-imported-material). Unsupported inline materials retain the grey default. Both report `MATERIAL_DEFAULTED` |
| area lights | emissive material in pbrt-v4 photometric units (RGB keeps its magnitude), source sidedness and optional power; unequal resolved radiances stay separate. An image (`filename`) is not imported: the surface emits one constant colour and the report shows `EMISSION_APPROXIMATED`. Use glTF with an emissive texture for a patterned lamp |
| point, spot, distant lights | transformed world position/direction, RGB candela or lux, optional power/illuminance and spot cone |
| infinite light | authored constant or HDR environment, converted from PBRT equal-area mapping to engine equirectangular mapping |
| unsupported light types | skipped and counted |
| media | `MakeNamedMedium` definitions and `MediumInterface` bindings that name a medium report `MEDIUM_SKIPPED`. Visible surfaces keep their surface materials |

For an image that includes the authored medium, render the original scene in
PBRT. See [PBRT's participating-media format](https://www.pbrt.org/fileformat-v4#participating-media-1).

| glTF / OBJ | Ludus |
| --- | --- |
| glTF metallic-roughness | base colour factor x texture; metallic and roughness factors stay scalars. The cook takes metallic from glTF blue and roughness from glTF green, and writes them as metallic in surface-map alpha and roughness in surface-map blue |
| glTF `normalTexture` / MTL `norm` | surface map RG at the normal map's resolution; `scale`/`-bm` is the normal strength, clamped to [0, 8] |
| glTF `alphaMode` | `MASK`: LUSCN v5 alpha mask at `alphaCutoff`, coverage = texture alpha x `baseColorFactor` alpha; `BLEND`: opaque (`ALPHA_APPROXIMATED`) |
| glTF / MTL emissive (`emissiveFactor` x strength, `Ke`) | linear RGB nits; *decorative* emission (see the budget planner); `emissiveTexture`/`map_Ke` become an sRGB emission map multiplying it |
| MTL Phong terms | the deterministic conversion in the OBJ profile above |
| `KHR_lights_punctual` | the analytic light path below: colour x intensity in candela or lux |

Roughness follows pbrt: alpha is `sqrt(r)` when `remaproughness` is true and
`r` otherwise; the engine value is `sqrt(alpha)`, clamped to [0.045, 1].
Spectra are mapped to RGB through a small table, and blackbody emitters use a
cited curve fit. Every approximation adds a diagnostic code.

### Import a display-only emissive material

In a Wavefront MTL material, add `# ludus_emission_mode display_only` on its
own line inside that material's `newmtl` block. Keep `Ke` and any `map_Ke` as
authored. Other MTL readers see an ordinary comment. In a native Ludus scene
source, set `"mode": "display_only"` in the material's `emission` object.
Leaving the mode absent, or selecting `physical`, uses physical emission.
A World slot can override either import choice in its
[Material inspector](editor-workspace.md#display-only-emission).

LUSCN v18 keeps the RGB factors, map and sidedness of display-only materials.
Their area source identity and luminous power are zero. Worlds without
display-only emission continue to cook to the version their other features use.

## Authored lighting profile

The shared scene profile is [LUSCN01 version 5](../architecture/content-resources.md#import-profile-and-alpha-masks-luscn-v5):
the version 3 records, with stable placed-object and source identities, emission
sidedness, requested lumens, analytic lights and HDR environment pixels; indexed
meshes whose per-triangle bake charts are derived rather than stored
([version 4](../architecture/content-resources.md#indexed-scene-meshes-luscn-v4));
and alpha-masked materials within the import profile. Older v1 to v4 bundles remain
readable; v1/v2 keep their historical two-sided emission.

Light units follow pbrt-v4, whose `SpectrumToPhotometric` normalizes a light's
spectrum to one nit but measures only the illuminant behind an RGB value. An RGB
`L` or `I` therefore keeps its magnitude: `rgb L [30 30 30]` emits 30 nits, times
`scale`. Blackbody and other spectra, and the default white, are normalized with
fixed Rec.709 luminance `0.2126 R + 0.7152 G + 0.0722 B` to one nit, then multiplied
by `scale`. Requested area-light power resolves per placed shape after scaling as
`C × scale × lumens / (π × world area × side count)`, where `C` is the RGB value or
the normalized spectrum, so the recorded power is the light's emitted luminous
power. Point power divides by `4π`; distant illuminance is lux. Imports made before
this rule divided RGB lights by their own luminance; reimport into a fresh World to
correct their brightness. The engine uses squared spot falloff, so power
normalization integrates that lobe rather than PBRT's smoothstep lobe. Outer
half angle is PBRT `coneangle`; inner is `coneangle - conedeltaangle`.

Constant environments follow the same rule, with optional illuminance divided by π.
HDR PFM preserves linear energy; PNG/TGA environments decode sRGB. The source
light transform rotates the environment into world space. Optional HDR
illuminance uses bounded angular quadrature over the source light-space +Z
hemisphere. Lighting files enter the source digest closure, so changed sky bytes
invalidate the import preview. Values above the profile bounds reject, rather
than tone-map the lighting source. One infinite light is supported per PBRT
source scene; multiple directives reject explicitly. Separate imported scenes
combine through the durable scene-asset assembly contract.

The RGB proxy, material approximations, finite light range and coarse triangle
charts prevent pixel parity with PBRT's spectral path tracer. EXR, media,
rough transmission and textured area emission remain unsupported. See the
[renderer lighting contract](../architecture/renderer-systems.md) for viewport
area-light, shadow and indirect-transport limits.

## Selecting a companion lighting environment

A glTF can contain geometry and materials without usable lighting. The full Intel
Sponza main glTF declares 24 punctual lights with zero intensity and does not
reference its bundled `textures/kloppenheim_05_4k.hdr`. Importing that glTF alone
therefore preserves a dark scene; the importer does not enable those lights. Each
disabled light adds a `LIGHT_DISABLED` warning to the import report; when no
enabled light or environment remains, the message names the remedies. A disabled
light keeps its authored position and direction. When a World renders almost
black, the editor warns and offers to add a sun aimed like the first disabled
directional light; **Add World Preset → Sun** adds the same one (see [Lighting a World that renders black](editor-workspace.md#lighting-a-world-that-renders-black)).

In the World's import preview, choose **Choose environment…**, then select the
bundled HDR inside the scene source folder. Review the updated preview and choose
**Import previewed scene**. **Use source lighting** removes the selection and
rebuilds the preview. The import stores the choice, and a later reimport starts from it (see
[Reimport with stored options](#reimport-with-stored-options)). When composing several scene imports, select the environment on one of them; their lighting assets add during assembly. The
chosen environment is stored in the cooked lighting asset, so reopening the World
and assembling it at runtime use that lighting without needing the original file.

Native callers pass the root-relative image name in
`BestEffortOptions::EnvironmentFile` or `AssetOptions::EnvironmentFile`; empty
preserves source lighting. This option adds one latitude/longitude environment to
a scene that has none. It rejects a conflicting authored environment, unreadable
image or path that escapes the source directory, including through a symlink.
Analytic lights and material emission remain as authored. The cooked scene's enabled
punctual lights feed the same preview snapshot for raster graphs and the legacy
lighting path; disabled sources remain in the stored definition. It applies to
best-effort entries, not the frozen reference cooker or a custom cooker.

The image uses engine coordinates: +Y is north, longitude zero is +X, increasing
longitude turns toward +Z, and the top row borders the north pole. HDR stays
linear. Bright peaks are factored into bounded texels and a power-of-two radiance
multiplier within the existing lighting representation; their product preserves
the retained texels' radiance within binary32 precision. No exposure or clipping is baked into
this choice. The image is hashed during preview and import, and the choice itself
participates in the approval token. Changed bytes invalidate pending publication.
The report records the image, dimensions and retained radiance multiplier.

The ordinary raster viewport uses cosine-convolved diffuse SH and roughness-filtered
specular environment lighting. It remains interactive without reference path tracing.
This profile has no environment visibility, local occlusion or indirect bounce
transport; interior lighting can leak through walls. It does not reproduce the
scene's offline reference renders. CPU and GPU reference paths use the same
retained lighting with their existing transport and visibility rules. Environment
storage shares the declared import byte budget with geometry and material maps.

## Reimport with stored options

Each scene import stores the options it was cooked with, and a reimport starts
from them. For example, Intel Sponza's glTF references no environment. After
you import it once with its bundled `kloppenheim_05_4k.hdr`, every reimport
uses that image again until you choose otherwise.

**Where the options live.** The project catalog (`assets/catalog.json`) keeps a
build record for every artifact of an import. Its `settings.import_options`
object holds the canonical options: `{"environment_file": "<name>"}` for a
chosen environment and `{}` for source lighting. The name is relative to the
scene source folder. The build record feeds every artifact key of the import
(see [project scene import](../architecture/resource-management.md#initial-stage-5-storage-and-renderer-profile)),
so a reimport with the same sources and options reproduces the same keys, and a
changed option publishes new revisions. Imports through the frozen
`pbrt-reference-v1` profile take no options and record none, so their keys keep
matching the recorded goldens.

**In the Editor**, open the **World** menu and choose **Reimport scene**, then
the import. The submenu lists each import of the World by its source file; its
tooltip shows the source path and stored options. The import preview opens with
the stored options applied. Its first line says it is a reimport, and **Import
options** names the lighting environment or source lighting. Change the options
with **Choose environment…** or **Use source lighting**, then choose **Import
previewed scene** to commit them. **Discard preview** leaves the accepted import,
its stored options and the catalog unchanged. The **Import report** lists each
import with its source and stored options.

If the stored environment image no longer exists, the preview does not start.
The panel names the file and its folder and offers **Choose environment…** or
**Use source lighting**. Either one starts a new preview with that choice. If the
scene source itself is gone, World says so; restore it or use **Import scene…**.

**On the command line**, `--entry` names the scene file inside SOURCE:

```sh
# First import: choose the environment.
ludus-cook scene import PROJECT scenes/main.lulevel path/to/sponza \
    --entry NewSponza_Main_glTF_003.gltf --environment textures/kloppenheim_05_4k.hdr
# Reimport: reuses the stored environment.
ludus-cook scene import PROJECT scenes/main.lulevel path/to/sponza --entry NewSponza_Main_glTF_003.gltf
# Reimport without an environment.
ludus-cook scene import PROJECT scenes/main.lulevel path/to/sponza \
    --entry NewSponza_Main_glTF_003.gltf --source-lighting
```

Without `--environment` or `--source-lighting`, the command starts from the
stored options. A stored image that no longer exists fails with
`UnsupportedScene`. The message names the file and both flags. Without
`--entry`, SOURCE is a reference directory, as before. Native callers read the
same record with `ReadStoredImportOptions` in
`ludus/content/scene_cook/scene_assets.h`. Editor responses carry it as
`import_sources`, and the import preview response returns the options it would
record as `import_options`.

**Projects imported before stored options.** These catalogs have no
`settings.import_options`. They open and assemble unchanged. Ludus does not
migrate them on open or save. Their **Import report** shows **Import options: not
recorded**. **Reimport scene** previews them with the default options (source
lighting) and says so in the preview and status line. The command line prints a
note and uses the same defaults. Choose the environment again on that first
reimport. The commit then stores the options and publishes new artifact keys.

Juan Linietsky's [*Godot 3.0 released*](https://godotengine.org/article/godot-3-0-released/)
(29 January 2018, section "New asset workflow") describes import settings that
persist after the first import, can be edited later and drive reimport. Ludus
adopts the persistent, editable settings. Unlike Godot, Ludus does not reimport
changed files automatically: a revision changes only on an explicit import or
reimport (see [resource management](../architecture/resource-management.md#project-scene-import-and-saved-level-workflow)).
Content browser asset lifecycle work is tracked in
[#1270](https://github.com/The-Ludus-Project/Ludus/issues/1270).

## Budget planner

The cooked scene must fit the LUSCN v7 import profile: 256 meshes, materials and
textures, 256 MiB of textures and a 384 MiB bundle. The former independent
2M-vertex and 6M-index ceilings are removed: geometry is admitted by its actual
encoded bytes, including 48 bytes per v6 vertex and four per index. Every
placement is retained, or the import fails explicitly before baking when its
complete geometry cannot fit. Texture and lighting storage share the remaining
bundle allowance; renderer CPU/GPU budgets still apply independently.

Before planning, the shared cook compacts byte-identical
position/normal/UV/tangent records within each mesh, after tangent generation.
First-occurrence vertex order, every triangle, winding and attribute seams are
preserved; signed zeros remain distinct. Meshes without normals keep their
original topology so later generated smoothing does not change. The temporary
index/remap arrays use eight bytes per source vertex, with one mesh processed at
a time; this is separate from encoded file, cooked bundle and runtime budgets.

The schema-1 report adds `source.indices` and `cooked.indices` (three indices per
triangle). `source.vertices` counts authored records before tangent splitting and
compaction, including expanded placements. Reduced cooked vertex counts accompanied by
`VERTICES_COMPACTED` are exact sharing. Geometry admission retains every placement
or rejects the import; the legacy dropped-placement counters remain zero. Source
vertex/index counts saturate at the uint32 maximum. The frozen reference cooker is unchanged.

Each cooked mesh carries one material, so the planner:

1. reserves one slot per distinct emitter radiance, sidedness and power-normalization
   group; groups record their source shapes and area-light directives in the report.
   Decorative groups keep their source material's textures and maps. Required PBRT
   emitters retain the white base-colour approximation, split per source material
   when normal detail or shape coverage differs, and retain those normal maps and masks;
2. gives every other source material its own slot while they fit; beyond 256
   slots it ranks ordinary placements by world-space area and keeps the largest
   material groups;
3. merges each remaining material into the nearest kept slot
   (`MATERIALS_MERGED`); a merged material takes its slot's alpha mask;
4. merges all geometry of a slot into one world-space mesh;
5. keeps each placement's vertices shared (consumers derive the guttered
   per-triangle bake charts from the indices), and checks the complete geometry
   against the bundle byte budget. An over-budget scene reports `LIMIT_EXCEEDED`
   and produces no bundle; ordinary and emitter placements are never dropped;
6. writes each masked slot's coverage into its cooked base texture's alpha:
   the texture's own alpha (glTF), or the MTL/PBRT opacity map sampled nearest at the
   base resolution, times the constant opacity. An untextured masked slot takes
   the opacity map's resolution. A mask that keeps every texel cooks opaque, and an
   unreadable opacity map leaves the slot opaque (`TEXTURE_UNREADABLE`);
7. repacks each slot's tangent-space normal map (RG), roughness channel (B) and
   metallic channel (A) into one linear surface map at the normal map's resolution
   (otherwise the larger data texture's), sampling the others nearest; an absent
   normal is flat (0.5) and an absent multiplier one. Emissive slots cook their
   emission texture as an sRGB emission map. Byte-identical base swatches are shared
   after mask application; surface maps with identical source/channel selections
   are shared with independent per-material strengths and scalar factors. These
   maps follow the base textures while the bundle's 256 textures allow; beyond that a slot's roughness/metallic
   textures are averaged into its scalars;
8. halves the largest texture, oversized ones first, until every texture fits
   4096 texels and 16 MiB and all fit the byte budget (`TEXTURE_DOWNSCALED`).
   Geometry and authored lighting bytes are reserved first.
   RGB color and emission are decoded to linear light before box filtering and
   encoded back to sRGB. For a masked base texture, the importer weights each
   color by its final opacity and stores straight RGB with the average coverage.
   Transparent texels cannot tint a visible neighbor. A fully transparent box
   retains its ordinary mean color. Opaque materials and emission ignore alpha
   when averaging RGB.
   Packed normal RG reconstructs positive Z, averages unit
   directions and renormalizes; roughness, metallic and coverage remain linear
   scalar channels. Untextured slots get a 4×4 sRGB swatch. Halving averages
   coverage too, which slightly erodes thin cut-outs.

The v7 material extension retains the linear base-color factor separately when
the base image decodes. Shading multiplies it after sRGB decoding, including
after asset splitting and World assembly. A constant or fallback swatch already
contains its factor, so its retained multiplier is white. Best-effort extensions
record the representative source index but currently have no counted source name.
Re-import existing scenes to apply the corrected texture reductions and retained
v7 material factors to their cooked assets.

The editor's material graph uses bilinear reconstruction of the retained mip
and carries alpha-mask thresholds into raster, closest-hit and shadow coverage.
It does not retain per-map sampler differences or mip chains. This does not remove
texture admission budgets: Intel Sponza's 72 source 4K PNGs decode to 4.5 GiB of
RGBA8 before geometry, so the import still reduces resolution to fit its declared
budget. Its single `BLEND` dirt-decal material still receives the explicit opaque
approximation diagnostic; correct translucent composition and material reflection
sidedness remain separate viewport limitations. Source vertex colors in the
supplied main glTF are uniformly white; general nonwhite vertex-color import
remains unsupported.

A scene rejects when distinct emitter groups cannot fit the 256 mesh slots,
required emitter geometry exceeds capacity, lighting exceeds 128 analytic lights,
or authored energy cannot fit the finite profile. It does not merge all emitters
into the brightest light or clamp their energy to make the import succeed.
Emitters with equal radiance, sidedness, power and material share one group, which
is also the unit the World's [Lights list](editor-workspace.md#switching-lights)
switches.

pbrt area lights are *required* emitters. glTF emissive materials and MTL `Ke`
are *decorative*: their units are not photometric, so when emitter slots run
out (keeping one slot for ordinary surfaces) the smallest decorative emitter
groups, or decorative emission beyond the radiance profile, are cooked as
ordinary surfaces with `EMISSION_DROPPED` instead of failing the import.

The output is deterministic: the same input yields the same bundle and
report bytes. Paths in the report are relative to the entry directory.

## Importing in the Editor

World **Import scene…** (and the Level surface's **Import**) accepts `.pbrt`,
`.gltf`, `.glb` and `.obj` files, [voxel files](#voxel-files) (`.vox` and
`.luvox.json`), and Ludus's own
[scene source files](../architecture/scene-source-format.md) (`.luscene.json`),
including the engine's test scenes (the browser editor also accepts a scene folder
or `.zip` containing one). glTF and OBJ entries are routed to their best-effort
importers by content. For pbrt, Ludus::SceneCook picks the importer from the
file name:

- `scene-v4.pbrt` first uses `pbrt-reference-materials-v2`, preserving staircase2's
  source material identities and optical parameters. Only when that bounded
  profile rejects the scene does import fall back to `pbrt-best-effort-v1`; the
  preview says why. `AssetOptions::ShouldPreserveReferenceMaterials = false`
  explicitly selects the frozen `pbrt-reference-v1` compatibility profile.
- Any other `.pbrt` file uses `pbrt-best-effort-v1`.
- A source directory (the older flow and its tests) stays on the reference
  profile with no fallback.

Choosing a file first runs a dry-run preview on the scene worker thread, with
progress and **Cancel scene operation**. The preview panel lists source and
planned cooked counts and every warning-level fallback. **Import previewed
scene** cooks the source and checks the combined World before publication.
**Discard preview** closes the plan.

A best-effort import stores its full report in the scene manifest, beside the
input digests that guard against a source changing mid-import. Opening or
reassembling a World returns these reports as `import_reports`, and the
**Import report** toggle beside the World path opens them in the scrollable
inspector. Reports start collapsed so their length does not squeeze the viewport
or hierarchy controls.

Full best-effort cooks report `cooked.material_texture_payload_bytes` in JSON
and **Cooked material texture payload** in World. This is the sum of the
stored RGBA8 pixel bytes after packing and downscaling. Each texture record
counts once, including generated swatches. The total excludes HDR environment
pixels and bundle record overhead. Use it to compare cooked material variants.
Use [runtime profiling](runtime-profiling.md#check-a-gpu-budget-on-target-hardware)
for target-device evidence. Dry runs defer image decoding, so the total first
appears after a successful full cook. Earlier saved reports acquire the value
on reimport.

Farhan Noor describes using regular asset audits to find expensive textures and
material sets during production. [Telltale's move to PBS, Game Developer, 2017](https://www.gamedeveloper.com/production/telltale-s-move-to-pbs-shifting-technologies-and-practices#:~:text=Prior%20to%20Batman)

Reference imports have no such report; their approximations still appear as
warnings.

## Tests

`ludus_best_effort_import_tests` writes a synthetic fixture from C++ that
covers nested, cyclic and escaping includes, every shape and image format,
fallback materials, lights, media and instancing. It checks diagnostics,
runtime decoding, determinism, merging, budget drops and dry runs.

`ludus_scene_import_tests` covers the glTF, OBJ, image and tangent paths with
checked-in CC0 fixtures under `modules/content/scene_cook/tests/fixtures`:
an OBJ/MTL room (quads, negative indices, smoothing groups, Phong and PBR
materials, an emitter, a normal map), an instanced glTF scene with an external
buffer and the same scene as a self-contained GLB (whose cooked bundles must be
byte-identical), a data-URI JPEG asset, and image fixtures written by
independent encoders (Pillow JPEG, the OpenEXR library, Ward RGBE). The
generators `generate_scene_fixtures.py` and `generate_image_fixtures.py` beside
them document provenance; the build does not run them. Malformed, truncated,
out-of-range, unsupported, escaping-path, cancellation and budget cases are
generated in memory. `ludus_scene_assets_tests` imports the glTF, GLB and OBJ
fixtures through the editor's preview, import, commit and assemble path.
Its `[reimport]` and `[metadata]` cases cover node metadata, source matching and
the import plan. The `[metadata]` cases of `ludus_editor_tests` preview and
import a declared floor with Properties hidden, walk on it with **Explore as
Player**, undo the import, and reimport a changed source over World edits.
`texture_decode_tests.cpp` (part of `ludus_scene_import_tests`) treats a cook
without a job system as the oracle. It requires byte-identical bundles, reports
and input digests from systems with 0, 1, 3 and 7 workers. The scenes cover every
map kind, unreadable and undecodable images, failures at the texture-count limit,
odd-sized textures halved once or more, and surface maps sampled across
resolutions; the serial halved and repacked textures are also compared with
references built texel by texel. It also tests a shared metallicRoughness image,
out-of-order takes, a busy system and cancellation.

Configure with `-DLUDUS_BUILD_SCENE_COOK_FUZZERS=ON` (native Clang) to build
`ludus_scene_cook_pbrt_fuzzer`, a libFuzzer target over the pbrt reader, PLY
reader and image decoders, and `ludus_scene_cook_import_fuzzer` over the glTF
and OBJ readers, the OpenEXR/Radiance/JPEG decoders and tangent generation.
Seed it with the fixture directory.

### Reference scene downloads

These scenes support optional local import and renderer checks. Keep the
downloaded assets and their license files outside source control. The examples
below use `references/resources/` as the local root. Extract only the scene you
need, retain its relative paths, and avoid an extra archive directory level.

For a small local set, keep **The Wooden Staircase** for the importer smoke
test and **Modern Hall** for the [reference capture sample](../examples/reference-scene.md).
Add **PBRT Bistro** for the full geometry import check, **Sponza Base Scene**
and **Colorful Curtains** for the combined World check, and **Sun Temple** for
the [renderer acceptance](../examples/reference-scene.md#full-static-sponza-and-suntemple-acceptance).
Keep any locally edited variants alongside their source scene.

#### PBRT v4 scenes

Choose the **pbrt v4** download next to the named scene in
[Benedikt Bitterli’s rendering resources](https://benedikt-bitterli.me/resources/).
Copy the whole extracted scene directory, including `scene-v4.pbrt`, its models,
textures and license, to the corresponding local path.

| Download | Local path under `references/resources/` |
| --- | --- |
| The Wooden Staircase | `scenes/staircase/` |
| Modern Hall | `scenes/staircase2/` |
| Contemporary Bathroom | `scenes/bathroom/` |
| Bedroom | `scenes/bedroom/` |
| The White Room | `scenes/living-room-2/` |

The [PBRT v4 example scenes repository](https://github.com/mmp/pbrt-v4-scenes)
provides Bistro, San Miguel and Zero Day. Copy the selected directory under
`references/resources/scenes/`. Use a sparse clone outside the Ludus checkout
to fetch a single scene. For example, to fetch Bistro into a fresh directory:

```sh
git clone --depth 1 --filter=blob:none --sparse https://github.com/mmp/pbrt-v4-scenes.git /tmp/pbrt-v4-scenes
git -C /tmp/pbrt-v4-scenes sparse-checkout set bistro
mkdir -p references/resources/scenes
cp -R /tmp/pbrt-v4-scenes/bistro references/resources/scenes/
```

| Download | Local path under `references/resources/` |
| --- | --- |
| [PBRT Bistro](https://github.com/mmp/pbrt-v4-scenes/tree/master/bistro) | `scenes/bistro/` |
| [San Miguel](https://github.com/mmp/pbrt-v4-scenes/tree/master/sanmiguel) | `scenes/sanmiguel/` |
| [PBRT Zero Day](https://github.com/mmp/pbrt-v4-scenes/tree/master/zero-day) | `scenes/zero-day/` |

#### NVIDIA Open Research Content Archive

Use the **Download** link on the corresponding asset page. Keep the FBX,
textures and accompanying files together.

| Download | Local path under `references/resources/` |
| --- | --- |
| [Amazon Lumberyard Bistro](https://developer.nvidia.com/orca/amazon-lumberyard-bistro) | `Bistro_v5_2/` |
| [Emerald Square](https://developer.nvidia.com/orca/nvidia-emerald-square) | `EmeraldSquare_v4_1/` |
| [SpeedTree Trees and Plants](https://developer.nvidia.com/orca/speedtree) | `SpeedTree_v2/` |
| [UE4 Sun Temple](https://developer.nvidia.com/ue4-sun-temple) | `SunTemple_v4/SunTemple/` |
| [Beeple Zero-Day](https://developer.nvidia.com/orca/beeple-zero-day) | `ZeroDay_v1/` |

#### Intel Graphics Research sample packs

The [Intel GPU Research Samples Library](https://www.intel.com/content/www/us/en/developer/topic-technology/graphics-research/samples.html)
provides an individual download for each pack. Extract each under the local
path below. For the import and renderer checks, keep the Sponza glTF files
with their companion binaries and textures. The static renderer fixture
also uses the base pack's HDR environment.

| Download | Local path under `references/resources/` |
| --- | --- |
| Jungle Ruins Scene | `JungleRuins/` |
| Sponza Base Scene | `main_sponza/` |
| Colorful Curtains | `pkg_a_curtains/` |
| Ivy | `pkg_b_ivy/` |
| Trees | `pkg_c_trees/` |
| Emissive Candles | `pkg_d_10k_candles/` |
| Animated Knight | `pkg_e_knight_anim/` |
| Flood | `pkg_f_flood/` |
| Volumetric Explosion | `pkg_g_explosion/` |

### Local smoke test with licensed scenes

Download The Wooden Staircase from the [reference scene catalog](#reference-scene-downloads)
to run the licensed smoke test locally:

```sh
LUDUS_PBRT_SCENES_DIR=~/Ludus/references/resources/scenes \
  ctest --test-dir out/build/linux-clang-development -R best_effort --output-on-failure
LUDUS_PBRT_SCENES_DIR=... LUDUS_PBRT_SMOKE_OUTPUT=/tmp/staircase \
  out/build/.../ludus_best_effort_import_tests "[licensed]"
```

The test skips when `staircase/scene-v4.pbrt` is missing under the directory.

For glTF and OBJ collections (for example the Khronos glTF sample assets or the
McGuire Computer Graphics Archive), set `LUDUS_GLTF_SCENES_DIR` and/or
`LUDUS_OBJ_SCENES_DIR`; every `.gltf`, `.glb` and `.obj` below them must import
or fail with a report that explains why:

```sh
LUDUS_GLTF_SCENES_DIR=~/glTF-Sample-Assets/Models LUDUS_OBJ_SCENES_DIR=~/mcguire \
  out/build/linux-clang-development/modules/content/scene_cook/ludus_scene_import_tests "[licensed]"
```

### PBRT Bistro geometry acceptance

The supplied `bistro/bistro_cafe.pbrt` uses 865 PLY meshes and 741 inline triangle
meshes, with 1,606 placements and 2,838,960 triangles. Thanks to Amazon Lumberyard
for the Bistro assets; retain the supplied `LICENSE.txt`. Assets and generated
reports stay outside source control. With that licensed input available:

```sh
ludus-cook pbrt references/resources/scenes/bistro/bistro_cafe.pbrt out/bistro --workers 4
LUDUS_PBRT_SCENES_DIR=references/resources/scenes \
  out/build/macos-clang-development/modules/content/scene_cook/ludus_best_effort_import_tests '[bistro]'
LUDUS_EDITOR_IMPORT_ENTRY=references/resources/scenes/bistro/bistro_cafe.pbrt \
  out/build/macos-clang-development/modules/content/scene_cook/ludus_scene_assets_tests '[scene_assets][licensed]' -s
```

Use the equivalent native build directory on Linux. The optional test skips when
the input is absent; when present it checks the supplied version's source counts,
zero geometry drops, preservation of all indices and decoding through the runtime
Resources consumer. Ordinary generated regressions independently compare every
triangle corner's attribute bytes before/after compaction, including normal/UV/
tangent seams, signed zeros, missing normals, malformed input and cancellation.
The catalog test exercises Editor import, commit and assembly, then checks the
same complete geometry through Resources decoding.

The unshared input represents 442,773,216 bytes of v6 vertex/index records before
headers or textures, already above 384 MiB. Exact sharing makes the complete
geometry fit the byte-based admission policy without introducing another fixed
vertex or triangle ceiling.

Measured on October 30, 2026 with native macOS arm64 Clang 23.1.3, Development,
warnings as errors, and four texture workers:

| Quantity | Previous 2M-vertex / 6M-index profile | Compaction + complete-geometry byte admission |
| --- | ---: | ---: |
| Source vertex records | 8,514,702 | 8,514,702 |
| Retained triangles | 667,392 | 2,838,960 |
| Cooked vertices | 1,999,998 | 2,892,578 |
| Dropped placements | 1,432 | 0 |
| Bundle bytes | 368,253,580 | 402,583,744 |
| Textures reported downscaled | 3 | 99 |

The current report has `source.indices == cooked.indices == 8,516,880` and no
shape failures or geometry drops. Bundle and texture byte ceilings remain
384 MiB and 256 MiB; retained geometry takes priority over texture resolution.
The initial Editor-path run rejected its dependency closure even though this
bundle fit: material JSON, the scene manifest and license add encoded bytes that
are absent from the bundle. `MAX_RESIDENT_CLOSURE_BYTES` now owns a separate
512 MiB logical-closure ceiling, while single artifacts and assembled bundles
retain their existing ceilings. Logical aliases are charged independently even
when they share a physical artifact file. This admission limit does not describe
peak import memory or decoded renderer residency.
With PBRT normal maps and shape coverage enabled, the same scene keeps all
1,606 placements and 8,516,880 indices, with 2,922,810 cooked vertices (MikkTSpace
frames keep additional seams), 136 material/mesh slots and 252 texture images.
All 131 used normal images survive, serving 135 material slots, and 17 material
slots retain cutout masks, including emissive surfaces. No normal maps are dropped
for texture capacity, and no texture reads fail. The bundle is 401,941,792 bytes;
210 images are downscaled to preserve geometry under the existing byte limits.
Eight light meshes omit UVs; retaining PBRT's implicit per-triangle coordinates
lets them carry normal detail as well. The six dielectric transmission drops remain.
The report now includes each slot's `normal_texture`, `alpha_masked` and
`alpha_cutoff`; material declaration counts and labels exclude the synthetic
shape-mask variants. Required PBRT emitters retain white base reflectance with
their authored normal detail and shape masks. Full geometry import/runtime decoding does not qualify
interactive viewport performance, GPU memory use or PBRT material/lighting parity.
Earlier SDKs can reject the larger geometry counts even though the LUSCN v6 wire
layout is unchanged.

### Intel New Sponza with curtains

Import `main_sponza/NewSponza_Main_glTF_003.gltf`, then import
`pkg_a_curtains/NewSponza_Curtains_glTF.gltf` into the same World. The preview is
an import plan. The viewport displays the World with the curtains after the
import commits and the combined scene reaches the renderer. Adding the curtains
preserves the World start view and the active viewport camera.

Thanks to Intel's New Sponza team for the main scene and curtain add-on.
Keep both packages' license files with the source assets. With the licensed
inputs available, exercise catalog preparation, publication, assembly and
runtime decode with the following command:

```sh
LUDUS_NEW_SPONZA_DIR=references/resources \
  out/build/macos-clang-development/modules/content/scene_cook/ludus_scene_assets_tests '[sponza]' -s
```

The regression checks 3,106,815 cooked vertices and all 17,233,152 indices
from the two packages. A combined World uses the
[assembly ceilings](../architecture/content-resources.md#import-profile-and-alpha-masks-luscn-v5)
so it can retain the texture payloads produced by each source cook. On macOS
arm64, the combined bundle was 548 MiB including 340 MiB of RGBA8 textures. The
import, assembly and decode regression reached 2.9 GiB peak process RSS in a
local run. The largest curtain mesh exceeds the per-mesh light-bake chart limit.
It keeps its indexed geometry in the realtime viewport. Older Editors and SDKs
can reject the resulting bundle.

## Third-party code

| Dependency | Use | Pin and licence |
| --- | --- | --- |
| [stb_image](https://github.com/nothings/stb) 2.34 at [593e3c23](https://github.com/nothings/stb/commit/593e3c23f6853a141e304628fa5f71e13a781013) (Sean Barrett) | PNG, JPEG, Radiance decoding and the zlib inflater used by the EXR reader | `third_party/stb`, SHA-256 checked, MIT/public domain |
| [MikkTSpace](https://github.com/mmikk/MikkTSpace) (Morten S. Mikkelsen) | tangent generation | `third_party/mikktspace`, SHA-256 checked, zlib |

Both are C, exception-free and private to `Ludus::SceneCook`. OpenEXR is read by
an original subset reader instead of the OpenEXR library, which needs C++
exceptions and Imath and supports far more than environment maps require;
the subset's unsupported compressions report `Unsupported` explicitly.
