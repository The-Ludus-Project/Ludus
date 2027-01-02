# Build render graph packages without the Editor

Write a saved graph, compile its shaders and run the cooked package from the command line or an application.
See [Save, validate and build render graphs](render-graph-authoring.md) for other render graph tasks.

## Create a saved graph and import it

In the native editor, open your game project and choose **File → New Render Graph...**.
(Without any graph, the Render Graph document already shows the
[engine default](render-graph-authoring.md#start-customizing-the-renderer).) Choose a **Template**.
Below its description, **Needs** lists any special preview requirements.
If the current device lacks a requirement, the dialog explains where you can
preview the graph. You can still choose **Create** to work on it for another
device.

Enter a graph name and choose **Create**. The editor creates `graphs/<name>/` inside the selected game
project, including `main.lurender.json`, the reusable `rasterize.lurender.json`,
`main.lushader.json` and editable `main_shaders/*.slang` functions, then opens the
graph on the canvas. The Raster starter copies the same canonical package used by
the engine default, with viewport-relative color/depth targets and editable clustered
deferred material and lighting shaders. It exports a color image and uses the RendererStatic interface
required by the editor preview. Target profiles are
Metal/WGSL on macOS and SPIR-V/WGSL on Linux. Creation needs no shader compiler or
running viewport and never overwrites an existing graph folder. A failed creation
keeps the previously open draft. Graphs and shader sources belong to the game
project; engine/SDK files are read-only inputs.

Next, open a World viewport and choose **Build & Preview**. The result appears in the
**Render Preview** tool window. The editor detects the
selected project's SDK shader helper and prepared shader compiler automatically;
SPIR-V/GLSL dependencies are detected only when the graph declares those targets. See
[editing and building](render-graph-shader-editing.md#edit-and-reload-graphs-rg3) and the
[preview's supported rendering profile](render-graph-shader-editing.md#preview-a-cooked-generation).
Creation and building do not change the game's selected runtime renderer.

From a checkout, use `./scripts/ludus`; after installation use `ludus`:

```bash
./scripts/ludus render-graph new out/my-render-graphs
./scripts/ludus render-graph validate out/my-render-graphs/main.lurender.json
./scripts/ludus render-graph dump out/my-render-graphs/main.lurender.json
./scripts/ludus --json render-graph dump out/my-render-graphs/main.lurender.json
```

`new` creates a new directory containing `rasterize.lurender.json` and
`main.lurender.json`. Existing directories/files/symlinks are never replaced.
Sources are staged and validated before publication; failure cleans the owned
staging directory. This creates graph sources, not a game project, SDK, build
tree or shader package. No command downloads tools or starts the renderer.

The root has Scene, Camera, color/depth Target, imported Subgraph and Present
nodes. The camera's target input names its designated presentation texture;
its view and the scene feed the imported graph. The raster result, rather than
the unwritten target, feeds Present. Its import is an ordinary editable source
record:

```json
{
  "id": "raster",
  "kind": "Subgraph",
  "asset": "rasterize.lurender.json",
  "configuration": "ColorAndDepth"
}
```

The asset path is relative to the graph package root, not to the importing file
or current working directory. By default the package root is the root graph's
directory; `--root path/to/package` supports root documents in a subdirectory.
Imports cannot use absolute paths, `..`, URLs or symlinks escaping that root.
Each file owns a distinct asset ID. Repeated imports of the same file are
separate instances with shared asset/configuration identity and scoped node IDs.

`validate` and `dump` only read files. They validate the entire declared import
closure's interfaces and reject bad unselected configurations too. Initialization
and active camera routing are evaluated for the selected root configuration.
Source bytes are rechecked before a result is returned; a changed source rejects
the candidate. A caller can retain its previously validated plan unchanged.

## Offscreen and depth-only roots

```bash
./scripts/ludus render-graph new out/offscreen-graphs --output offscreen
./scripts/ludus render-graph dump out/offscreen-graphs/main.lurender.json
./scripts/ludus render-graph new out/depth-graphs --output depth
./scripts/ludus render-graph dump out/depth-graphs/main.lurender.json
```

All three creation modes save the identical `RasterizeGraph` source asset. The
presentation and offscreen-color roots import its `ColorAndDepth` configuration;
only their targets and terminal operations differ. The depth root explicitly
imports `DepthOnly` and exports a depth texture, with no color port/attachment.

Consuming only Depth from a `ColorAndDepth` import is legal: Color's consumer is
optional, but the authored color work/attachment remain in the plan. It never
selects or creates `DepthOnly`. Authors must expose another configuration and
users must select it explicitly. Changing a selected configuration does not
repair incompatible connections automatically. Unknown configurations or
connections to unavailable ports fail validation.

Inspect a reusable library without pretending its unbound inputs are a closed
execution graph:

```bash
./scripts/ludus render-graph validate out/my-render-graphs/rasterize.lurender.json --library
```

This returns `InterfacesOnly`, listing all declared configurations and ports.
It does not prove concrete resource initialization or camera routes. For a closed
root with additional authored configurations, use `--configuration Name` on
`validate` or `dump`; omission chooses the asset's declared default. Imports
always contain an explicit configuration name. There is no connection-driven
automatic selection in RG0.

## Version 1 source format

Sources are bounded UTF-8 JSON. Duplicate fields, nonfinite constants, unknown
fields/versions, duplicate identities and unsupported node kinds are errors.
Text editors modify the saved source directly; future editor UI will use this
same document representation. Generated plans are not a second authored source.

| Record | Required fields and contract |
| --- | --- |
| Asset | `version: 1`, `id`, `default`, `configurations`; default names a declared entry |
| Configuration | `id`, `inputs`, `outputs`, `nodes`, `edges`; optional `layout` |
| Interface input | `id`, `type`; each required input is bound by the containing Subgraph node |
| Interface output | `id`, `type`, `source`, `required`; source is `node.port`; required means the imported output must have a consumer |
| Connection | `from`, `to`, each `node.port`; `input.port` denotes a configuration input and cannot be a destination |
| Layout | `positions`, containing unique `{node, x, y}` records for existing configuration nodes; coordinates are bounded integers |

IDs are 1..63 ASCII characters: first a letter, then letters, digits, `_` or `-`.
`input` is reserved as a node ID. Node/input/output IDs are unique within their
respective configuration tables; configuration IDs are unique within an asset.
Texture outputs of a root configuration are explicit Export roots. Other library
outputs become roots only when a containing graph consumes or exports them.
Root execution configurations cannot contain unbound interface inputs.
Every node accepts the optional [`enabled` Boolean](render-graph-canvas.md#disable-a-node).

| Node kind | Additional fields | Inputs / outputs |
| --- | --- | --- |
| Scene | Optional [`domains`](render-graph-diagnostics.md#declare-scene-domains-per-role) | Outputs `scene: Scene`; declares a future scene-snapshot binding |
| Camera | `active`, `role` (`Presentation` or `Offscreen`), `target_type` | Input `target` of the specified texture type; output `view: View`. An inactive camera may leave target unbound and needs no route, but cannot drive a raster pass |
| Target | `type`, `format`, `extent: [width, height]` or `"RenderSize"`, `samples`, `imported`, `initialized`, `presentation` | Optional `size: RenderSize` input; outputs `texture` of the specified texture type; names physical resource version 0 |
| Buffer | Fixed `bytes`, `bytes_per_pixel` and `extent: "RenderSize"`, or [`shader_struct`](render-graph-ray-passes.md#size-an-ordered-buffer-from-a-shader-struct) | Optional `size: RenderSize` input for per-pixel sizing, plus a shared persistent `buffer: Buffer` output for [ordered ray passes](render-graph-ray-passes.md#order-ray-passes-and-share-persistent-buffers) |
| StructuredBuffer (version 2) | `stride` in bytes, `count` as a positive integer or `"ColorTarget"` | Outputs zero-initialized `buffer: Buffer`; native ray storage follows the [reservoir workflow](render-graph-scene-shaders.md#create-structured-reservoir-buffers) |
| OutputSize (version 2) | `extent: "Viewport"` or fixed `[width,height]` | Outputs graph-only `size: RenderSize`; the viewport mode uses physical drawable pixels |
| RenderSize (version 2) | `extent: "OutputSize"` with `scale: [numerator,denominator]`, fixed `extent`, `"Texture"`, or `{"reference":"View","scale":[numerator,denominator]}` | `output: RenderSize` for output-derived scaling, or optional color/depth `texture` metadata input; outputs graph-only `size: RenderSize` |
| Raster | `mode`, `vertex_layout: RendererStatic`, `material` (`DefaultOpaque` or `DefaultMasked`), `depth_load`, `depth_store`; also `color_load`, `color_store` for ColorAndDepth | Inputs Scene/View/DepthTexture, plus ColorTexture for ColorAndDepth; outputs written depth/color versions |
| Accumulate | `samples` (1..4096) | Required `color: ColorTexture` input and written `color: ColorTexture` output; [linear ray mean](render-graph-output.md#accumulate-ray-samples-explicitly) |
| Denoise | `quality` (`Fast`, `Balanced` or `High`) | Required `color: ColorTexture` input and written `color: ColorTexture` output; [OIDN filtering](render-graph-output.md#denoise-ray-output-with-oidn) |
| ToneMap | `exposure` (0.01..64 linear multiplier); optional `curve` (`Reinhard` by default, or `PbrNeutral`) | Required `color: ColorTexture` input and written `color: ColorTexture` output; [exposure, display curve and sRGB encoding](render-graph-output.md#tone-map-ray-output-explicitly) |
| Subgraph | `asset`, `configuration` | Selected asset interface defines its input/output ports |
| Export | `type` | Input `texture` matching ColorTexture or DepthTexture; external output root when enabled |
| Present | None | Input `color: ColorTexture`; root for the written version of an imported presentation target |

The Raster input names are `scene`, `view`, `depth`, and (when available) `color`.
Outputs are `depth` and `color`. Types are `Scene`, `View`, `ColorTexture` and
`DepthTexture`; interface outputs and Export nodes accept only texture types.
Color targets use `RGBA8Unorm`; depth targets use `Depth32Float`. The initial
profile admits one sample and width/height each in 1..16384 pixels. These bounds
describe RG0's contract profile, not a hardware-capability guarantee. Unsupported
formats/samples/layouts/material families reject rather than invent variants.

All Boolean fields require JSON `true`/`false`; Boolean values are not integers.
Only imported targets may declare initialized previous contents. A presentation
target must be an imported color texture. Active presentation cameras require a
color target flagged for presentation; offscreen cameras require a target without
that flag. A valid active route must carry the camera's rendered result to Present
or Export on its designated physical resource. Presenting an already initialized
target without rendering the camera does not satisfy that requirement.

## Initialization, versions and order

Raster attachment load is `Clear`, `Load` or `Discard`; store is `Store` or
`Discard`. Clear initializes the complete attachment; Load requires defined prior
contents. Arbitrary scene geometry after Discard does not establish complete
initialization. Store preserves defined contents; Discard invalidates them even
after a clear. Undefined outputs cannot be exported/presented. Color/depth extents
and sample counts must match in a ColorAndDepth pass.

Writes produce a new logical version of the same physical target. Two passes
cannot independently write from the same preceding version: connect the first
pass's output to the second pass's input. Exports/Present must consume the final
physical version. A texture connection does not copy previous contents to another
physical allocation. Copies, history, resolve, stencil and sampled-texture/compute
nodes are outside RG0's profile and are rejected as unknown kinds/fields.

Dependencies determine order; the earliest ready node in the authored node array
breaks ties. Imported nodes expand at that position through their own deterministic
order. Within-frame cycles and recursive imports are errors. The dump preserves
nested instance paths, source asset/configuration, scene/view identity, technique,
attachment versions and initialization, dependencies and observable roots.

The text dump's **Logical resource uses** section gives the inclusive first and
last serial operation numbers for each logical texture or buffer. For example,
`000..001` on an upscale source means operation 000 writes it and operation 001
samples it. Export and Present roots appear alongside the resource with the
version they read. An initialized import passed directly to Export can show
`no pass use`. Under each range, the dump lists the expanded operation ID and
which version it reads or writes. A clear writes a new version without reading
the previous one. A discarded store marks the written version undefined.

To use the same report in a script, run `ludus --json render-graph dump
main.lurender.json --resource-uses`. The `resource_uses` array beside `plan` lists the qualified
`resource`, its `type`, ordered `uses`, and `roots` for the selected configuration.
Each use's zero-based `operation` indexes `plan.passes`; `read` and `write` are
version numbers, including version zero. Only writes carry `defined`. Each root
has an `id`, `kind`, and the `version` it reads. The Editor's Execution Plan
still displays serial operations and raw plan JSON; the resource list is
currently available through the CLI.

For physical memory and completion, see
[logical resource uses and submitted work](../architecture/render-graph-authoring.md#logical-resource-uses-and-submitted-work).

Two cameras contributing to one target need explicit ordering and preservation.
A later full Clear removes the earlier camera's contribution and its final route
fails. An explicitly authored Load technique receiving the previous version can
preserve both. Viewport rectangles/compositing remain later Renderer integration;
RG0 never infers merging or blending from two output connections.

Repeated instances reuse the same authored technique identity; the plan reports
the selected unique technique IDs. This is not a shader binary or device pipeline
count. Moving nodes through `layout` changes source hashes but not the semantic
digest or serial plan. Plans and source labels are deterministic after relocation
under the same package-relative paths.

## Bounds, errors and verification

Each asset is at most 128 KiB; a closure contains at most 32 files, 2 MiB of
source bytes and eight levels including the root. Each asset has at most eight
configurations; each configuration admits eight input/output ports, 128 nodes
and 512 edges. Expansion admits at most 1024 nodes and 256 serial operations.
The validator rejects capacity excess before publishing a plan.

CLI success exits 0; contract/source failures exit 1. `--json` returns schema 1
with `plan`, `library` or `created`; failure returns `error.code` and
`error.message`. Stable graph error codes have prefix `RenderGraph` and suffix
`Schema`, `Version`, `Capacity`, `Source`, `SourceChanged`, `Configuration`,
`DuplicateIdentity`, `Port`, `TypeMismatch`, `UnboundInput`, `UnboundOutput`,
`UnusedRequiredOutput`, `Recursion`, `Cycle`, `Initialization`,
`AttachmentMismatch`, `MultipleWriters`, `StaleVersion`, `CameraTarget` or
`CameraRouteMissing`. Messages identify the source/configuration or nested node
path; diagnostics are capped at 4 KiB of UTF-8. Directory-creation conflicts use
the existing host-tooling errors.

Run the source and CLI regressions with:

```bash
PYTHONPATH=scripts/python python3 -m unittest test_render_graph test_ludus_cli -v
```

The project-SDK CI job also installs the wheel and exercises saved/imported
presentation and depth roots outside the checkout. The macOS host-tooling suite
runs the graph regressions. RG0 assertions cover contracts and provenance; GPU
pixel, shader compilation and scene-coverage evidence must come from their later
stages and cannot be inferred from this validator's success.

## Build explicit shader packages (RG1)

RG1 delivers the bounded scalar/vector uniform raster profile of the
[build contract](../architecture/render-graph-authoring.md#deterministic-shader-and-graph-build).
It generates shared CPU/schema/shader declarations, resource bindings and entry
wrappers; calls the existing SDK shader helper; verifies target layouts and stage
links; and publishes all authored techniques/profiles/recipes as one immutable
package. It does not create device pipelines or execute the diagnostic graph.

Start with an RG0 closed root and create its sibling build source:

```bash
ludus render-graph new out/raster-sources
ludus render-graph new-build out/raster-sources/main.lurender.json --profiles metal wgsl
ludus --json render-graph build out/raster-sources/main.lushader.json out/raster-build \
  --helper /path/to/sdk/lib/cmake/Ludus/shaders \
  --compiler /path/to/pinned/slangc
```

Use the SDK built from this revision or later: its `shaders` directory includes
`compile_graph_stage.py`. The helper remains the owner of target compilation;
the editor/CLI share the build service, rather than introducing another compiler.
The host tools wheel owns the editable starter graph/functions. The source
checkout's `cmake/shaders` directory by itself lacks installed toolchain locks;
use an installed SDK. No command downloads tools, repairs game projects or
changes engine capabilities. See [shader toolchain setup](../decisions/0010-shader-toolchain-feasibility.md).

For the Linux Vulkan/browser chain, explicitly admit its three targets:

```bash
ludus render-graph new out/browser-raster
ludus render-graph new-build out/browser-raster/main.lurender.json --profiles spirv wgsl glsl
ludus render-graph build out/browser-raster/main.lushader.json out/browser-build \
  --helper /path/to/sdk/lib/cmake/Ludus/shaders \
  --compiler /path/to/pinned/slangc \
  --validator /path/to/pinned/spirv-val \
  --spirv-cross /path/to/verified/spirv-cross
```

Targets are `metal`, `spirv`, `wgsl` and `glsl` (ES 3.00). Slang must match the
SDK pin, SPIR-V uses the pinned validator, and GLSL additionally verifies the
SPIRV-Cross source/build identity and binary digest. Metal and WGSL can build on
macOS without a Linux SPIR-V validator. The initial build profile has vertex and
fragment functions, float scalar/vector fields, read-only uniform bindings in
set/group zero, and one color plus depth or depth alone. Matrices, arrays,
texture/storage bindings, compute/ray stages, custom fragment-depth outputs,
MSAA and broader attachment profiles reject; extend them with independently
qualified schema/target fixtures. Transform rows can use explicit `Float4` fields.
The illustrative starter vertex takes clip-space positions; it does not wire an
engine scene or implement scene-material/deformation/coverage parity.

### Source ownership and finite choices

The closed version-1 `.lushader.json` source has these fields:

| Field | Contract |
| --- | --- |
| `version`, `id` | Version 1 and an ASCII identifier |
| `profiles` | Nonempty, unique list of admitted targets; all are built |
| `schemas` | At most 16 named `Uniform`, `Vertex` or `Varying` schemas; at most 16 fields each |
| `programs` | Named stage/function/source records; input/output schemas and explicit uniform bindings |
| `techniques` | Explicit `DefaultStaticOpaque.ColorAndDepth`/`.DepthOnly` and/or `DefaultStaticMasked.ColorAndDepth`/`.DepthOnly` mappings and legal pipeline recipes |
| `budgets` | Author bounds for configurations and registered programs; legacy artifact/pipeline budgets are ignored |
| `settings` (optional) | Up to 128 typed shader constants exposed in Properties and the canvas Graph Settings dialog |

Each setting declares `id`, `label`, `type`, and `value`. Types are `UInt32`,
`Float32`, or `Bool`; numeric settings also require `minimum` and `maximum` with
`0 ≤ minimum ≤ value ≤ maximum ≤ 1,000,000`. UInt32 values/ranges must be JSON
integers; Float32 numbers must be finite. Bool values are booleans and omit ranges.
IDs are unique shader identifiers; labels are nonempty and at most 128 characters.
The builder emits global `static const` declarations before authored stage sources
and includes them in stage cache identity. They create no runtime uniform binding.
Save/rebuild applies a changed value; undo/redo and source edits use the same manifest.

Identifiers use 1–63 ASCII letters/digits/underscores and start with a letter;
reserved C++/Slang/wrapper names reject. A field has `id` and `type`
(`Float32`, `Float2`, `Float3`, `Float4`). Vertex/varying fields also declare
`semantic` and `location` in 0–15; ordinary varying locations are unique. Vertex inputs use Float2/3/4.
Vertex output has exactly one Float4 `SV_Position`; other supported semantics
are POSITION, NORMAL, TEXCOORD0–9 and COLOR0–9. System position is not a user
varying link. Field names are stable schema identities in this initial format;
a rename is a schema change, rather than an implicit migration.

A program declares `id`, `stage`, `source`, `function`, `input`, `output` and
`bindings`. Vertex input/output name Vertex/Varying schemas; fragment input names
a Varying schema and output is `Color` or `Depth`. Color functions return float4;
Depth functions return void and may implement authored coverage/discard. Entry
wrappers add stage and target semantics. Uniform bindings declare `id`, `schema`
and a unique `slot` in 0–7. Shader authors write functions using those generated
values, with no manually duplicated structs or resource register declarations:

```slang
float4 PSMain(RasterVarying value)
{
    return float4(material.tint * material.gain, 1);
}
```

Each technique declares `id`, `configuration`, `vertex`, `fragment` and nonempty
`recipes`. A graph raster with `material: DefaultMasked` selects the
`DefaultStaticMasked` technique of its mode. When both depth-only techniques are
declared, `DefaultStaticMasked.DepthOnly` must name its own authored coverage
program rather than the opaque void depth program. The starter manifest shows the entire source format. Every program
belongs to a technique; unknown, implicit or wrong-stage selections fail.
All root graph configurations and their import interfaces are validated, and
selected graph techniques must appear in the build manifest. Both authored
techniques are cooked even if the current root only selects one. Unused Color
never manufactures a depth-only program.

A recipe declares `id`, `color`, `depth`, `samples`, `topology`, `cull`, `front`,
`depth_compare`, `depth_write` and `blend`. The profile admits RGBA8Unorm or None,
Depth32Float, one sample, TriangleList, None/Back/Front culling,
Clockwise/CounterClockwise front face, Less/LessEqual/Equal/Always comparison,
explicit Boolean depth writes and Opaque blend. This describes portable prewarm
requests; device capability and Ready status remain pending. Load/store belongs
to the graph plan, rather than the shader program. Recipe keys compare complete
canonical state, stage identities, vertex schema and target binding layouts;
recipe/node names and camera/extent values do not create extra shader programs.

A manifest authors two budgets, `budgets.configurations` and `budgets.programs`.
Program counts have no separate fixed engine ceiling: `budgets.programs` is a
positive integer chosen by the author. Adding programs beyond 32 is supported
when that authored budget admits them; editor shader creation grows it as needed.
The configuration budget is at most 8. Target artifacts (registered programs
multiplied by target profiles) and target pipelines (raster recipes multiplied by
target profiles) follow from the manifest itself, so they have no authored budget:
only the supported ceilings of 1536 target artifacts and 64 target pipelines bound
them, and the error names the counts to reduce. Source and package byte/file limits
also apply. Manifests written by older tools may still carry `budgets.artifacts` and
`budgets.pipelines`; the builder accepts and ignores them, and the editor removes them
when it next changes the budgets, so a stale value can no longer fail a build after
programs are added. The configuration bound counts authored techniques and the root graph's own
configurations. Imported configurations that Subgraph nodes reach do not spend
it: they expand into the root plans, whose techniques, programs, ray variants,
expanded nodes, passes, files and depth keep their own bounds. The package
reports the reachable count as `graph_configurations`. Reports distinguish declared programs,
unique stage identities, target artifacts and unique recipe keys. Deduplication
never permits the authored count to exceed its bound or silently drops a target.

Shader sources and literal quoted includes must remain inside the package root.
Includes are relative to their shader file; graph imports are relative to the
package root. Module imports, dynamic/continued includes and source remapping
reject. An include cycle is captured when an unconditional leading `#pragma once`
in the cycle proves traversal can terminate; Slang still validates declarations
and rejects recursive shader calls or duplicate callbacks. Unguarded include cycles
report the complete cycle, separately from the include-depth limit. Conditional
includes are conservatively tracked; a conditional pragma is not treated as a guard.
The compiler reads staged captured sources only, and its dependency file is
checked against that closure. The combined build snapshot is bounded to 512
files/4 MiB, including graph metadata, authored shaders and SDK helpers; each
authored file is at most 128 KiB and each SDK helper at most 256 KiB, with include
depth 16. Slang modules lowered from LUSL sources are derived data and do not count
toward the 4 MiB; their total is bounded to 8 MiB. The native shader worker retains
its separate 64-file request limit, including the generated wrapper. Each stage
receives only its captured closure from the larger package snapshot. Source or
compiler limit failures preserve the prior package. Generated artifacts are at most 2 MiB each
and a generation is at most 64 MiB/8192 files, with a separately bounded 2 MiB integrity
index. These package-wide ceilings accommodate the shipped template catalog, which
currently declares 144 programs and 235 files (about 1.2 MB before SDK helpers),
without requiring deletion of built-in libraries. A catalog regression counts every
template plus SDK helpers against the source bounds, and all four profiles against
the artifact ceiling. This capacity check does not promise that every template can
execute on every profile or that every library combination shares a compatible ABI.
Authored files and SDK helpers use the same admission check before capture, so a helper
cannot silently overfill the snapshot. Use `--root` for a containing
package when the sibling root/manifest lives in a subdirectory; program source
paths are relative to that package root, not the manifest directory.

### Generated layouts and publication

`current.json` names a content-addressed directory under `generations/`.
`build-report.json` contains candidate job timing, cache hit/miss counts and the
[variant cost inventory](#attribute-shader-variant-costs) outside the immutable
generation. Only `current.json` determines activation; a failure
after reporting can leave an unactivated candidate report. Inspect the report's package path:

```bash
ludus --json render-graph verify-package /path/to/raster-build/generations/GENERATION_DIGEST
```

| File/directory | Purpose |
| --- | --- |
| `package.json` | Plans, explicit selections, counts/bounds, program descriptors, complete recipe keys, routes, pending runtime checks and provenance |
| `schemas.json`, `schemas.h` | Logical schema source and generated C++ values/per-program/target uniform packers |
| `programs/KEY/` | Target artifact, raw reflection, verified stage descriptor and generated wrapper |
| `sources/` | Captured graph/build/function/include sources for source-directed diagnostics |
| `integrity.json` | Complete bounded file inventory and SHA-256 identities |

Generated C++ uses Ludus primitive aliases and has no owning runtime containers,
allocation or exceptions. Include `schemas.h`, fill logical values, and call the
appropriate `ludus::render_graph_generated::Pack_PROGRAM_TARGET_BINDING` with
caller-owned native-endian upload bytes. Null/short output returns false and
preserves output; input/output must not overlap. Padding is zeroed, and bytes
beyond the target's occupied size remain untouched. The packer is usable on any
thread when callers provide independent storage; device uploads retain their
own RHI ownership/thread rules. A native C++ struct is never reinterpreted as the
shader buffer: `Float3` followed by `Float32` places the scalar at 16 in Metal
and at 12 in the qualified SPIR-V/WGSL/GLSL profile. Target reflection and emitted
Metal/WGSL/GLSL declarations are checked independently, including field identities
and offsets; inter-stage consumers must match a typed subset of vertex outputs.

Stage cache identities include captured transitive sources, generated wrappers,
used schemas, target/profile and the actual helper/generator/tool/library/lock
identities. Graph layout, camera count, extent and recipe state do not enter stage
identity. Pipeline state changes rebuild packages/recipes and reuse stages;
a changed included function rebuilds only its affected stage/targets. Cached
entries compare full identity and every artifact digest. Corrupt/missing entries
rebuild; a corrupt cooked generation is rejected, never reported ready. Metal
source debug paths are remapped to package-relative owners for clean-build
reproducibility, and saved wrappers/source snapshots retain provenance.

One nonblocking cooperative writer owns a build tree; a second CLI/editor job
reports Busy. Different trees do not share writable compiler state. Cancellation
is supported through the shared API callback and CLI interruption; compiler
process groups are terminated/reaped and private staging is removed. Source/tool
snapshots are rechecked before publication. Compiler/reflection/budget failures,
cancellation, stale sources and failed publication preserve the previous
`current.json`. Cache entries completed by a failed job may be reused later;
they cannot activate a partial package. A completed generation is published
before the pointer is atomically replaced, and old generations remain available.
This guarantees process-level publication, not power-loss durability across all
filesystems; raw edits to cache/generation/build trees are unsupported.

### Attribute shader variant costs

The `inventory` object in `build-report.json` shows which authored choice
produced each stage artifact and pipeline recipe. The JSON CLI prints the same
report under `build`:

```bash
ludus --json render-graph build graph.lushader.json /path/to/raster-build \
    --helper "$LUDUS_SDK/lib/cmake/Ludus/shaders" --compiler "$SLANGC"
```

| Field | Contents |
| --- | --- |
| `choices` | One entry per root configuration and qualified graph node that selects a technique, with its pass kind, admitted recipe IDs and, per profile, the stage artifact keys and recipe keys it uses |
| `techniques` | Every cooked technique, including manifest techniques with no root route (`routed: false`), with the routes that select it |
| `artifacts` | One entry per unique stage key: profile, stage, programs, bytes, the techniques and choices that share it, its number of requests, `cache` (`miss`, `hit` or `reuse`) and `compile_seconds` when this build compiled it |
| `recipes` | One entry per unique recipe key, with its technique, profile, recipe ID, stage keys and the choices that use it |
| `programs_without_artifacts` | Registered programs that emitted no stage, such as unfinished callbacks |
| `counts` | Distinct authored choices, techniques, unrouted techniques, stage requests, unique artifacts, compiled stages, local cache hits, reuses within the build, recipe keys and total artifact bytes |

A `hit` comes from the local artifact cache. A `reuse` is a stage key that an
earlier request in the same build already resolved, such as two programs with
identical definitions. Artifact bytes are charged once per key, however many
techniques or choices share it. `compile_seconds` measures one compiler request
after it acquires a worker lane; concurrent stages overlap, so their sum is not
the build's elapsed time. Timing, cache outcomes and host paths never enter
stage, recipe or generation identity. The inventory adds no budget: the authored
limits above still decide admission.

The report covers portable shader work only. Recipe keys describe the pipelines
a Renderer may request; they do not measure device pipeline creation, first-use
misses or driver memory, and artifact bytes are not a proxy for device residency.
[Device pipeline preparation](#device-pipeline-preparation) reports those on
the device, keyed by the same recipe keys.

To reduce a cost, find the choice that owns the expensive keys and check which
keys it shares. Reuse a compatible program, move a value into an existing
parameter, or split an explicitly chosen technique. Dropping a profile or
silently selecting another technique is not a repair.

#### Inspect and limit sampled shader bindings

Set `budgets.sampled_textures_per_stage` in the shader build manifest to enforce
a sampled-descriptor budget for one or more entries in `profiles`. For example,
`"sampled_textures_per_stage": {"spirv": 2}` admits up to two sampled
descriptors in each reflected SPIR-V stage. An omitted target has no authored
budget. The build counts live sampled views in compiler reflection, including
fixed descriptor-array elements. Samplers, storage textures and additional
reads from the same descriptor leave the total unchanged.

Inspect `sampled_resources` in the build report to join a stage's actual and
allowed counts to its artifact and recipe keys in `inventory`. Each entry lists
its reflected slot, name, kind and count. For merged scene-compute layouts, a
slot can read an authored input in one pass and use the renderer's black fallback
in a pass that leaves the same slot unwired. The report lists each route and its
graph location. Other reflected bindings can have unavailable provenance.

When a stage exceeds its budget, select the limit or binding row in the native
Editor diagnostic navigator or Error List to inspect the stage or authored
input. Remove an active sampled read and its unused input, or split the reads
across stages that use separate layouts. The same report is in the installed
CLI's JSON error. The budget check runs after target compilation and before
package publication. It preserves the current package and drawable preview.
The renderer separately admits the compiled layout against the enabled device
profile. A compiler that rejects a stage before reflection supplies its own
diagnostic.

The Vulkan `NamedColorInputs` qualification uses the existing scene-compute
graph. The enabled Vulkan RHI profile on Intel UHD Graphics 620 with Mesa
26.0.8 reported 256 sampled descriptors per stage, and Slang 2026.1.2 compiled
both counts. The at-limit stage reflects bindings 12 (`weights`) and 16 (`mask`).
The writer samples the renderer's black fallback at binding 16 and writes the
blue mask. Adding `diffraction` makes binding 17 live, so the authored cook
budget rejects three descriptors against two. Removing that input and read
restores the accepted package and preserves fallback attribution. A second load
from the weights binding leaves the reflected count at two. The accepted
variants produce cyan inside the writer's 8×8 dispatch footprint and black
outside. The installed CLI fixture compares both admitted and rejected entries
with Slang reflection and verifies that the prior package survives rejection.

The fixture follows Seidel and Heidrich's discussion of abrupt shader resource
exhaustion and Flanagan et al.'s approach of showing the evidence behind a
derived result. [Hardware Shading: State-of-the-Art and Future Challenges, GH '00](https://www.graphicshardware.org/previous/www_2000/presentations/invited.pdf#page=39) ·
[Static Debugging: Browsing the Web of Program Invariants, PLDI '96, §§2–3](https://doi.org/10.1145/231379.231387)

#### Diagnose a reflected texture conflict

In the Vulkan scene-compute build, a handwritten shader declaration can overlap
a graph-owned sampled color binding. When both declarations are live, the
target reflection check rejects the duplicate slot before descriptor budgets,
runtime cooking, or pipeline creation. The diagnostic identifies the selected
configuration, qualified pass, input and slot. It shows the expected graph
binding and the conflicting shader kind and access together at the input
on the canvas. The diagnostic's source links lead to declarations verified
against the build's source snapshot. Follow the repair for the identified
consumer when the graph's producer and input are intentional.

Direct pass-through subgraphs can name their selected instance and ports. The
diagnostic verifies the producer against the exact lowered resource version
before displaying that path. Unsupported paths are marked unavailable.
Stock Slang emits an overlap warning with a source caret. Reflection alone
supplies the declaration and slot, so a compiler response without a caret
can leave the location unavailable. The RHI still owns device-specific
capability, synchronization and resource-state checks.

The Editor reports the rejected draft and the generation that produced the
retained preview. Open the binding diagnostic from the canvas with Properties
hidden to compare the graph input and reflected declaration, then use the
source links to reach the conflicting shader. On the SDK route, read the
first `error.diagnostics` record with code
`RenderGraphBuildResourceContract`. Its `resource_contract` object reports
the same binding and declarations. The failed candidate leaves the prior
build pointer and runtime package readable.

The two-pass Vulkan fixture uses binding 12 for `weights` and keeps the
adjacent mask at binding 16. `NamedColorInputs` reads a forwarded
`Texture2D<float4>`. The fixture replaces that read with a live
`Texture2D<float>` or `RWTexture2D<float4>` declaration at binding 12. Both
drawables initially render cyan at (0, 0) and black at (95, 63). Once the
consumer reads the graph-owned texture again, changing the producer's weights
color changes the selected consumer's first pixel to blue. The package
qualification checks the kind and access variants, including the kind
declaration in both source orders.

From a clean installed SDK and installed `ludus` CLI, run the fixture with
a new output directory.

```sh
python3 tests/sdk_consumer/verify_resource_contract.py \
  --cli "$LUDUS_CLI" --sdk "$LUDUS_SDK" --compiler "$SLANGC" \
  --validator "$SPIRV_VAL" --output out/resource-contract
```

The fixture writes the exact one-shot invocation, SDK source revision,
per-variant exit statuses and the diagnostic excerpt to `acceptance.json`.
The invocation has this form.

```sh
"$LUDUS_CLI" --json render-graph build \
  out/resource-contract/source/main.lushader.json out/resource-contract/build \
  --runtime-package out/resource-contract/published.lurgrt --configuration NamedColorInputs \
  --helper "$LUDUS_SDK/lib/cmake/Ludus/shaders" --compiler "$SLANGC" --validator "$SPIRV_VAL"
```

In a Linux Editor build, `ctest --test-dir out/build/linux-clang-development
-R ludus_editor_resource_contract --output-on-failure` exercises the same
sources through Build & Preview with Properties hidden. Set
`LUDUS_RESOURCE_CONTRACT_EVIDENCE` to an output directory to capture the
accepted, rejected and repaired views, with grayscale and compact views of
the binding comparison. For the formative walkthrough, give a reviewer the
rejected canvas and visible preview, then
give them the SDK excerpt in a separate pass. Ask them to point to the evidence
for the failing pass, declaration to change, failed draft and displayed
generation. Compare the canvas at normal and smallest readable scales with
color removed, and score confusion about the displayed generation separately
from binding, field and repair accuracy. Record the time for each repair
choice in the canvas and text presentations. Keep the kind-only and
access-only variants separate. Record the reviewer observations
alongside the fixture's generation and pixel evidence.

#### Masked color and depth fixture record

Measured on 14 November 2026 on an Apple M5 (10 CPUs) under a load average of
about 37, with pinned Slang 2026.1.2, Metal and WGSL profiles, an empty local
artifact cache for cold builds and concurrent stage compilation. Timings are
noisy under that load; the counts and bytes are deterministic. Each fixture
routes one technique from its root and cooks the other manifest technique
unrouted.

| | `masked_color` | `masked_depth` |
| --- | --- | --- |
| Routed choice | `Default` / `Main/raster/draw` → `DefaultStaticMasked.ColorAndDepth` | `Default` / `Main/raster/draw` → `DefaultStaticMasked.DepthOnly` |
| Unrouted technique | `DefaultStaticMasked.DepthOnly` | `DefaultStaticMasked.ColorAndDepth` |
| Stage requests / unique artifacts / recipe keys | 6 / 6 / 4 | 6 / 6 / 4 |
| Artifact bytes (all profiles) | 48,708 | 48,708 |
| Cold build elapsed, 3 runs | 2.2–3.9 s | 3.3–4.6 s |
| Warm build: compiled / hits / elapsed | 0 / 6 / 0.7 s | 0 / 6 / 1.4 s |
| Shared coverage edit: compiled / hits | 4 / 2 | 4 / 2 |

| Stage | Bytes, Metal / WGSL | Cold compile seconds, Metal / WGSL (range of the two fixtures' 3-run medians) | Shared by |
| --- | --- | --- | --- |
| `Geometry` vertex | 10,748 / 10,134 | 1.8–2.1 / 1.6–1.7 | both techniques |
| `MaskedColor` fragment | 7,527 / 6,988 | 1.8–1.9 / 1.7–1.9 | ColorAndDepth |
| `MaskedDepth` fragment | 6,946 / 6,365 | 1.6–1.8 / 0.7–1.4 | DepthOnly |

The coverage edit charges compile time only to the two fragment stages in each
profile, and each fragment keeps its reflected uniform layout and stage links.
The unrouted technique accounts for one third of each fixture's artifacts and
half of its recipe keys, and its fragment recompiles on every coverage edit.
Changing the per-draw `Threshold` changes no build input, so it requests no
compile; it is a runtime uniform value (see [Masked coverage](#masked-coverage)).

#### Device pipeline preparation

`RenderGraph::GetPipelineReport` reports what the device did with the recipes
of an initialized graph. It returns one row per used technique, keyed by recipe,
plus the device totals from `rhi::GetPipelinePreparationReport`
(`ludus/graphics/rhi/pipeline_preparation.h`). A generated package header
carries `RECIPE_KEYS`, the bytes of `inventory.recipes[].key` for each routed
technique and target. The row for the device's target therefore uses the same
key as `build-report.json`. Version 35 runtime generations (`.lurgrt`) carry the same keys for the routed
techniques and targets. Older generations, hand-built programs, and techniques
with ambiguous keys report `HasRecipeKey == false`.

| Field | Contents |
| --- | --- |
| `Recipe`, `HasRecipeKey` | Technique, the device's shader target and, when known, the recipe key |
| `NativePipelines` / `ReadyPipelines` | Native pipelines compiled from the technique's stages, and how many completed |
| `DrawnPipelines` | Of those, pipelines that an accepted draw used |
| `PrewarmSeconds` / `QueueSeconds` | Native creation time, and time spent queued in `RequestPipeline` before creation started |
| `FirstUseMisses` | Draw requests that found the recipe still preparing: rejected `Render`/`Encode` calls plus RHI draw-time uses of a preparing pipeline |
| `Device` | Session totals: resident and preparing pipelines, native creations, shared requests, first-use misses, failures, preparation seconds, driver memory |

Times are wall-clock time on the owner thread. A synchronous backend measures
the creation call. Asynchronous preparation also includes worker queueing and
the delay until the owner thread polls for completion. Timing never enters
recipe, pipeline or package identity. The RHI never creates a pipeline inside a
frame, so a first-use miss is a rejected or skipped draw, not a hidden stall.
No backend reports driver memory for a pipeline: `HasDriverMemory` is false on
Metal, Vulkan, Direct3D 12, WebGPU and WebGL 2. Artifact bytes are not used in
its place.

One recipe becomes several native pipelines. A technique's Renderer context
prepares surface and offscreen variants, conventional and reverse depth, and an
overlay. Rows do not include pipelines the Renderer owns, such as composite,
lighting, deferred resolve and compute pipelines. Those pipelines count only in
`Device`. Stage pipelines are created directly for each graph. A second graph or
activated generation with identical stages therefore prepares its own native
pipelines. Only `rhi::RequestPipeline` callers with identical stage handles and
state share one native pipeline (`SharedRequests`).

The bilinear upscale pass, including the MetalFX surface copy, is the exception.
Its pipelines are reported in `Upscale`, not `Recipes`. Graphs initialized with
the same `RenderGraphProgramCache` share its shaders and layout. They request
the pipeline through `rhi::RequestPipeline`, so equal targets share one native
creation. `RenderGraphActivation` passes one cache to its active and candidate
generations. `GetProgramCacheReport` returns created and shared dependency sets.

| `Upscale` field | Contents |
| --- | --- |
| `Requests` | Pipeline requests the graph owns, one per target it draws (surface, RGBA8) |
| `SharedRequests` | Of those, requests that joined a pipeline another graph or generation had queued or created |
| `ReadyRequests` | Of those, requests whose native pipeline completed |
| `PrewarmSeconds` / `QueueSeconds` | Native creation and queue time of the ready pipelines; a shared pipeline reports its single creation |

See the [managed pipeline pilot](../architecture/renderer-systems.md#first-migration-and-acceptance)
for ownership, cancellation and retirement.

Bilinear pilot, measured on 18 November 2026 on an Apple M5 with Metal under a
load average of about 40–50. The build was `macos-clang-debug`, with three runs
of a 48×32 to 96×64 surface upscale. An unshared graph drew first. Then an
active graph and a candidate graph drew with one shared cache:

| | Active graph | Candidate graph |
| --- | --- | --- |
| Upscale requests / shared | 1 / 0 | 1 / 1 |
| Native upscale creations | 1 | 0 |
| Upscale native preparation | 0.25–0.28 ms | shares the active creation |
| Upscale queue time | 0.04 ms | shares the active creation |
| `Render` CPU time, after preparation | 0.39–0.49 ms | 0.39–0.49 ms |

The shared graphs' pixels equal the unshared graph's pixels. Each graph still
creates its own scene-stage pipelines, as described above.

The installed-SDK consumer `tests/sdk_consumer/render_graph_bilinear.cpp` runs
the same three graphs through the public API. It runs natively in the macOS
and Linux SDK jobs, under the Vulkan validation layer on Linux. In the browser
it runs in Chromium on the SwiftShader WebGPU adapter, through
`render-graph-bilinear-browser-test.mjs` in the "Renderer browser tests
(baseline)" job. It fails unless the candidate joins the active graph's
pipeline and both shared exports equal the unshared export byte for byte. One
`bilinear graph=` log line per graph reports requests, shared requests and
upscale prewarm and queue microseconds. The same line gives the wall time until
the graph was drawable and the `Render` CPU time. Browser builds need the
Linux-pinned SPIR-V validator, so the browser case has no local run.

Masked color and depth fixtures, measured on 14 November 2026 on an Apple M5
with Metal under a load average of about 17–26. The build was `macos-clang-debug`,
with three fresh processes per fixture. The Metal driver's own shader cache was
not cleared or controlled:

| | `masked_color` | `masked_depth` |
| --- | --- | --- |
| Device row | `MaskedColorAndDepth`, Metal key `b7286773…` | `MaskedDepthOnly`, Metal key `1a905536…` |
| Build recipe keys / keys prepared on this device | 4 / 1 | 4 / 1 |
| Native pipelines / drawn | 6 / 1 | 6 / 1 |
| Recipe prewarm, 3 runs | 1.9–2.3 ms | 0.46–0.63 ms |
| Device creations after `Initialize`, including the composite | 7 | 7 |
| First-use misses | 0 | 0 |
| Creations added by a `Threshold` edit and a moved item | 0 | 0 |

The device prepares only the routed technique on its own target. The unrouted
technique and the WGSL keys in the build inventory cost the Metal device
nothing. Of the six native pipelines prepared for the routed recipe, one is
drawn by a single-pass offscreen graph. The surface, reverse-depth and overlay
variants are prepared but unused here. Vulkan and WebGPU records come from CI.
The native shader-worker reload fixture exports the recipe digest and preparation
counts for initial and replacement generations. Its owner-thread sample covers
polling and render submission while the driver's replacement work is paused.
First readback is measured separately. The queue and native time fields sum
individual pipelines and can overlap. The installed SDK runtime fixture checks
that the same recipe reported by its compiled header is ready before drawing
either activated generation. Use the [Qt edit trace](editor-workspace.md#trace-a-shader-edit-to-its-first-paint)
to correlate a native editor replacement with the first updated image.

#### Native renderer reload measurement

The shader-worker reload fixture used one 96×64 raster graph on Apple M5 and
the Metal implementation shipped with macOS 26.6 (25G72). Slang 2026.1.2 built
Metal and WGSL. Filling an empty cooked-artifact cache took 5.97 s with six
stage misses. Rebuilding the same graph took 1.41 s with six hits and produced
the same runtime SHA-256 (`351174d7…`). Changing the fragment color from red to
green kept the CPU interface identity (`7c90fffb…`) and compiled two stages.
The active Metal recipe changed from `4e5993a5…` to `2fc3249f…`.

The renderer ran twice in fresh processes with the same cooked files. Driver
caches were left under OS control and host load was high. These are two observed
runs with unknown driver cache state.

| Metal renderer measurement | First process | Fresh process repeat |
| --- | ---: | ---: |
| Startup, staging request to observed readiness | 2478 ms | 63.1 ms |
| Startup, first service to verified readback | 2514 ms | 84.6 ms |
| Startup recipe, summed native creation | 27.6 ms | 26.5 ms |
| Replacement, latest staging request to observed readiness | 924 ms | 19.8 ms |
| Replacement recipe, summed native creation | 71.3 ms | 10.7 ms |
| Owner-thread poll and submission while replacement held, p95 / maximum, 32 frames | 3.46 / 14.6 ms | 1.47 / 5.65 ms |

Each recipe prepared six pipelines, drew one, and reported zero first-use
misses and zero recipe queue seconds. During the injected hold, all sampled
frames matched the original red frame. The superseding generation produced
green. Failed native compilation and a mismatched CPU interface preserved
green. The CPU submission samples exclude readback and do not measure GPU work.
The first-process startup wait exceeds the time attributed to recipe creation.
These results leave the rest of setup and owner-thread scheduling unallocated,
so they do not establish grounds for a hybrid pipeline.

On the same Metal device, the independent installed-SDK fixture rendered
opaque and masked graphs through both compiled headers and cooked runtime
generations. It checked the recipe key and readiness before each dependent
draw and compared every exported pixel across both paths.

Cold startup and transitions in an independently packaged Release app, hosted
Editor Play with identical input, and the admitted browser viewport still
require qualification. Track the remaining measurements in
[#1253](https://github.com/The-Ludus-Project/Ludus/issues/1253).

### Acceptance evidence

The `[pipeline-preparation]` cases cover the device report. In
`ludus_rhi_render_tests` they check direct creation, two compatible requests
sharing one native pipeline and a first-use miss with paused native preparation.
In `ludus_renderer_render_tests` they check that the masked color and depth rows
carry the generated recipe keys and are fully prewarmed. They also check that a
`Threshold` edit or a moved item creates no native pipeline, and that a second
identical graph prepares its own. `test_render_graph_execution` checks that the
generated `RECIPE_KEYS` match `inventory.recipes` for the routed technique only.

`test_render_graph_build` covers deterministic clean/warm builds, transitive
invalidation, the variant cost inventory (cold/warm builds, shared-include and
isolated stage edits, a pass-order change, two configurations sharing a stage
and reuse within one build), independent target packing, budgets, strict source boundaries,
corrupt artifacts/descriptors, cancellation/staleness/compiler failures, Busy,
CLI/backend equivalence and unchanged prior publication. Pinned Slang acceptance
can be enabled with `LUDUS_RG1_SLANG`; optional `LUDUS_RG1_CXX` compiles/runs the
generated header. `tests/sdk_consumer/verify_render_graph_build.py` exercises the
installed wheel/SDK helper outside the checkout, clean/warm builds, real include
invalidation, compiler failure, relocated package verification and generated CPU
packing under ASan/UBSan. `render-graph-browser-test.mjs` validates emitted WGSL
and GLSL stages on pinned Chromium's software adapter; this is shader admission,
not a rendering or physical-GPU performance claim.

Local macOS evidence covers pinned Slang Metal/WGSL, pinned Chromium WGSL
admission and Clang 18 generated packing. On macOS 26.6 the local sanitizer
packing executable and an empty Clang 18 sanitizer control both stall at startup;
local ASan/UBSan acceptance is unavailable. CI runs the packing fixture with
sanitizers on its supported macOS/Linux hosts.
CI includes installed macOS Metal/WGSL and Linux SPIR-V/WGSL/GLSL acceptance.
Linux SPIR-V/GLSL evidence must pass that job; it is not inferred from macOS.
DeviceCapabilities, SceneCoverage, PipelineReadiness and GpuExecution remain
explicitly pending even after successful RG1 publication.

## Execute cooked static graphs (RG2)

Use an explicitly authored Renderer instance interface when creating build sources:

```bash
ludus render-graph new render-graphs --output offscreen
ludus render-graph new-build render-graphs/main.lurender.json --renderer-static --profiles metal wgsl
ludus render-graph build render-graphs/main.lushader.json out/raster-package \
  --helper /path/to/sdk/lib/cmake/Ludus/shaders --compiler /path/to/pinned/slangc
ludus render-graph emit-runtime out/raster-package out/RasterGraph.h --name RasterGraph
```

For a depth export, use `new ... --output depth`: the saved graph selects the
already declared DepthOnly technique. Neither disconnecting color nor
`emit-runtime` invents shader programs. Both declared techniques still enter the
bounded offline build; the generated execution header includes only selected
stages. A nonvoid depth function rejects at shader compilation instead of silently
discarding its return value. Generic `new-build` manifests (clip-space starter
inputs) still reject; executed techniques keep the `RendererStatic` instance
interface and may add the per-draw uniform bindings described below.

The source and installed SDK expose the same build helper:

```cmake
find_package(Ludus REQUIRED COMPONENTS GraphicsRenderer RenderGraphFormat)
add_executable(my_viewer main.cpp)
target_link_libraries(my_viewer PRIVATE Ludus::GraphicsRenderer)
ludus_compile_renderer_shaders(TARGET my_viewer SHADERS renderer_composite)
ludus_compile_render_graph(TARGET my_viewer NAME RasterGraph
    MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/render-graphs/main.lushader.json")
```

`LUDUS_SLANG_COMPILER`, and for declared SPIR-V/GLSL profiles
`LUDUS_SPIRV_VALIDATOR`/`LUDUS_SPIRV_CROSS`, identify prepared pinned host tools.
No configure/build step downloads tools. `ROOT` defaults to the manifest's
directory; use a dedicated source directory outside generated output. Nested
graph/shader paths are package relative; `new-build --root` preserves this owner.
`CONFIGURATION` defaults to Default. Target-local build outputs contain immutable
RG1 generations, a stage cache and the generated `RasterGraph.h`. Source and
installed helpers reuse the exact Python services; the SDK includes their stdlib
modules, so CMake generation requires Python but no installed wheel or checkout.

At setup, include `RasterGraph.h` and `renderer_composite.h`, call
`RasterGraph::MakePlan()` and `RasterGraph::MakePrograms()` in namespace
`ludus::render_graph_packages`. Pass the installed
`ludus::shaders::renderer_composite::Vertex()` and `Fragment()` descriptions to
`MakePrograms`; built-in recipe paths/entry points stay with Renderer. Initialize
`ludus::graphics::renderer::RenderGraph` with those values and the owned RHI
device. Ready permits Update; Pending requires Poll between frames. Generated
shader strings/reflection arrays have static storage. Pipeline/device/capability
failure never becomes a request to compile at draw time.

The World/extraction adapter supplies borrowed tables of `RenderGraphMesh`,
`RenderGraphItem` and generation-local `ViewDescription`, then a nonzero revision
and explicit coverage policy to Update. Emit one item for each intended
submesh/material slot, with a unique stable source identity; do not filter
incompatible items out beforehand. Static geometry and runtime transform/color
values are copied before Update returns. Camera input order and required target
indices are emitted into the plan. Each active camera must reach its designated
surface color or exported image, independently of another camera’s route.
View matrices must use the authored conventional [0,1] depth convention.

#### Change part of a mesh

By default, a raster graph compares every byte of each static mesh with the meshes it
holds and uploads a changed one whole. For a mesh that changes often in small parts, fill
in `RenderGraphMesh::Content`:

1. Take an `Identity` from `MakeRenderGraphMeshIdentity()` once for each mesh.
2. Increase `Revision` with every change of the geometry. Vertices can be added but not
   removed. Leave an unused vertex in place without a triangle.
3. List the changed runs of vertices and indices with the revision that changed them, and
   set `BaseRevision` to the oldest revision that the list leads from. Keep a few
   revisions of history, because a copy that is updated may be several behind. If you do
   not know the changes, set `BaseRevision` to `Revision`; the graph then uploads the
   mesh whole.

The graph compares revisions, keeps the bounds of each 64-vertex block, and writes the
runs into a GPU copy that no frame and no drawable scene uses. The scene with the changed
copy becomes drawable like any other candidate, so frames in flight keep their data and a
failed update leaves the last drawable scene. If no copy is free, or a write fails, the
graph uploads the mesh whole.

This costs memory: an identified mesh has two GPU copies from the start and three when
changes come faster than frames finish. Each has room for an eighth more elements, and at
least 1,536. The graph releases spare copies when the scene would otherwise exceed a
resource limit. `GetReport().Resources` counts reused, updated and created meshes.

The graph trusts the revisions. If the geometry changes under the same revision, or a run
is missing, the picture is wrong. Meshes with `MaterialSlots` or a baked surface chart
are still compared by their bytes. Do not give a height-field terrain an identity,
because an identified mesh gets no terrain levels.

The GPU test `Meshes updated in place draw the same pixels as meshes uploaded whole`
checks both paths pixel by pixel after each of eight edits.

#### What a changed scene keeps

When you pass nonzero `RenderGraphSceneRevisions`, a new scene also keeps parts of the
drawable scene that it replaces:

- **Materials.** A draw keeps its material when all of the material's inputs are equal:
  its values and textures, the lights, the light cluster bounds and the packed shadow
  regions. The graph compares the values, so a new `Materials` revision alone creates
  nothing. In a clustered graph, a geometry change that moves the scene bounds creates
  every material again.
- **The environment map**, while the `Environment` revision stays the same.
- **The deferred G-buffer** and the images allocated with it, while the `Instances` and
  `Materials` revisions and the output stay the same.

A failed update changes none of them for the drawable scene. Without revisions, every
changed scene prepares all of them again. `GetReport().Resources` counts created and reused
materials, and `GetAllocationReport().ReusedDeferredTargets` counts kept G-buffers.

`RejectIncomplete` is the shipping policy. `DiagnosticColor` can admit an editor
marker route for unsupported material/layout inputs. Known static positions use
magenta overlay geometry; an unknown vertex layout requires explicit finite
mesh bounds and uses a bounds proxy without reading unknown vertex data.
Diagnostic overlay draws never write required depth, and the coverage record
stays Unsupported. Missing transparent, masked or deformation routes remain
unsupported even for items outside the view. Explicit exclusions
are reported separately. Duplicate source identities or unapproved repeated
camera/role coverage remain conflicting under either policy.

`GetReport()` describes the latest candidate; `GetDrawableSceneRevision()`
identifies the last Ready extraction. `GetOutputSceneRevision()` identifies a
valid completed producer’s pixels; it returns zero while that producer is pending
or invalid and never relabels old pixels after a new scene becomes Ready. Actual
platform presentation/external consumer completion remain the caller’s ownership.
Pending or failed replacements preserve
that extraction. A rejected newer report remains rejected if an older pending
candidate becomes drawable. Coverage records belong to the graph until the next
Update/Reset. Mesh streaming and camera changes cause a fresh scan/preparation;
there is no coverage cache that can hide changed inputs.

For an export-only graph, prewarm its consumers with GetExportAllocation after
initialization. This borrows the allocation/aspect without claiming valid pixels.
Begin one caller-owned RHI frame, call Encode, then draw the prepared consumer
(e.g. Renderer composition) in that same frame. Encode does not acquire or present
a surface. End that frame with an actual submission token and pass it to
ConfirmSubmission whenever HasUnconfirmedEncoding is true, including after a
partial encoding failure. A missing/failed submission invalidates output; a
foreign token rejects. The actual token must belong to the encoded frame.
Update/Poll/Render cannot replace that unconfirmed encoding. Completion and
GetOutputSceneRevision/GetExport remain separate from submission admission.
This path lets offscreen rendering and presentation share one submission.

Render is a whole-frame convenience that acquires, clears and ends the carrier
surface under existing RHI rules, including for export-only roots; use Encode
when the caller owns frame composition. Call Render between frames with the
surface owner’s current drawable pixel width
and height and an empty completion token. It submits retained Ready views in
authored serial order and creates no shaders or pipelines. Resize preflight,
pending producer or device failure preserves the drawable extraction. The
acquired dimensions are rechecked; if a resize races acquisition, ending that
frame may clear/present the surface. Failed partial encoding returns actual
completion when available and invalidates export correctness; it does not roll
back accepted GPU work or promise unchanged surface pixels.

After producer completion, GetExport returns the graph-owned texture allocation
and Color/Depth aspect. Create the matching sampled RHI view; finish every
consumer before another Render or Reset. Export ownership is borrowed, not
transferred. Reuse is conservatively completion gated. Distinct logical depth images cannot
share one private color/depth allocation, and one plan has at most one acquired
surface owner; such topology is rejected before GPU setup. Depth is the allocation’s
private depth aspect; a depth-only graph currently pays for a compatibility RGBA8
allocation as well. Resize, foreign image import and history need another
qualified profile/generation; they reject here instead of silently changing
allocation identity. Reset before destroying the device.

The profile is bounded to 16 passes, 32 logical resources, 8 cameras, 1024 draw
items and 256 meshes. It qualifies RGBA8/Depth32, single-sample static geometry,
TriangleList, no culling, counter-clockwise front and conventional
Less/depth-write, for the opaque and explicitly authored masked families. A depth
export does not establish pre-Z equivalence for later shading with another
comparison, transparency, custom depth or deformation path. Arbitrary programs
with those semantics require explicit author qualification and parity fixtures.

### Per-draw uniform values

Add RG1 uniform bindings to the techniques' programs in a `--renderer-static`
manifest. Fields are `Float32`–`Float4` in slots 0–7, as in RG1. The emitted
header exports `UNIFORM_VALUE_COUNT` and one `UNIFORM_VALUE_<SCHEMA>_<FIELD>`
offset per schema field, for example:

```cpp
ludus::foundation::StaticArray<ludus::foundation::float32, RasterGraph::UNIFORM_VALUE_COUNT> values{};
values[RasterGraph::UNIFORM_VALUE_MATERIAL_TINT + 0] = 1; // Tint is Float3.
values[RasterGraph::UNIFORM_VALUE_MATERIAL_GAIN] = .5F;
item.Uniforms = {values.GetData(), values.GetSize()};
```

Values are grouped by uniform schema in identifier order; techniques reading one
schema share its values. Every item that is not intentionally excluded must supply
exactly `UNIFORM_VALUE_COUNT` finite values. An unbound plan requires none. Values
are copied before Update returns. Renderer packs them with the selected backend's
reflected layout: Metal, SPIR-V, WGSL or GLSL ES, never by reinterpreting a host
struct. Equal value sets share one immutable uniform buffer and binding snapshot
and stay instanced. Each bound technique admits at most 16 distinct sets per
extraction; more return CapacityExceeded and preserve the drawable scene.
`GetLastRejection` then reports `UniformSets`, and the report's
`UniformSetTechnique`, `UniformSetSourceId` and `UniformSetExcessItems` name the
technique, the first item beyond the limit and how many items match none of the
admitted sets. Each
item carries at most 64 logical values, a plan at most 16 bindings, and each block
at most 1024 bytes. A vertex and fragment stage may share a slot only with an
identical schema and layout. Changing values republishes the extraction and never
creates a shader or pipeline. The diagnostic magenta route is unavailable when the
opaque color technique binds uniforms, because it cannot honor the instance color.
Coverage stays Unsupported. Per-view values, matrices, arrays, textures and storage
bindings remain unqualified.

### Masked coverage

Declare `material: DefaultMasked` on the graph raster and author both
`DefaultStaticMasked` techniques. Share the coverage function between their
fragments through an include, and give the depth-only fragment its own program.
The checked-in [masked fixtures](../../tests/sdk_consumer/rg2/masked_color/main.lushader.json.in)
discard by a per-draw mesh-space threshold:

```slang
void ApplyCoverage(RasterVarying value)
{
    if (value.PositionMesh.x < mask.Threshold)
    {
        discard;
    }
}
```

Masked techniques cover only items declared `RenderGraphMaterial::Masked`.
An ordinary opaque technique covers only `Opaque` items. A flat color pass can
instead select [transparent draws](#select-and-order-draw-items). Deformation
and `Unsupported` items still need a compatible route.
Renderer rejects a masked depth-only fragment identical to the opaque depth
fragment, or a masked geometry stage that differs between the masked techniques. Renderer prewarms additional
finite built-in state combinations; these physical PSOs are separate from RG1’s
authored recipe budget. RG2 makes no scheduling/memory/performance improvement
claim. Interactive editor adoption, graph editing and reload are RG3.

#### Select and order draw items

In **Properties → Invocation** or the canvas node's **Details → Invocation**,
choose **Coverage / Order** on a Graphics Pipeline. This edits the invocation
and associated pipeline state in one undo step. The optional version-2 JSON
fields are `invocation.coverage` (a nonempty array of distinct classes) and
`invocation.order` (a string). The defaults are `["Opaque", "Masked"]` and
`"State"`. The selection narrows the material technique. A single technique
still handles just one compatible class.

| Coverage | Order | Technique and behavior |
| --- | --- | --- |
| Opaque, Masked or both | State | Include Opaque for DefaultOpaque or Masked for DefaultMasked. Keep the existing overlap-aware state sort and depth writes. |
| Transparent alone | BackToFront | Use DefaultOpaque's flat ColorAndDepth vertex and color interface with premultiplied blending and read-only depth testing. |

To add panes, connect the opaque pass's stored color and depth outputs to a
second Graphics Pipeline with the same Scene and View. Choose **Transparent /
Back to front** and export its color. The preset sets both loads to `Load`,
`blend` to `Premultiplied`, `depth_compare` to `Less` and `depth_write` to
`false`. These settings must match the manifest recipe. Use a separate
technique ID for each blend state even if both reuse the same shader programs.
See the [two-pass graph](../../tests/sdk_consumer/rg2/transparent/main.lurender.json)
and its [recipes](../../tests/sdk_consumer/rg2/transparent/main.lushader.json.in).

Pass straight linear RGBA through `RenderGraphItem::Material.Color`. The
renderer multiplies RGB by alpha before the vertex stage. Return premultiplied
RGBA from the fragment shader. Within each view, smaller `SortLayer` values
draw first (default zero), then farther projected world bounds centers, then
ascending source ID for deterministic ties. Changing the camera recomputes
depth. Opaque depth occludes the panes. Transparent draws leave depth intact.
Object sorting cannot resolve intersecting geometry or order triangles within
one mesh. This pass supports flat RendererStatic raster graphs only. It
provides no refraction, lighting, visibility IDs or authored layer masks.

Selection never removes an intended item from coverage reporting. An unmatched
pane reports Unsupported with its camera and source. Restore the blended pass
or explicitly exclude the item. Existing Raster nodes, migrated nodes and
older packages retain state order. Rebuild with the updated SDK to use the
new selection. Runtime package 53 appends one selection word per pass after
the color encodings. The selection determines the only legal order. Older
readers require an SDK update to load version 53.

At `f8e8b8a17` on an Apple M5 using Metal, the editor's `[draw-selection]`
test rendered this graph from the World extraction. Removing the blended
pass reported both panes and retained the displayed frame until repair.
The relocated SDK's `ludus_sdk_render_graph_runtime_consumer` compared all
768 covered pixels against a CPU source-over composite within two linear
RGBA8 codes per channel. Reversing submission between the compiled plan
and each of two runtime activations preserved every exported byte. The
checks also covered an opaque blocker, equal depths and a layer override.

#### Masked visibility producers

A visibility consumer reads the identity/depth pair that the raster immediately
before it writes. That producer clears and stores both aspects from the
consumer's view and may be `DefaultOpaque` or `DefaultMasked`. Masked
techniques draw only masked items, so a scene with opaque and masked items
uses two producers: a raster of one family clears and stores the pair, then a
raster of the other family loads and stores it, immediately before the consumer.
Each pixel then keeps the nearest fragment that either family's coverage keeps,
and the consumer reconstructs that surface. Both producers use the visibility
vertex layout and fragments that call `EncodeVisibility`. The masked producer's
fragment applies the same coverage function as its depth-only technique and
reads each item's per-draw uniform values. The
[masked visibility fixture](../../tests/sdk_consumer/rg2/masked_visibility/main.lurender.json)
wires an opaque producer, a masked producer that discards by a mesh-space
threshold, and a software-traversal resolve.

The cooker rejects a Load producer without an immediately preceding Clear
producer of the pair, and two producers of the same family, which would draw
each of their items twice; its message names both passes. The renderer applies
the same rule when it initializes a plan, and records both producers in the
consumer's ordered graph. The `[visibility][masked]` GPU test renders the
fixture's two quads and changes one item's threshold through its uniform values.

`test_render_graph_execution` checks lowering, rejection, deterministic header
publication, profile bounds and the RG1 nested-root/packer-name regressions. It
also checks uniform table lowering, merged stage slots, the interface identity
changing with uniform schemas and layouts, masked technique lowering, masked
coverage needing its own depth function, and still-rejected transparent
materials, deformation layouts and masked plans without masked techniques.
Renderer `[render-graph]` unit tests cover per-draw packing for the selected
target, set deduplication and its bound, incomplete or nonfinite values,
mismatched stage interfaces, malformed and missing target layouts, masked family
coverage, mixed opaque/masked views, and masked depth/geometry admission. Native
GPU tests render the `bound` fixture's per-draw values, compare its cooked
`.lurgrt` uniform tables and pixels with the compiled header, and require the
`masked_color` and `masked_depth` exports to agree byte for byte in depth and
pixel for pixel in coverage.
Renderer’s deterministic tests cover mixed material slots, visibility-independent
coverage, missing/conflicting routes, streaming readiness/failure and preserved
revisions, resize preflight and export initialization/completion. Native GPU tests
compile the actual graph package via the shared CMake helper, render changing
camera/instance inputs, compare direct/offscreen color byte for byte within one caller-owned frame and sample
DepthOnly output at independently expected geometry/background depths. The
installed `verify_render_graph_execution.py` fixture checks relocated CLI/CMake
header equivalence and rejects a nonvoid depth function with real Slang.

Local qualification uses warning-clean Clang 18 production code, pinned Slang
Metal/WGSL and Metal pixel regressions. CI additionally compiles/renders the
SPIR-V/Vulkan profile and qualifies installed SPIR-V/WGSL/GLSL headers. WGSL
stage admission alone does not establish browser runtime graph execution. The
installed RG3 runtime fixture (see [RG3 acceptance evidence](render-graph-shader-editing.md#rg3-acceptance-evidence))
also executes a compiled-header graph on WebGPU in the browser CI job. The RG2
Renderer unit suite also passes UBSan locally; ASan still stalls before
main in an empty control executable on this host. RG2 WGSL stages pass pinned
Chromium software-adapter admission.

## Programs written in LUSL

A program's `source` may name a `.lusl` file instead of a `.slang` one. The build
lowers it with `luslc` and compiles the generated Slang module in its place; see
[Render-graph programs](../modules/tooling/shader-language.md#render-graph-programs)
for the SDK headers, the `LUDUS_LUSL_STYLE` style setting, the optional
`budgets.specializations` budget, the LUSL section of `build-report.json` and
the current limits.

## Native shader worker and live development builds

Shader iteration is a development capability shared by the editor, standalone
applications and headless tooling. Slang runs in a persistent native worker;
Python retains graph/schema generation, independent layout validation and package
cooking. Compilation never requires starting the editor, GameHost or an RHI device.
The portable artifact and runtime-generation formats remain the shared boundary.

### Build and run the headless compiler

After preparing the pinned tools, select the host's native preset. For example:

```bash
cmake --preset macos-clang-development -B out/build/shader-worker \
  -DLUDUS_SHADER_WORKER_ONLY=ON -DLUDUS_BUILD_TESTS=OFF
cmake --build out/build/shader-worker
cmake --install out/build/shader-worker --prefix "$PWD/out/shader-sdk"
python3 tools/shader-worker/verify_install.py out/shader-sdk
```

Use `linux-clang-development` on Linux and `windows-msvc-development` on Windows.
Build the whole tools-only tree before installing; it also installs `luslc`. Install
into a new, empty prefix. `verify_install.py` checks the installed worker's version,
runtime libraries and licenses, and compiles one request through its endpoint. `LUDUS_SLANG_ROOT` selects an already
verified Slang distribution; default is `out/shader-tools/slang`. Configuration
and compilation perform no tool downloads. The tools-only closure contains Base,
Memory, Hash, Strings, Containers, Filesystem and Parsing, plus the compiler and
client, and the LUSL front end with `luslc`, which the worker uses for `.lusl`
sources ([LUSL in compiler requests](../modules/tooling/shader-language.md#lusl-in-compiler-requests));
it does not configure Qt, Platform, RHI, audio or game modules. A full SDK
can instead enable `LUDUS_BUILD_SHADER_WORKER=ON`. Native editor builds with 3D
preview enable the worker automatically.

The worker/API library supports native Linux, macOS and Windows. The pinned upstream
macOS Slang API library requires macOS 15; the compiler target advertises that
deployment minimum. Windows uses a named pipe instead of a Unix socket; see
[Windows worker](#windows-worker). Browser builds can consume cooked generations, but
cannot run this native worker or its client. Existing offline helpers remain
available, including the older multi-entry fullscreen compatibility path.

Create a private directory for the socket, then keep the worker running:

```bash
worker_directory=$(mktemp -d)
out/shader-sdk/bin/ludus-shader-worker --serve "$worker_directory/compiler.sock"
```

The standalone prefix contains the worker and native libraries. Install the
`ludus-tools` Python CLI separately; `$SDK` below names an existing full SDK
containing the graph/schema validation helpers, and `$SLANG` its verified compiler
distribution. These are build inputs and do not initialize the engine.

In another terminal, use that endpoint explicitly (or set
`LUDUS_SHADER_WORKER_SOCKET` for the graph CLI):

```bash
ludus --json render-graph build graphs/main.lushader.json out/graph-build \
  --helper "$SDK/lib/cmake/Ludus/shaders" --compiler "$SLANG/bin/slangc" \
  --worker-socket "$worker_directory/compiler.sock" \
  --runtime-package out/render-graph/main.lurgrt --configuration Default
```

`worker_directory` must name the same directory in both terminals. CI and
packaging use the same one-shot `build` command and its exit status. Add the
pinned validator/translator arguments when the manifest declares SPIR-V or GLSL.
CMake's graph and renderer raster/compute helpers accept
`LUDUS_SHADER_WORKER_SOCKET`; for an external installed worker, also set
`LUDUS_SHADER_WORKER_EXECUTABLE` to make its binary an explicit build dependency.
When the worker target is part of the build, that dependency is automatic.
Built-in recipe selection continues to belong to
`ludus_compile_renderer_shaders` and its manifest.

For continuous source iteration, replace `build` with `watch`. It observes the
explicit source root, debounces changes, and emits JSON only for completed builds
or errors. It requires a native worker and `--runtime-package`. Stop with Ctrl-C.
The watcher preserves the last runtime file on source, compile, validation or cook
failure, and rejects source changes detected before publication. The source tree
must be separate from generated output; `out/` and hidden directories are ignored.
An unchanged failure is retried after the next source edit or a restarted command.

A socket endpoint compiles several connections at once: half the online CPUs, at
most four, each on its own thread with its own Slang session (Slang compiles
concurrently only through separate global sessions). The first session starts with
the worker; the others start on first use. Every reply reports the endpoint's
`concurrency`: the sessions it can run, which drops to the running ones if a further
session cannot start. Graph builds keep no more requests outstanding than that, so a
queued request never waits behind more compiles than the worker runs. `--stdio`
serves one request at a time and reports a concurrency of one.

The native executable also accepts `--stdio`: each request/reply has a four-byte
little-endian byte length followed by versioned UTF-8 JSON, bounded to 16 MiB.
It supports multiple requests until EOF and needs no Unix socket in this mode.
One request carries a stage's whole source snapshot: at most
`shader_compiler::MAX_SOURCE_FILES` (256) files and `MAX_SOURCE_BYTES` (4 MiB)
combined. A ray kernel's snapshot holds the engine ray helpers (about 60 files)
plus the authored include closure. The graph build checks both limits before
sending and names the counts. A worker that cannot read a request replies with
status `InvalidRequest`, identity 0 and diagnostics naming these limits. The
client reports those diagnostics, not a protocol mismatch.
`--version` reports the pinned Slang version. An occupied socket is refused;
normal termination removes the worker's socket. SIGTERM or SIGINT stops the
worker at once, even during a compile, and the client sees a failed request.
Add `--stop-with-parent` as the last argument (after `--stdio` or the socket path)
to also stop the worker when the process that launched it exits, including a
crash or SIGKILL. The editor launches its workers this way. On Linux the kernel
tracks the launching thread, so start such a worker from a thread that lives as
long as its owner. After a crash, use a new private
endpoint or explicitly remove the abandoned socket after confirming no worker
owns it. Clients never silently switch to an offline compiler after worker failure.

### Windows worker

Windows file APIs accept paths of fewer than 260 characters unless a program
opts in to long paths, which the pinned Slang and DXC do not. A graph build
stages each program's sources under
`<output>/.rg1-<random>/<index>-<target>/source/`, where `<index>` is the stage's
position in build order, so program IDs do not lengthen staged paths. A deep
build tree with a long target or graph name can still push a staged include past
that limit; the build
then stops with `RenderGraphBuildSource`, naming the longest staged path and
asking for a shorter build directory or graph target/NAME, rather than letting
`slangc` report the include as missing. The Windows lane's
`ludus_render_graph_dxil_tests` fixtures' longest staged path, the clustered
`ZPrepass` cook's `_ludus_forward/renderer_atmosphere_transport.slang`, sits
about 30 characters below the limit.

On a Windows host, bootstrap the pinned tools with `python scripts/shader-probe
bootstrap`, then add the worker to the MSVC runtime preset. The worker builds only
on a Windows host because it loads the pinned DXC:

```powershell
cmake --preset windows-msvc-runtime -DLUDUS_BUILD_SHADER_WORKER=ON
cmake --build --preset windows-msvc-runtime --target ludus-shader-worker
.\out\build\windows-msvc-runtime\modules\tooling\shader_compiler\ludus-shader-worker.exe --serve \\.\pipe\ludus-shader-$PID
```

The endpoint is a local pipe name, `\\.\pipe\<name>`; remote and file-system
names are rejected. The pipe grants access only to the user who started the worker
and refuses remote clients. A name another process already owns is refused, as an
occupied socket is elsewhere. Sixteen listening instances act as the connection
backlog. Requests are still compiled one at a time (replies report a concurrency
of one), and a connection that makes no
progress for 30 seconds is dropped. A client finding every instance busy gets
`Unavailable` from `ludus::tooling::shader_compiler::Client` at once. The Python
helpers retry until a free instance appears. Pass the same pipe name wherever a
socket path is accepted on other hosts: `--worker-socket` and
`LUDUS_SHADER_WORKER_SOCKET`.

Requests may select `Target::Dxil` (wire value 4). The worker compiles it as the
offline Windows build does: shader model 6.0, with `LUDUS_DXIL` defined to 1. The
pinned `dxil.dll` signs every container; an unsigned container is reported as
`Unavailable` and never returned. The build verifies `dxcompiler.dll` and
`dxil.dll` against `config/shader_toolchain.json` and copies them beside the
worker with the Slang runtime libraries. Their hashes join the worker identity.
`cmake --install` puts the worker and these libraries in `bin`. The DXC license
texts go in `share/ludus-shader-tools/licenses/dxc`. The worker refuses to start
when DXC cannot be loaded from its own directory. Other hosts report DXIL
requests as `Unavailable`.

Ctrl-C, Ctrl-Break and closing the console stop the worker at once, even during a
compile. `--stop-with-parent` registers a wait on the launching process and stops
the worker when that process exits, including `TerminateProcess`. The process
creation times guard against a reused parent process identifier. In `--stdio`
mode the standard handles are often anonymous pipes, which cannot time out; the
worker serves them until the owner closes its input.

The tools-only install works on Windows too. `windows-msvc-development` with
`LUDUS_SHADER_WORKER_ONLY=ON` installs the worker, `luslc`, Slang, DXC and their
licenses, as described in [Build and run the headless compiler](#build-and-run-the-headless-compiler).

To rebuild a runtime graph through this worker, list `dxil` in the manifest's
profiles and pass the named pipe and pinned DXC directory to `render-graph build`
or `render-graph watch`. For example, after starting the worker on
`\\.\pipe\ludus-shader-dev`, run this from your project with `$SDK` and `$tools`
set to the runtime SDK prefix and the pinned `out/shader-tools` directory:

```powershell
ludus --json render-graph watch graphs/main.lushader.json out/graph-build `
  --helper "$SDK/lib/cmake/Ludus/shaders" --compiler "$tools/slang/bin/slangc.exe" `
  --dxc-path "$tools/dxc" --worker-socket '\\.\pipe\ludus-shader-dev' `
  --runtime-package out/render-graph/main.lurgrt
```

The producer checks the worker's Slang and DXC library hashes before it reuses
cached stages or compiles new ones. The editor's embedded editors and live
viewport arrive with the Windows editor port. The Windows lane runs
`ludus_shader_compiler_tests` and
`ludus_shader_worker_protocol` for compilation and protocol failures, and
`ludus_shader_reload_gpu` for producer-to-renderer reload. See the
[Windows D6c milestone](../architecture/windows-direct3d12.md#d6-deliver-runtime-and-developer-workflows).

### Editor and game clients

The editor starts and connects its bundled native shader worker automatically.
For an advanced shared-worker setup, optionally set **Native shader worker** in
**Tools → Options... → Render Graph** to its endpoint. **Build & Preview**
builds/cooks an immutable draft and previews a
successful result only if its project/request and semantic source/configuration
identity still match. Native World rendering enables **Live Preview** automatically for
background builds after graph/shader saves and paused shader typing;
layout-only moves do not schedule a build. When the unedited engine default is already
loading or drawing, Live Preview keeps it; **Preview** and **Build & Preview** load it
again. Saving is independent. **Cancel Render
Graph Job** disables live building; failures retain the last drawable preview. The existing preview's
static-material/profile restrictions still apply.

The World viewport follows project graph sources through **Live Preview**. It does
not require users to distinguish engine recipe reload from project shader reload.
The engine's rendered editor setup includes its worker automatically; endpoint
preferences remain available for advanced shared-worker setups. See
[Start customizing the renderer](render-graph-authoring.md#start-customizing-the-renderer).

Standalone native games can link `Ludus::ShaderDevelopment` and create a
`ludus::runtime::shader_development::ReloadSession` over their producer's final
`.lurgrt` path and existing `RenderGraphActivation`. `Initialize` pins the output
directory and starts one dedicated file-read worker. Call `Service` between frames
with a monotonic timestamp, then drive the activation's existing `Poll` and
`Update` protocol. Metadata observation/open can access disk; shader payload reads
are asynchronous. A newer publication cancels/drains the old read before its
buffer is reused. Failed reads/decodes never stage a partial generation. Inspect
`ReloadReport` separately from the activation report and presented image.

`Ludus::ShaderDevelopment` also builds on Windows, where the producer publishes DXIL
generations for Direct3D 12 (WARP in CI). The `ludus_shader_reload_gpu` journey starts the named-pipe
worker and uses the same producer as the build and watch commands. It runs the
renderer with the first DXIL package, rejects an invalid source edit while
preserving the published package, then publishes a compatible edit and checks
that the running renderer changes from red to green. A truncated replacement
then fails delivery while the green frame stays drawable.

Applications needing direct source compilation can link
`Ludus::ShaderCompilerClient`. `Client::Submit` copies an immutable set of relative
source paths/texts plus target/stage/entry and a caller-owned request identity;
`Poll` advances nonblocking IPC. Cancel discards the reply locally. Callers validate
the echoed identity, reflection and their own interface contract before creating
replacement resources. This lower-level API does not bypass graph admission or
pipeline readiness. `Ludus::ShaderCompiler` is the optional in-process API library
for tools or applications that explicitly choose to embed the compiler. Its
synchronous `Compile` belongs on a dedicated worker thread; one compiler instance
is confined to one thread. Neither client library initializes an engine/editor.
The standalone install exposes these components through `LudusShaderTools`:

```cmake
find_package(LudusShaderTools REQUIRED COMPONENTS ShaderCompilerClient)
target_link_libraries(my_development_tool PRIVATE Ludus::ShaderCompilerClient)
```

Request `ShaderCompiler` and link `Ludus::ShaderCompiler` when embedding the API.
Target reflection includes `nativeEntryPointResourceUsage`, a map from global
parameter names to booleans queried from Slang's generated-code metadata. Slang's
API JSON alone omits the CLI's per-entry usage records; consumers must retain this
metadata when deriving live resource bindings. The graph and recipe adapters
validate it before comparing emitted target layouts.

The worker copies at most 64 source files and 4 MiB of source bytes into a closed
in-memory Slang filesystem. It cannot fall back to source files on disk. It retains
one global Slang session and reuses its latest module/session only while the entire
snapshot and root source are identical. Any changed file creates a fresh session;
objects from the old session are released first. Sequential requests avoid sharing
non-reentrant Slang state between threads. Outputs are bounded to 2 MiB each for
artifact/reflection; diagnostics to 64 KiB. The graph cache includes native worker
implementation identity and the actual API-library digest alongside existing
source/schema/tool identities. Native and command-line compiler cache entries are
distinct; a worker replacement during a graph build is rejected.

Graph native ray-query compute stages also use the persistent worker. Their explicit
`Target::SpirvRayQuery` profile emits SPIR-V 1.5 with `spvRayQueryKHR`; the Metal
adapter translates that output with the pinned SPIRV-Cross tool. This profile
accepts compute stages only and uses a separate session from portable raster
targets. An older worker rejects the new target rather than compiling it with
the wrong profile. Rebuild/install the shader tools and restart the editor's
worker when updating this implementation.

Ray callback edits invalidate the linked compute stage. The image vertex and
fragment stages track the renderer helper bundle independently of authored
callbacks. Engine helper dependencies remain conservative; conditional authored
includes still participate in invalidation even when disabled. Macros remain
compile-time definitions. Returning to a previously compiled source variant can
reuse its verified artifact cache entry.

Each build hashes the compiler/helper contents afresh. Repeated tool validation
within that build reuses a hash only when the newly opened file has the same
device, inode, size, nanosecond modification time and change time. These stamps
and hashes never persist between build jobs. Replacements, deleted files,
symlink retargets and edits that restore modification time remain detectable;
stale tools reject publication and discard new cache entries. Debounced file
notifications queue their build without a second editor debounce.

### Portable artifacts and device compilation

SPIR-V and DXIL are intermediate representations themselves. Slang's serialized
modules are an earlier, compiler-specific IR that can preserve frontend work;
they are not device machine code. This worker emits SPIR-V, WGSL or MSL as selected
by the caller. Existing RHI shader/pipeline creation still lets the graphics
implementation compile for the actual adapter and driver before activation.
Measure that device preparation separately from source compilation.

A future server can distribute portable artifacts or compiler modules, and may
also distribute validated device-cache blobs for matching hardware/driver keys.
Vendor name alone is insufficient: Vulkan's pipeline-cache header includes vendor
ID, device ID and a pipeline-cache UUID. Retain portable-artifact fallback when
opaque cache data is rejected. No device-cache server or portable vendor-machine-
code format is introduced here. See the [Vulkan pipeline cache contract](https://docs.vulkan.org/spec/latest/chapters/pipelines.html#pipelines-cache)
and [Slang's compilation API and sessions](https://docs.shader-slang.org/en/latest/compilation-api.html).

### Benchmark and acceptance

`tools/shader-bench/macro_toggle.py` measures macro reloads on a copy of an existing
shader package. Supply `--source` (the package directory), package-relative
`--shader`, `--macro`, a new `--output`, the complete installed shader `--helper`
bundle, `--compiler`, and any required `--spirv-cross`/`--validator`. Use
`--worker-socket` for an already running private worker and `--python-path` to
compare another checkout's tooling. For example:

```sh
python tools/shader-bench/macro_toggle.py \
  --source /path/to/project/graphs/Main \
  --shader main_shaders/closest.slang --macro DEBUG_LIGHT_SOURCES \
  --helper /path/to/sdk/lib/cmake/Ludus/shaders \
  --compiler /path/to/slangc --spirv-cross /path/to/spirv-cross \
  --worker-socket /path/to/compiler.sock --output out/macro-toggle
```

Each sample starts a fresh CLI process and includes validation, shader building,
runtime cooking and atomic runtime publication. Fresh-variant samples alternate
the macro and add a unique harmless source comment to require compilation;
cached-variant samples alternate the exact two previously built sources. Raw
samples and medians are written to `report.json`. Worker startup, editor debounce
and GPU pipeline activation are excluded, so these times alone do not establish
save-to-present latency. The benchmark never edits its input package.

`tools/shader-bench/benchmark.py` measures real CLI builds without a device. Run
it once without `--worker` and once with `--worker /path/to/ludus-shader-worker`,
using different empty `--output` directories and the same pinned `--compiler`.
It writes raw JSON samples under the selected ignored output directory. The
native run starts one worker and retains it for all samples; compiler startup
is outside per-request times. Cold refers to an empty artifact cache, not flushed
OS caches. Both runs use a fresh Python CLI process per sample.

On October 18, 2026, macOS arm64, pinned Slang 2026.1.2, seven samples per case,
three static-profile programs and Metal/WGSL targets, the pre-implementation
baseline measured 1402.90 ms for an empty artifact cache and 735.72 ms for one
shader edit. Repeating both paths after implementation produced:

| Case | Existing CLI median | Persistent native median |
| --- | ---: | ---: |
| Empty artifact cache | 1595.25 ms | 888.27 ms |
| Cached artifacts | 399.29 ms | 390.52 ms |
| Single shader edit | 734.33 ms | 562.72 ms |
| Shared include edit | 741.80 ms | 601.58 ms |
| Invalid shader edit | 389.79 ms | 270.37 ms |

The final native run's one-time worker startup was 522.60 ms, measured
separately. An installed, relocated tools-only consumer also compiled WGSL using
only installed headers/libraries. ASan/UBSan passed the compiler and socket tests.

These small-fixture wall times do not establish large-project throughput or GPU
pipeline latency. Graph preparation still invokes Python validation helpers, and
the first worker has one compilation lane. Cache misses are currently sequential.

The native API tests cover deterministic output, source/include invalidation,
all three targets, closed inputs and diagnostics. The worker integration test
uses the real native client and compiler to cover cancellation, malformed and
abandoned connections, cached graph builds, changed shaders, compile failures,
occupied endpoints and worker exit. The dedicated `ludus_shader_reload_gpu` test
passes worker-produced generations through the native game loader, driver
pipeline preparation and real pixel readback; it checks changed pixels, failed
publication preservation, superseded reads and interface-mismatch preservation.
Before asynchronous driver preparation, the first local Metal run's
changed-generation read/preparation/activation took 65.3 ms, and its largest
delivery-service call, including initial driver preparation, took 251.3 ms.

Activation now explicitly queues native shader compilation, reflection checks and
graphics/compute pipeline creation on a dedicated preparation lane. The owner
thread consumes completions through normal RHI polling; it never waits for a
replacement's driver compilation. The old generation stays active until every
replacement pipeline is Ready and the latest accepted scene extraction is ready.
Superseding a candidate detaches it immediately; its native dependencies remain
retained until late completions can be retired safely. CPU interface mismatch,
queue exhaustion, allocation failure and native compile failure leave the active
view intact. RHI shutdown drains preparation before releasing device resources.
Browser backend policy is preserved; see the
[native RHI preparation contract](fullscreen-rendering.md#portable-raster-r1).

The strengthened Metal regression pauses actual pipeline work on its worker,
draws eight frames from the previous generation, supersedes that blocked
candidate, and then admits the successful replacement. It also corrupts a valid
MSL artifact to trigger a native asynchronous compiler failure and verifies the
active green image survives. In the first local run of that regression, the
largest delivery-service call took 0.371 ms, and replacement processing took
24.67 ms including deliberately paused frames and supersession. These are single
observations with different workloads, not percentile estimates or a comparable
end-to-end speedup against the earlier synchronous run. Owner-side file observation,
validation, allocation, completion collection and scene updates still have costs;
no universal frame-time bound is claimed. The test reports service/pipeline timing
separately from source compilation and refuses a skipped GPU case. Linux, browser
and physical-device qualification remain distinct from any local macOS result.
