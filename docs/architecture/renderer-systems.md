# Low-level renderer systems architecture

Status: L0 scene submission, L1 views/depth, L2 mutable versions/overlays and
L3 material/content versions and L4 lighting baseline implemented, October 11, 2026. L4 starts from merged
L3 at `f9cc7c8`. L5 portable scaling is implemented with workload-specific measurement gates; L6 implements the RT0/RT1 static-query and progressive-reference scope below; other advanced effects remain plans.
Correctness fixtures do not establish a measured speedup.
The initial decisions below were saved before opening the Gems article map.
The [reference review](renderer-systems-gems-review.md) records the subsequent
article readings and the concrete revisions now incorporated below. Its
[conference and journal plan](renderer-systems-gems-review.md#conference-and-journal-research-plan)
maps GPC, REAC and other sources to Ludus's owners, phases and validation gates;
recommended full readings remain distinct from completed source inspection.
Existing RHI, camera, resource and text documents retain their respective detailed
contracts.

Build a small data-oriented `GraphicsRenderer` over the existing
[RHI and GraphicsDevice design](rhi-gdi.md). Use immutable frame snapshots,
explicit output views, versioned mesh/material resources, bounded submissions,
and a fixed readable pass sequence. Start with CPU visibility and conventional
forward shading. Add clustered lighting and GPU visibility as independently
measured capability paths; keep a direct-draw reference path for debugging.

“Best” means predictable correctness and useful performance for a specified
workload. It does not mean that one technique wins on desktop, integrated GPUs,
tile GPUs and browsers. An AAA architecture needs scalable contracts and strong
inspection tools; it need not begin with every expensive rendering technique.

## Initial decisions before article review

| Decision | Rationale |
| --- | --- |
| Renderer owns scene policy; GDI owns work planning; RHI owns native state and lifetime | Preserve existing owners rather than introduce a second device wrapper |
| Compact immutable snapshots and packets, one serialized submission owner | Separate scene mutation from resource use and make captures explainable |
| Stable view identity distinct from camera, target, viewport and logical screen | Support split screen, editor previews and offscreen work without global current state |
| CPU frustum culling, material sorting and adjacent instancing first | Small portable correctness oracle and useful initial optimization |
| Forward raster baseline; clustered forward extension | Share opaque and transparent lighting and retain a simple WebGL path |
| Offline shader packages, explicit material templates and immutable instances | Bound permutations and remove shader compilation/name lookup from draws |
| Ordinary ordered passes with declared uses | Precise hazards and pooling without an opaque scheduler |
| Completion-scoped upload/frame storage and transactional version publication | Avoid in-flight overwrites and half-published reloads |
| Linear-light shading/composition with explicit final output encoding | Prevent gamma errors and inconsistent UI blending |
| Triangle-expanded debug lines and painter-ordered glyph/sprite quads | Portable width and ordering with reusable batching |
| Baked lightmaps/probes plus dynamic direct lighting | Useful quality without requiring real-time global illumination |
| Reference modes, bounded traces and workload gates before advanced features | Optimize with evidence while retaining inspectable behavior |

## Repository fit and current limits

Read [AGENTS.md](../../AGENTS.md), [ADR 0003](../decisions/0003-standard-library-usage-policy.md)
and the [foundational include model](foundational-headers.md) before implementation.
Use Ludus aliases and owned containers/algorithms, explicit results, `noexcept`
on infrastructure paths, and small public headers. New borrowed-view APIs belong
to Ludus; the R1 `std::span` exception does not automatically extend to Renderer.
No public native API types, runtime STL caches, exception-based dependency or
global registration constructors are implied by this proposal. Document new
public contracts with Doxygen and source attribution beside affected code.

| Inspected owner | Shipped boundary | Renderer implication |
| --- | --- | --- |
| [R1 portable raster](../development/fullscreen-rendering.md#portable-raster-r1) | Vulkan, Metal, WebGPU and WebGL 2; indexed instanced triangles, immutable resources, one acquired color target and private depth | A small flat/unlit consumer can use it now; general pass attachments, streaming and modern depth policy need explicit extensions |
| [RHI/GDI architecture](rhi-gdi.md) | R2 lifetime services, R3 ordered graph and R4 buffer compute/indirect profiles are implemented; R5 remains proposed | Reuse retained batches/completion and authored graph passes; storage textures, raster-stage storage and general mutable uploads remain deferred |
| [Camera systems](camera-systems.md) | C0 evaluation is implemented; advanced rigs/history remain proposed | Consume `CameraSample`; renderer owns projection, jitter, render-origin conversion and history |
| [Text](text-font-rendering-research.md) and [FontSystem](../../modules/text/include/ludus/text/font_system.h) | Native CPU shaping/rasterization plus L2 GraphicsText R8 atlas/Renderer adapter; browser consumes copied coverage fixtures, CPU font bootstrap remains pending in the [F0–F6 ledger](../../.kiro/specs/text-font-rendering/tasks.md) | Keep shaping independent; standalone F0–F6 gates and browser CPU font dependencies remain incomplete |
| [Resources](resource-management.md) | Content/audio portions exist; general coordinator and graphics streaming are proposed | Do not block the first scene on a universal asset manager |
| [Frame update](frame-update.md), [world](game-world.md), [UI](ui.md) | Separate simulation, presentation and UI ownership | Extraction adapters sit above Renderer; it must not depend on an ECS or UI toolkit |

The R1 compatibility frame still clears depth to one and defaults to less-than
depth. L1 adds explicit pass clear depth and pipeline comparison state. FoundationMath's
intended 3D convention is reverse-Z `[0,1]`. Pair reverse-Z projections with clear zero and Greater explicitly. The L1
fixtures prove ordering on native and browser backends; existing consumers keep
their conventional default.
Existing R1 consumers keep their documented behavior. L3 expanded the initial 16
records per kind to 32 and supplied immutable R8, RG8 and linear/sRGB RGBA8 mip
chains. L4 expands records to 64 and adds the bounded lighting profile below. One binding group remains the portable profile;
this bounded content slice does not establish a general streaming/lighting contract.

## Portable scene submission (L0)

`Ludus::GraphicsRenderer` now supplies the first portable static scene consumer.
Its public contract is [renderer.hpp](../../modules/graphics/renderer/include/ludus/graphics/renderer/renderer.hpp).
It depends on FoundationMath and GraphicsRhi, with FoundationContainers privately;
application adapters provide ordinary values without an ECS, UI or gameplay-camera
link. Native and browser builds export the same component.

Compile the installed flat recipe during the application build:

```cmake
find_package(Ludus CONFIG REQUIRED COMPONENTS GraphicsRenderer)
target_link_libraries(my_app PRIVATE Ludus::GraphicsRenderer)
ludus_compile_renderer_shaders(TARGET my_app SHADERS renderer_flat)
```

Create a ready portable-raster device, then initialize `Renderer` with the generated
`renderer_flat::Vertex()` and `Fragment()` descriptions. Poll pending setup on later
owner-thread turns. `CreateMesh` copies finite position-only geometry and uint32
mesh-local indices; poll a pending mesh before snapshot admission. `CreateSnapshot`
copies `SceneItem` transforms, flat materials and nonzero unique application source
IDs, and retains each mesh incarnation. Editing the original items or releasing a
mesh cannot change an accepted snapshot. A new snapshot cannot use a detached mesh.

`PrepareView` copies a finite conventional world-to-clip transform, derives visibility
and creates one immutable instance buffer during setup. Sorting/instance scratch is
reserved in renderer-owned storage at initialization, keeping preparation within the
browser default stack rather than requiring application stack overrides. Repeated `Submit` only records
bounded retained R2 packets; it performs no renderer heap allocation or resource
creation. The prepared view remains reusable. Releasing its source snapshot/meshes
is legal. The application sets the drawable extent/clear through RHI `SetFrameTarget`
between frames before submission; zero extent retains work for retry. Releasing the
view drops CPU ownership while accepted GPU uses retire in
RHI. Poll the returned completion independently from presentation. A skipped target
retains a finished batch for retry; terminal failure is still explicit. Reset the
renderer between frames before destroying its borrowed device.

L0 compatibility defaults use six mesh slots, four snapshot slots, eight prepared
views and 256 objects per snapshot/view. [L5.1](#l51-budgeted-scene-capacity) makes these capacities configurable. Retained versions consume slots until their last consumer releases.
The six meshes require twelve RHI buffers and four nonempty views require four more;
other RHI consumers and GPU retirement can exhaust the configured RHI budget
earlier. Setup failures preserve public outputs; Ready/Pending creation alone grants
ownership. Large geometry is also constrained by enabled RHI buffer limits. These are
bounds of this initial profile, not performance targets or a streaming budget.

Opaque objects use the view transform, depth clear one and less-than depth testing.
Use near-zero/far-one projection; do not pass FoundationMath's reverse-Z factories
unchanged. Use the L1 view builder and explicit frame/pass path below for reverse-Z. Overlays use their own
local-to-clip affine transform, ignore the world view and render after opaque draws
without depth testing. Overlay inputs use straight linear RGBA; preparation converts
RGB to premultiplied values. Unauthored flat materials default to opaque magenta.
General textures, arbitrary shaders/material templates, submeshes and live
instance updates remain later phases. L1 adds viewport/scissor and offscreen composition.

Visibility reuses FoundationMath's outward-rounded affine AABB transform and checked
frustum classification, including reflection/shear and boundary contact. Overlays are
classified against the canonical clip volume. Opaque mesh sorting uses the new
caller-scratch `FoundationContainers::StableSort` only within mutually disjoint
projected-bound runs. Near-plane crossings block reordering. Overlapping geometry
keeps input order, including coplanar depth ties; painter overlays always keep input
order. Adjacent compatible packets instance through a fixed 80-byte record containing
four clip-transform rows and a color. This conservative ordering may batch less than
a general opaque state sort; measure before extending it. `ViewReport` records actual
source order, visibility and draw counts. `ViewDescription::Reference` disables
visibility, sorting and instancing while preserving the same opaque/overlay semantics.

The public-only [SDK consumer](../../tests/sdk_consumer/renderer/CMakeLists.txt)
and [shared scene](../../tests/sdk_consumer/l0_scene.h) exercise the installed shader,
detached source ownership and 120 submissions. Native pixel tests and the
[browser harness](../../tests/sdk_consumer/renderer-browser-test.mjs) compare optimized
and unsorted direct images, with independent color samples to reject equally blank
images. Unit tests cover empty and 256-object scenes, tangency/shear, painter ordering,
coplanar overlap, invalid/stale identities, pending dependencies, capacity recovery,
skipped targets and GPU retention. Metal and pinned Chromium WebGPU/WebGL 2 are local
qualification paths; Linux Vulkan validation and supported-host sanitizers are CI
gates. Software GPU checks make no physical GPU performance claim.

## Views and depth (L1)

The [view API](../../modules/graphics/renderer/include/ludus/graphics/renderer/views.hpp)
provides allocation-free `ResolveViewMapping`, `SplitViewRectangle`, physical/window
pointer conversion and `BuildViewDescription`. A resolved mapping carries the actual
drawable dimensions, rounded viewport, owning region, origin, per-axis scale, crop
transform and IntegerFit fallback. Input uses top-left pixel-edge coordinates and
half-open regions. Window input receives explicit physical pixels per window unit;
DPI is applied once. Picking rejects bars/cropped exterior unless clamping is requested.
Zero extent returns NotReady without replacing outputs. Checked shared split edges
cover odd dimensions without cracks. Mapping extents are bounded to 2^24 so binary32
pixel edges remain representable.

`BuildViewDescription` reuses FoundationMath's right-handed reverse-Z factories for
centered orthographic, finite perspective and infinite perspective. It uses the logical
screen aspect. Its default `ProjectionSpace::LogicalScreen` produces an uncropped
offscreen image; presentation applies Fill crop once. For direct output-region drawing,
request `ProjectionSpace::OutputRegion` and use the mapping viewport/scissor; this
applies crop to world geometry and overlays during preparation. Do not present that
already cropped image. Infinite
perspective uses five-plane culling. Near maps to one, far to zero. Prepared views
retain their depth convention; reverse-Z preparation requires the L1 profile ready.
`Submit` remains the conventional L0 compatibility path; L1 uses `DrawView` inside
an acquired frame and finishes with R2 `EndFrame(device, completion)`.

Cook the installed composition shader alongside `renderer_flat`, then call
`InitializeViews(renderer_composite::Vertex(), renderer_composite::Fragment())`
after the flat renderer becomes Ready. Poll `PollViews` on subsequent owner turns
until Ready. L1 setup adds five pipelines, an immutable nearest/clamp sampler and
one index buffer. Pipeline creation stays outside frame drawing. It consumes the
existing RHI budgets rather than increasing them; a full L0 allocation can explicitly
reject L1 setup. Failed L1 setup leaves the L0 profile usable but requires Reset to
release its partial candidate before restarting.

Create linear RGBA8 RHI attachment textures with `TextureDescription.Attachment=true`.
`DrawView` selects a compatible surface/offscreen flat pipeline and pairs the prepared
view's depth convention with Less/clear one or Greater/clear zero. Its pass has explicit
load/store, viewport and scissor. Clears always cover the complete attachment; they
are never interpreted as per-view rectangular clears. To preserve neighboring split
views with independent clear colors/depth, draw each into its own offscreen target,
then composite into the shared surface with `DrawPresentation`. Ordinary R3 direct
pass switching ends the producer and establishes the sampled use; RHI's single
ledger retains attachments, bindings and geometry until actual completion.

`PreparePresentation` copies immutable quad geometry and a resolved mapping and
retains the sampled texture incarnation through its view/binding snapshot. The
source pixel aspect must match the logical screen aspect; its shading resolution
can differ. Four presentations are bounded separately, each using one vertex buffer,
view and binding set. Ready/Pending alone grants ownership. Poll presentation status
between frames; it may create the binding snapshot after asynchronous dependencies
are ready. Repeated draws create no renderer resources or heap allocations.
Destroying the original texture owner cannot invalidate an accepted presentation;
undefined sampled contents still reject. Top-left UVs are shared across backends,
including WebGL's existing stored-attachment flip.

Presentation geometry is prepared between frames. `DrawPresentation` compares its
mapping dimensions with the **actual acquired extent** before changing the pass;
a resize mismatch returns NotReady. End that frame, resolve a replacement mapping
using the acquired dimensions, prepare the replacement, then release the old
presentation between frames. Rendering resolution changes similarly create a full
replacement target/presentation pair before publication; old GPU uses retire through
completion. No automatic target mutation, history allocation or hidden DPI state is
introduced. PreparedView/Presentation identities carry owner, slot and non-wrapping
generation; there is no temporal history in this flat L1 profile.

The public-only installed SDK fixture renders orthographic and infinite perspective
views, verifies zero-extent skips, replaces 48-square targets with 96-square targets,
and resizes presentation from 96x64 to 120x80 over 120 accepted frames. Native pixels
compare optimized finite perspective against direct infinite perspective; browser
oracles compare optimized/direct and cross-backend images at both extents for Fit and
Fill. A native Fill fixture compares logical-source composition with direct output
samples and independently detects double cropping. Independent
samples prove near red survives later far green, different orthographic/perspective
corners, top-right overlay UV orientation, bars and neighboring view preservation.
Unit fixtures cover mapping inverses, explicit DPI, crop/fit/integer fallback, shared
split edges, output preservation, five-plane culling, stale handles, capacity recovery
and texture retention after release. These checks establish correctness, not a speedup.

## Implemented L2: mutable versions and overlays

L2 adds completion-scoped **replacement versions**, rather than exposing unsafe
in-place writes. `ReplaceSnapshot` publishes a copied dynamic instance scene
atomically; earlier prepared views retain the old snapshot. Set
`ViewDescription::ScheduledUpload` to copy instance bytes into R2's bounded staging
ring. Preparation returns Pending, with an owned prepared view. Poll RHI lifetime
and view readiness between frames before drawing. Release the previous version
after accepted submission; its physical resources remain in the authoritative RHI
registry until GPU completion. Source arrays and CPU lists can immediately be reused.
Admission failure keeps the prior snapshot/ready image. Exhausted upload/resource
quotas cause explicit backpressure, never a wait or an implicit eviction.

The [overlay API](../../modules/graphics/renderer/include/ludus/graphics/renderer/overlays.hpp)
uses one reserved CPU triangle arena for solids, thick lines and coverage quads.
Append operations allocate nothing and reject complete commands on overflow.
Homogeneous lines clip the positive-W and canonical near/far planes before
perspective division; physical widths have a one-pixel minimum. Butt caps and a
square for zero projected length are deliberate baseline choices. Each view builds
its own expanded list using that view's clip coordinates and actual viewport size.
Pass `OverlayStrokeFilter::Tent` to opt into prefiltered lines. The fragment
shader integrates a unit-area separable tent aligned with the stroke axes, with
one physical pixel of support on either side of each axis. It uses signed
distances to both ends and both sides of the ideal rectangle. The padded quad
keeps six 48-byte vertices and shares the existing bindings and draw runs.
Its depth plane agrees with the hard stroke throughout the rectangle.
Depth-tested end padding stops at the canonical near/far planes. X-ray keeps
the full fringe around the already-clipped ideal rectangle. Scissoring and
premultiplication apply to the fringe just as they do to the stroke interior.

World-unit widths, joins, persistent timed commands, worker merging and x-ray
convenience helpers remain later debug features.

Cook the installed `renderer_overlay` recipe (`renderer_overlay.lusl`) with
`ludus_compile_renderer_shaders`. Initialize
`OverlayRenderer`, then poll its fixed pipelines. `Prepare` copies the complete list
and captures an exact R8 atlas view/binding; four logical versions share existing
RHI quotas. `GetStatus` completes upload ownership and binding setup between frames.
`Draw` consumes the ready version during an acquired frame. Every command loads
and stores initialized color and depth, with read-only depth; the scene pass must
store depth even for mixed always-visible/depth-tested lists. Surface and linear
RGBA8 offscreen pipelines support conventional/reverse-Z tests without modifying
scene depth. Command scissors intersect the pass scissor. Only adjacent compatible
commands merge; font quads and debug triangles retain their authored painter order.
All colors are straight display-linear RGBA, premultiplied once in the shader.
Compose after scene/history production; this baseline has no temporal history.

[GraphicsText](../../modules/graphics/text/include/ludus/graphics/text/coverage_atlas.hpp)
owns a 256-square CPU R8 shadow and at most 512 sized glyph-cache entries. Shelves
reserve a transparent one-texel gutter before packing, with linear filtering and
no mipmaps. `AppendText` draws each glyph extended into that gutter
(`ExtendIntoGutter`), so fractional positions keep the whole filter footprint.
Cells never move or evict until an explicit reset. `Publish` copies a
complete page into a new immutable sampled R8 texture. Vulkan retains staging and
polls the upload fence; WebGPU validates asynchronously. Destroying the public
page handle or resetting the CPU shadow cannot change an already prepared label.
Publication, retained old/new pages and pending GPU retirement all count against
RHI resource quotas. Dirty rectangles and range updates are deferred until a
measured need warrants their additional hazard contract.

The native [Text bridge](../../modules/graphics/text/include/ludus/graphics/text/text_adapter.hpp)
consumes existing shaped glyph IDs, 26.6 positions, bearings and original byte
clusters. It copies temporary raster masks immediately, then produces generic
baseline-relative quads. Caller-assigned font content versions prevent cross-font
cache aliases. Warm runs use the cache without reshaping or rasterization. Missing
glyphs use the face's visible `.notdef`; atlas pressure is a status that lets the
caller retain its earlier label. Paragraph layout/fallback remain CPU/UI policy.
CPU Text's FreeType/HarfBuzz bootstrap is still native-only; the browser GraphicsText
target accepts copied R8 masks and shaped placements without pretending to shape
Unicode. The standalone [F0–F6 ledger](../../.kiro/specs/text-font-rendering/tasks.md)
remains authoritative for that larger text milestone.

The simple baseline expands quads into the same triangle stream as debug geometry,
sharing one index buffer and one upload per list, rather than adding a separate
instanced glyph path. There is no per-line/per-glyph GPU allocation. Fixed-quad
instancing remains a measured optimization; it must preserve these exact ordering,
scissor and coverage contracts. Whole-version replacement similarly favors a
small, auditable lifetime contract over premature in-place range mutation.

The public-only [L2 SDK fixture](../../tests/sdk_consumer/renderer_overlays.cpp)
renders 120 accepted frames with new scheduled instance and overlay versions,
without waiting for preceding frame completion. Native and browser pixel oracles
check R8 orientation, painter blending, scissor intersections and near-clipped
thick lines. Reference-backend stress holds submissions outstanding, cancels uploads,
checks old bytes and texture retention, exercises capacity recovery, and invalidates
stale handles on release/restart. CPU fixtures cover Latin, Hangul and Arabic shaping,
cluster provenance, warm cache reuse, transparent gutters and atlas pressure.
These are correctness checks; no throughput or physical GPU speedup is claimed.

#### Prefiltered debug stroke qualification

The [readback regression](../../modules/graphics/renderer/tests/overlay_stroke_render_tests.cpp)
integrates the declared tent by 256-step midpoint quadrature along each stroke
axis. It compares 16 diagonal phases at requested widths 0.5, 1 and 4 pixels on
64-square and 128-square framebuffers. On Apple M5 Metal (macOS 26.6, build
25G72), a requested 0.5 pixels gives the same result as 1 pixel. These are
worst results over the tested widths, phases and scales. Integrated contrast
is the sum of linear pixel intensities over a stroke's tile.

| Metric | Hard | Tent |
| --- | ---: | ---: |
| Worst interior absolute pixel error | 0.496 | 0.00329 |
| Worst endpoint absolute pixel error | 0.692 | 0.00297 |
| Worst absolute integrated contrast error | 1.214 | 0.0527 |
| Largest integrated contrast range across phases | 2.000 | 0.0510 |

The regression also reads back the clipped cap and zero-length square, reverse
endpoint order on overlapping translucent strokes, half-open scissors, occluded
and X-ray fringes, and a subsequent depth-tested stroke. It checks the
premultiplied blend on the fringe and verifies that the earlier stroke leaves
scene depth available to the later draw.

The acceptance budget allows no extra vertices, bindings or backing and at most
0.10 ms of added mean GPU overlay pass time on each matched route. The native
[World route](../../apps/editor/tests/ray_path_inspection_tests.cpp) replays three
orbit steps from a saved camera and samples the built-in raster preview's
`Viewport/Overlay` scope. The installed-SDK fixture uses Portable Raster and
cycles four quarter-pixel camera offsets over 120 accepted frames at 96 × 64.
Run the fixture with `--profile-strokes` for Tent and add `--hard-strokes` for
Hard. It reports the sum of overlay pass times per timed frame and the RHI
host and logical-resource backing peaks.

On the same Metal adapter, the SDK fixture timed 115 frames per mode in each
of two runs with reversed run order. Hard and Tent averaged 154 and 93 µs in
the first pair and 127 and 155 µs in the second. Each mode used 24 vertices
for the fixture. Both modes recorded identical backing within each pair. The
larger peaks were 3,083,118 host bytes and 75,018 logical resource bytes. The
consumer was built against a staged installed SDK with this change's overlay
object, public header and recipe.

### Selection outline on the GPU

`SelectionOutlineRenderer`
([header](../../modules/graphics/renderer/include/ludus/graphics/renderer/selection_outline.hpp))
draws the silhouette outline of one selected triangle mesh over an image. It finds the
outline in screen space instead of from the mesh's edges, so a frame costs one rasterization
of the mesh's triangles and a bounded per-pixel search near it, selecting a mesh costs one
upload, and nothing is built from the mesh on the CPU. The editor uses it for the World
viewport's selection.

- **Mask pass.** The mesh is rasterized into an RGBA8 mask the size of the target, white where it covers
  a pixel. The mask uses all four clip coordinates from the image’s mesh-to-clip transform. The
  rasterizer clips triangles against the same near, far and side planes as the image. Scene-depth testing
  is disabled so the outline stays visible through other objects.
- **Edge pass.** One quad over the mesh's projected bounds, padded by the casing width, samples the mask.
  Each pixel searches its neighbourhood, a square of radius `ceil(casing half width)` pixels capped at
  eight, for the nearest pixel whose coverage differs from its own, and turns that distance into
  coverage of the main stroke and of the wider casing, centred on the silhouette. Stroke and casing
  combine in premultiplied alpha, and the pass loads and blends over the target.
- **Why a bounded search, not jump flooding.** The strokes are a few pixels wide, so a search that
  stops at the stroke width is cheaper and simpler than log2(extent) flood passes over a full-size
  texture, and needs only one extra texture. A larger width than `MAX_STROKE_WIDTH_PIXELS` is rejected.
- **Portability.** It uses the portable raster profile only: vertex and index buffers, one per-instance
  stream, one sampled texture with a sampler, premultiplied blending, and surface or RGBA8 linear
  attachments as targets. The LUSL sources are `renderer_selection_mask.lusl` and
  `renderer_selection_outline.lusl`, cooked with the shader helper like the other renderer recipes,
  and the same pipelines serve the native and browser backends.

Initialize with the four stages, poll until Ready, then `SetMesh` once per selected mesh and `Prepare`
a version (one 320-byte buffer, at most four at once) for each distinct matrix and target extent.
`Draw` records its two passes into an open frame; it takes the target and optional viewport from the
pass description it is given. Only the outer contour and the contours of holes in the projected
area are stroked, which is the same silhouette the CPU outline marks.

## Implemented L3: material and content versions

L3 extends the existing Renderer with [MaterialProgram, MaterialVersion and
MaterialDescription](../../modules/graphics/renderer/include/ludus/graphics/renderer/materials.hpp).
A program owns one immutable shader/layout incarnation and six R2 pipeline-cache
requests: surface/offscreen × conventional depth/reverse-Z/painter. Create and poll
programs outside an acquired frame. A ready program admits immutable material
parameters, a sampler and an exact retained sampled texture view. Draws perform no
shader compilation, binding construction or parameter upload. Mesh creation copies
positions and optional finite top-left UVs into a 20-byte vertex in L3 (40 bytes with L4 normals/bake UVs); L0 flat shaders
ignore UVs. Existing flat/error materials keep their behavior.

```cmake
ludus_compile_renderer_shaders(TARGET my_app SHADERS renderer_material)
ludus_cook_texture(TARGET my_app NAME albedo SOURCE assets/albedo.texture.json)
```

The installed shader ABI has seven vertex inputs (position, four transform rows,
instance color, UV) and fragment bindings 0/1/2 (48-byte uniform/texture/sampler).
Per-target reflection exposes and verifies float4 `Tint`, `UvTransform`, `Options`
at 0/16/32 before admission. Equal-sized incompatible numeric shapes reject. The offline raster layout verifier additionally accepts
bounded float4 and float4x4 arrays and matrices, with independently checked WGSL
and GLSL ES packing, including pinned Slang's narrow matrix storage wrappers;
unsupported nested/runtime layouts reject. Source compilation
and generated manifests remain build-time work, never renderer reload work.

Use `PrewarmMaterialProgram` and `GetStatus` until ready, then `CreateMaterial` and
poll that candidate. `PublishMaterial(candidate, current)` transfers a ready owned
candidate into the current identity and detaches the previous owner. Failed or
pending admission preserves the old material; callers keep drawing its prepared
views. Snapshots and prepared views retain their exact material/program/texture
incarnations, and RHI retains accepted GPU dependencies after public release.
Publication changes future snapshot inputs, not previously captured views. Release
unpublished candidates explicitly. A program's null texture uses its ready white
fallback; a null scene surface uses L0's magenta flat/error material. Opaque and
masked materials use the scene layer and write depth; Painter uses the Overlay
layer and premultiplies straight color/texture alpha exactly once. This remains an
unlit schema; the lit baseline is described below. Packed tangent-space normal detail is available in the opt-in [surface fidelity profile](#material-and-lighting-fidelity).

The raw texture JSON contains integer `width`, `height` (1..32768), `format`
(`R8Unorm`, `Rg8Unorm`, `Rgba8Unorm`, `Rgba8Srgb`), `semantic` (`color`, `data`,
`normal`, `mask`) and complete top-down tightly packed integer-byte `pixels`.
Color and normal maps require RGBA8. Only color maps can use sRGB.
The cooker defaults to a full chain down to 1×1. An integer `mip_levels`
selects a prefix starting with the base image. All selected levels count
toward `max_upload_bytes` (an integer byte count, default 64 MiB, maximum
512 MiB), including padding to four bytes per row.

If the upload exceeds the budget, the cooker reports the required bytes and
the limit. Use the suggested `mip_levels` if fewer levels are acceptable, or
resample the source and update its dimensions and pixels. For example, a
2×2 RGBA8 image needs 16 bytes for the base and 4 more for the 1×1 mip.
With a 16-byte budget, `"mip_levels": 1` keeps only the base. Check the
[enabled device limits](../development/fullscreen-rendering.md#reference-scene-texture-profiles-r18)
separately before upload.

The cooker writes source and upload hashes and inspectable level offsets and
row pitches. Fractional box footprints include odd edges;
sRGB RGB is decoded before filtering and re-encoded afterward, alpha stays linear.
Color filtering associates alpha then restores straight alpha, avoiding transparent
RGB bleed. Normal RGB is decoded, averaged and renormalized (degenerate averages
use +Z). Data averages channels independently. Optional mask `cutoff` in (0,1]
selects the nearest attainable discrete coverage using a monotone alpha scale;
the manifest reports coverage error, which need not be zero. Thanks to Khronos's
[KTX 2.0 §3.10.2, Use of Transfer Functions](https://registry.khronos.org/KTX/specs/2.0/ktxspec.v2.html#_use_of_transfer_functions)
for the decode/filter/encode rule. This raw profile includes no image codec,
compressed formats or runtime mip generation. Render-graph scene resources build
imported material textures' chains at upload with the same colour rule: `Rgba8Srgb`
RGB is filtered as associated colour, and a footprint without coverage keeps its
plain mean so an authored fill under zero alpha survives; `Rgba8Unorm` data
averages channels independently. Damian Trebilco's
[*Pre-Multiplied Alpha*](https://github.com/dtrebilco/PreMulAlpha) README prompted
checking this upload path for the transparent-edge bleed it describes.

RHI requires every declared sampled level to be initialized; offsets/pitches and
aggregate upload extent are validated before native work. Sampled views expose the
whole exact format/chain. Attachment textures remain single-mip; L4 adds capability-gated RGBA16F. Mip filters
and finite LOD clamps are explicit; the compatibility sampler clamps level zero.
`MaterialDescription::Lod` selects derivatives (-1) or an explicit initialized
level for deterministic previews, still subject to the sampler's mip/LOD clamps. Streaming residency/partial mip ranges remain
planned. `AsyncUpload` requests nonblocking Vulkan setup with fence-retained staging;
mip/data uploads also use that path. The cooker sets it. Legacy one-level RGBA8
setup retains its compatibility behavior; native/browser readiness is always explicit.

Default budgets are two program and eight material records, including detached
CPU-retained incarnations. L3's historical RHI budget of 32 records per kind covered L0/L1's seven pipelines,
L2's six and two overlapping six-variant programs (25); this changes table capacity,
not binding or hardware limits. R2 pipeline, upload and retirement budgets still
apply independently: backpressure returns an explicit status, never overwrites old
content. No unbounded cache, persisted driver blobs or draw-time permutations were
added. Thanks to the [Khronos Vulkan Guide, Pipeline Cache](https://docs.vulkan.org/guide/latest/pipeline_cache.html)
for motivating explicit prewarm; implementation uses Ludus's existing field-comparing
R2 cache.

The public-only [L3 SDK fixture](../../tests/sdk_consumer/renderer_materials.cpp)
cooks and renders color mips, masked coverage, painter blending and transactional
red→green replacement over 120 frames. Native pixel fixtures compare surface and
offscreen conventional/reverse-Z output, including a prepared view retained across
publication and rejected reload. Browser checks compare optimized/reference and
WebGPU/WebGL2/Auto/fallback images before and after replacement. Unit fixtures
exercise bounded overlap, stale identities, retained old versions, exact ABI rejection
and no additional pipeline creation during draws. Cooker fixtures independently
check transfer functions, odd areas, normal normalization and mask quantization.
The installed SDK separately cooks a matrix/vector-array/matrix-array fixture and
checks its target's 240-byte range and 0/64/96/224 member offsets.
These establish correctness; physical GPU performance, streaming throughput and
compressed-content quality require separate qualification.

## Implemented L4: bounded forward lighting

L4 adds [lighting.hpp](../../modules/graphics/renderer/include/ludus/graphics/renderer/lighting.hpp)
and three installed shader sources: `renderer_lit.slang`, `renderer_shadow.lusl`,
and `renderer_output.lusl`. It preserves L0–L3 callers and immutable version
publication. Calls are serialized on the renderer/device owner thread; prepare,
prewarm and poll between acquired frames, then draw only ready resources.
Failure preserves caller outputs unless a documented accepted candidate is pending
or failed. Release failed/pending candidates explicitly. No draw compiles a shader,
creates bindings, allocates scene storage or changes an accepted material version.

Initialize flat rendering and views, then call `InitializeLighting(outputVertex,
outputFragment, flatShadowFragment)` and poll `PollLighting`. Cook the lit source
with `FragmentMain` and again with `ShadowMain`, and pass their vertex, lighting
fragment and masked-shadow fragment descriptions to `PrewarmLitProgram`.
`GetStatus(program)` completes the legal depth/painter variants for linear RGBA8,
optional RGBA16F, and conventional-depth masked shadows. Opaque/masked lit materials
belong to the scene layer; painter lit materials belong to Overlay. Lit views draw
into a linear attachment with `DrawView`; legacy surface `Submit` rejects them.

Meshes copy position, base UV, normalized normal and bake UV into a 40-byte vertex.
Lit snapshots require normals and an invertible finite normal transform (inverse
transpose components bounded to 1e12), and world bounds within ±1e6 meters.
Instances occupy 192 bytes, retaining the legacy clip/color prefix. Perspective
specular evaluation uses `ViewDescription::CameraPosition`; orthographic views
use the opposite normalized `CameraForward`. Both camera fields are validated.
The installed ABI has sixteen vertex attributes, a 1040-byte fragment uniform at
binding 0, base texture/sampler at 1/2, bake texture at 3, and shadow texture/nearest
sampler at 4/5. Reflection verifies all member names, offsets and numeric shapes,
including the masked-shadow subset, before admission. Fewer than sixteen enabled
attributes returns Unsupported. The RHI exposes the enabled attribute bound (up
to sixteen); original shaders still use their original eight-attribute profile.

### Material and direct-light model

`CreateLitMaterial` copies metallic [0,1], perceptual roughness [0.045,1], emission,
constant environment irradiance/radiance and the L3 base texture/tint/alpha schema.
Linear emission/environment components are bounded to 10000. The baseline uses
single-scatter isotropic GGX, height-correlated Smith visibility, Schlick Fresnel,
a fixed dielectric F0 of 0.04 and Fresnel-weighted Lambert diffuse. Metallic removes
diffuse. The baseline has no multiscatter compensation, normal-map/tangent profile, BRDF
LUT or environment convolution. Constant specular radiance uses a declared Fresnel
approximation; it is a deterministic fallback, not a full image-based-lighting bake.

Environment, sky and baked irradiance arrive from the whole hemisphere, so their diffuse
weight is that lobe's directional average rather than one minus the Fresnel term at the
view angle, which lost 58% of the light at n·v = 0.1:

```text
diffuse = baseColor (1 - metallic) (1 - F0) A(n·v) E / π
A(μ)    = (1/π) ∫ (1 - (1 - l·h)^5) max(n·l, 0) dω_l
```

`ComputeLitDiffuseTransmission` returns `A` from a cubic whose largest error against
independent integration over n·v in [0, 1] is 7.2e-5; it falls only from 1.000 at normal
view to 0.972 at grazing. `renderer_environment_layout.h` owns the coefficients for both
shader languages, the deferred baked-lighting G-buffers and the Editor's isolated
material preview. The clear-coat trial keeps its own coat transmission. Under a unit
environment, the raster radiance of a white dielectric's diffuse lobe compares with
`CpuOracle` as follows (lavapipe, RGBA8 linear target, tolerance 0.01):

| n·v | View-angle Fresnel (before) | `(1 - F0) A(n·v)` | `CpuOracle` |
| --- | --- | --- | --- |
| 1 | 0.961 | 0.961 | 0.960 |
| 0.5 | 0.929 | 0.957 | 0.956 |
| 0.2 | 0.647 | 0.945 | 0.946 |
| 0.1 | 0.392 | 0.941 | 0.940 |

Thanks to Yoshiharu Gotanda (tri-Ace), [*Practical Physically Based Rendering in
Real-time*](http://research.tri-ace.com/), GDC 2012, slides 34–36, for weighting ambient
diffuse by a precomputed hemispherical term. That profile uses the complement of its
tabulated specular albedo. Ludus integrates the diffuse lobe it declares instead, so that
raster and the reference estimate the same integral.

`EvaluateLitBrdf` is an allocation-free independent CPU reference returning BRDF ×
max(N·L,0); degenerate/invalid inputs preserve its output.

Thanks to Google and the Filament authors, [*Physically Based Rendering in Filament*,
§4.4 Standard model and §5.2.2 Direct lighting](https://google.github.io/filament/main/filament.html),
for the GGX/Smith/Schlick model and photometric conventions. Code credits the source
and records the simpler single-scatter/constant-environment departures.

Directional intensity is illuminance in lux; point and spot intensity is candela.
Positions/ranges use meters. Point/spot evaluation uses inverse-square attenuation,
a smooth finite range, and for spots a squared smooth cone between distinct inner
and outer half-angle cosines. Zero-distance attenuation is bounded at 1e-4 square
meters. Intensity is finite [0,1e6], hue channels [0,1], range [0.01,1e6]. Every
submitted light is validated, including dropped entries, and identities must be
unique/nonzero. `SelectDirectLights` admits at most 128, retaining the eight smallest
SourceIds in ascending order. `LightSelection::Dropped` reports successful
saturation; excess input capacity rejects and preserves output. Stable selection
avoids frame-order flicker; it does not promise brightness-optimal selection.
Shader radiance clamps finite output to 65504 before attachment conversion. Emissive
materials do not create lights. Clustered lists belong to L5.

### Baked chart admission and replacement

The offline raw-texel cooker accepts optional `bake` metadata only for linear
`Rgba8Unorm`, semantic `data`, and `mip_levels: 1`. It validates nonzero uint64
`source_id`, `scene_revision`, `dependency_revision`; optional `direct_light_id`
(zero means indirect-only); twelve column-major affine `transform` components;
three `scale` components; and integer `gutter` (1..16, default one). Nonzero numeric
components below binary32's minimum magnitude (`2^-149`) are rejected before header
generation; zero and representable subnormal values are accepted. Every gutter texel
must replicate its nearest interior texel, and the interior is at least 2×2.
The cooker checks the border strips and corners against the interior edge.
The texel-center transform and replicated border keep the mip-zero filter
footprint inside the chart. Marco Tarini, Cem Yuksel and Sylvain Lefebvre describe
an invisible-seam technique that aligns the sample grids and matches their
values across a mesh edge in
[*Rethinking Texture Mapping*, SIGGRAPH 2017, §§4.1 and 4.3](https://doi.org/10.1145/3084873.3084911).
The generated `Bake(texture)` returns the immutable metadata and texel-center UV
transform; the manifest retains that metadata with source/upload hashes.
See the [SDK bake source](../../tests/sdk_consumer/l4-bake.texture.json) for a complete
example. The input is authored irradiance, not a runtime lightmapper or chart packer.

Materials retain a ready single-mip linear RGBA8 chart. Bake UVs are clamped to [0,1]
before the supplied interior transform, so bilinear level-zero sampling cannot cross
a gutter. A valid bake requires exact SourceId, both revisions and affine transform
on each SceneItem. It replaces environment diffuse irradiance. If `DirectLightId`
identifies a selected light, it also replaces that light's **direct diffuse** term;
dynamic direct specular remains. Indirect-only charts preserve all direct lighting.
A moved object or mismatched revision uses environment diffuse and all dynamic direct
terms, counted by `ViewReport::BakeFallbacks`. No stale chart is silently applied.

#### Minification of the World triangle charts

The World worker packs each triangle into a four-by-four tile with a two-by-two
interior and a replicated one-texel border. The minification trial holds the
bake, UVs, and chart placement fixed and downsamples each tile independently.
At mip one the two-by-two reduction blocks each contain four identical texels.
The level reproduces all four interior samples exactly. The same UVs access
only tap indices zero and one in each tile dimension. At mip two the tile
shrinks to one texel and the old UVs need a tap in an adjoining tile. The
admitted LOD range for unchanged UVs is therefore [0, 1], including fractional
blending. This bound is specific to the worker layout.

The comparison uses raw linear red irradiance, with green and blue set to zero.
The metric is root mean square error against the exact integral over square
pixel footprints. An uncut affine ramp supplies the continuous control, two
constant triangles supply a true lighting step, and adjacent zero and one tiles
check isolation. The offline test forces integer and quarter-step LODs to
inspect each admitted footprint. Its manufactured receiver views use square
footprints of 1/8 and 1/2 of the receiver width. The adoption budget is at least
20% lower error, zero chart bleed, no seam regression beyond one encoding unit,
at most 25% additional texture payload including gutters, and at most 5% more
median native viewport GPU time. The renderer tests tagged
`[lightmap-minification]` also cook a real centroid bake with a visibility
boundary and compare it with the legacy level-zero path.

| Offline control | Level-zero RMSE | Mip-one RMSE | Largest seam at mip one |
| --- | ---: | ---: | ---: |
| Continuous affine ramp | 0 | 0.05138 | 0.0625 |
| Deliberate 0.25-to-0.75 step | 0.10964 | 0.10964 | 0.5 |
| Unrelated zero and one charts | 0 | 0 | Separate surfaces |

The ramp's seam was 0.03125 at LOD 0.5. The signed four-tile payload grew
from 512 to 640 bytes and the two-tile centroid payload grew from 128 to
160 bytes. A local Apple silicon run measured about 0.0002 ms of incremental
cook time for the signed fixture and 0.0005 ms for the centroid fixture.
These measurements cover CPU preparation of the added texel payload.

The replicated mip cannot change the value in a constant centroid chart.
Correctly integrating a pixel that spans those triangles requires weighting
their coverage. The signed corner bake already reconstructs an affine signal
inside each chart. Bilinear sampling of the reduced tile contracts that signal
towards the tile centre. Two distinct chart mappings can therefore acquire a new
jump across an otherwise continuous edge. Chart isolation alone does not
qualify this mip for either of the tested representations. See the
[native replay](../development/editor-workspace.md#replay-fixed-mip-lightmap-minification)
for the World and camera setup.

A separate aligned control uses two rectangular charts on an uncut affine
field. The right chart rotates 90 degrees, with both texel grids sharing the
same phase at every admitted level. Replicating across each chart's edge left
a 0.125 irradiance jump and a maximum 0.0625 error at that seam. Filling both
charts' seam filter support from the common field reduced both to zero for
LODs zero through one, including the three fractional samples. Both variants
used the same 640-byte packed payload. Local cook times were about 0.0025 ms
for edge replication and 0.0013 ms for the shared-support control.
The test assumes known shared sample locations. The current packed layout
still fails the filter-footprint check at level two. Nicolas Ray, Vincent
Nivoliers, Sylvain Lefebvre and Bruno Lévy describe the underlying
grid-alignment and shared-support conditions in
[*Invisible Seams*, EGSR 2010](https://doi.org/10.1111/j.1467-8659.2010.01746.x).

### Immutable shadow atlases

`PrepareShadowAtlas(snapshot, description, atlas)` retains the exact opaque/masked
caster snapshot and up to 80 light views in a [4,2048] RGBA8 atlas. Call `GetStatus`,
then draw once with `DrawShadowAtlas` inside an acquired frame and successfully end
that frame before publishing materials using it. Partial drawing failure poisons the
candidate; a failed/aborted frame requires discarding it and preparing another.
Ready rendered atlases may be retained by lit materials after public ownership is
released. Two atlas incarnations support bounded overlap. No in-place rewrite can
change the image of an older prepared view.

Cells leave a clear texel on all sides and separate expanded gutter rectangles.
All cells use conventional Z [0,1], clear depth one, independent of camera reverse-Z.
Depth is packed into RG16 within RGBA8; nearest 2×2 manual PCF clamps each sample to
that cell's interior texel centers. Receiver bias is explicit [0,0.01] in normalized
light depth. Region order chooses the first containing projection, permitting two
explicit directional cascades and spot projections. Point and weighted area
samples require six canonical cube projections: +X, -X, +Y, -Y, +Z, -Z. Use
`BuildPointShadowMatrix` with a positive explicit near distance and far equal to
Light.Range; all six faces and matching source terms are validated before
preparation. Local uncovered receiver regions conservatively occlude, while
uncovered directional cascade regions retain the declared unshadowed fallback. Opaque flat/unlit
geometry casts; masked casters require the lit alpha shader; painters never cast.

`BuildDirectionalShadowMatrix` fits finite unjittered caster/receiver bounds, snaps
XY center to a texel grid and pads one texel. The caller owns cascade splits and
spot projection authoring; no temporal jitter or automatic fit policy is hidden.
Atlas light identity, position/direction/range/cone must match selected material
lights; color/intensity may change without changing visibility. New geometry,
source identity, transform, opacity domain, or masked material incarnation invalidates
cached visibility. Each atlas remembers the complete caster-set comparison for its
most recent receiver snapshot, including its generation. Receivers and camera views
sharing that snapshot reuse the result. Even a moved caster outside the main view
selects unshadowed direct lighting and increments
`ShadowFallbacks`. Lighting-only opaque material replacement keeps visibility valid.
Render a new atlas for the changed casters. Restoring the original caster set also
makes the retained atlas valid again.

### Linear composition and capabilities

`RasterCapabilities::HdrColor` requires sampleable, linearly filterable, blendable
RGBA16F color attachments. Vulkan queries format features, Metal/WebGPU expose the
supported profile, and WebGL 2 requires `EXT_color_buffer_float`. Rgba16Float is
attachment-only, one mip; unsupported devices return Unsupported and callers choose
the linear RGBA8 LDR path. LDR clips radiance above one before tone mapping; HDR
preserves it. This is explicit quality selection, not a failed-frame fallback.

For a dark gradient, check the scene attachment and the final SDR output
separately. At exposure one, Reinhard followed by sRGB maps scene-linear
`0.001` to display byte `3` when the scene attachment is RGBA16F. A linear
RGBA8 scene attachment rounds that input to `0` before tone mapping, so the
same pixel produces byte `0`. For a fixed camera, exposure, and tone curve,
compare a scene-linear readback and the resulting SDR bytes for the same
ramp. If the linear target merged distinct shades, try a supported float
attachment where the chosen profile admits it. If the shades survive until
the SDR write, evaluate dithering at that write. Use the same comparison when
choosing the precision of a linear display intermediate for UI composition.
[Bram Stolk's dark-gradient example](https://stolk.org/blog/srgb-versus-linear-colour-space.html)
illustrates the cost of quantizing before the transfer.

`PrepareLightingPresentation` retains an immutable source, mapping and manual
exposure. It precreates both output encoding choices and selects one using the
acquired `FrameInfo.Encoding`. Apply exposure and the selected `ToneCurve` once: guarded per-channel
Reinhard by default, or Khronos PBR Neutral (`LightingOutput::Curve`, `RasterViewport::Initialize`'s
`toneCurve`), which keeps hue and saturation below 0.76 and compresses highlights toward white.
The Editor viewport uses PBR Neutral; the engine and the SDK stay on Reinhard. The graph `ToneMap` node defaults
to Reinhard and also offers PBR Neutral, which the engine default graph selects; graph conversion shares
`display_tone_mapping.slang` with this presentation.
For UI composition, tone-map scene into a **linear RGBA8 display intermediate** with
`Encode=false`, blend linear UI there, then present with `ToneMap=false`, exposure
one and `Encode=true`. Hardware sRGB attachments encode automatically; unorm surfaces
use the shader's sRGB curve, so conversion occurs once. Draw-time encoding selection
creates no resource. Old unlit textured materials are not admitted to HDR targets;
flat overlays remain available. Exposure is manual; auto exposure and tone-map curves
beyond Reinhard and PBR Neutral remain planned. The proposed
[physical camera model](camera-systems.md#physical-camera-model) derives EV100 and
the white point from camera settings and fixes the order of exposure, white balance,
grade, display transform and encoding.

`PrepareSdrPresentation` copies a display-referred image without applying a tone
curve. Declare whether the source RGB contains linear values or sRGB codes stored
in a UNORM texture. With a UNORM destination, the shader encodes linear RGB and
copies existing sRGB codes directly. With an sRGB destination, the shader passes
linear RGB to the attachment and decodes existing sRGB codes before the
attachment writes them. Alpha passes through in both cases. The destination
encoding comes from the acquired surface for each frame or from the format of
the explicitly selected offscreen attachment. On Vulkan and Metal,
`RequestTextureReadback` can inspect the stored RGB codes and alpha of an sRGB
color attachment directly. That readback does not sample the image.

RasterViewport acquires a tone-mapped RGBA8 UNORM image containing sRGB codes.
World Demo uses that same image for the final SDR copy in standalone and hosted
Play. The packaged First Person Player uses the SDR copy for the default graph's
PBR Neutral ToneMap export. Lighting Room uses the ForwardLit graph's linear
export with `PreparePresentation`, which retains the established linear
composition behavior.

The Editor's Solid and Albedo viewport shows a very subtle vertical gradient behind the scene
(`surface.viewportTop` to `surface.viewport`, `config/design-tokens.json`); Lit keeps the scene's own
background. It costs no pass, draw or attachment: `RasterViewport::Initialize`'s `hasBackdrop` clears the scene
target to alpha zero, and the existing output pass adds the gradient, in display space, under each pixel by
`1 - alpha` (`LightingOutput::HasBackdrop`, `Output.w`). Every scene blend is premultiplied, so a
partly covered pixel such as a grid line keeps its share of the backdrop. The default is off, which leaves
the clear colour, the image and the uniform contents of games, exports and reference captures unchanged.
The shader's endpoint constants must equal the tokens; `test_design_tokens.py` enforces it. Measured on
lavapipe at 1080p over 15 runs of 40 frames, a viewport frame (render to acquire) has a median of 7.8 ms
with the backdrop and 8.6 ms without it: no measurable difference.

Spatial antialiasing is FXAA 3.11 in that same output pass (`LightingOutput::Antialiasing`, `SpatialAntialiasing`
Off, Fast or Balanced; `Output.w` carries `backdrop + 2 * mode`, so the 16-byte uniform did not grow). It runs on
the display colour, after exposure, tone mapping, encoding and the backdrop, so its edge test sees what the viewer
sees; object overlays are drawn into the scene target first and are filtered with the scene. Every pixel loads
itself and its four neighbours and rejects flat ones there, with a square-root brightness in place of the sRGB
encode so the rejection test costs no powers. An edge pixel loads its corners, walks both ways along the edge
until the brightness pair average departs by a quarter of the gradient (four pixels in Fast, sixteen in
Balanced, with the 3.11 thresholds and sub-pixel weights of each) and blends toward the neighbour across the
edge. The taps are exact texel loads, not the half-pixel bilinear taps of the reference algorithm, so the shared
nearest sampler is unchanged and the pair average costs two loads. The editor's
[built-in raster preview](../development/editor-workspace.md#earlier-built-in-viewport-profile)
starts with Fast and saves the View menu choice with navigation. A native World
render graph filters its Final output with the same edge search through its
[Antialias node](../development/render-graph-scene-shaders.md#antialias-raster-output),
which the default graph sets to Fast
([below](#antialiasing-in-the-default-world-graph)). SDK callers
select the mode through `LightingOutput` or `RasterViewport::Initialize`, which
default to Off. The filter assumes the image maps one to one onto the target, as
`RasterViewport`'s does. Off uses a single source sample per pixel. Measured on
lavapipe at 1080p over 15 runs of 40 frames
(a software rasterizer, so pessimistic for the five loads per pixel), the median viewport frame (render to
acquire) is 6.7 ms with Off, 12.5 ms with Fast and 12.2 ms with Balanced (5.7, 10.7 and 10.4 ms in an earlier run; the two modes cost the same because the rejection test of flat pixels dominates); a hardware
GPU is not measured.

A display-space filter can smooth a visible edge. A thin feature that falls
between raster samples can still disappear as the camera moves. Alexander
Reshetov and Jorge Jimenez discuss the sampling limit and the tradeoffs of
pattern-based edge blending in their HPG 2017 retrospective.
[Reshetov, “Pros and cons”](https://www.highperformancegraphics.org/wp-content/uploads/2017/Retrospective/HPG2017_Reshetov_MLAARetrospective.pdf) ·
[Jimenez, slides 18–20](https://www.iryoku.com/research-impact-retrospective-mlaa-from-2009-to-2017/)

#### Measured coverage of spatial antialiasing

The [analytic coverage benchmark](../../modules/graphics/renderer/tests/viewport_antialiasing_coverage_tests.cpp)
measures missed coverage, stair steps and corner softening separately. It
renders flat unlit polygons through the normal `RasterViewport` output pass in
Off, Fast and Balanced (Linear8, Reinhard, no backdrop) over a blue background.
The polygons are an oblique edge about 20° from vertical, an isolated strip
10/32 pixel wide, two overlapping strips at distinct depths, an acute wedge of
about 20° and a staircase rising one pixel in eight. The camera moves them right
and down over one pixel in sixteen equal steps.

The comparator follows Catmull: the expected pixel value is the box-filtered
visible area of each surface. Each polygon is clipped against the pixel square
and the area hidden by a nearer polygon is subtracted. The expected linear
composite then passes through the documented output conversion (clip to [0,1],
per-channel Reinhard, sRGB encode) before it is compared with the capture. A
64 × 64 stratified point estimate cross-checks the three-surface areas and their
partition of the pixel. Each surface of the overlapping strips has its own
primary colour, so each captured channel recovers one visible weight. Errors
are in 8-bit display steps over each region's edge band: pixels with fractional
coverage and their eight neighbours. A background patch and a feature interior
are flat controls.

Measured on Metal (Apple GPU) at 128 × 64:

| Measurement | Off | Fast | Balanced |
| --- | --- | --- | --- |
| Oblique edge, mean / max error | 17.85 / 156.1 | 14.60 / 109.1 | 14.76 / 109.1 |
| Staircase, mean / max error | 19.72 / 155.8 | 16.93 / 111.0 | 17.54 / 91.8 |
| Acute corner, mean / max error | 23.75 / 155.8 | 22.89 / 151.4 | 25.15 / 151.4 |
| Contrast lost inside the corner | 0 | 0.100 | 0.157 |
| Thin strip: frames vanished of 16 | 11 | 11 | 11 |
| Thin strip: total contrast / expected, visible frames' maximum | 1.40 | 1.11 | 0.96 |
| Strips: far / near / background weight mean error | 0.102 / 0.135 / 0.145 | 0.056 / 0.080 / 0.169 | 0.056 / 0.097 / 0.180 |
| Strips: recovered weights' sum, mean deviation from one | 0.012 | 0.176 | 0.215 |
| Strips: frames missing the far / near colour | 12 / 9 | 12 / 9 | 12 / 9 |
| Flat controls, maximum error | 0.48 | 0.48 | 0.48 |

Off agrees with point sampling at every pixel centre farther than 1/32 pixel
from an edge. The filtered modes reduce the error of the oblique edge and the
staircase. Balanced's 16-pixel walk lowers the staircase's worst pixel below
Fast's. Neither mode improves the acute corner. Both soften contrast inside it.

All modes share the sampling limit. The thin strip vanishes in the 11 phases in
which no pixel centre falls inside it. Each strip colour is missing in exactly
the phases in which no centre sample reaches it, including phases in which the
centre misses the overlap. A filter that reads only the display image has
nothing there to blend. Where a surface was sampled, blending toward a
neighbour recovers part of the strips' visible weights. Blending in display
space does not preserve the partition, so the recovered weights of the three
surfaces no longer sum to one. Recovering missed coverage needs more samples
per pixel, such as MSAA or temporal accumulation, not a better display-space
filter.

The test asserts exact agreement of Off with point sampling and unchanged flat
controls. It asserts the analytic dropout counts in every mode, the improvements
and limits above, and bounds with about a quarter of headroom over these
measurements. Set `LUDUS_RENDERER_COVERAGE_REPORT=1` to print the backend,
viewport size and every value per mode. Linux CI runs the same assertions on
Vulkan. Its values are not recorded here.

#### Antialiasing in the default World graph

The default graph applies the same edge search
([spatial_antialiasing.luslh](../../modules/graphics/renderer/shaders/spatial_antialiasing.luslh))
through its [Antialias node](../development/render-graph-scene-shaders.md#antialias-raster-output).
The clustered deferred pass draws its finished image, overlays included, into a
private RGBA8 image with depth. A fullscreen draw then filters the colour into the
graph output and copies the depth, so later passes and editor overlays still test
against the scene.

The coverage benchmark above also renders its polygons through the default graph,
as emissive surfaces under the same Reinhard curve. Measured on Metal (Apple M5)
at 128 × 64, as mean / maximum error in display steps:

| Measurement | Viewport Off | Graph Off | Viewport Fast | Graph Fast | Viewport Balanced | Graph Balanced |
| --- | --- | --- | --- | --- | --- | --- |
| Oblique edge | 17.85 / 156.1 | 17.85 / 156.1 | 14.60 / 109.1 | 14.43 / 109.1 | 14.76 / 109.1 | 14.58 / 109.1 |
| Staircase | 19.72 / 155.8 | 19.72 / 155.8 | 16.93 / 111.0 | 16.64 / 111.0 | 17.54 / 91.8 | 17.32 / 91.8 |
| Acute corner | 23.75 / 155.8 | 23.75 / 155.8 | 22.89 / 151.4 | 22.72 / 151.4 | 25.15 / 151.4 | 25.00 / 151.4 |
| Overlapping strips | 56.71 / 153.1 | 56.71 / 153.1 | 55.14 / 149.9 | 54.98 / 149.9 | 55.62 / 149.9 | 55.48 / 149.9 |

Off is identical in both paths, and every filtered pixel of the graph is within one
8-bit code of the viewport's. `RasterViewport` blends unrounded display values and the
graph blends the stored codes, which moves a mean error by up to 0.29 display steps
and a strip's recovered weight by up to 0.008. The test asserts the one-code bound
and accepts 0.5 display steps and 0.01 of a weight.

A saved World looks the same in the Editor and in an installed SDK application. With
the cube of `tests/sdk_consumer/raster_baseline` turned to give oblique edges, the
Editor's viewport capture and that fixture's `raster_capture --keep-antialiasing` wrote
identical 96 × 64 pixels in each mode on the same adapter. Fast and Balanced each
changed 240 of them from Off.

GPU time and memory at 1920 × 1080 on a physical Apple M5 (Metal, macOS 26.6). Each
of six runs interleaves five rounds of 59 warm frames per mode, and the ranges are
the runs' medians. The machine was compiling other work, so clocks and absolute times
vary. A lattice of triangles bounds the cost: 240-pixel cells leave almost every pixel
at the five-load rejection test, and 12-pixel cells put an edge near every pixel.

| Mode | Whole GPU frame, few edges | Added by the filter | Whole GPU frame, dense edges | Added by the filter | Added image memory |
| --- | --- | --- | --- | --- | --- |
| Off | 1.65–2.35 ms | — | 3.01–3.53 ms | — | 0 |
| Fast | 2.71–3.49 ms | 0.52–1.15 ms | 4.49–5.35 ms | 1.19–1.83 ms | 16.6 MB |
| Balanced | 2.76–3.54 ms | 0.97–1.58 ms | 4.66–5.35 ms | 1.20–1.84 ms | 16.6 MB |

The added time is the difference between a run's medians. The filter pass's own GPU
interval is not used: on a tile-based GPU it overlaps the passes before it.

Repeat the measurement with
`LUDUS_ANTIALIASING_BENCHMARK=1 ludus_renderer_render_tests "[.antialiasing-benchmark]"`.
Physical Vulkan, Direct3D 12 and WebGPU adapters are
[not measured](../development/gpu-coverage-ledger.md#ledger).

Default renderer budgets are eight prepared views (four shadow views plus scene/UI
and overlap), two atlases, two programs, eight materials, four snapshots and four
presentations. RHI tables grow to 64 per kind: two seven-variant lit programs,
L0/L1's seven, L2's six, output/shadow and HDR flat variants exceed L3's 32. These are
bounded record capacities, not wider bindings, allocations or hardware guarantees.

The shared [public-only SDK fixture](../../tests/sdk_consumer/renderer_lighting.cpp)
uses cooked bake metadata, valid/invalid bake revisions, all four atlas cells,
masked casters, a retained atlas across lighting-only replacement and moved-caster
fallback. It renders LDR/HDR, emission, environment and painter samples through a
linear display intermediate over 120 frames. Native pixel tests compare reference
and optimized images and independent interior values. Browser checks cover forced
WebGPU/WebGL 2, Auto and unavailable-WebGPU fallback with both profiles, before and
after caster movement. Unit tests cover stable overflow, malformed ABI/input,
reference BRDF guards, retained atlases and conservative invalidation; cooker tests
cover gutters, revisions and mip admission. These validate correctness, not physical
GPU performance or production bake quality.

### Authored forward graph integration

The [forward-lit graph template](../development/render-graph-templates.md#use-the-forward-lit-template)
uses the existing authored material program, light selection and environment
preparation. Its private scene resource owner retains shared immutable mesh/texture
incarnations across instances, passes and replacements. Material and light edits
stage new scene generations; camera-only revision promises reuse prepared content.
This graph profile is opaque and unshadowed. Its admission, budgets, shader ABI and
publication boundaries belong to the linked graph workflow and
[scene contract](shared-scene-shader-contract.md#authored-forward-material-execution).

### Skinned meshes and motion vectors

A skinned mesh is an ordinary mesh whose vertex data is its bind pose, plus one
`SkinInfluence` per vertex and a palette size. Draw it in this order:

1. Create the mesh with `SkinInfluences` and `SkinPaletteSize`. Creation
   validates the entries and renormalizes the weights.
2. Between frames, call `CreateSkinPose` with that mesh's palette:
   `skin[j] = component[j] * inverseBind[j]`, without the character's world
   transform. The renderer uploads an immutable version. Poll it to Ready.
3. Set the pose as `SceneItem::Skin`, with a skinned lit program's surface. The
   renderer applies `Transform` once, after skinning.
4. Release the pose. Snapshots and views that use it keep their version until
   submitted GPU work retires.

The vertex stage blends the affine palette entries, so linear blend skinning
includes its usual volume loss at strong twists. Normals use the cofactor matrix
of the blend, which stays correct for nonuniform scale and reflections. The
shader and `TrySkinVertex` share this contract, and the tests compare them.
Bounds follow the pose: the renderer expands each palette entry's bind box by
its transform, for camera and shadow views alike.

A coarse level has its own mesh, palette numbering and pose (`LodSkin`). Both
levels must be skinned or both rigid.

**Motion views.** `InitializeMotion` adds a pass that writes screen motion to an
RGBA16F target. Prepare the view with `ShouldPrepareMotion` and call
`DrawMotionView`. XY is the UV offset from a pixel to the same surface point in
the previously presented frame. W is one only when the camera, transform and
palette all have a previous value. `SkinMotionHistory` keeps the palettes of
every level, so a level switch finds its previous pose. Reset it on a seek or
teleport. No engine pass reads the result yet; temporal filters are separate
work.

**Opt-in Vulkan compute.** The [A5 comparison](../examples/character-demo.md#compare-computed-vertices)
uses the same bind meshes, normalized influences, conservative posed bounds and
mesh-local palettes as the default vertex path. To request it on a fresh renderer,

1. Compile `renderer_compute_skinning` and `renderer_motion_computed` with
   `ludus_compile_renderer_shaders`. After renderer initialization, call
   `InitializeComputeSkinning` with the compute stage, then poll
   `PollComputeSkinning` to Ready before creating skinned meshes or motion
   pipelines. On Unsupported, continue with the original raster recipes.
2. For computed meshes use the ordinary lit vertex, shadow and depth recipes.
   Pass the vertex stage of `renderer_motion_computed` to `InitializeMotion`.
   Keep the pose on the item so culling, level selection and caster identity
   still follow its geometry. Instances with identical mesh-local poses may
   share a pose and apply independent object transforms.
3. Pass the last **presented** level's owned handle as `PreviousPose` to
   `CreateSkinPose`, leaving `PreviousPalette` empty. Omit the handle at spawn
   or after a seek or teleport. A different mesh incarnation resets history.
   A stale or foreign handle is an error. The motion binding retains only the
   previous vertex buffer, so the caller can release the old handle after
   successful creation. Without history, current positions supply both inputs
   and the motion target's validity channel is zero.
4. Poll each pose to Ready between frames. After acquiring the frame, call
   `EncodeSkinning(pose, surface)` once before any draws that read that pose.
   Encode every level that will serve as history. A second dispatch for the
   same version returns `InvalidState`. Each pending dispatch occupies one
   `StorageLimits::Graphs` slot until encoding or release.

The ordered graph reads the bind vertices, influences and current palette. A
64-lane group checks the vertex count before loading. Every surviving lane
writes the complete 80-byte vertex, including the posed position, cofactor
normal, transformed tangent and orientation, and unchanged material attributes.
The final Vulkan barrier publishes the storage writes to vertex input and
vertex shader storage reads. Motion fetches the previous position by vertex
index. Snapshots retain the current pose and submission tracking retains both
buffers through the last GPU read. For background on the reuse and memory
tradeoff see János Turánszki, [*Skinning in a Compute Shader*](https://turanszkij.wordpress.com/2017/09/09/skinning-in-a-compute-shader/),
opening discussion and closing notes.

**Limits.** Skinning needs three vertex-stage storage buffers
(`rhi::RasterStorageCapabilities`), and creation returns `Unsupported` without
them. Skinned items are opaque and use the lit programs. Baked charts,
refraction, raster water, foliage, visibility programs and reference path
tracing do not take deformed geometry. For skinned ray queries, see
[dynamic native ray queries](#dynamic-native-ray-queries). The [character demo](../examples/character-demo.md) is the complete
consumer, and [A5](skeletal-animation.md#a5-skinned-character-and-demo) lists
the acceptance evidence.

## L5: opt-in portable scaling

The engine default now uses these conservative light lists in the
[clustered deferred graph](../development/render-graph-authoring.md#default-clustered-deferred-lighting),
with shared material/light evaluation and an optional z-prepass. The L5 forward
recipes and their measurements below remain independently available.

L5 adds CPU-built clustered forward lighting, conservative grouped visibility,
and caller-authored screen-size LOD. The ordinary L4 shader and eight-light path
remain available. These additions are opt-in; performance qualification is
workload-specific and does not follow from passing software-GPU fixtures.
Native parallel recording and compute assignment remain optional future work.

### Clustered lighting and inspection

Cook the centralized `renderer_clustered` and `renderer_clustered_shadow`
recipes, then use `PrewarmLitProgram`:

```cmake
ludus_compile_renderer_shaders(TARGET game SHADERS
    renderer_clustered renderer_clustered_shadow)
```

The renderer-owned [recipe manifest](../../modules/graphics/renderer/shaders/recipes.json)
and separate installed `LudusRendererShaders.cmake` helper own source paths,
entry points, and FoundationMath/RHI include roots. Engine targets, editor,
installed SDK consumers and reference-scene use the same recipes. Unknown or
repeated recipes fail configure; changes to the manifest trigger reconfigure,
and the offline compiler's depfile tracks included Slang sources. Custom shaders
still use `ludus_compile_shader`; neither helper acquires tools or compiles at
runtime. A LUSL recipe may name `defines`, the configuration values it lowers
with: `renderer_lit.lusl` serves the lit, clustered, surface, authored and debug
recipes this way, and `renderer_deferred_lighting.lusl` the deferred, Atmosphere
and skin resolves. Recipes preserve artifact names and shader layouts, including
`VertexMain`/`ShadowMain` for clustered shadows. The installed SDK
[scaling consumer](../../tests/sdk_consumer/renderer_scaling.cpp) demonstrates
this sequence without private renderer access.

Set `LitMaterialDescription::Clusters` to a borrowed `LightClusterDescription`;
`Lights`/`LightCount` provide up to 128 unique lights. Creation copies everything
before returning. Program/profile mismatch is rejected without publication.
`BuildLightClusters` supplies an allocation-free independent inspection API;
invalid input and count overflow preserve its output. Material reports include
all admitted normalized lights, written assignments and overflow cell counts.

The regular 8×8×8 grid has finite bounds in a rigidly transformed space. An
unjittered world-to-view transform gives view-space cells; identity gives
world-space cells. Columns must be orthonormal within 1e-5, bounds lie within
±1e6 meters, and extents are [0.01,2e6] meters. Unlike a projection-shaped or
logarithmic grid, these cells use linear XYZ intervals. Point/spot range spheres
intersect conservative cell AABBs; spots do not prune by cone, and directional
lights intersect every cell. A rounding margin protects tangencies. Assignment
never depends on opaque depth or normals, so it also covers painter recipients.

Each cell stores up to 32 ascending light indices in a fixed stride. Zero
terminates a partial list; byte 255 marks overflow. The renderer can encode an
exact 128-bit mask inside the same stride when an overflowing cell contains
fewer than all the admitted lights. A second byte of 255 identifies the mask,
which starts at the next RGBA8 texel and is traversed in ascending light order.
Older shaders still read the first byte and evaluate the full list. New shaders
do the same for older payloads, cells containing all lights, and samples outside
the box. The public `BuildLightClusters` inspection still returns the original
index-list payload. `Counts` and overflow counters describe compact-list capacity.
Empty cells skip direct evaluation.

The reference view evaluates all lights. `DirectLighting` evaluates that same
full list while retaining optimized geometry packets, isolating shading cost.
Thanks to Michal Drobot, [*Improved Culling for Tiled and Clustered Rendering*,
SIGGRAPH 2017, PDF pp. 15–18](https://www.activision.com/cdn/research/2017_Sig_Improved_Culling_final.pdf),
for flat bit arrays. The overflow encoding uses the existing 3D cell membership
and needs neither a depth-bin lookup nor subgroup operations.

The portable GPU representation is a 64×64 nearest-sampled RGBA8 index texture
(16 KiB), plus an 8800-byte fragment uniform containing the lights, existing
material/shadow terms and grid transform. It needs eight bindings, sixteen vertex
attributes and that uniform range. Unsupported profiles return Unsupported;
applications explicitly choose L4 instead. This CPU/texture implementation runs
on the existing raster backends, including WebGL 2, without requiring storage or
compute support. Materials own and retire the immutable grid texture and views
alongside their other bindings. Assignment is setup work, not a draw-time rebuild. Its reusable CPU workspace is
allocated only on first clustered material creation; ordinary L4 has no grid
workspace or GPU grid resources. Frequently changing light sets pay assignment
and immutable upload costs again, so this profile targets cached light sets.

Thanks to Ola Olsson, Markus Billeter and Ulf Assarsson,
[*Clustered Deferred and Forward Shading*, HPG 2012, pp. 87–96](https://research.chalmers.se/en/publication/161725),
for the spatial-grouping principle described in their abstract. Ludus uses a
bounded CPU-built regular grid, without their occupied-sample/normal clustering
or historical performance claims. The full-list fallback is a deliberate
correctness choice rather than the earlier proposed saturated eight-light list.

### Grouped visibility and authored LOD

Snapshots cache conservative unions for contiguous groups of sixteen opaque
objects. Rejected groups skip individual tests; fully inside groups admit their
members without further AABB tests. Intersecting groups and overlays retain
individual conservative classification. Input order and painter semantics remain
unchanged. Opaque sequences already ordered by material, uniform set and mesh
preserve source order and skip pairwise overlap searches. This includes
heterogeneous batches: every stable subrange sort would leave that sequence
unchanged. Unordered sequences retain conservative overlap constraints. Reference
views bypass visibility and packet optimization.
`ViewReport::CulledGroups` and `BoundsTests` expose the work saved. This fixed
hierarchy benefits spatially coherent source order; it is not a spatial index.

An opaque `SceneItem` may supply `LodGeometry`, `LodPixels` and `PreviousLod`.
The snapshot retains both exact mesh incarnations and unions their transformed
bounds. Lit alternatives need normals; compatible material and bake UV authoring
is the caller's responsibility. `ViewDescription::EnableLod`, physical
`LodWidth`/`LodHeight` and fractional `LodHysteresis` select by projected bounding-box
diameter. Near-plane intersections remain conservatively large. Feed
`SelectedLods` back by `SourceIds` when authoring the next snapshot, not by array
position. Shadow and reference views use full geometry. Automatic simplification,
streaming, spatial indexing and occlusion are outside this implementation.

Use conventional per-vertex UVs for these authored alternatives. The Infinite
head retessellation trial found that the tested shared volume mappings missed
either the projected texture-error budget or the per-vertex storage budget.
[Volume-encoded UV trial](../development/benchmark-scenes.md#compare-volume-encoded-uvs-after-retessellation)

### Correctness and measurement

The [shared SDK fixture](../../tests/sdk_consumer/l5_scene.h) contains 256 objects,
128 spatial lights, overflow and outside-grid variants. A mixed variant combines
directional, point and spot lights in descending `SourceId` order, overflows some
cells with part of the list and leaves half the image outside the grid. Native and browser pixels
compare clustered/optimized against full-list/direct images, with a nonblank
check and a brightness check requiring all 128 directional lights. Pixel-aligned
geometry avoids treating backend edge ownership differences as lighting error. Browser checks exercise WebGPU, WebGL 2, Auto and fallback, and LDR/HDR.
WebGPU and WebGL 2 draw 120 frames; Auto and fallback stop once their selected backend and image are checked. Unit tests check conservative boundary assignment, malformed input,
output preservation, grouped rejection and retained LOD selection.

Run physical-adapter measurements separately:

```sh
python scripts/benchmark-renderer \
  --executable out/build/<preset>/modules/graphics/renderer/ludus_renderer_render_tests \
  --backend metal --device "actual adapter and OS/driver" \
  --runs 3 --output out/renderer-benchmark
```

The harness checks paired images and reports three variants (clustered, direct reference, direct optimized), cold scene setup, warm view
preparation, recording, serialized completion/readback latency, median/p95/p99,
resolution, counters, known scene resource bytes and tool pins. GPU pass timestamps
are explicitly unavailable; completion/readback CPU latency is not GPU execution
time. The 640×360 fixtures are not an AAA scene benchmark or a frames-in-flight
throughput test. Known memory excludes driver/pipeline allocations, retired
versions and renderer CPU storage. These historical measurements used six meshes/eight materials/256 objects.
L5.1 removes those fixed ceilings; neither stage establishes full Sponza or
Staircase2 import or fidelity. Record adapter-specific results before choosing the clustered profile.

### Apple M5 measurement, October 11, 2026

[Raw measurements and source hashes](../assets/renderer/l5-apple-m5.json) record
three runs on an Apple M5 (8 GPU cores), Metal OS driver on macOS 26.6 (25G72),
640×360 LDR, eight warmup frames and 64 samples per variant per run. Values below
are medians of the three per-run medians/p95s. Host frequency/background work is
uncontrolled; these are serialized CPU-clock microfixture measurements, not GPU
pass timings or an FPS/production-scene claim.

| Fixture | Variant | Prepare median (µs) | Serialized median (ms) | Serialized p95 (ms) |
| --- | --- | ---: | ---: | ---: |
| localized | clustered | 64.2 | 5.064 | 5.339 |
| localized | direct-reference | 87.8 | 6.083 | 6.467 |
| localized | direct-optimized | 62.5 | 5.710 | 6.013 |
| overflow | clustered | 64.0 | 4.572 | 4.812 |
| overflow | direct-reference | 89.7 | 4.954 | 5.242 |
| overflow | direct-optimized | 61.1 | 4.553 | 4.774 |
| outside-grid | clustered | 65.3 | 5.710 | 5.944 |
| outside-grid | direct-reference | 87.7 | 6.083 | 6.382 |
| outside-grid | direct-optimized | 63.2 | 5.727 | 5.943 |

Localized clustering improves this workload versus direct lighting with the same
optimized geometry. Grouped visibility and homogeneous packet admission reduce
preparation cost versus the direct reference. Overflow offers no clustering
benefit and can add cost; outside-grid shading is effectively the full-list path.
The profile remains opt-in. Benchmark GPU bytes cover geometry, instances, light
uniform/index texture and scene target only; presentation/driver/retirement and
CPU workspace memory are excluded. Re-measure after changing lights every frame,
resolution, layout, backend or adapter before choosing a shipping configuration.

### Overflow mask GPU time, December 29, 2026

This opt-in case draws each fixture at 1920×1080 with the Slang original, which
evaluates the full list in an overflowing cell, and with the LUSL shader, which
reads the mask. It alternates 12 blocks of 20 frames for each shader in one
process and reads whole-frame GPU timestamps, so CPU work and readback are excluded:

```sh
ludus_renderer_render_tests "[.l5-gpu-timing]"
LUDUS_L5_TIMING_CONTROL=1 ludus_renderer_render_tests "[.l5-gpu-timing]"
```

The second command draws the Slang original against itself. Its median paired
differences on an Apple M5 (macOS 26.6), with other work on the computer, reached
0.63 ms, so smaller differences below are not a change.

| Fixture | Full list median / p95 (ms) | Mask median / p95 (ms) | Median paired difference (ms) |
| --- | ---: | ---: | ---: |
| localized | 15.02 / 19.87 | 8.05 / 13.66 | −6.24 |
| all-directional | 14.73 / 18.40 | 15.26 / 18.96 | +0.49 |
| outside-grid | 16.09 / 20.07 | 16.07 / 18.85 | −0.17 |
| mixed overflow | 15.91 / 19.09 | 14.86 / 19.24 | −1.67 |

The mask saves time where an overflowing cell excludes lights. All-directional
cells hold every light, so they store no mask. Samples outside the grid have no
cell and evaluate the full list with either shader: that cost comes from the
number of lights, and the mask does not add to it. Fit
the grid bounds to the receivers to avoid it. The two columns also differ in
shader compiler; the unchanged fixtures bound that effect.

### Overflow in the Editor and an installed SDK

The Editor test `[light-overflow]` saves a World whose floor and cube lie under 40
crowded lights, with 8 more in a far corner. It opens that World in the default
Raster viewport, raises one crowded light from 0.05 to 2 cd in Properties, saves,
then orbits the camera. At each of the three steps the clustered image equals
full-list shading within one display code, and at most 1 in 200 viewport pixels
differ from it by more than two. The lights cast no shadow maps, because the renderer fills
at most 64 shadow faces per submission and a still view would otherwise depend on
how many submissions it had drawn.

![The same lit cube and floor three times, with identical highlights and falloff](../assets/renderer/light-overflow-editor.png)

*The World after the light edit and camera move, on an Apple M5: the live viewport,
a clustered capture and a full-list capture. The edited light makes the bright circle
on the right; it and the falloff across the floor match in all three.*

With `LUDUS_LIGHT_OVERFLOW_OUTPUT` naming an existing directory, the test also writes
the World, its Play package, a Raster graph authored in the Editor and the compared
images. `tests/sdk_consumer/light_overflow` cooks that graph with an installed SDK and
draws the World with clustered lights and with the full list:

```sh
mkdir -p out/light-overflow out/light-overflow-run/clustered out/light-overflow-run/full-list
LUDUS_LIGHT_OVERFLOW_OUTPUT=$PWD/out/light-overflow ludus_editor_tests "[light-overflow]"
cmake -S tests/sdk_consumer/light_overflow -B out/sdk-light-overflow -G Ninja \
  -DCMAKE_PREFIX_PATH="$PWD/out/install/macos-clang-development;$PWD/out/conan/macos-clang-development" \
  -DLUDUS_LIGHT_OVERFLOW_GRAPH=$PWD/out/light-overflow/graphs/Main/main.lushader.json
cmake --build out/sdk-light-overflow
cd out/light-overflow-run
../sdk-light-overflow/light_overflow ../light-overflow ../sdk-light-overflow authored.lurgrt
```

Pass the compiler, sysroot and shader-tool options that `scripts/ci/macos_native.py`
uses for the other consumers. On an Apple M5, 119 of the 512 cells overflowed and no
channel of the two 640×480 frames differed by more than one code. Two Raster packages
cooked before masks existed drew the same World with the same result and no
migration. Each variant also writes `timings.json` with per-pass GPU timestamps.
Those runs are not paired: a package that ignores masks measured 1.35 ms in one
variant and 3.05 ms in the other as the GPU clock changed, so use the paired
measurement above to judge cost.

## L5.1: budgeted scene capacity

Renderer initialization accepts copied `Limits`, preserving the six-mesh,
eight-material and 256-object compatibility defaults. All registry kinds are
configurable: meshes, snapshots, prepared views, presentations, material programs,
material versions and shadow atlases. `GetConfiguredLimits()` returns the selected
counts; static `GetLimits()` returns defaults. Counts are positive and below
UINT32_MAX, with checked counter/size bounds. `Objects` must fit the enabled RHI
`DrawsPerFrame`; an incompatible request returns `Unsupported`.

Registry arrays, each snapshot's items/groups, each view's packets and reusable
visibility/sort/instance workspaces are reserved exactly once at initialization.
Their addresses remain stable, and preparation reuses CPU workspace without
pool growth. `Limits::HostBytes` covers State, reserved metadata/workspaces and
optional lazily allocated cluster scratch. `GetHostBytes()` reports requested
reserved bytes, excluding allocator overhead, transient mesh upload conversion,
RT1's separately budgeted retained data, RHI resources and driver allocations.
Invalid counts return `InvalidDescription`; checked size overflow or budget
exhaustion returns `CapacityExceeded`; allocation failure returns `OutOfMemory`.
Failed initialization remains uninitialized. Reset releases the reservations.

These are maximum renderer incarnations, not GPU resource reservations. Detached
versions still consume slots while snapshots/views/captures retain them. Renderer
slot recycling advances generations; RHI separately retains submitted resource
uses through completion. Other RHI consumers, shader variants, simultaneous views,
materials, shadows and replacement versions consume the independently configured
RHI counts/bytes. Increasing renderer capacities alone cannot promise that every
resource combination fits.

For example, configure device storage before startup and pass renderer limits
after the device is Ready (shader descriptions come from the installed cooker):

```cpp
rhi::DeviceDescription deviceDescription;
deviceDescription.Storage.ResourcesPerKind = 512;
deviceDescription.Storage.DrawsPerFrame = 2048;
deviceDescription.Storage.DrawsPerPlan = 2048;
deviceDescription.Storage.RayResourcesPerKind = 256;
deviceDescription.Storage.RayInstances = 2048;
// CreateDevice(..., deviceDescription, device, surface), then poll startup.
rr::Limits limits;
limits.Meshes = 128;
limits.Materials = 128;
limits.Objects = 2048;
limits.HostBytes = usize{64} * 1024 * 1024;
// renderer.Initialize(device, flatVertex, flatFragment, limits).
```

`ViewReport` counts cover the entire view. Inline `SourceIds`/`SelectedLods` hold
only the first `Reported = min(Visible, 256)` entries. For full diagnostics, supply
optional borrowed `SourceIdOutput`/`SelectedLodOutput` arrays and `DetailCapacity`
through the input report. Either requested array must accommodate every visible
object; insufficient capacity fails before GPU resource publication. Preparation
failure preserves the report and output arrays. Successful output follows actual
packet/instance order, including source-order reference views and LOD selections.

RT1 retains an explicitly budgeted dynamic instance table instead of 256 embedded
entries. Native RT0 uses R6's stable host-budgeted pages for all ray resource kinds,
with `StorageLimits::RayResourcesPerKind` independent of general raster counts.
`StorageLimits::RayInstances` requests the TLAS ceiling; query
`RayCapabilities::MaxInstances` after startup for the enabled backend limit.
Vulkan also bounds the returned instance identity to its 24-bit custom-index field.
Structure/input/opacity/scratch bytes still require explicit per-resource ray
budgets. Default counts, 4096-ray batches and native per-buffer limits are retained.
No dynamic AS update/refit, scene ingestion, material expansion or virtual residency
is added by this capacity milestone.

Validation covers 20 meshes, 16 material versions, a 513-object snapshot with a
partial final culling group, full-order diagnostics, exhaustion/output preservation,
detached retention, stale handles and recovery. An RT1 CPU capture shades instance
512 after owners detach. Native RT0 tests retain 72 distinct BLAS geometries in a
513-instance TLAS, verify instance identities 0/64/512 and release dependencies
only after the batch retires. Counts establish capacity and lifetime correctness,
not full-scene fidelity or performance.

## Owners and module shape

```text
Game/World/Editor adapters     UI layout       GameplayCamera        Text CPU
             \                   |                  |                  /
              +------ immutable scene, view and overlay inputs ------+
                                      |
                            GraphicsRenderer
                     extraction-free packets and effects
                                      |
                            GraphicsDevice
                   pass plans, frame storage, uploads
                                      |
                              GraphicsRhi
                native objects, accepted uses, completion
                                      |
                     Vulkan / Metal / WebGPU / WebGL 2
```

This diagram is data flow, not permission for RHI to depend on gameplay.
Renderer receives ordinary values and resource leases through application
adapters. GameplayCamera and Text remain independent CPU owners. Start with one
renderer instance per device, multiple views and one owner thread. Proposed
`modules/graphics/renderer/include/ludus/graphics/renderer/` contains small scene,
view, material, debug and frame contracts; private tables, pass implementations,
shader bindings and caches stay in `src/internal/`. Native completion/retirement
remains in RHI and is serviced through GDI; never duplicate its handle registry.

Use ordinary functions and a few private records. Do not add a polymorphic
renderable per object, a public pass class per effect, or a universal render
command bytecode. Pass implementations accept their concrete data and emit RHI
encoder work. The first implementation can record serially; native parallel
recording is an optional private optimization with completion-scoped pools.

Following Donald Revie's separation of representation and rendering context
(*GPU Pro 3*, V.4, sections 4.4–4.8), store complete pass inputs rather than a
mutable global context stack. Material packages explicitly name legal depth,
shadow, color and debug variants. Resolve parameters at cook/load, and bound
variant combinations before admission. Thanks to Revie for this distinction and
the account of configuration/optimization costs; the [review](renderer-systems-gems-review.md)
explains why Ludus does not adopt his general object/XML pipeline.

### Required RHI/GDI extensions

| Needed contract | Owner and migration boundary |
| --- | --- |
| Clear depth, compare/cull state, viewport and scissor | RHI explicit raster state alongside the unchanged R1 compatibility behavior |
| Color/depth attachment views, pass begin/end and resolve intent | RHI encoders; GDI declares uses/imports and preserves shared-target rectangles |
| Scheduled range uploads, mutable instance/constants and R8/mip sampling | RHI validates operations; GDI owns tickets, bounded staging and readiness |
| Reflection/layout growth and ready pipeline requests | Shader tools validate targets; GDI caches/prewarms; Renderer chooses material variants |
| Compute/storage and indirect operations | Independently negotiated RHI capabilities; Renderer has an authored direct/CPU alternative |
| Acceleration-structure descriptions/builds, shader query support and exact retained versions | Optional RHI extension; GDI declares build/read/scratch hazards; Renderer owns ray-scene selection and transport |

Each extension requires native and browser evidence under the pinned toolchains,
including explicit unsupported results for optional features.
Do not increase current R1 limits globally as an incidental renderer refactor.
Keep first consumers within existing limits or explicitly fail their requested
profile. Detailed retention, state and submission rules remain owned by
[RHI/GDI](rhi-gdi.md#resource-and-command-contracts).

## Frame contract and concurrency

1. Service completions, pending resource/pipeline validation and bounded uploads.
2. Admit complete resource candidates at the frame boundary. Acquire exact
   resource versions for this frame; incomplete candidates retain the old version.
3. Accept immutable scene, view and overlay snapshots. Validate identity, ranges,
   finite values and configured capacities before publication.
4. Build render views, CPU visibility/LOD and draw lists from those values.
5. Resolve ready pipelines/bindings and select declared effect variants.
6. Build ordered passes; GDI validates declared subresource uses and plans imports.
7. Record/submit through one RHI owner. On acceptance, transfer retained uses to
   its authoritative ledger; on failure discard unsubmitted reservations safely.
8. Commit temporal state only for accepted render work under the view's policy.
   Presentation outcome is tracked separately; skipped acquisition does not
   advance rendered history. Recycle frame storage only after all CPU and GPU users.

Inputs are copied into owned bounded storage before a submission API returns,
unless it explicitly accepts a transferable lease. Worker tasks receive disjoint
packet ranges and exact leases; their joins are CPU readiness, not GPU retirement.
No callback borrows an application's stack or addresses into a mutable world.
The render snapshot can contain interpolated transforms while simulation remains
fixed-tick. Avoid a dedicated render thread initially: measure extraction,
recording, joins, memory and input-to-display latency before adding buffering.

Creation requires a null output. Invalid description/handle, unsupported feature,
not-ready input, out-of-memory, budget exhaustion and device loss are distinct
outcomes. Failed admission preserves outputs and the previously usable version.
Bounded diagnostics carry source/view/object/pass IDs. Optional debug geometry
may be dropped with a counter; essential scene work must not silently disappear
because a packet buffer overflowed. A frame admission failure returns a status
and preserves the last valid presentation where the surface permits it.

## Primitive submission, visibility and batching

Use a persistent mesh resource plus frame-local instance data. A mesh owns
immutable vertex/index chunks, vertex layout, topology, bounds, submesh ranges
and LOD metadata. A scene item supplies mesh/version, submesh, material/version,
current/previous transform, visibility flags, stable object ID and sort layer.
Visibility flags describe policy; they must not expose native render state.
Large world positions use `float64`; convert to checked origin-relative
`float32` per view. Singular normal transforms, NaNs and unrepresentable bounds
are explicit invalid inputs, with a diagnostic and documented fallback.

Build dense arrays, reuse reserved capacity and keep authoring names out of hot
packets. Initially perform scalar conservative frustum/bounds tests and authored
screen-size LOD with hysteresis. Add spatial indexing, SIMD and occlusion only
after measured need. Animated/deformed bounds must conservatively contain the
posed geometry; delayed visibility must never hide a newly visible object.
Shadow visibility is computed for the light's view independently of main-view
visibility. Streaming hints use visibility but never synchronously load in culling.

Sort opaque packets by pass, coarse depth bucket, pipeline, binding/material,
mesh and stable source ordinal. Compare depth-first versus state-first sorting
on actual scenes; no hardcoded bit allocation establishes an optimal key.
All key collisions resolve with explicit record comparisons. Masked geometry
preserves coverage rules across depth/shadow/color variants. Transparent 3D draws
use stable back-to-front bounds depth with explicit layer overrides; intersecting
surfaces have documented approximation limits. UI and 2D overlays preserve
painter order and merge only adjacent compatible packets.

Instance adjacent draws only when mesh/submesh, layout, pipeline, bindings,
pass state, scissors and blend semantics agree. Instance range limits and
transform handedness/cull mode must be honored. Mesh-local indices and deliberate
buffer slices preserve R1's zero base-vertex/first-instance portable contract;
later native paths may use capabilities without changing scene identity.

Transient triangles/quads use a reserved upload allocator with checked sizes and
per-frame quotas. Persistent terrain, sprites and dynamic meshes use the same
packet path, with geometry preparation in their owners. No per-line/per-glyph
resource creation or virtual call. GPU culling/indirect draws later consume the
same logical scene records and expose the same source IDs; direct CPU rendering
remains available as a comparison mode.

## Views, viewports and virtual screens

Keep these concepts distinct:

| Concept | Meaning and lifetime |
| --- | --- |
| `ViewId` | Renderer-owned stable identity plus generation; one logical output's settings/history |
| Camera sample | Pose/lens input for this frame, not a render target or GPU owner |
| Physical target | Surface image borrowed for the acquired frame, or an owned offscreen texture version |
| Viewport | Top-left physical pixel rectangle and explicit canonical depth range |
| Scissor | Intersection of drawable bounds and clipping rectangles; empty is a no-op |
| Virtual screen | Authored logical extent and fit/fill/stretch/integer-fit policy mapped into a physical viewport |
| Render extent | Shading resolution, optionally scaled independently of presentation/overlay resolution |

Resolve against the **actual acquired extent**, not a requested window size.
Use one mapping for drawing and pointer coordinates: translate to viewport,
subtract fit offsets, divide by scale; reject letterbox bars unless the caller
requests clamping. Keep logical UI units, physical pixels, texture texels and
world units explicit. Round viewport edges once with checked integer arithmetic;
derive neighboring split-screen edges from shared boundaries to avoid cracks.
Scissors use consistent half-open bounds. DPI is input to the logical/physical
mapping and glyph raster size, not a second hidden multiplier.

For logical extent `(Lw,Lh)` and physical viewport `(x,y,W,H)`, fit uses
`s = min(W/Lw,H/Lh)` and centered offset `((W-s*Lw)/2,(H-s*Lh)/2)`.
Map logical point `p` to `(x,y) + offset + s*p`; invert that same mapping for
pointer input. Validate positive finite dimensions before division. Fill uses
the maximum scale; stretch has separate axis scales. The mapping record retains
the final rounded content rectangle so drawing, clipping and hit tests agree.

Zero-sized or hidden views skip work without allocating histories. Fit preserves
aspect with bars; fill crops; stretch is explicit. Integer-fit uses the largest
whole-number scale that fits; when none fits, select fractional fit and expose
that fallback in the mapping record. In a shared target, each view owns a rectangle;
load/store/clear semantics must preserve neighbors. Whole-attachment clears may
not masquerade as per-view clears. Compose offscreen views when scissored clears
or distinct lighting/extents cannot be supported correctly in one pass.

The renderer owns unjittered matrices for culling/picking and jittered matrices
for temporal shading. Use right-handed +Y-up/-Z-forward math, reverse-Z `[0,1]`
after the explicit RHI extension, and per-backend viewport/depth conversion.
History keys include ViewId generation, render extent, projection convention,
origin epoch and effect/layout revision. Reset on camera cuts, restart, incompatible
resize/projection changes and failed history production. Origin rebasing requires
consistent current/previous transforms or reset; it is not a camera teleport.
Dynamic resolution never changes simulation aim or logical UI coordinates.

## Textures, surfaces and GPU memory

Use three separate owners: content texture versions, GDI-managed transient
attachments, and RHI-borrowed acquired surface images. A surface is not an asset.
Texture descriptors declare dimension, format/encoding, extent, mips, layers,
samples and legal usage. Texture views name checked subresource ranges and
compatible interpretation; sampler state is independent. Reject unsupported
combinations before frame recording using per-format capability matrices.

Offline cooking generates semantic mips: color in linear light, normal-map
renormalization, mask coverage preservation where requested, and separate data
texture treatment. Choose compression per target profile, with a verified
uncompressed variant; a backend name never guarantees a codec. Streaming publishes
only initialized mip ranges with legal sampling clamps and exact immutable
binding snapshots. Begin with whole-texture replacement; partial uploads need
RHI range hazards and a residency protocol before they become a feature.

GDI upload tickets distinguish copied source ownership, scheduled destination
work and sampling readiness. Caller bytes may be freed only under that declared
source contract; staging ranges live through their backend consumption obligation.
Budget upload bytes/work per frame and apply backpressure. Never block rendering
on disk, synchronous readback or device-idle to make routine updates convenient.

Separate logical release, CPU lease release, submitted completion and physical
memory retirement. Descriptors/atlas regions cannot be reused while earlier
packets reference them. Report live, pending-upload, transient, cached and
pending-retirement bytes separately. Budgets include temporary old/new overlap
during hot reload, aligned storage and multiple frames in flight.

Start with transient pooling by exact compatible descriptor and completion proof.
Attachment aliasing is a later native path whose lifetime overlap and memory
requirements are validated; distinct WebGPU textures are not promised physical
aliasing. Histories and cached shadows are persistent imports. Every pass states
load/clear/discard and store/resolve intent, resource ranges and readers/writers.
GDI compiles those uses in the author's order; RHI commits state only on accepted
submissions. Undefined transient contents cannot be sampled.

Arseny Kapoulkine's *GPU Zen 2* article 4, sections 4.4–4.6, reinforces this
ordered plan and explicit attachment intent. Thanks for the pipeline/attachment
tradeoffs: precreate the legal material states, and use pass-integrated resolve
when supported and sufficient. A streamed destination enters the pass plan with
a readiness dependency; streaming scheduling itself remains a GDI service.
Ludus does not infer safety from a discard hint or assume all GPUs benefit equally.

Resize creates complete replacement target sets, publishes at a boundary and
retires old sets after use. On device loss invalidate all GPU incarnations and
history, keep recreatable CPU descriptions, and explicitly restart/rebuild.
Use fallback textures/materials only if ready and compatible. An invalid shader
or surface cannot trigger an undocumented backend switch.

### View-dependent ocean rendering

Consider a bounded raster prototype when a 3D World needs moving water across
the horizon. Thanks to **Huw Bowles, Daniel Zimmermann, Chino Noris and Beibei
Wang**, *Crest: Novel Ocean Rendering Techniques in an Open Source Framework*,
SIGGRAPH 2017, slides 7–25 and 27–33, for matching nested displacement textures
to camera-centered mesh rings and using one blend weight for the mesh and the
sampled shape at each transition. Filter out wavelengths each level cannot
resolve. Keep these moving grids in the renderer's per-view state. World water
level and gameplay queries should stay independent of camera position and LOD.
[SIGGRAPH course slides](https://www.advances.realtimerendering.com/s2017/Ocean_SIGGRAPH17_Final.pptx)

Start with a fixed grid rendering the same waves as a control. Compare it with
snapped, morphing rings at matched near-field detail. Sweep across tile edges,
altitude scale changes and grazing horizon views. Record visible seams, shape
or normal discontinuities, CPU/GPU frame time and peak GPU memory. An initial
prototype can evaluate waves analytically on the mesh. If a measured workload
needs textures, exercise the ordered raster graph with a render-to-texture pass
and subsequent vertex-stage sampling on the target. The compute storage texture
profile remains [R12b follow-up work](rhi-gdi.md#follow-up-milestones-r6r17).

The [Terrain tool](terrain.md#add-terrain) already generates a river mesh from
the terrain recipe and publishes it with the selected World. For an ocean tool,
first prove that the same authored sea level and wave settings work in a
standalone raster scene. Then verify viewport navigation, resize and failed
reload behavior, followed by Play and an installed-SDK build on the chosen
target. The [terrain LOD roadmap](terrain.md#performance-and-delivery-gates)
and [Drift's top-down water](drift-game-integration.md#filter-cosmetic-ripples-by-pixel-footprint)
have their own baselines.

Crest's depth-peeling example is a separate experiment for views that cross
multiple water surfaces. The one- and five-layer images in slides 55–56 show
why rear surfaces affect the water path length. Revisit it with a named scene
requiring that effect and a layer budget measured against the existing ordered
raster path. The slide 69 measurement is for a 720p GTX 980M setup.

## Materials, shaders and pipeline control

The [render graph architecture](render-graph-authoring.md) owns reusable
graph/function/resource nodes, camera output routes, scene coverage,
author-declared compilation configurations, shared schemas, incremental builds
and editor/reload integration. See its
[execution boundary](render-graph-authoring.md#logical-resource-uses-and-submitted-work)
for the relationship between the offline plan, cooked profiles and RHI.
Users can consume selected graph outputs; this never synthesizes shader variants.
Depth-only rendering requires an authored technique preserving geometry/coverage.

The [material system design](#material-system-design) defines World assignments,
material interfaces and execution requirements.

Retain Ludus's pinned Slang/tool chain and SPIR-V, MSL, WGSL and GLSL ES artifacts.
Cook explicit reflection with numeric bindings, stage interfaces, parameter
offsets, matrix packing, sizes and alignment. Validate each emitted target;
equal total buffer sizes do not prove matching members. CPU constants use
generated serialization/packing at the boundary rather than accidental C++
struct layout. Shader source/artifact hashes and compiler/schema versions belong
in the cooked package; unsupported profiles reject cooking or select authored
variants, never silently omit fields.

View/Material/Draw are update-frequency conventions, not a promise of three
physical descriptor groups on the present R1 interface. Map logical data to each
profile's verified layout. Cache immutable binding snapshots, allocate dynamic
constants from aligned completion-scoped storage, and intern compatible layout
identities through GDI rather than relying on structurally similar handles.

### Render pipeline and pass resources

Proposed, November 2026. A project can reuse a pass definition across graphs and
run it with different inputs. Its invocations should share a prepared pipeline
when their device state matches. Today `RenderGraphActivation` stages an
immutable package and retains the active graph until the candidate is ready.
Most graph programs still create their own shader, layout and pipeline handles
during preparation. RHI's raster `RequestPipeline` coalesces requests that
already share exact shader and layout handles. Two graph generations can
therefore prepare the same device state separately. The bilinear upscale pass is
the first migrated exception; see
[First migration and acceptance](#first-migration-and-acceptance).

| Resource or instance | Identity and owner |
| --- | --- |
| Pass definition | A reusable authored node or subgraph and its typed interface, declared resource use and admitted pipeline recipes. The graph library owns its stable ID within its authoring scope. A cooked package pins the definition revision and its dependencies. |
| Pipeline recipe | An immutable description of admitted shader stages, layout and fixed state. The package owns the portable recipe and its provenance. Several definitions or invocations can reference the same recipe. |
| Prepared pipeline | A device-session resource for one compatible recipe. Renderer selects the recipe, GDI manages acquisition and prewarming through the existing RHI services, and RHI owns the native handle and retirement. |
| Pass invocation | The graph instance owns input bindings, targets, dynamic values and any persistent history. The frame uses the exact prepared pipeline and resource versions selected for that invocation. |

Use the existing graph library and package closure to publish reusable
definitions. Give references a source identity and an exact cooked revision.
A copied invocation can keep the same definition while changing its port
bindings. An edited definition produces a new revision. A compatible new
definition revision can retain the same pipeline. Graph order, attachment
load/store operations and the declared uses remain part of the
[graph contract](render-graph-authoring.md#pipeline-readiness-and-execution).

#### Pipeline identity and reuse

- Within a device session, reuse immutable stages by their validated target
  artifact, entry point and interface metadata, and layouts by their complete
  binding contract. Hashes may find candidates. Compare the canonical
  descriptions before sharing and retain the exact RHI incarnations. Distinct
  authored names can resolve to the same device state.
- Resolve recipes against the target compatibility contract before requesting
  a pipeline. Include stage and layout incarnations, vertex interface,
  topology, fixed raster/depth/stencil/blend state, ordered attachment
  formats, sample count and any admitted specialization. Compute and ray
  recipes carry their own stage, layout and fixed state contracts. Dynamic
  values such as camera constants, attachment handles, and an extent-only
  resize stay with the invocation unless a recipe explicitly specializes on
  one of them.
- RHI raster requests compare the explicit color format sequence, sample count
  and stencil enablement. When stencil is enabled, both faces, both masks and
  the reference participate in equality. The initial graph migration uses the
  existing single-sample portable raster contract. Sharing for compute and ray
  pipelines requires their own RHI qualification.

The #1313 request-order qualification passed on 2026-12-03 with a physical Intel
UHD 620 (PCI `8086:3ea0`), Ubuntu 26.04.1, Mesa 26.0.8 and Clang/LLD 23.1.4.
The Development source build used warnings as errors. The reference-backend
compatibility matrix now checks both request orders for attachment count,
ordered formats, sample count, alpha-to-coverage and enabled stencil state,
including both faces' operations, masks and reference. Together with the
equivalent-request lifetime control, it passed 677 assertions in two cases.

The native
[`[pipeline-request]` case](../../modules/graphics/rhi/tests/raster_pipeline_request_tests.cpp)
uses the same shaders and layout with reversed RGBA8 Unorm/sRGB attachment
sequences. In each request order it creates exactly two native pipelines and
shares an identical third request. It releases the first request after graph
draw acceptance, verifies the other request remains usable, and releases each
last request before submitting its retained graph. All four draws complete;
their complete 8 × 8 Unorm readbacks match independently specified yellow/cyan
outputs. Both output locations are checked as the Unorm attachment moves between
them. Native residency returns to zero after completion. This case passed 178
assertions with no skips; the existing physical MRT/stencil image control also
passed.

An isolated fault build omitted only the ordered-format comparison. Both native
request orders failed the creation-count assertion (`1` instead of `2`); the
reference matrix rejected the omission for attachment order and format in both
orders. The production implementation was unchanged, and both clean binaries
passed again after the control. This qualifies the Vulkan request-order and
retained-draw path. Other compatibility fields have reference-matrix evidence;
this record does not claim a physical per-field matrix, other native backends,
or combined batch/promotion qualification.

#### Acquisition, activation and release

1. During graph preparation, resolve the required recipes for the selected
   configuration and target. Request each distinct recipe once per owning
   generation and keep its lease for as long as any invocation can record
   with it. Prioritize required requests over speculative prewarm. Use the
   existing owner-thread polling and backend creation path. A native driver
   call can still take time, so measure preparation separately from recording.
2. Treat pending, ready and failed as explicit outcomes. Publish the complete
   candidate with the existing activation transaction only after all required
   pipelines, compatible bindings and other prerequisites are ready. Keep the
   last drawable generation during preparation or failure. An optional
   invocation can use an explicitly authored compatible ready alternative.
   Report the requested recipe, outcome and available repair at the owning pass.
3. Record using the resolved handles. A candidate that changes only invocation
   values can reuse the current pipeline. If a shader, layout or fixed state
   changes, acquire the new dependencies before releasing the active leases.
   Release a cancelled candidate's requests and reject stale completions by
   device session and generation. Accepted work retains the retired pipeline
   through the RHI completion ledger. Device loss invalidates prepared
   handles, while the cooked definitions and recipes remain available to
   prepare for the replacement device.

Track unique recipes, outstanding requests and live pipeline records
separately. Budget active, preparing and retired records that still occupy
capacity. Apply the existing RHI quotas and drop speculative requests before
rejecting required preparation for capacity. A warm lease pins a ready
pipeline. The final release removes its shared request entry, with physical
retirement governed by RHI. Measure reuse before retaining an idle working
set. Any future persistent driver cache is a device/driver-qualified
accelerator. Its absence or rejection falls back to ordinary preparation.

#### First-use fallback decision

Thanks to JMC47 and MayImilae for documenting Dolphin's hybrid mode in
[*Ubershaders: A Ridiculous Solution to an Impossible Problem*](https://dolphin-emu.org/blog/2017/07/30/ubershaders/)
(Dolphin Emulator, July 2017, “Hybrid Mode Ubershaders” and “Shader Variant
Generation”). Dolphin discovers guest GPU state at draw time. Its already
compiled interpreter renders that state while a specialized shader prepares.
The article reports higher GPU cost for the interpreter and driver stalls when
fixed blend or depth state still requires a new native pipeline.

Ludus can enumerate required recipes from the selected cooked configuration.
Prewarm those recipes and retain the active graph through replacement. The
[native reload pixel regression](../development/render-graph-authoring.md#benchmark-and-acceptance)
exercises drawing while replacement preparation is pending. The first drawable
graph still depends on its own required pipelines. Defer a hybrid shader until a
representative cold run attributes a first-draw or frame-time spike to a required
native pipeline. Measure request-to-ready latency and owner-thread frame-time
tails separately on the affected backend. Any prototype needs a ready pipeline
for the full attachment and fixed-state contract, equivalent pixels and pass
side effects, and a measured GPU cost while the specialization prepares.

#### First migration and acceptance

Start with the existing built-in bilinear pass. It currently creates shader,
layout and pipeline handles in `RenderGraphUpscaleProgram`. Share its immutable
program dependencies and acquire the compatible raster pipeline through the
request service. Keep per-invocation input bindings and outputs with their
graph. Exercise two instances of the same pass and an overlapping active and
candidate generation. Verify one backend creation for matching state, distinct
requests for incompatible target contracts, and no new pipeline request on a
compatible resize or input rebind. Compare output with the current pass, cancel
a pending replacement and retire a released pipeline while an accepted frame
still references it. Use existing native and browser raster fixtures to
qualify the profile. Record creation counts and preparation time separately
from frame time. Before widening reuse, test inequality for every newly
admitted field that affects compatibility or rendering.

**Status** Implemented for the bilinear pilot (issue 1307). A
`RenderGraphProgramCache` bound to one device owns the pass's vertex and
fragment stages, binding layout, linear sampler and full-target quad. Graphs
lease a dependency set by the complete canonical description of the composite
stages: the stage, every target artifact and entry point, reflected inputs,
bindings, uniform members and GLSL ES names. Pointers and hashes never select a
set. The native-preparation hint is excluded because it does not change device
state. Each graph then owns one `rhi::RequestPipeline` request per target it
draws. Equal shader and layout incarnations and fixed state therefore share one
native pipeline, while the surface and RGBA8 targets keep distinct pipelines.
Source views and binding sets stay with the graph's scene. A resize or input
rebind recreates only those and issues no pipeline request.

`RenderGraphActivation` owns one cache shared by its active and candidate
generations. A graph initialized without a cache gets a private one, so separate
hosts keep their previous isolation. Pipeline acquisition stays inside
preparation, and the existing activation transaction publishes the candidate.
A cancelled candidate releases its request; when it was the only owner, the
queued native creation is dropped. The final lease destroys a dependency set.
RHI retires pipelines and shaders still referenced by accepted frames only after
completion. No idle set is retained. `RenderGraphPipelineReport::Upscale`
reports each graph's requests, shared requests and preparation seconds
separately from frame time, and `RenderGraphProgramCacheReport` counts created
and shared dependency sets. Reference-backend tests cover sharing, distinct
targets, resize and rebind reuse, cancellation and in-flight retirement. A
native pixel test compares the shared graphs with an unshared graph. The
installed-SDK consumer `tests/sdk_consumer/render_graph_bilinear.cpp` repeats
that comparison through the public API on Metal and Vulkan and, in Chromium,
on WebGPU (`render-graph-bilinear-browser-test.mjs`). Each run compares every
exported byte of the shared graphs with the unshared graph on the same
backend. It does not compare bytes across backends. Other renderer-owned
programs keep their direct creation.

Thanks to Oleksandr Drazhevskyi for separating logical resources from their
backend objects, Sebastian Aaltonen for preparing pipeline state outside the
draw loop, and Nicolas Lopez and Michel Bouchard for describing the ownership
costs of registering packaged passes. The
[reference review](renderer-systems-gems-review.md#render-pipeline-resource-management-follow-up)
records the evidence and its application here.

## Material system design

**Status** Proposed. The current scene path resolves material IDs into an
indexed table of built-in models. This design extends that boundary to
project-defined materials and pass requirements. The
[shared scene shader contract](shared-scene-shader-contract.md#surface-and-material-values)
describes the current shader inputs.

### Definitions, instances and World bindings

A **material definition** is versioned project content. It describes typed
parameter expressions, scattering and layer composition, output interfaces and
dependencies. Its parameter schema records stable field identities, defaults,
units, valid ranges and texture semantics. Engine-provided definitions use the
same asset model as project definitions.

A **material instance** references a definition and supplies parameter and
texture overrides. Changing those values produces an immutable instance
revision. Editing composition produces a definition revision. A prepared
instance pins the exact revisions of its definition and dependencies.

A **material binding** assigns a logical instance ID to a durable mesh slot.
World owns assignments and overrides. A mesh supplies slot identities and
default assignments. An object can override a slot without changing other
users of the mesh. The renderer resolves each draw and surface hit to a compact
material handle valid for its prepared scene generation. Persist logical IDs
and slot identities according to the
[content contract](content-resources.md#typed-source-materials-luscn-v7).

Resources owns content revisions and leases. Renderer owns preparation, GPU
bindings, pipeline compatibility and retirement. World and material assets
carry neither backend bindings nor graph pass identities. The editor owns
drafts and undo through the existing document history.

### Composition and programmable operations

Parameter expressions compute values such as color, roughness and texture
coordinates. A **Mix** combines scattering responses with a declared
weighting rule. A **Layer** models ordered interfaces and any intervening
medium, including attenuation and internal reflection. Each composition
operation owns matching evaluation and sampling semantics. Begin with the
existing [coated-diffuse model](#non-scattering-coated-diffuse-reference) as
the first layer operation.

The baseline to prototype is a bounded typed program for parameter expressions
and closure records for scattering. Validate types, graph cycles, operation
versions and resource requirements before execution. The format owns admission
limits for instruction count, closure storage, nesting and scratch. Measure
those limits and execution cost on representative targets before freezing the
representation. CPU and GPU reference evaluators consume the same declared
semantics. Optimized lowering can use a different physical representation
with parity evidence.

A new instance or a supported composition can enter a live World as data.
The shader package supplies the set of executable operations. A new custom
operation requires a compatible implementation package before use. Material
programmers can supply namespaced, versioned operations with typed inputs,
resources, supported interfaces and sampling contracts. Technical artists can
compose those operations and expose instance controls. Operations used for
reference transport follow the [CPU and GPU acceptance
contract](#cpu-and-gpu-reference-implementation-requirement).

Use the existing shader cooker to validate target artifacts and include
operation implementations in a finite package. Runtime dispatch belongs to
Renderer. An explicit specialized technique can bind an implementation during
cooking. Parameter values, instance counts and ordinary compositions expressed
in the data representation do not create shader variants. Any authored static
specializations count toward the existing shader and pipeline budgets.

### Interfaces and pass requirements

Material authors own surface behavior. Render graph authors own passes,
traversal, lighting, sampling strategy, MIS, reuse and outputs. A general pass
declares the material interfaces and guarantees it needs. A specialized pass
can declare a named extension interface or an exact implementation when the
technique or experiment requires it.

| Interface | Contract |
| --- | --- |
| Coverage | Evaluate surface presence consistently for color, depth, closest-hit and shadow queries under the profile's declared sampling policy. |
| Emission | Evaluate emitted radiance at a point and direction. Expose conservative emissive participation for emitter discovery. A light-sampling strategy declares any additional sampling or power-estimation requirements. |
| Local surface scattering | Evaluate and sample reflection and transmission at the hit, with declared density and random-address semantics. |
| Subsurface scattering | Sample transport to another surface point, with explicit geometry queries, distance units and density measures. |
| Medium boundary | Describe any supported interior and exterior transitions. |

Absence has defined semantics where appropriate. For example, a missing emission
output emits zero radiance. A missing required scattering interface is a
coverage failure.

A local scattering sample reports its outcome, direction, event kind, measure
and complete continuation weight. The contract distinguishes continuous
directional density, delta probability mass and any estimated density for MIS.
A null event retains its probability mass. An integrator uses the returned
weight directly. Address material randomness from the caller's path event so
internal work cannot shift later transport dimensions.

Declare guarantees at the level an estimator actually consumes. A reuse pass
can require replayable sampling or a particular directional density contract.
Renderer checks those requirements against the assigned material before
activation. For example, a graph that cannot consume an internal-walk weight
can report its sampling requirement for any incompatible closure. It needs
no test for the coated-diffuse model by name.

The [scene format](../../modules/content/scene_format/include/ludus/content/scene_format/material.h)
owns this vocabulary. Each material reports a mask of capabilities: continuous
reflection, a fixed three-value sampler, transmission, an internal walk and
delta events. A built-in model reports what it guarantees for every parameter
value. A project BRDF adds the fixed-dimension sampler only when it declares
one. A `MaterialRequirement` lists the capabilities a pass requires and the ones
it cannot consume. The fixed-dimension reflection requirement of
Rao-Blackwellized Metropolis requires continuous reflection and the fixed
sampler, and excludes transmission, internal walks and delta events. The scene
packer tests every assigned material against it. `RequireSceneBsdf` reports
the result to the pass. The Wave Tracing `Transport` requirement admits every
resolved material.

A graph's ray shader package carries its own copy of the scene evaluator. The
renderer writes its scene kernel version into each dispatch. A package compiled
for another version fails every pixel with the interface-version reason and
asks for a rebuild. It does not run its stale evaluator.

Raster techniques declare their own representation. Deferred routes require a
compatible G-buffer output. A forward route can evaluate a richer surface
interface or bind a declared technique. A ray-compatible closure may need a
separate raster approximation. Select it through authored policy and report
it as an approximation. The raster baseline continues to admit unlit,
metallic/roughness, masked and premultiplied transparent families where the
profile supports them. Limit two-sided and specialized effects to justified
variants. Depth and shadow techniques preserve the same geometry and
coverage requirements. The
[scene coverage contract](render-graph-authoring.md#cameras-reusable-raster-graphs-and-scene-coverage)
owns reporting per slot, role and view.

### Diffuse and rough conductor Mix

The [scene source format](scene-source-format.md#material) exposes a single
weighted composition of Lambertian and isotropic rough conductor. Import it
into an open World through the scene importer. The cooker retains the
Lambertian color, the conductor's optical constants and GGX alpha, and the
conductor weight as material data. LUSCN v8 admits the Mix tag in the v7
record layout. Its metallic field stores the conductor weight and supplies
the metallic fraction for the raster approximation. Earlier cooked versions
keep their existing model set.

If the conductor weight is $w$, the surface value is $(1-w) f_d + w f_c$.
One uniform selects a lobe with those weights and two more sample its
direction. The evaluator returns $(1-w) p_d + w p_c$ in solid angle for
direct lighting and MIS. Continuation uses that full density with the
weighted value and cosine. Null GGX proposals retain their probability.
Thanks to Pharr, Jakob and Humphreys, [Physically Based Rendering, fourth
edition, section 2.2.3](https://pbr-book.org/4ed/Monte_Carlo_Integration/Improving_Efficiency),
for the one-sample mixture-density construction.

The Wave Tracing graph requests the full surface transport interface.
Rao-Blackwellized Metropolis requests continuous reflection with a
fixed three-value sampler. The scene packer records whether the assigned
materials satisfy that restriction. The graph checks it before tracing and
reports an incompatible material requirement for internal walks and delta
transmission. Both graphs admit the Mix through their common BSDF calls.
### Project BRDF programs

A project can import a [versioned reflection program](scene-source-format.md#project-brdf-program)
under its own material name. Version 1 supports three cosine-power terms with
project-authored weights, powers and base color. This is a bounded data program
with a CPU oracle and a shared Slang implementation.

For normalized lobe weight $w_i$ and exponent $e_i = (1-r) p_i$, the BRDF
multiplies the base color by the weighted sum of
$(e_i+2)(n·v)^{e_i}(n·l)^{e_i}/(2\pi)$. One uniform selects a lobe.
Two uniforms sample its cosine-power solid-angle density
$(e_i+2)(n·l)^{e_i+1}/(2\pi)$. Evaluation and continuation return the full
mixture density. Thanks to Pharr, Jakob and Humphreys for the mixture
construction and hemisphere CDF inversion in *Physically Based Rendering*,
fourth edition. [Section 2.2.3](https://pbr-book.org/4ed/Monte_Carlo_Integration/Improving_Efficiency)
and [Appendix A.5.2](https://pbr-book.org/4ed/Sampling_Algorithms/Sampling_Multidimensional_Functions).

Wave Tracing uses the standard BSDF calls for the program. Metropolis uses
those calls when the program declares fixed-dimension reflection. An omitted
or false declaration produces the existing incompatible material requirement
diagnostic. Scene kernel ABI 15 adds closure programs. Rebuild existing ray
graph shader packages; a stale package fails with the interface-version reason
instead of running its old evaluator. The graph sources use the same interface.

### Material closure programs

A [closure program](scene-source-format.md#closure-program) adds a new
composition of supported lobes as data. It needs no new model tag, scene kernel
ABI or graph edit. The program is owned by the [scene format](../../modules/content/scene_format/include/ludus/content/scene_format/material_program.h)
and has two parts. A straight-line parameter program runs over eight float4
registers. A flattened mixture of up to eight leaf lobes follows it. The lobes
are diffuse, isotropic GGX conductor, cosine power and
[Oren–Nayar](#project-oren-nayar-lobe-under-renderer-owned-lights). With RGB lobe weights
$w_i$ and selection weights $s_i$, the mean of each $w_i$, the surface value is
$\sum_i w_i f_i$. One uniform selects a lobe with probability $s_i / \sum_j s_j$,
and two more sample its direction. Evaluation and continuation return the full
mixture density $\sum_i s_i p_i / \sum_j s_j$. This generalizes the
[Mix](#diffuse-and-rough-conductor-mix) and the same one-sample mixture
construction of Pharr, Jakob and Humphreys, *Physically Based Rendering*,
fourth edition, [section 2.2.3](https://pbr-book.org/4ed/Monte_Carlo_Integration/Improving_Efficiency).

A program's capabilities come from its operations. The mixture offers
continuous reflection and the fixed three-value sampler only when every lobe
does. It carries any lobe's transmission, internal walk or delta events.
Every version-1 operation offers both, so a version-1 program satisfies the
fixed-dimension reflection requirement by construction. Layered, dielectric
and subsurface operations stay built-in models until gate 4 defines their
estimated-density and null-event contracts.

LUSCN version 11 stores one fixed-width program record after the extension of
each program material. The cook, the Resources decoder and the validator share
the limits and field layout. The decoder rejects programs with unknown opcodes,
forward register reads, nonzero padding or out-of-range parameters.

Two interpreters evaluate programs, with their arithmetic in the same order.
The CPU oracle lives in `reference_bsdf.cpp`. One Slang interpreter,
`material_program.slang`, serves the GPU preview, the GPU reference and the
render-graph scene interface. The scene packer appends each program's words
after the environment, and the surface record's scattering word points at them.
Each instruction clamps its result to the constant limit, so every value stays
finite. Lobes clamp negative weights to zero and roughness to the minimum.

Raster profiles draw a program material with its authored base colour,
metallic and roughness as a metallic-roughness approximation. Editor World
import keeps programs through the project catalog and the assembled World.
The World Material group lists their lobes and capabilities; see
[inspect a closure program](../development/editor-workspace.md#inspect-a-closure-program).
An unsupported imported material can be mapped to a program like any other
supported material. Editing a program's parameters per instance belongs to the
Material document of gate 1.

The tests check four properties:
- With a white base, the built-in Mix written as a program matches the Mix in
  value and density. With a tinted base, the values still match.
- The project BRDF written as a program matches it in value and density.
- Sampled densities integrate to the accepted fraction, and the estimated
  energy agrees with the integrated energy.
- Programs are reciprocal.

The CPU/Metal parity case renders a three-lobe program whose weights read the
textured base colour, under the existing RMS bound. Wave Tracing renders a
program through the transport interface with unchanged graph source.
Rao-Blackwellized Metropolis admits it under the fixed-dimension requirement.

The lobe set has no microfibre term for fuzzy surfaces such as moss or velvet,
which Brinck's moss shader (*The Technical Art of Uncharted 4*, SIGGRAPH 2016
Talks, slides 42–58) layers over its microfacet base. A paired CPU and GPU
lobe waits for a named material that the current lobes cannot match
([#3739](https://github.com/The-Ludus-Project/Ludus/issues/3739)).

#### Compare the raster approximation with the program

The authored base colour, metallic and roughness are both the program's surface
inputs and its raster approximation, so nothing ties the raster view to the
lobes. `CollapseReferenceProgram` measures the gap. It runs the program on the
CPU oracle's interpreter and blends the lobes' parameters into one slab: a
diffuse albedo, a specular reflectance at normal incidence and a roughness.
Diffuse and Oren–Nayar lobes, and cosine-power lobes with a zero exponent, add
their weight to the diffuse albedo. A conductor adds its weight times its
normal-incidence Fresnel reflectance to the specular reflectance, and any other
cosine-power lobe adds its weight. The specular roughness averages the specular
lobes' roughness operands, weighted by the mean of each lobe's contribution.
`ComputeMetallicRoughnessSlab` gives the slab the raster draws from the same
inputs. The World Material group shows both slabs and their largest difference;
see [inspect a closure program](../development/editor-workspace.md#inspect-a-closure-program).
For the weathered gold of `closure-program-block.luscene.json` the diffuse
albedos agree, but the raster's red specular reflectance is 0.432 against the
lobes' 0.917.

The collapse is the parameter blending of Sébastien Hillaire and Charles de
Rousiers, *Unreal Engine Substrate: Authoring Materials That Matter*, Advances
in Real-Time Rendering in Games, SIGGRAPH 2023, slides 58–62 and 75. Substrate
represents matter as principled slabs, so a mix collapses by interpolating
diffuse albedo, F0 and roughness, and a cheaper path such as Lumen draws the
fully collapsed tree. Ludus applies the rule to a closure program's flat lobe
mixture. The slab summarizes the program, and transport does not use it. A
cosine-power operand sets an exponent rather than a GGX width, so a blend that
includes one is only indicative. Drawing the collapsed slab instead of the
authored inputs would change raster output, so it remains a separate decision.

#### Measured costs

These costs are measured with `ludus_reference_benchmark` on the glossy
Cornell box. The metal surfaces use each fixture's material. The build is a
macOS debug build on Apple silicon. Each figure is the minimum over nine runs,
because this GPU's clock varies up to 3.5x between runs.

| Material | GPU transport, 256×256, 64 spp, depth 8 | CPU oracle total, 64×64, 16 spp |
| --- | --- | --- |
| Built-in Mix | 344 ms | 739 ms |
| Mix as a program | 304 ms | 1626 ms |
| 2 constant lobes | 383 ms | 1495 ms |
| 4 constant lobes | 641 ms | 2139 ms |
| 8 constant lobes | 598 ms | 2367 ms |
| 8 lobes from surface inputs | 418 ms | 2371 ms |

On the GPU, a program costs no more than the built-in Mix within this
variance at two lobes. It costs up to about 1.9 times as much at four to
eight lobes. On the CPU, the oracle costs two to three times as much as the
Mix, partly because it validates the program on every call. The Mix and its
program converge to the same mean luminance. The limits keep their starting
values: 8 registers, 8 constants, 32 instructions and 8 lobes. Release-build
measurements remain open.

#### Texture-weighted mixing of distinct lobes

Robert L. Cook's wood in *Shade Trees* (SIGGRAPH ’84, pp. 223–231,
[Fig. 1b](https://graphics.pixar.com/library/ShadeTrees/paper.pdf)) uses a
grain texture to mix two separately shaded responses. Blending their
appearance parameters instead can lose each response's directional behaviour.
A version-1 program expresses Cook's choice directly. It mixes lobes, not
parameters. The grain mix reads a scalar mask $m$ from the base colour input,
after its texture. A white diffuse lobe takes the weight $1 - m$, and a glossy
gold conductor with roughness 0.3 takes $m$. The surface value is
$(1 - m) f_d + m f_c$, and the mixture density is $(1 - m) p_d + m p_c$.

The composition is authored once, in
[`grain-mix-board.luscene.json`](scene-source-format.md#engine-test-scenes).
A `[scene-source]` check requires its compiled record to equal the renderer
tests' fixture byte for byte. Every test then loads that record without editing
a graph or shader:

- The CPU oracle compares the program at masks 0, 1 and 0.35 with the typed
  Diffuse and Conductor models, evaluated independently and weighted. The
  directions include the mirror direction and two off-specular directions.
  Each sampled continuation has the full mixture density and weight. The
  sampled albedo equals the weighted sum of the lobes' sampled albedos.
- The CPU/Metal parity case renders an opaque board whose linear base texture
  holds stripes of the three masks. It meets the typed-material parity bounds
  for matched raw linear radiance.
- The Wave Tracing graph is the general transport graph. Its geometric-optics
  export of the program at each mask matches the same weighted sum of its typed
  Diffuse and Conductor exports within 1e-3, at the gold's mirror peak. On
  Metal the wave export has returned zero or unbounded pixels on some runs
  regardless of the material, so the check does not use it.
- The Rao-Blackwellized Metropolis graph is the restricted estimator. It admits
  the program under the fixed-dimension requirement at every mask and
  completes its capture.

`ludus_reference_benchmark` measured the cooked board against the same board
as a built-in Mix with weight 0.4. That Mix is the same BSDF as the program at
the authored mask of 0.4. The build, device and minimum-of-nine method match
the table above. GPU captures are 256×256 at 64 spp and depth 8. CPU captures
are 64×64 at 16 spp.

| Board material | GPU transport device time | GPU total | CPU oracle total | GPU mean luminance |
| --- | --- | --- | --- | --- |
| Built-in Mix | 54 ms | 221 ms | 153 ms | 0.16715 |
| Grain mix program | 104 ms | 333 ms | 170 ms | 0.16706 |

The board has six triangles, so material evaluation takes a larger share of
the time than in the Cornell box. The program's median device time was about
1.5 times the Mix's, within this GPU's run-to-run variance.

#### Project Oren-Nayar lobe under renderer-owned lights

A project can author a rough diffuse lobe as data with the `oren_nayar`
[closure-program operation](scene-source-format.md#closure-program). It is the
qualitative model of Michael Oren and Shree K. Nayar,
[*Generalization of Lambert's Reflectance Model*](https://people.computing.clemson.edu/~ekp/courses/dpa8090/assets/papers/OrenNayar1994.pdf)
(SIGGRAPH ’94, pp. 239–246). Its angular response gives the project
BRDF fixture a measurable difference from the Lambertian control. For albedo
$\rho$,

$$f = \frac{\rho}{\pi}\left(A + B \max(0, \cos(\phi_i - \phi_o)) \sin\alpha \tan\beta\right),$$

with $\alpha$ and $\beta$ the larger and smaller polar angle,
$A = 1 - 0.5\sigma^2/(\sigma^2 + 0.33)$ and $B = 0.45\sigma^2/(\sigma^2 + 0.09)$.

- **Roughness units.** The lobe's roughness register holds $\sigma$, the
  standard deviation of the facet slope angle, in radians. It is not perceptual
  roughness. Evaluators clamp it to $[0, 1]$ radians, about 57°. $\sigma = 0$
  is exactly Lambertian.
- **Evaluation.** Both interpreters use the vector form
  $\max(0, l \cdot v - (n \cdot l)(n \cdot v)) / \max(n \cdot l, n \cdot v)$
  for the azimuthal term, in the same arithmetic order. The model is reciprocal.
- **Proposal density.** The lobe samples the cosine-weighted hemisphere, with
  density $\cos\theta_i / \pi$ in solid angle. Its sampler consumes the
  mixture's three uniform values, so the lobe offers continuous reflection and
  the fixed three-value sampler. A program of it satisfies the fixed-dimension
  reflection requirement.
- **Reflectance.** At normal view the hemispherical reflectance is $\rho A$.
  It stays at most $\rho$ for views up to 60° from the normal. The published
  model is not energy conserving near grazing view for small $\sigma$: it
  returns up to about 1.5% more than $\rho$ at $\sigma \approx 0.2$ radians.
  Ludus keeps the published values and reports this limit rather than
  renormalizing the lobe.

Scene kernel ABI 19 adds the operation. Rebuild ray graph shader packages; a
stale package fails with the interface-version reason instead of reading the new
lobe as another operation.

Pat Hanrahan and Jim Lawson,
[*A Language for Shading and Lighting Calculations*](https://people.csail.mit.edu/ericchan/bib/pdf/p289-hanrahan.pdf)
(SIGGRAPH ’90, pp. 289–298), give surface and light shaders distinct roles. The
surface integrates whatever incident light the renderer supplies. The fixture
uses that separation: it cooks one program once and changes only the
renderer-owned lights and the occluders between captures.

The tests check these properties:
- **CPU oracle.** The lobe matches an independent float64 evaluation of the
  published angular form at $\sigma$ of 0, 0.2, 0.5 and 1 radian. At zero
  roughness it equals the typed Diffuse model. Values of $\sigma$ outside the
  admitted range clamp. An angular sweep fixes a 60° incident direction and
  compares two 45° outgoing directions. In the light's plane the response
  includes the $B$ term; across it only $A$ remains. A quadrature over
  $\sigma \in [0, 1]$ checks reciprocity, the reflectance bounds and the
  normal-view value $A$. Every proposal is accepted, and its density equals
  the evaluated density $\cos\theta_i / \pi$. The sampled reflectance agrees
  with the integrated reflectance.
- **Two directional lights.** A board with the lobe is lit by two
  independently switchable directional lights with distinct colours and
  directions. An orthographic camera sees it with one direct-light bounce. The
  CPU oracle and the GPU reference capture each light alone and both together.
  With one light, every pixel equals the analytic response at the renderer's
  world-space directions, within a relative 1e-4. With both, the region means
  equal the linear sum. A strip beyond the camera's view then shadows the first
  light only. Its shadowed pixels are black under the first light, keep the
  second light's response, and the two-light mean drops to the second light
  alone. A depth-4 capture with a sky follows the declared density through
  continuation. Every capture meets the matched raw-radiance bounds of the
  typed-material parity case.
- **General graph.** The Wave Tracing graph renders the lobe through the
  transport interface with unchanged source. At normal incidence its
  geometric-optics export equals $A$ times the Lambertian control's.
- **Restricted estimator.** The Rao-Blackwellized Metropolis graph admits the
  program under the fixed-dimension requirement and completes its capture.

The project owns the lobe through a provider scene,
`tests/scenes/materials/oren-nayar-provider.luscene.json`. Its
`project/oren-nayar` material is the closure program with σ = 0.5 radians.
Registration and cooking use the same path as a
[project BRDF program](#project-brdf-programs): importing the provider into a
World registers the material in the project catalog. **Assign Project BRDF**
then binds a slot to it through the level's `project_brdf` binding, and the
cook writes the provider's program record for that slot. No graph, shader,
model tag or scene kernel ABI changes. A World of two boards from
`oren-nayar-two-light-boards.luscene.json` puts the project material on one
board and keeps the built-in Diffuse control on the other. Two World
directional lights carry the fixture's directions, colours and illuminances,
because scene sources cannot author lights.

Philipp Slusallek and Hans-Peter Seidel,
[*Towards an Open Rendering Kernel for Image Synthesis*](https://doi.org/10.1007/978-3-7091-7484-5_6)
(Rendering Techniques '96, pp. 51–60), put reflection and emission behind
interfaces in a small extensible kernel. These checks qualify Ludus's
equivalent boundary, from project registration through cooking, graph
execution and packaging:

- **Saved World in the Editor.** The `[project-provider]` Editor test saves the
  World and reopens it. It switches the lights through the World's light
  switches and captures each light alone and both together three ways: the
  CPU oracle and the GPU reference, as paired raw linear captures with one
  scattering event and centred rays, and the compute ray-tracing template, as
  the World graph capture. Each one-light CPU pixel equals the analytic
  response within a relative 2e-4. The CPU and GPU images meet the parity RMS
  bound of 1e-3. Every capture's board means are within 3% of the analytic
  means, and both lights together are the sum of each alone. The graph renders
  the control and the project material with unchanged source.
- **Standalone app.** `tests/sdk_consumer/project_brdf_world` builds a Qt-free
  app against the installed SDK, cooks the installed compute ray-tracing
  template and launches the app from its staged package with the Editor's
  exported `scene.luscn`. Its board means for each light set must be within 3%
  of the analytic response and of the Editor's CPU, GPU and graph captures. See
  [qualify a project BRDF provider](../development/project-sdk-workflow.md#qualify-a-project-brdf-provider).
- **Unavailable provider.** When the provider's catalog record is missing, the
  binding check runs before the cook visits any dependency. The diagnostic
  names the project material, by its project name and resource ID, and the
  slot. Its repairs are to import the provider scene again, which restores the
  material under the same resource ID, or to choose **Use Inherited Material**.
  A binding to a material that is no longer a project BRDF or closure program
  is named the same way. The Editor test rejects such a replacement World and
  checks that the last drawable World stays presented, with the same scene,
  image and revision, until the reimported provider prepares.

### Preparation and publication

Validate the candidate definition and overrides, resolve its exact dependencies,
prepare renderer bindings and techniques, and evaluate coverage for the
affected views. Publish the complete generation once it is ready. Keep the
last drawable generation visible while preparation is pending or fails.
Diagnostics identify the candidate separately from the presented revision.

A request carries project and revision identity so stale completions cannot
publish. A generation updates material bindings and dependent emitter or
coverage data together. Invalidate affected reference accumulation when the
integral or sampling state changes. Retain the old resources until their
accepted uses complete. Unchanged geometry can retain its prepared resources.

### Import and repair

Keep supported geometry usable when a material cannot be resolved. Preserve
source identity, slot assignments, recoverable parameters and texture
references in bounded import data. Distinguish missing definitions or
operations, invalid inputs, failed preparation and unavailable techniques.

Use a conspicuous purple diagnostic technique where the role can draw the
geometry. Otherwise show a selectable marker or bounds proxy. The diagnostic
leads to the affected slot and a repair. Required unresolved coverage makes
reference output incomplete. Shipping follows the graph coverage contract
for rejection or a named authored fallback.

- **Map to existing material** replaces the selected assignments with a
  compatible project material.
- **Create material from import** opens a typed draft carrying supported
  values and texture references. Show unsupported inputs and their source
  identity so the author can supply a mapping or implementation.
- **Locate dependency** or **Choose compatible profile** addresses missing
  implementations or unavailable techniques at their respective boundaries.

Show the affected slots before a shared replacement and apply it as one
undoable edit. Keep source identity for reimport. Clear the diagnostic after
a compatible revision publishes.

The [Material document](../development/editor-workspace.md#edit-a-coated-diffuse-material-from-world)
opens from a World slot or its renderable in the Materials sidebar. The first
slice shows coated-diffuse parameters and shared uses, and uses World history,
save, and scene preparation for slot overrides. The proposed composition canvas
will share that validation and history. A later Scattering Lab can inspect
lobes, sampled directions, energy, and raw CPU/GPU reference results.

### The first opaque layered material

The first authored opaque layered material is a dielectric varnish over a
diffuse wood substrate, built on the shared closure evaluator of gate 2. It is
the engine test scene
[`materials/varnished-wood-panel.luscene.json`](scene-source-format.md#engine-test-scenes),
with the panel beside a black companion patch under the same coat.

The layer order is a parameter blend, the operation Davide Pesare names *pattern
layering*: an ordered coat over a substrate whose weights blend before the lobes,
distinct from mixing scattering responses or walking an attenuating coat. The
coat is a `cosine_power` reflection highlight weighted by the coat's
normal-incidence reflectance, and the diffuse wood substrate is weighted by the
coat's complementary transmittance, so the coat sits over the wood and attenuates
it. The reflectance is the Fresnel `((eta − 1) / (eta + 1))²` of the authored
coat index 1.5, which is 0.04. The lobe order records the layer order: the
substrate lobe first, the coat lobe over it.

Because every lobe of the closure program is a fixed-dimension reflection, the
layered material carries that same guarantee
(`SupportsFixedDimensionReflection`), so the restricted estimators of gate 2
accept it with unchanged graph source and the general graphs draw it too. A
raster profile draws the material's metallic-roughness approximation
(`base_color`, `metallic`, `roughness`), which is the author's visible
approximation of the coat.

**Author it.** Edit the panel's program in a
[scene source](scene-source-format.md#closure-program), or import the fixture
into World and edit the coat reflectance and the substrate colour as closure
parameters. Raising the coat reflectance deepens the varnish; the black patch's
black substrate leaves the coat reflection alone, so it reads the coat response
on its own, the black-substrate control role of
[PR #1364](https://github.com/The-Ludus-Project/Ludus/pull/1364). Changing the
layer order or an invalid parameter fails the program with a message that names
the fix (scene source) or keeps the edit buffer and the last drawable World
until a valid revision is ready (World Material document).

**Author it from a World slot.** An author also creates the layered material
directly from a slot with
[Make Coated Diffuse…](../development/editor-workspace.md#edit-a-coated-diffuse-material-from-world):
a built-in coated-diffuse model whose ordered layers are a dielectric coat
(typed coat GGX alpha, index of refraction and optical thickness) over the
slot's diffuse base colour as the substrate. This is the shared built-in
coated-diffuse evaluator rather than the closure program of the fixture; the two
express the same ordered coat over a substrate. The Material document names the
ordered layers and edits the typed coat parameters, with a shared instance for
every inheriting slot and a per-slot override, through World's edit, history,
save and preparation. An invalid coat value keeps the edit buffer and the last
drawable World until a valid revision is ready, and because the coat runs an
internal walk, the document names the fixed-dimension profile that cannot
capture it and the compatible-profile or raster fallback.

**Package it.** Cook the World and its materials with `ludus-cook import`, then
consume the same cooked World and material revision from a project built against
the installed SDK, the
[installed-SDK project workflow](../development/project-sdk-workflow.md). The
layered material is ordinary cooked content: it needs no engine source and no
new renderer entry point, so a project on a compatible renderer profile draws
the authored coat response while the author changes camera or lighting. A
profile that cannot consume a material capability gives the author an explicit
diagnostic or a named fallback, the same capability contract the Editor uses.

The [coated conductor layer](#coated-conductor-layer) qualifies the dielectric
coating over a conductor substrate for metallic paint. Its sibling fixture,
`materials/metallic-paint-panel.luscene.json`, puts the paint beside a
bare-conductor control in this panel's layout. Scene sources author it as
`coated_conductor`, and World authors it with **Make Coated Conductor…**.

### Implementation gates

1. Preserve existing material IDs and rendering behavior through adapters for
   legacy scene records. Open a coated-diffuse instance from World, edit it,
   apply, undo, save and reopen it. Exercise pending, failed and successful
   publication.
2. Prototype data-driven parameter and closure evaluation with measured CPU
   and GPU costs. Migrate one general transport graph and one restricted
   estimator to declared material requirements. Load a supported new
   composition on newly loaded geometry without editing either graph.
3. Import an unsupported material shared across several slots. Select its
   diagnostic surface, create or map a replacement, then verify undo,
   save/reopen and reimport. Status: World offers **Map to existing
   material** and **Create material from import**, a diffuse or
   metallic-roughness draft from the imported values. The Editor regression
   covers the selected slot, cancel, an in-dialog rejection, one-step undo
   and redo, and a failed preparation that keeps the last published view. It
   also covers save/reopen and reimport
   ([repair an unsupported imported material](../development/editor-workspace.md#repair-an-unsupported-imported-material)).
   Coated, layered and project-BRDF drafts remain open, and the dialog does
   not yet list the unsupported source inputs by name.
4. Register a project-defined BRDF with paired reference implementations.
   Verify that the general graph accepts it with unchanged source and the
   restricted graph either admits it or identifies a missing guarantee.
   Expand physical layering and subsurface transport with raw linear CPU/GPU
   parity and explicit profile coverage. Status: the
   [first opaque layered material](#the-first-opaque-layered-material) is
   authored on the shared closure evaluator as an ordered dielectric varnish
   over a diffuse wood substrate (`materials/varnished-wood-panel.luscene.json`,
   the varnished-wood cook check), with a black companion patch for the coat
   response on its own. A project
   [Oren–Nayar lobe](#project-oren-nayar-lobe-under-renderer-owned-lights)
   has paired CPU and GPU reference implementations. It is qualified under
   two renderer-owned directional lights and a shadowing blocker, and the
   general and restricted graphs accept it with unchanged source. A project
   owns it through a provider scene registered with **Assign Project BRDF**,
   and a saved World draws it beside the built-in control in the Editor and
   in a standalone app built against the installed SDK
   ([provider boundary](#project-oren-nayar-lobe-under-renderer-owned-lights)).
   World also authors the layered material directly from a
   slot with **Make Coated Diffuse…**: a created coated-diffuse material (its
   base colour the substrate, typed coat alpha, IOR and thickness the coat),
   edited through the Material document's shared instance, per-slot override,
   undo, redo, save and reopen, with the internal-walk profile diagnostic. The
   [coated conductor layer](#coated-conductor-layer) qualifies metallic paint, a
   rough dielectric coat over a rough conductor, with paired CPU and GPU
   reference implementations. The general graph draws it with unchanged source,
   and the restricted graph rejects its internal walk before tracing. Scene
   sources author it as `coated_conductor`, with the metallic-paint panel beside
   a bare-conductor control (`materials/metallic-paint-panel.luscene.json`, the
   metallic-paint cook check). World authors it from a slot with **Make Coated
   Conductor…**, whose coat and conductor fields share the instance, override,
   history, save and diagnostic paths of the coated diffuse. pbrt's
   `coatedconductor` imports as the typed layer and names approximated inputs.

### Hair and skin rendering

Start with a static character bust shared by the renderer, World editor and
installed SDK consumer. Use the same authored assets and lighting when
comparing techniques. The first milestone uses the existing triangle scene
and typed materials, with no dependency on skeletal deformation or native
curve traversal. The bust is the
[engine's Infinite head scan](scene-source-format.md#character-bust)
(`tests/scenes/characters/infinite-head`, Creative Commons Attribution 3.0),
which the Separable Subsurface Scattering demo also used. It is one skin slot
without eyes or hair, so bleed tests add their own eye and hair geometry.

- **Raster hair.** Render a hairstyle as two-sided, alpha-masked cards with an
  authored strand direction for directional highlights. Reuse mesh slots,
  textures and existing colour, depth and shadow passes. Verify matching
  coverage across those passes and supported ray hit and shadow queries.
  Compare GPU time and overdraw against the same cards with ordinary masked
  shading. [Raster hair cards](#raster-hair-cards) ·
  [Hair cards #1371](https://github.com/The-Ludus-Project/Ludus/issues/1371)
- **Raster skin.** Adapt the two separable convolutions in Jorge Jimenez et
  al., *Separable Subsurface Scattering* (Computer Graphics Forum, 2015),
  to the deferred lighting path. Filter diffuse lighting only, with depth and
  skin profile boundaries, and preserve specular detail. Expose base colour,
  roughness and RGB scattering distances in world units. Compare against
  ordinary PBR on the bust and measure GPU time and transient memory.
  Status: the [`skin` material](scene-source-format.md#skin) cooks to LUSCN v14,
  and the clustered deferred profile spreads its diffuse lighting
  ([raster skin diffusion](#raster-skin-diffusion)), and World slots become skin
  in the editor, with editable base colour, roughness and scattering distances.
  On the bust, skin adds about 1.7 ms of GPU time per
  1600×1080 frame on an Apple M5 over the matched PBR control, and 36 bytes per
  pixel of targets ([measurements and comparison](../development/benchmark-scenes.md#measure-raster-skin-on-the-character-bust)).
  [Paper and implementation notes](https://iryoku.com/separable-sss/) ·
  [Real-time skin #1372](https://github.com/The-Ludus-Project/Ludus/issues/1372)
- **Reference skin.** Use the normalized diffusion profile in Per H.
  Christensen and Brent Burley, *Approximate Reflectance Profiles for
  Efficient Subsurface Scattering* (Pixar Technical Memo 15-04, 2015).
  Reuse the authored skin inputs, triangle queries and light sampling. Add a
  surface-to-surface transport operation with a same-region query, area PDF
  and explicit continuation weight. Implement it in the CPU oracle and GPU
  compute tracer together and compare matched raw scene-linear outputs under
  the [reference acceptance contract](#cpu-and-gpu-reference-implementation-requirement).
  A lit slab and adjacent surfaces test the diffusion profile and region
  isolation. Use the backlit ear to decide whether to add thin-feature
  transmission. Status: implemented in both tracers
  ([reference skin subsurface scattering](#reference-skin-subsurface-scattering)),
  with lit-slab, region, thin-slab, depth parity and bust evidence. The backlit
  bust decides that thin features need a dedicated, energy-conserving
  transmission model; the comparator studies remain follow-up work.
  [Technical memo](https://www.seanet.com/~myandper/abstract/memo1504.htm) ·
  [Reference skin #1373](https://github.com/The-Ludus-Project/Ludus/issues/1373)

#### Raster hair cards

A `HairCard` material (`content::scene_format::MaterialModel::HairCard`, LUSCN
v13) stores a strand direction, two highlight shifts and two highlight weights in
its typed scattering slots (`HairCardParameters`). Its record keeps zero metallic,
and base colour, roughness, textures and the alpha mask keep their usual meaning.
Author it in a [scene source](scene-source-format.md#hair-card) or from code.

The forward raster profile with authored inputs shades a hair card as follows.
Select the [Forward lit template](../development/render-graph-templates.md#use-the-forward-lit-template)
in the World viewport to use this profile.

- **Strand frame.** The authored tangent sets the frame. Without one, the
  texture-coordinate derivatives give dP/du and the handedness. A card with
  neither uses `ComputeHairCardFallbackTangent`. The strand is rotated from the
  tangent toward the bitangent in the front-side frame, so both sides of a card
  share one physical direction.
- **Two sides.** A back face turns its shading normal toward the viewer and is
  shaded like a front face. A light on the far side of the card contributes
  nothing; transmission through the card is not modelled.
- **Lobe.** Per light, the result is
  `cos · (baseColor/π + w₁ S(s₁) + w₂ baseColor S(s₂))`. Here `cos` is the cosine
  with the facing normal, and `S(s)` is the Kajiya–Kay highlight
  `(p + 2)/(2π) · sin^p(strand′, half vector)`. The strand is tilted toward the
  normal by the shift `s`, and `p = 2/α² − 2` for `α = roughness²`, clamped to
  [1, 65536]. James T. Kajiya and Timothy L. Kay, *Rendering Fur with Three
  Dimensional Textures* (SIGGRAPH ’89, pp. 271–280, “The specular component”,
  Fig. 8) supply the highlight cone around the fibre tangent. Stephen R. Marschner
  et al., *Light Scattering from Human Hair Fibers* (ACM TOG 22(3), 2003) supply
  the opposite shifts of the surface and internal reflections, which set the
  defaults. Thanks to the authors. The card normalization, the gating and the
  Lambertian diffuse term are Ludus's raster approximation, not either paper's
  model.
- **Environment.** Environment and baked terms use the ordinary dielectric
  approximation about the facing normal.

`hair_card.hpp` evaluates the same lobe on the CPU. The `[hair-card]` tests in
`ludus_reference_material_tests` sweep the view through the predicted
longitudinal peak at two incident angles and three shifts. They check the peak
value, rotation with the strand direction, both sides and finite output near
tangent-aligned directions. The `[hair-card][gpu]` forward-lit test in `ludus_renderer_render_tests` checks the
same behaviour in linear raster pixels. It samples nine view directions at each
of two incident angles and compares them to the independent longitudinal
`cos^p((θᵢ + θₒ)/2 + s)` curve. An ordinary masked surface provides a control.
Back faces match front faces where an ordinary card is dark, and far-side lights
are gated. It also checks that a metallic hair card is rejected while the
last drawable scene is kept.

The masked color pass also writes depth. It and the shadow caster discard through
`SampleBaseTexel` with the same cutoff. Ray scenes apply the record's mask in
closest-hit and shadow queries. The coverage fixtures use the same RGBA texel
and cutoff across the forward color/depth pass, the deferred directional shadow
pass and the triangle-loop, compute BVH and supported native ray queries. A
separate probe raises the cutoff from 0.5 to 0.75 with alpha held at 128/255,
so each coverage comparison detects a cutoff mismatch.

Other paths make declared approximations:

- **Clustered deferred profile.** It packs the facing normal and resolves the
  ordinary lobes, because the G-buffer stores no strand.
- **Lit programs without authored inputs.** They have no hair parameters and
  shade a hair card with the ordinary lobes.
- **Ray previews and render-graph ray passes.** They receive the
  metallic/roughness dielectric lobes (`GetSurfaceReflectionScattering`).
  Reference captures add subsurface transport
  ([reference skin subsurface scattering](#reference-skin-subsurface-scattering)). Hair transport waits for
  the [strand prototype](https://github.com/The-Ludus-Project/Ludus/issues/1374).
- **Raster mesh lights.** Deferred raster mesh lights shade a hair card with the
  ordinary lobes.

World slots become hair cards in the editor, which edits the strand controls
and mask cutoff with the World history. See
[make a slot a hair card](../development/editor-workspace.md#make-a-slot-a-hair-card).
The [shared character bust](scene-source-format.md#character-bust) supplies the
interactive World fixture and the
[matched hair timing and overdraw comparison](../development/benchmark-scenes.md#measure-raster-hair-on-the-character-bust).

#### Raster eye

The authored raster material path uses the `Eye` model (LUSCN v16) on a
spherical cornea and a recessed iris plane. The opaque eye mesh has a circular
front projection, with optical forward along local +Z, positive X to the
texture's right and positive Y towards the top. Use UV0, centred at (0.5, 0.5),
with its unit square spanning the globe diameter, and use uniform scale. The
equator maps to the inscribed circle. The shared colour map carries iris inside
radius 0.52 and sclera outside it. An optional alpha mask marks the lid line
where wetness should increase the reflection's sharpness. Alpha one keeps the
ordinary sclera roughness and alpha zero gives the full lid-line effect.

At each pixel the shader reconstructs the spherical normal from the projected
UV and transforms the camera ray to the globe basis. It applies Snell's law
from air into the cornea, intersects the transmitted and unrefracted rays with
the iris plane, and adds their difference to the authored projection. With a
cornea index of one those intercepts coincide. The intersection is smoothly
suppressed when either ray is nearly parallel to the iris plane. A smoothstep
between the authored iris and outer limbus radii blends the two colour samples.
Wetness reduces the sclera's roughness and pulls the lid line towards the sharp
corneal roughness. The lit shader samples the material's usual tangent-space
normal map for reflection.

The clustered deferred path stores the composited material in its existing
G-buffer. Eye pixels keep zero metallic and no skin profile, so the separable
skin pass cannot sample across their boundary. An authored directional light
casts the lid shadow through the default graph's existing shadow map. The
colour texture carries iris and sclera pigmentation and the lid-line mask.
Shadow strength comes from the lighting and geometry.

This uses one spherical interface and an opaque planar iris, ordinary dielectric
Fresnel, and the viewport's existing shadow resolution. It omits light-ray
refraction, caustics, internal volume transport, dispersion and a separate tear
meniscus. Ray and reference captures use ordinary dielectric metallic/roughness
lobes. Thanks to Jorge Jimenez for the spherical intersection and projected UV
approach in *Digital Ira and Beyond: Creating Photoreal Real-Time Digital
Characters*, SIGGRAPH 2014 Courses, §8. [Course notes](https://vgl.ict.usc.edu/Publications/2014/Digital%20Ira%20and%20Beyond%20Creating%20Photoreal%20Real-Time%20Digital%20Characters.pdf)

The GPU projection regression checks the apex at 0°, ±25°, ±45° and ±60°.
It compares the shader's final iris U against
`0.5 + depth × (tan(θ) − tan(asin(sin(θ) / index))) / 2` within `0.00002`
of the UV domain. Unit index must return the authored UV exactly.
See [Measure raster eyes against PBR](../development/benchmark-scenes.md#measure-raster-eyes-against-pbr).

#### Raster skin diffusion

A `Skin` material (`content::scene_format::MaterialModel::Skin`, LUSCN v14)
stores a linear RGB scattering distance in metres in `MaterialScattering::K`.
Its record keeps zero metallic, and base colour, roughness, emission and textures
keep their usual meaning. Author it in a
[scene source](scene-source-format.md#skin) or from code
(`LitMaterialDescription::Scattering`, `SceneShaderMaterial::Scattering`).

The renderer gives each distinct nonzero scattering distance of its live skin
materials a profile slot, at most `DEFERRED_MAX_SKIN_PROFILES` (64) at once;
creating a material with another distance when every slot is taken returns
`CapacityExceeded`. A skin pixel stores −(its one-based slot) in the G-buffer's
metallic channel, which a dielectric does not need, and the diffusion passes read
the slot's distance from a per-view profile table. The G-buffer layout and size
are unchanged, and emission, baked probe and chart terms and coverage keep their
meaning. A view whose opaque packets draw skin with a nonzero distance runs three
passes in place of the single lighting resolve, for its final colour; lighting
views (`DeferredLightingView`) use the ordinary resolve's lighting-view variant:

1. **Deferred/Lighting.** A built-in variant of the resolve
   (`renderer_skin_deferred.slang`, or `renderer_atmosphere_skin_deferred.slang`
   with the atmosphere) writes two RGBA16F targets. One holds the linear
   radiance without skin diffuse; the other holds the skin pixels' diffuse
   radiance from the environment, analytic lights and mesh lights. With an
   atmosphere, the diffuse part takes the view segment's transmittance and the
   inscattered light is added once, to the first target.
2. **Deferred/SkinBlur.** A horizontal convolution of the skin diffuse.
3. **Deferred/SkinComposite.** The vertical convolution, added to the first
   target, then the graph's ToneMap into the RGBA8 output with the sky, as the
   ordinary resolve writes it.

Views without skin, or with only zero distances, keep the ordinary resolve.

The kernel adapts Jorge Jimenez, Károly Zsolnai, Adrian Jarabo, Christian
Freude, Thomas Auzinger, Xian-Chun Wu, Javier von der Pahlen, Michael Wimmer
and Diego Gutierrez, *Separable Subsurface Scattering* (Computer Graphics
Forum 34(6), 2015). Section 4, equations 4 and 5, give the pre-integrated
kernel: the 1D marginal of a radially symmetric profile, applied as one
horizontal and one vertical convolution of the diffuse layer only. The profile
is Brent Burley's normalized diffusion as given by Per H. Christensen,
*An Approximate Reflectance Profile for Efficient Subsurface Scattering*
(SIGGRAPH 2015 Talks, section 2): `R(r) = (e^(−r/d) + e^(−r/(3d)))/(8πdr)`,
with each channel's scattering distance as `d`. Thanks to the authors. The
distance is the profile's own `d`, not a diffuse mean free path: for a medium
with mean free path `ℓ = 1/σt′` and albedo `A = σs′/σt′`, `d = ℓ/s` with
Christensen's equation 2, `s = 1.85 − A + 7(0.8 − A)³`. The editor's
**Make Skin** default, (1.50, 0.94, 0.57) mm, is this distance for the skin1
coefficients of Henrik Wann Jensen, Stephen R. Marschner, Marc Levoy and Pat
Hanrahan, *A Practical Model for Subsurface Light Transport* (SIGGRAPH 2001,
table 2). Their diffuse mean free path for the same skin, (3.67, 1.37, 0.68) mm,
is about twice as wide.
Following section 6 of the paper, the seven taps are shared by the three
channels and placed by the dominant channel. Its 1D kernel is cut into a centre
bin and three pairs of side bins of equal energy, truncated at 99 percent, with
each side tap at its bin's energy median, about 0.31, 1.04 and 3.15 scattering
distances out. Each channel weights a tap by its own profile's energy in the
tap's bin, read from a 32-entry strip-energy table. A tap's world offset becomes
pixels through the footprint of one pixel at the centre's depth.

A tap counts only when it is skin and lies within half its offset of the
centre's tangent plane. The weights of the taps that count are renormalized.
Flat lighting is therefore unchanged, and other materials and surfaces at
another depth neither bleed in nor darken the edge. Departures from the paper:

- The filtering axes are not rotated per pixel (the paper's jittering), so
  small bright features can show the separable kernel's cross.
- The footprint is screen-aligned rather than on the surface's tangent plane.
- The spread light is pre- and post-scatter textured, following Eugene d'Eon
  and David Luebke, *Advanced Techniques for Realistic Real-Time Skin
  Rendering* (GPU Gems 3, chapter 14, section 14.5.2): the resolve divides the
  diffuse light by the square root of the albedo, and the composite multiplies
  the spread light by the square root of the centre's albedo. Half of the base
  colour's detail stays sharp. The paper spreads irradiance in texture space; a
  channel of zero albedo receives no spread light here.
- There is no transmission through thin features. John Parsaie and Yibing
  Jiang's frame breakdown of *ADAM: Episode 3* describes the same separable
  blur, with its authored profiles also controlling transmission through ears
  and nostrils. Benchmark a bounded raster term on the backlit bust once the
  reference has an energy-conserving thin-feature target.
  [Parsaie and Jiang, Unity Blog, 2018, “Subsurface scattering”](https://web.archive.org/web/20180126094714/https://blogs.unity3d.com/2018/01/24/rendering-and-shading-in-adam-episode-3/) ·
  [#2924](https://github.com/The-Ludus-Project/Ludus/issues/2924)
- Emission and the baked probe and chart irradiance that the G-buffer stores with
  it are not spread; only live sky, analytic-light and mesh-light diffuse is.

The skin targets are three RGBA16F attachments with private depth at the
G-buffer's extent, 36 bytes per pixel. They are allocated on a view's first skin
draw and reported apart from the G-buffer in
`RenderGraphAllocationReport::DeferredSkinAllocations` and
`DeferredSkinAttachmentBytes`. `src/internal/skin_diffusion.h` builds the kernel
on the CPU and mirrors the shader's weights. The `[skin]` tests in
`ludus_reference_material_tests` check the strip energy against the Bessel-K₀
form of the marginal, the bins and the per-channel weights. The `[skin][gpu]`
tests in `ludus_renderer_render_tests` render quads through the default graph
and compare each with the same scene at zero distance. They check that light
crosses an albedo edge with red reaching furthest, that flat lighting is
conserved, that spreading stops at a non-skin material and at a depth edge, that
each material spreads by its own profile, that the skin targets appear only with
skin, that emissive skin draws while metallic skin is rejected, and that the
sharp specular edge between glossy and rough black skin is unchanged.

Other paths make declared approximations:

- **Forward raster profiles.** They shade skin as its metallic/roughness surface.
- **Ray previews and render-graph ray passes.** They receive the
  metallic/roughness dielectric lobes (`GetSurfaceReflectionScattering`).
  Reference captures add subsurface transport
  ([reference skin subsurface scattering](#reference-skin-subsurface-scattering)).
- **Builds without the renderer's built-in shaders.** They also keep the
  ordinary resolve for skin (`LUDUS_RENDERER_SKIN_SHADERS`).

The material layout gains `SkinScattering` after the hair-card words, so
render-graph packages cooked before it are rejected until recooked, as for hair
cards. World slots become skin in the editor, which edits the base colour,
roughness and scattering distance with the World history. The editor's `[skin]`
viewport case draws the bust in the World viewport through the default graph
and checks that **Make Skin**, switching a light off, an orbit and a resize
each present a new frame. See
[make a slot skin](../development/editor-workspace.md#make-a-slot-skin).
The [bust measurements](../development/benchmark-scenes.md#measure-raster-skin-on-the-character-bust)
compare skin with ordinary PBR in one process and record the GPU time and the
skin targets' memory. Metal reports one timing per command encoder, so the
three passes' shares of the difference are not measured separately there.

Reuse the [World material document and its undo history](../development/editor-workspace.md#edit-a-coated-diffuse-material-from-world).
An artist must be able to import the bust, assign and edit hair and skin
materials, undo and redo, save and reopen, and reimport with slot mappings
and overrides preserved. A rejected edit reports an actionable repair at the
point of edit and preserves the last drawable view. For game delivery, cook
and package that saved World in an
[independent project built against the installed SDK](../development/project-sdk-workflow.md).
Verify retained material assignments, textures and shader dependencies, and
compare the clean package's rendered output with the editor on a declared
target and raster profile. The standalone qualification depends on both
raster features, and no single raster profile shades both, so it qualifies the
one saved bust World through the forward lit profile for hair cards and the
clustered deferred profile for skin. See
[Qualify hair and skin in a standalone game](../development/hair-skin-standalone-qualification.md)
and the [`hair_skin_bust` fixture](https://github.com/The-Ludus-Project/Ludus/tree/develop/tests/sdk_consumer/hair_skin_bust).
[Installed SDK #1400](https://github.com/The-Ludus-Project/Ludus/issues/1400)

### Static strands in reference captures

The Hair Curls prototype uses compact cubic sweeps. Its
[geometry preflight](../development/benchmark-scenes.md#check-the-hair-curls-strand-proxy-budget)
rejected the four- and eight-sided triangle tubes against the 1 GiB budget.
The compact hierarchy fits the entire black lock and preserves the tangent
and signed cross-section offset needed by Chiang's near-field model.
It uses an ordinary compute pipeline and shader BVH traversal. The physical
acceptance target for this prototype is Vulkan with compute storage.

Supply `ReferenceCaptureDescription::StrandsOrNull` with a nonempty borrowed
array of world-space cubic spans, shared Chiang parameters and a geometry
budget. Give every physical strand a stable ID and set cap flags only at
its endpoints. Begin and Update copy the inputs. Set `RouletteDepth` to
`MaxDepth`. Start from an empty snapshot, keep a finite camera range and
supply a constant RGB environment or an HDR environment map. For
`GpuCompute`, compile the `renderer_reference_strand` and
`renderer_reference_reduce` SDK recipes and enable reference rendering with
`HasStrandTrace` set. The usual `CpuOracle` setup takes the same description.

The profile estimates a bounded-depth RGB integral with continuation samples
from the Chiang mixture and the environment evaluated on escape. Flat caps
absorb and the first continuation query excludes the just-hit span, whose
internal scattering the fiber event already estimates. Unresolved bounded
intersections fail the capture with a traversal diagnostic. Native hardware
ray queries, interactive preview, triangle instances, analytic lights,
atmosphere backgrounds, participating media, optical connections and active
roulette return `Unsupported`. Geometry that exceeds its budget returns
`CapacityExceeded`; a rejected update preserves the previously accepted
capture and its samples.

A [saved World](../development/editor-workspace.md#capture-a-static-groom) can
supply the spans. `ludus::content::scene_cook::CookStaticGroom` reads a geometry include in two passes. It
counts before allocating, converts uniform cubic B-splines to Bézier spans
and publishes the complete array on success. The caller owns the array and
deducts its storage from the capture's geometry allowance. Source order
defines identity, so reordering shapes changes IDs. The include remains
part of the project and must travel with the World.

The strand compute kernel splits each row band into linear tiles of at most
128 pixels and submits one ray segment per depth per tile.
This bounds work between submissions on dense locks. Three extra float4
words per pixel keep the ray, throughput and strand identities on the GPU.
A terminated pixel retains its status until the final reduction. Only a
complete valid path commits to the compensated sums. The CPU and GPU first
reject spans whose projected control hull lies entirely to one side of
the ray after expansion by the radius and rounding allowance.

For the [Hair Curls comparison](../development/benchmark-scenes.md#reproduce-the-saved-groom-comparison),
set `BacklightDirectionWorld` to a unit vector toward the backlight.
An escaping ray multiplies the environment by the square of the positive
part of its dot product with this vector. Zero disables the multiplier.
With `ShouldGroupByStrand`, primary escape still goes to Emission. Direct
collects paths that encounter one distinct strand ID, even across multiple
spans. Indirect collects paths encountering at least two IDs. This changes
attribution only. Both options are part of capture identity.

[Raster strand reconstruction](https://github.com/The-Ludus-Project/Ludus/issues/2505)
and [live deformation](https://github.com/The-Ludus-Project/Ludus/issues/1249)
remain separate work.

[Strand prototype #1374](https://github.com/The-Ludus-Project/Ludus/issues/1374) ·
[Chiang et al.](https://media.disneyanimation.com/uploads/production/publication_asset/152/asset/eurographics2016Fur_Smaller.pdf) ·
[Procedural traversal #1246](https://github.com/The-Ludus-Project/Ludus/issues/1246) ·
[Animation #1181](https://github.com/The-Ludus-Project/Ludus/issues/1181) ·
[RT3 #1249](https://github.com/The-Ludus-Project/Ludus/issues/1249)

## Lighting and the default pass sequence

The [ForwardLit graph](../development/render-graph-templates.md#use-the-forward-lit-template)
passes the same scene light list to each material. L4 retains the eight lowest
source IDs from up to 128 analytic lights and reports the number omitted in
`GetReport().Resources.DroppedLights`. A nearby point light can therefore be
omitted even when it is the only light in range of a particular mesh. Unity’s
2018 lightweight forward pipeline selected up to eight lights **per object**.
That distinction matters when choosing a profile for a scene with many local
lights. [Tim Cooper, *2018 and Graphics*, “Lightweight Rendering Pipeline”](https://web.archive.org/web/20180121165007/https://blogs.unity3d.com/2018/01/18/2018-and-graphics/)

L5 adds an opt-in CPU/texture clustered profile across the
portable backends. Future compute assignment requires a compute/storage-capable
profile and its own measurement gate. Cluster bounds and light lists
must be conservative, capacity-checked and inspectable; overflow uses a declared
bounded fallback rather than corrupting memory or silently dropping arbitrary
lights. WebGL 2 retains CPU assignment and the L4 light-list option. Deferred shading, visibility
buffers, bindless, mesh shaders and ray tracing are separate options, not startup
requirements; their bandwidth/material/platform costs need workload evidence.

The review of Billeter, Olsson and Assarsson's “Tiled Forward Shading”
(*GPU Pro 4*, II.4, sections 4.4–4.8) adds a correctness rule: transparent lighting
cannot reuse light rejection derived only from opaque occupied depths. Start
with a regular view-space 3D grid covering the declared near-to-lighting-far range
and conservative light-volume intersections, independent of opaque occupancy.
Infinite-far camera projections still require a finite lighting range and a
declared farther-surface fallback. Later opaque-only depth/normal pruning uses
separate lists. Empty sky samples and every MSAA sample need explicit handling.
Thanks to the authors; their historical timings are not Ludus performance evidence.

Harada, McKee and Yang's “Forward+” (*GPU Pro 4*, II.5, sections 5.3 and 5.6)
motivates compact culling bounds separate from shading properties, occupancy
visualization and independent shadow budgets. Use a fixed-stride capped list per
cluster initially. Bounds-check both the local append and total buffer extent;
store the **written** count, never an unbounded attempted count. Saturation sets
an overflow flag and makes the shading variant select a stable bounded fallback
list prepared on the CPU and uploaded before assignment; this needs no synchronous
GPU readback. Async telemetry reports affected clusters and quality reduction.
Unshadowed lights and shadow assignments have independent limits. Compact
prefix-sum lists, light BVHs and 2.5D masks are
later alternatives. Thanks to the authors; do not copy their demonstration's
fixed workgroup/list capacities or make opaque depth masks authoritative for
transparent shading.

Use linear RGB shading, a documented GGX metallic/roughness BRDF with energy
conservation, roughness floors and numerical guards. Define directional light
illuminance in lux and point/spot luminous intensity in candela; author lumens
only through an explicit solid-angle conversion. Radius/cutoff and temperature
conversion are bounded; world distance is in meters. An emissive material does
not automatically illuminate surrounding objects. Exposure belongs to each view;
the initial mode is manual and stable. BRDF details, artistic approximations and
reference fixtures must be specified in the lighting implementation change.

Static direct lighting may be baked into lightmaps, while irradiance probes
approximate indirect diffuse for moving objects; filtered reflection environments
serve indirect specular. Cook versions carry bake-space transforms, UV/chart data,
normalization, scene/dependency hashes and encoding. Keep baked direct and dynamic
direct contributions distinct to avoid double lighting. A moved baked object/light
invalidates its bake or uses a documented dynamic fallback. Lightmap packing,
probe placement and content quality belong to cook tools; rendering only consumes
ready versions. Missing bakes select a declared neutral/ambient fallback.

Dynamic shadows use bounded directional and local-light allocations. Each extra
projection counts against the per-view draw and memory budgets. The
[large-world visibility design](#large-world-raster-visibility) defines how the
default graph scales its directional and sky coverage.

An initial lit view follows this author-visible sequence:

| Stage | Inputs and outputs |
| --- | --- |
| Upload readiness | Exact prepared versions become available before their first use |
| Shadow passes | Light views and conservative caster lists produce depth maps |
| Optional depth prepass | Opaque/masked geometry produces depth; enabled only by measured benefit |
| Optional cluster assignment | View/light bounds produce capped cluster lists |
| Opaque/masked forward | Geometry, direct lights, bakes and environment produce linear scene color/depth |
| Sky and transparent | Declared depth behavior and ordered blending into scene color |
| Scene effects | Authored AO/temporal/other variants with explicit inputs/history, initially disabled |
| Exposure/tone mapping | Scene-linear HDR, when supported, becomes display-linear color |
| Debug/UI/text | Display overlays compose in linear display space at presentation resolution |
| Output | Encode once according to the actual attachment/output contract, then present |

World-space debug may instead compose into scene color **after** temporal effects
and history production, before exposure/tone mapping; use retained scene depth
for testing. Display overlays are display-referred. Tag the domain so neither is
tone-mapped twice and debug primitives do not enter temporal history.
HDR attachments/blending and multisampling require format/capability checks;
the portable baseline has an authored LDR path. Hardware sRGB output and shader
encoding are mutually exclusive. On a nonlinear unorm target lacking linear
blending, composite into a supported linear intermediate then encode once.
Antialiasing starts with a simple spatial variant or verified MSAA path (the Editor viewport's FXAA is the
spatial variant; see the output pass above); TAA is a later feature needing motion vectors, jitter and history rejection tests.

Depth-guided scene effects read one opaque depth per pixel. A blended surface
drawn afterwards without depth therefore takes the background's depth of field,
motion, occlusion and reflections. In *ADAM: Episode 3*, a helmet visor showed
this failure. The production fix drew it as opaque into a second fully shaded
frame that reused the first frame's G-buffer and depth. Both frames were
post-processed, then composited by the visor's blurred alpha. The default
deferred profile admits no blended materials yet. When the first blended raster
path meets a qualified depth-guided effect, compare that composite with
blending before and after the effects for one named shot.
[Parsaie and Jiang, Unity Blog, 2018, on Marian's visor](https://web.archive.org/web/20180126094714/https://blogs.unity3d.com/2018/01/24/rendering-and-shading-in-adam-episode-3/) ·
[#2925](https://github.com/The-Ludus-Project/Ludus/issues/2925)

## Large-world raster visibility

Proposed for the default clustered deferred graph. The current graph fits
one map per admitted directional light and 64 fixed sky-direction maps to the
World's scene bounds. With an illustrative 18 km light-space span, the 1022-texel
directional interior samples about 18 m per texel and the 126-texel sky
interior about 143 m per texel. The projected span varies by direction. Both
scales can miss a room-sized roof, and the sky shader's texel-scaled receiver
offset also grows with the span. Measure direct visibility per light and
diffuse sky visibility separately. The [current graph
guide](../development/render-graph-authoring.md#directional-shadows) describes
the shipped fit, filtering and scene resource reports.

### Stabilized directional cascades

The default clustered deferred graph can fit one stabilized near cascade for each
admitted directional light and retain its whole-scene map for far receivers and
fallback. The [Metal doorway replay](../development/render-graph-authoring.md#doorway-replay-on-metal)
records the measured near and whole-scene footprints and split error. Keep light
selection and shadow eligibility tied to the light's source identity. Sun and
Moon each get independent visibility when both are admitted. The default graph
owns cascade selection, atlas allocation and lifetime. World extraction and
games continue to supply camera, light and caster inputs through the existing
renderer boundary. Preserve the caller-authored atlas contract described in
[Immutable shadow atlases](#immutable-shadow-atlases).

- Derive a finite near receiver slice from the unjittered camera, including a
  blend interval at the split. Enclose it in a sphere, use a padded square in
  the light basis, and snap its center to a world-anchored texel grid. Keep the
  footprint size fixed for a given lens and split. Select by unjittered
  view-space depth and blend visibility where both maps provide valid coverage.
- Extrude the guarded receiver footprint toward the light when collecting
  casters. Include offscreen roofs, masked geometry and terrain ridges whose
  bounds can intersect that volume. Fit conservative light-space depth
  independently of XY, with padding for bias and filtering. Whole terrain
  meshes remain valid caster inputs. Use finer terrain bounds when available
  and measure the draw and triangle cost of large single meshes.
- Start with the current conventional light depth and four-tap caster-plane
  comparison. Bound bias using the chosen light-space depth range, effective
  texel size and reconstructed receiver uncertainty. Keep filter taps inside
  the tile. Measure both self-shadowing and detached contacts at grazing
  incidence. If far casters force a depth span that makes packed depth too
  coarse, qualify a higher-precision representation against these measurements.
- Reuse a region while its snapped projection, caster coverage, geometry,
  transforms and opacity inputs remain valid. A light-direction change
  invalidates that light's affected regions. Intensity and color affect
  admission and shading, and can reuse compatible visibility. Include
  committed terrain coverage in the cache identity. Measure rebuilds caused
  by coarse scene revisions during ordinary player and shutter motion.
- Publish matching shadow data and view metadata through the existing
  candidate and submission lifecycle. During preparation, use compatible
  coarse coverage for a new view. Keep the last drawable accepted view when
  replacement preparation fails. Retain resources through GPU completion and
  account for overlapping generations. On atlas or draw-budget exhaustion,
  use the valid whole-scene map and report the downgrade. Retain the declared
  out-of-coverage behavior, and verify older graph packages and unsupported
  profiles through their existing raster route.

An initial Metal prototype can pack two 512 × 512 tiles in a separate
1024 × 1024 attachment to preserve the existing mesh-light and sky slots.
RGBA8 and a 32-bit depth attachment together occupy 8 MiB before alignment per
generation. The prototype must measure actual allocation, submission cost and
peak overlap. Keep this private to the renderer and RHI. Qualify any new
binding or package layout through the source build and installed SDK before
requiring it. [Directional implementation and acceptance #1723](https://github.com/The-Ludus-Project/Ludus/issues/1723)

### Diffuse sky visibility

At each receiver, integrate incident sky radiance over visible directions
weighted by the surface cosine. Compare the existing maps with independent
geometry rays at the same 64 directions, then compare both with a converged
hemisphere integral. The first comparison measures spatial lookup error. The
second measures the directional discretization, including narrow openings.
Match the production treatment below the horizon or measure that contribution
separately. Keep diffuse sky, analytic direct light and baked diffuse bounce
independently inspectable.

If spatial error dominates, prototype a bounded, world-anchored local region
using the existing direction set. Include remote up-sky casters or combine
local and distant blocker coverage per direction. Keep the visibility cache
independent of sky radiance and camera motion. Invalidate affected regions when
caster geometry, transforms, opacity or terrain coverage changes. For an
unavailable or exhausted local region, use the coarse sky path and report
its coverage. If angular error or the resolve cost dominates, compare with a
compact directional visibility field. Qualify interpolation at thin walls and
openings with directional radiance and geometry-ray controls. [Baseline sky
visibility #1620](https://github.com/The-Ludus-Project/Ludus/issues/1620) ·
[Large-world sky acceptance #1724](https://github.com/The-Ludus-Project/Ludus/issues/1724)

### Qualification and SDK delivery

Use a redistributable roof, wall, doorway and shutter fixture inside a landscape
spanning approximately 18 km. Keep the landscape in the submitted scene and
caster set. At fixed world-space receiver probes, record raw visibility and
scene-linear radiance before tone mapping. Use **Shadow coverage** and
**Light** for Sun and Moon, then **Sky visibility** and **Sky diffuse** with
the sky radiance preserved. Include covered, opening,
exterior and roof-removed controls. Test a grazing angle and an offscreen
caster whose shadow crosses a visible receiver. Walk and turn through the
doorway in both directions, cross the split, resize and test a camera cut.
Independently test pending, failed and successful publication and stale
completion.

Starting targets are direct visibility at most 0.05 in known shadow and at
least 0.95 in known light away from the filter band, a near footprint at most
0.10 m per texel, and camera-induced drift at most one effective near texel
against world-space edge samples. For sky, start with at most 0.10 absolute
visibility error and diffuse luminance error at most 10% of the exposed
control. Choose probes whose dense oracle predicts distinct covered and
opening values. Confirm the thresholds on the reference geometry before
collecting acceptance evidence.

Report light and cascade identity, split and overlap, active sky region,
metres per texel, bias, caster draws and triangles, invalidation cause,
fallback and generation. On named macOS/Metal hardware at fixed resolution,
record cold preparation, warmed shadow and resolve median and p95 timings,
presented frame pacing, atlas occupancy and peak live bytes. Use the
initial incremental GPU p95 budgets of 1.5 ms for the near cascades and
3 ms for sky refinement as prototype gates. Start with caps of 8 MiB for
additional direct map attachments and 16 MiB for additional resident sky
map color per generation. Measure steady and replacement memory independently,
including private depth and temporary attachments.

Exercise **Force raster** in the editor and a native app built against a
relocated arm64 macOS Development SDK at the same engine revision. Recook the
default graph from that SDK, record the graph identity and compare the same
probes and camera path through editor Run and a bundled launch outside the
project directory. Verify the existing fallback on another supported raster
backend and an older graph package. See the [lighting view
guide](../development/editor-workspace.md#inspect-lighting-terms) and the
[SDK installation workflow](../development/project-sdk-workflow.md#install-an-sdk).

### Later shadow techniques

Use fixed stabilized cascades as the portable baseline. Compare
sample-distribution splits when a measured scene wastes resolution or submits
too many casters with fixed splits. Quantize changes and measure coverage and
edge motion at a camera cut or disocclusion. Evaluate moment filtering after
projection tuning if edge aliasing remains, with matched light leak,
contact error and memory tests.
[Lauritzen, Salvi and Lefohn, *Sample Distribution Shadow Maps*](https://doi.org/10.1145/1944745.1944761) ·
[Moment filtering #1717](https://github.com/The-Ludus-Project/Ludus/issues/1717)

Adaptive shadow maps refine a bounded hierarchy in response to receiver demand.
Virtual shadow maps take that approach to page residency and directional
clipmaps. Consider a Metal prototype once fixed cascades miss a measured quality
target and the renderer can bound caster submission per page, residency,
invalidation and fallback. Compare camera cuts, large terrain primitives and
rotating celestial lights against the fixed-cascade baseline. Qualify each
required capability on the target device.
[Fernando et al., *Adaptive Shadow Maps*](https://www.graphics.cornell.edu/pubs/2001/FFBG01.pdf) ·
[Epic's Fortnite virtual shadow map report](https://www.unrealengine.com/tech-blog/virtual-shadow-maps-in-fortnite-battle-royale-chapter-4) ·
[Apple Metal feature tables](https://developer.apple.com/metal/Metal-Feature-Set-Tables.pdf)

Perspective and trapezoidal shadow maps, which warp one map toward the camera,
are not candidates. Tom Forsyth's *Practical Shadows*, GDC 2004, lists the
special cases each warp must handle: directional lights become point lights,
and casters can lie behind the camera plane. Warped shadows also shimmer as the
camera moves, and a camera facing the light gains nothing. Stabilized cascades
avoid these cases with a fixed footprint per split. Forsyth's alternative of
several frustums per light, each sized to the texel density its objects need,
is the demand-driven idea that adaptive and virtual shadow maps above refine.

The fixed-footprint design adapts Michal Valient's enclosing-sphere stabilization
and Microsoft's texel placement and filter guidance. The directional sky-field
candidate draws on Sloan, Kautz and Snyder's separation of incident lighting
and precomputed transfer.
[Valient, *The Rendering Technology of Killzone 2*, GDC 2009](https://www.guerrilla-games.com/media/News/Files/GDC09_Valient_Rendering_Technology_Of_KillZone_2_Extended_Presenter_Notes.pdf) ·
[Microsoft, *Cascaded Shadow Maps*](https://learn.microsoft.com/en-us/windows/win32/dxtecharts/cascaded-shadow-maps) ·
[Sloan, Kautz and Snyder, *Precomputed Radiance Transfer*, SIGGRAPH 2002](https://www.cs.jhu.edu/~misha/ReadingSeminar/Papers/Sloan02.pdf)

## Clear-sky atmosphere design

[ADR 0030](../decisions/0030-atmospheric-lighting.md) proposes sharing filtered
sky lighting, caching directional visibility and resolving aerial perspective
from a volume. The implementation below supplies the comparison baseline.

Add an **Atmosphere** entity to the World to render a spherical Earth-like sky
lit by an authored distant Sun. The first viewport milestone covers a clear
sky, a resolved solar disk, sunsets and the sunlit portion of twilight for
cameras at or above the surface and inside the atmosphere. A sunless ray can
go dark in this profile.
The [World environment architecture](world-environment.md#atmospheric-transport-and-renderer-integration)
defines how clouds and local fog compose with the clear-sky path.

### Ownership and inputs

- Choose **Atmosphere** from the World's existing entity creation menu. The
  editor adds and selects the entity in one undoable edit. Edit its Transform
  and Atmosphere component in **Properties**. Transform position in world metres
  anchors the surface, and rotation maps the entity's local +Y to outward up.
  The **Earth clear sky** preset supplies the physical radii independently of
  entity scale. The component stores the preset, the Sun's angular radius in
  degrees, and a reference to a directional light by persistent entity identity.
  Extraction converts the angle to radians. Save, delete and undo through the
  ordinary World document operations.
- A0 admits one Atmosphere entity per World. A World without one uses its
  ordinary background. If an add or duplicate would create a second Atmosphere,
  reject the edit and identify the existing entity to edit or remove. If a
  loaded World has conflicting Atmosphere entities, identify them and use the
  ordinary background until the author resolves the conflict. The game or editor
  owns the clock and light transform. Reuse the
  [celestial directional light drivers](../development/editor-workspace.md#celestial-directional-lights)
  for moving the Sun.
- Extraction resolves the selected light into a unit world direction **toward**
  the Sun and RGB illuminance on a perpendicular plane, in the renderer's
  linear RGB photometric convention. Use that direction for the disk and
  scattering. Preserve the authored illuminance and direction even when a
  celestial driver would suppress direct ground lighting below its geometric
  horizon. The sphere tests light visibility independently at each scattering
  point, including points above a viewer already in shadow. A disabled light
  contributes zero. A newly added Atmosphere can be saved with an empty Sun
  reference. An empty or unresolved reference uses the ordinary background
  and identifies the **Sun** field in Properties so the author can select a
  directional light. Preserve an unresolved identity so undoing deletion of
  the referenced light restores the binding.
- GraphicsRenderer owns the immutable resolved atmosphere, the prepared GPU
  textures and per-view sampling state. Keep profile and view data distinct.
  Compute planet-relative inputs from the local surface anchor using binary64
  on the host. Keep the camera-relative world reconstruction already used by
  the renderer. Pass altitude and radial up explicitly and use stable ray
  intersections near the horizon. The planet centre is derived from the
  anchor, up and bottom radius. The atmosphere adds no mesh or physics shape.
- The built-in profile owns the bottom and top radii, altitude density laws,
  scattering and absorption coefficients in inverse metres, and normalized
  phase functions in inverse steradians. Use Rayleigh molecules, exponential
  aerosol density with a Cornette–Shanks phase approximation, and a tent
  profile for ozone absorption. Use the Earth defaults from the sample for
  Sébastien Hillaire's *A Scalable and Production Ready Sky and Atmosphere
  Rendering Technique*, §4 (Computer Graphics Forum, 2020). The sample's
  aerosol extinction is 4.440 × 10⁻⁶ m⁻¹ and scattering is 3.996 × 10⁻⁶ m⁻¹,
  so absorption is 0.444 × 10⁻⁶ m⁻¹. Table 1 lists 4.40 × 10⁻⁶ m⁻¹ in its
  absorption column. Thank you to Hillaire for the Earth profile and LUT
  parameterizations. [Paper](https://doi.org/10.1111/cgf.14050),
  [accompanying sample defaults](https://github.com/sebh/UnrealEngineSkyAtmosphere/blob/master/Application/SkyAtmosphereCommon.cpp#L8-L42).

### Light transport and raster integration

For a ray, return two independent quantities, RGB transmittance `T` and
scene-linear in-scattered radiance `Lscatter`. Integrate extinction (scattering
plus absorption) through the shell using Beer–Lambert transmittance. Integrate
single scattering along the view segment with view transmittance, the local
scattering coefficient and phase function, and transmittance toward the Sun.
Use zero incident sunlight at a sample if the ray from it to the Sun hits the
planet. The cosine for forward scattering is the dot product of the outward
view direction and the direction toward the Sun. Stop at the first opaque
boundary or top-of-atmosphere exit. A ground hit ends the integral with a dark
boundary. For an exit, compose `Lscatter + T * Lboundary`. In vacuum, the
result is the boundary radiance. The same segment contract can later composite
aerial perspective over geometry by using surface radiance at the finite
endpoint.

Start with Hillaire's transmittance and sky-view LUTs (§5.2–5.3). The
transmittance table depends on the profile and quality. Its domain is rays
that reach the top of the atmosphere. Test ground intersection before lookup.
The sky-view table depends on that profile, observer altitude, the zenith
angle of each active light, cloud shade and quality. Store scattering for
unit incident illuminance and multiply by source RGB at composition.
Use a horizon-focused parameterization that
keeps ground-hit and top-exit samples on separate filter domains. Camera
rotation, viewport size and exposure reuse both tables. Pure camera motion
that changes altitude or a light's zenith angle updates the sky-view table.
Reconstruct each basis from radial up and the light direction with a stable
pole convention. The Earth profile allocates a 256 × 64 RGBA16F transmittance
table per deferred program and a 192 × 128 RGBA16F sky region per light.
[Moonlit air](world-environment.md#moonlight-through-the-air-and-clouds)
adds the second region only at night, below the Sun's in the same texture.
The two table types use 96 and 80 quadrature steps respectively. Live and
candidate views share matching tables, and RHI's submitted texture state
distinguishes a usable table from an abandoned frame. Orthographic views use
the camera's centre altitude and parallel view rays. Builds configured without
the offline Slang compiler reject the atmosphere request.
Publish matching inputs and texture generations together once ready. A
pending, failed or stale candidate preserves the last drawable viewport
generation. Existing frame leases govern retirement.

In the default [clustered deferred resolve](../development/render-graph-authoring.md#default-clustered-deferred-lighting),
draw the sky with the same scene-linear exposure, tone map and output encoding
as the material resolve. The sky draw preserves depth. The material resolve
then overwrites covered samples and leaves the sky elsewhere. This placement
requires no new graph shader bindings or HDR color edge. Evaluate the solar disk at
pixel resolution with edge coverage and analytic ground occlusion, then
attenuate it by view transmittance. The disk-average radiance for angular
radius `a` and top-of-atmosphere perpendicular illuminance `E` is
`E / (pi * sin(a)^2)`. A resolved disk multiplies this by
`(1 + p/2) * mu^p` per RGB channel, with `mu` the cosine between the viewing
ray toward the observer and the visible solar surface normal. The factor
has unit mean over projected disk area, so the profile preserves `E` in each
channel. As the pixel footprint approaches the disk radius, blend toward the
disk-average radiance. The scattering term uses a directional Sun
approximation. Keep the disk out of the sky-view texture and apply exposure
once to the result.

Thanks to Sébastien Hillaire for presenting solar limb darkening in
*Physically Based Sky, Atmosphere and Cloud Rendering in Frostbite*, SIGGRAPH
2016 course notes, §4.1.3 and Appendix B. The three-channel approximation uses
power-law fits from Daniel Hestroffer and Christian Magnan, *Wavelength
dependency of the Solar limb darkening*, §2 and Table 2. Ludus normalizes the
fit to its authored perpendicular illuminance.
[Frostbite course notes](https://media.contentapi.ea.com/content/dam/eacom/frostbite/files/s2016-pbs-frostbite-sky-clouds-new.pdf) ·
[Solar measurements](https://ui.adsabs.harvard.edu/abs/1998A%26A...333..338H)

### Opaque raster lighting

The default World enables atmospheric lighting for its Atmosphere entity. The
SDK's `ShouldLightScene` setting defaults to false for background-only views.
For atmospheric lighting, pass the linked directional light's stable
`SunSourceId` alongside the same direction and top-of-atmosphere illuminance
used for the sky. The deferred resolve attenuates that light at each receiver
and applies its existing shadow visibility. Other lights retain their authored
inputs.

The Atmosphere entity's height is the height of the planet's ground, which hides
the Sun and Moon from surfaces below it. A floor at that height is lit. The resolve
rebuilds a surface's height from depth, so rounding puts such a floor on either side
of the ground. Surfaces at most 0.5 m below the ground
(`LUDUS_ATMOSPHERE_GROUND_TOLERANCE_METRES`) therefore count as lying on it and
receive the light that reaches height zero. Lower surfaces receive none, so place the
entity at or below the lowest floor that should be sunlit
([#4121](https://github.com/The-Ludus-Project/Ludus/issues/4121)). The tolerance
applies to surfaces. A camera below the ground still gets no atmosphere, because its
altitude comes from the camera position rather than from depth.

A 32 × 32 table stores isotropic multiple scattering by altitude and solar
zenith. The raster model follows Hillaire §5.5 with 32 angular samples and 24
steps per ray. It estimates the higher orders by repeatedly returning the
locally averaged fraction of scattered radiance, using a black ground boundary.
The sky-view integral adds this source to single scattering. Opaque materials
use cosine quadrature for diffuse sky irradiance and a roughness-dependent GGX
filter for specular sky radiance, both sampled from the observer's sky view.
The GGX samples advance in order of decreasing projected cosine. The filter
stops once that cosine reaches zero because all remaining weights are zero.
The sky replaces the authored environment contribution while the atmosphere is
active. The sky lighting table omits the solar disk, which is already represented
by the linked direct light.

The deferred resolve integrates extinction and in-scattering over the finite
camera-to-surface segment, clipped to the shell or ground. A short daylight
ray can use fewer than the usual 16 midpoint samples. For segments up to
4 km with solar zenith cosine at least 0.1 and no cloud shade, the shader
bounds the change in altitude using radial travel and planetary curvature.
It uses two samples within a quarter of the aerosol scale height and four
within one scale height. Longer or steeper paths, low Sun and cloud shade
retain 16 samples. The resolve applies the result to lit surface radiance
before exposure and tone mapping. It reuses texture slots after the G-buffer
pass and keeps the graph package interface intact. Transparent surfaces and other renderer
profiles remain outside this integration. If the
camera leaves the atmosphere shell, surfaces use the ordinary raster lighting.

An Atmosphere is an optional World feature. `RenderGraph::Update` admits a
camera with an enabled Atmosphere in a graph without the clustered deferred
programs, and clears that camera's Atmosphere for the graph's raster passes.
Ray kernels draw it through two scene functions instead.
`EvaluateEnvironment` reads a CPU-resolved distant sky, the same one the RT1
reference uses (below), and the linked Sun carries the transmitted illuminance.
`ApplyAerialPerspective` reads a table of haze along view segments from the
camera's altitude. The builder records which functions a kernel calls from its
reflected bindings. `GetWorldFeatureSupport` reports each feature as Supported,
Approximated or Not rendered. `RenderGraphReport::UnrenderedWorldFeatures`
names the features the World uses and the graph does not draw. The editor
reports those as a warning, not a rejection. The functions, their limits and the
editor's table are described under
[World features](../development/render-graph-scene-shaders.md#world-features).

### Shared atmospheric environment

[ADR 0030](../decisions/0030-atmospheric-lighting.md#share-the-incident-light)
shares the incident sky light of Atmosphere-lit views. Issue
[#3569](https://github.com/The-Ludus-Project/Ludus/issues/3569) publishes that
light as a world-oriented environment. The diffuse and specular filters of
[#3570](https://github.com/The-Ludus-Project/Ludus/issues/3570) will read it.
Until then no resolve samples it, so frames are unchanged.

**Contents.** A generation holds what `SampleAtmosphereEnvironment` returns for
each direction. It adds the solar and active lunar sky regions weighted by
their illuminances, then composes the result with the
[cloud layer's environment](world-environment.md#light-under-clouds).
The solar and lunar disks, stars and planets are excluded. The authored Sun and
Moon stay separate direct lights, and the sky draw keeps the visible disks. A
World without an Atmosphere, or whose Atmosphere does not light the scene, holds
no generation and keeps its existing environment path.

**Layout.** The RGBA16F target is 257 × 128 texels
(`renderer_atmosphere_layout.h`, `LUDUS_ATMOSPHERE_ENVIRONMENT_*`):

- Columns span a closed turn of azimuth about the observer's radial up, in the
  frame `MakeAtmosphereSampleBasis` builds from that up alone.
- Rows repeat the sky table's elevations: 64 above and 64 below the geometric
  horizon, each half filtered on its own. The texels of a half's horizon row
  read the table at that row, so the horizon stays a filter boundary.
- Texels hold radiance divided by the view's sky visibility irradiance scale,
  which keeps a noon sky inside half-float range. On moonlit nights the
  scale uses the larger of peak lunar illuminance and 1/16384 of peak solar
  illuminance. This preserves faint moonlight when the Sun below the horizon
  still has its full boundary illuminance.

`SampleAtmosphereLightingEnvironment` inverts the mapping. One generation is
394,752 logical bytes, counting the RHI's private Depth32Float.

**Key.** A generation is keyed by every input its texels read
(`AtmosphereEnvironmentKey`):

- the observer's radial up and altitude
- the direction and illuminance of each light that contributes to the sky
- the cloud layer's up, base, top, extinction and phase asymmetry, its weather
  coverage threshold, and whether it is a weather layer
- the camera's height clamped to the layer
- the format, version and table filtering

The camera's orientation is not part of the key. Neither is the camera's
position across the deck, nor the weather map's drift. Turning in place
therefore reuses the generation. Climbing, a moving Sun or a changed cloud
layer each build a new one. On a curved planet, a horizontal move also changes
the radial up and builds a new generation.

**Sharing and retirement.** Each graph's atmosphere program counts references
to its generations. A view acquires the generation for its key when it is
prepared. The candidate view of an Update is prepared while the current view
still holds its generation, so the two can be live at once. They share one
generation when their keys are equal, and the old one is retired with the
current view otherwise. A generation is drawn under the
`Deferred/AtmosphereEnvironment` GPU scope until an accepted submission defines
it, and every later frame and view reads it as published. Releasing the last
reference destroys its handles. Submitted frames that read the generation keep
the RHI resource alive until they complete. A generation that cannot be created
counts as a failure. Its view keeps the per-pixel evaluator, and the next view
generation retries.

**Report.** `RenderGraph::GetAtmosphereEnvironmentReport` returns live and peak
generations and bytes, hits, builds, draws, retirements and failures. The
renderer tests check reuse on rotation and on replacement with equal inputs.
They check a rebuild for each input, the overlap of candidate and current
views, first use, injected failure, and Worlds without Atmosphere lighting
(`tests/render_graph_atmosphere_environment_tests.cpp`).

**Accuracy and cost on Apple M5.** A test-only probe draws 64 directions: four
elevations on each side of the horizon at ±0.25°, ±1.5°, ±9° and ±54°, each at
eight azimuths starting 3° from the Sun. It writes the environment lookup and
`SampleAtmosphereEnvironment` for each direction as exact float32 bits.
The tests declare their tolerances before measuring: 3% relative error away
from the horizon and 10% within a quarter degree of it. Errors below 0.1% of
a channel's brightest probe are not compared relatively. Measured worst
relative errors were:

| Sky | Away from the horizon | Within 0.25° of it |
| --- | --- | --- |
| Noon, Sun 64° up | 0.12% | 0.10% |
| Dusk, Sun 2° up | 0.35% | 0.09% |
| Twilight, Sun 1.7° below the horizon | 0.11% | 0.10% |
| Dusk at 3 km | 0.10% | 0.09% |
| Overcast at noon, extinction 0.02 per metre over 500 m | 0.13% | 0.08% |

These errors are the size of RGBA16F rounding. Dividing by the irradiance
scale keeps texels near one. A direction whose radiance falls below about
6 × 10⁻⁵ of the scale stores a subnormal half float and loses relative
precision.

With the Sun moving every frame, each frame rebuilt one generation. The
median `Deferred/AtmosphereEnvironment` GPU time was 32.8 µs per rebuild over
20 frames, with a peak of two live generations (789,504 bytes) while the
candidate and current views overlapped. A steady sky drew nothing over 20
frames. Other builds shared the machine during the measurement. A view that
draws no geometry skips the deferred resolve, so it holds no environment.
Backends other than Metal are listed as gaps in the
[GPU coverage ledger](../development/gpu-coverage-ledger.md#ledger).

### Reference capture of an Atmosphere

RT1 shares the raster resolve's solar sky and transmitted direct lights.
Its sky omits the raster sky's scattered moonlight. When an Atmosphere
lights the scene and the camera is inside its shell,
`ResolveAtmosphereEnvironment` evaluates the transmittance, multiple-scattering
and sky-view tables on the CPU, at the camera's altitude and solar zenith, with
the shader's parameterizations, quadrature and bilinear lookups in binary64. The
profile constants and step counts come from `renderer_atmosphere_layout.h`, which
the Slang tables also read. The function writes a latitude/longitude image of
the disk-free sky, averaged over 2 × 2 directions per texel. The editor uses
512 × 256 texels, about one sky-table texel each. It also returns the linked Sun's
illuminance after transmittance at the observer, zero below the geometric horizon.
The editor's reference capture supplies the image as the capture's environment
map. It replaces the imported environment, as the raster's atmosphere lighting
does. Both RT1 paths bilinearly reconstruct its radiance on primary misses, with
longitude wrap and latitude clamp. The capture also gives the `SunSourceId`
directional light that illuminance.
The CPU oracle and GPU compute therefore sample one input through their existing
environment and directional-light estimators. Other lights are unchanged. Both
light every surface with the Sun resolved at the camera, so neither has the raster's
[ground cutoff per surface](#opaque-raster-lighting). A camera
below the ground or above the shell, or an Atmosphere that does not light the scene,
leaves the capture's inputs unchanged.

For observers inside the atmosphere shell, primary rays that miss geometry also
evaluate the Sun and Moon disks, procedural stars and unresolved planet points.
The CPU oracle and GPU compute use the same frozen directions, apparent radii,
lunar phase and RGB transmittance. The transmittance is sampled at the observer's
altitude in 256 directions from the geometric horizon to zenith (uniform in the
square root of the normalized zenith cosine), then interpolated for each ray.
The ground blocks the boundary below the horizon. Disks use the ray direction
directly. Stars and planets use the angular width of a pixel at image center to
filter unresolved sources. The Sun's limb profile preserves its normalized
disk radiance, and a dark lunar disk still blocks sources behind it.

RT1 traces visibility for sky and direct lighting, where the raster's cosine
and GGX sky quadrature is unshadowed. The celestial boundary contributes only
to primary misses and has no light-sampling PDF. The environment CDF continues
to sample the scattered sky, and the linked directional lights still supply
direct Sun and Moon lighting. This preserves one owner for each direct
contribution. Aerial perspective along scene segments, observer altitude
changes along paths, orbital views, the Milky Way band, and finite celestial
emitters in reflected or refracted paths remain outside this approximation. Tests cover four agreements. The CPU sky matches the
independent single-scattering quadrature within 8%. Its higher orders match the
24-order solution within 20%. The zenith Sun matches analytic optical depth
within 0.2%. The GPU sky pixels match the CPU tables within 8-bit quantization
plus 2%. A matched CPU-oracle and GPU-compute capture of the resolved sky and
attenuated Sun meets the raw-AOV tolerances of the
[GPU-compute reference](#gpu-compute-reference).

### Celestial background and orbital views

The Atmosphere entity's celestial provider supplies distant scene-linear radiance.
It evaluates a deterministic procedural star field, an optional Milky Way,
unresolved planet points and an optional Lambertian Moon. The Moon uses the
linked directional light's world direction and color.
Its phase comes from the visible disk normals and the direction toward the Sun.
The lunar disk masks background sources behind it. The renderer applies view
transmittance and planet occlusion to the celestial boundary before it adds
in-scattering and applies exposure and tone mapping. The celestial boundary
contributes to the displayed sky. Surface skylight and aerial perspective keep
their solar transport model.

Inside the shell, the sky view and transmittance tables serve the background.
For perspective cameras above the shell, a ray that misses it sees the
unattenuated boundary. A crossing ray integrates between the near and far
intersections, or stops at the ground sphere and hides the boundary. This
renders the limb and the visible atmosphere over a dark ground. SDK callers
opt in with `AtmosphereDescription::Celestial.IsEnabled`. Orbital backgrounds
support observer altitudes up to one billion metres. Orthographic views use
the in-shell range and the observer's common ray direction. The graph uses
its ordinary clear outside the supported range.

The native `[orbital-limb]` tests observe Earth from 500 km. The renderer
test aims the central pixel at rays with impact radii 103, 97, 1 and −1 km
above the ground radius. These rays respectively miss the atmosphere, cross
the outer shell, graze the ground and end at its surface. A black celestial
boundary isolates single scattering. An overhead Sun lights each chord.
A second Sun crosses the horizon along the +1 km chord and leaves the
ground-terminated ray in shadow.

The binary64 reference clips each ray to the two spheres and integrates
view extinction and Sun-path extinction independently of the shader tables.
The linear RGBA8 export has tone mapping disabled. Each RGB channel has a
half-code rounding allowance (0.5/255) plus 4% of the reference radiance
for transport discretization. Exactly dark probes must read zero. Run the
renderer case with Catch2's `-s` to see the measured and expected radiance,
absolute error and, for nonzero references, relative error. The editor case
sweeps the selected World's perspective camera over the same directions at
fixed exposure with its ordinary sky lighting enabled. The lunar
transmittance fixture separately measures extinction of boundary radiance.

On Apple M5 Metal, the maximum absolute error among 24 channel comparisons
was 0.00872 (2.86% relative) in twilight red just above the ground tangent.
At that same pixel, green read 1/255 against 0.004594 (14.6% relative
error), and blue read zero against 0.000000730 (100%). The space probes and
the shadowed ground-terminated probe returned exactly zero in all channels.
Doubling the reference integration from 1,536 view × 384 solar midpoints
changed predicted radiance by at most 0.000328 across the probes.

The built-in World samples Mercury, Venus, Mars, Jupiter and Saturn from the
linked Earth celestial driver's date and observer location. It prefers the
Sun link, then uses the Moon link if it has the Earth driver. Directions
use the JPL approximate orbital elements, the Earth–Moon barycenter and
mean sidereal time. The sampler uses the existing Earth driver's date
range and omits light time, precession and nutation. The apparent illuminance
uses full-phase magnitudes, a Lambertian phase law and inverse-square distance
to both the Sun and the observer. The raster shader spreads each point over
its pixel footprint. A procedural band with dust lanes uses the Hipparcos
galactic axes and shares that rotating frame with the procedural stars.
The galactic texture, tints and star locations are illustrative. Cast eclipse
shadows and lunar atmospheric illumination remain separate extensions.
[JPL approximate planetary positions](https://ssd.jpl.nasa.gov/planets/approx_pos.html) ·
[NASA planetary fact sheets](https://nssdc.gsfc.nasa.gov/planetary/planetfact.html) ·
[Gaia galactic coordinate convention](https://gea.esac.esa.int/archive/documentation/GDR3/Data_processing/chap_cu3ast/sec_cu3ast_intro/ssec_cu3ast_intro_transforms.html)

NASA Science describes the lit-sphere geometry and the Moon's nominal apparent size.
[Moon phases](https://science.nasa.gov/moon/moon-phases/) · [Hubble glossary](https://science.nasa.gov/mission/hubble/multimedia/hubble-glossary/)

### Milestones and acceptance

| Stage | Result and acceptance |
| --- | --- |
| A0. Clear-sky viewport | Compare raw scene-linear GPU transmittance and scattering against independent binary64 quadrature of the same single-scattering model. Use analytic vacuum and constant-extinction checks, phase normalization, vertical and grazing paths on both sides of the horizon, and day, sunset and twilight views at several altitudes. Assert finite nonnegative radiance, bounded transmittance, correct planet shadow and no disk through ground. Establish absolute error floors for dark values and relative tolerances for lit values before tuning LUT quality. Test entity creation through the existing menu, Properties edits, deletion and undo, save/reopen, and duplicate rejection in the selected World's interactive viewport. Exercise an empty Sun reference, deleted Sun and undo, camera movement and resize. Check geometry/depth preservation, disk coverage, one tone map and recovery on re-entering the admitted altitude range. Exercise Pending, failure, stale completion and successful publication while retaining a prior GPU image. Record backend, LUT dimensions, GPU timings and update frequency; qualify each supported backend separately. |
| A1. Atmosphere lighting and aerial perspective | Add multiple scattering after comparing against a declared higher-order solution. Use the same solar input and atmosphere transmittance for the linked direct light at receivers. Generate diffuse and filtered specular environment lighting from the sky when enabled, replacing that environment's lighting contribution and excluding the solar disk already represented by direct lighting. Apply the finite-segment contract to opaque geometry before tone mapping. Document transparent/profile coverage and test no double counting, monotonic homogeneous extinction and distance-dependent haze. |
| A2. Night sky and space | Add an independent celestial provider for top-of-atmosphere radiance and disk geometry, beginning with stars and the Moon. Compose through the same transmittance and planet occlusion so stars attenuate toward the horizon and the Moon can share its direction with an authored light. Qualify shell entry and exit and limb rendering for orbital views. Lunar phase and eclipses require explicit source/occluder geometry. Airglow or aurora would add a separate emitting term within the atmosphere. |
| A3. Tabulated particle optics | Add an offline cook for wavelength-dependent particle optics, with versioned density, scattering, absorption and normalized angular phase data. Preserve spectral inputs through the relevant transport before color conversion when claiming spectral fidelity. Check angular resolution and interpolation near forward peaks, then compare a Mars dust preset against the paper's published measurements. |

A0's quadrature is a numerical oracle for the raster sky. Any later reference
transport integration follows the [CPU and GPU reference requirement](#cpu-and-gpu-reference-implementation-requirement).
Freeze the atmosphere and celestial source versions for both implementations.
Define the same transport profile and environment sampling/PDFs for misses
and direct lighting, including the ownership of solar energy, then compare
matched raw CPU and GPU outputs.

The tabulated particle boundary follows Simon Schneegans, Tim Meyran, Ingo
Ginkel, Gabriel Zachmann and Andreas Gerndt, *Physically Based Real-Time
Rendering of Atmospheres using Mie Theory*, §3 (Computer Graphics Forum, 2024).
Thanks to the authors for separating particle optics from atmospheric
transport. Their implementation extends Bruneton's precomputed transport.
Ludus would qualify the combination with the Hillaire-style pipeline as a
separate result. [Paper](https://doi.org/10.1111/cgf.15010)

## Ray tracing and path tracing

Ray tracing supplies intersection and visibility queries. Path tracing uses those
queries to estimate light transport through sampled paths. A ray-traced shadow
does not require a path tracer; a path tracer does not require a native ray
pipeline or recursive hit shaders. Treat traversal, transport, sample reuse and
reconstruction as separate private components with shared scene contracts.

| Rendering mode | Role and initial scope | Cost and fallback policy |
| --- | --- | --- |
| Raster | Portable gameplay and direct-draw correctness path | Existing portable profile remains independently usable |
| Hybrid rays | Raster primary visibility plus selected ray visibility, reflections or indirect diffuse | Effects have independent ray/build/history budgets and authored raster/bake/probe alternatives |
| Progressive reference path tracing | Frozen-scene editor/debug captures; direct and indirect transport for supported materials | Accumulate independent samples without denoising or temporal reuse; explicit unsupported status on devices/content outside the profile |
| Real-time path tracing | Optional high-end gameplay mode with moving scenes | Requires measured sampling/reconstruction quality and tail latency; no universal frame-rate promise |

One `GraphicsRenderer` accepts the same scene/view/material versions for these
modes. Each mode composes a concrete pass plan; do not introduce another asset
manager, camera stack or GPU lifetime registry. Hybrid transport replaces a
specified lighting term rather than adding another copy of it. For example,
ray-traced indirect diffuse replaces the selected probe/lightmap indirect term.
Full path tracing evaluates supported emitters and scattering directly; it does
not also add baked lighting, ambient occlusion or prefiltered IBL approximations.
Record any intentionally mixed approximation in the capture's rendering profile.

### Unified light discovery and incident sampling

Scene shaders enumerate analytic lights, mesh emitters and the environment through
`GetLightCount` and `GetLightInfo`. For direct lighting, `SampleLight` selects one
catalog source and samples its incident light at a world-space position. A
`SurfaceHit` supplies the same position through `shadingHit.PositionWorld`.
The chosen light kind owns its draws. The integrator handles visibility and
scattering separately.
The result carries the source PMF and the conditional probability separately.
For a BSDF ray, `EvaluateLightAlongRay` returns emitted radiance and the two
probability terms under the same selection policy, whether the ray hits a mesh
or escapes to the environment.

Use the uniform policy for ordinary direct lighting. A shader that already
estimates the mesh contribution with a specialized proposal can use the non-mesh
policy for its remaining contribution. Its PMF is normalized over the analytic
and environment sources, and the two estimates are added. The CPU oracle and GPU
reference keep their matched named proposals and random addresses. Existing
authored shaders can still use the explicit-coordinate API.

#### Scene ownership and source identity

Publish one logical catalog of light sources with each ready ray scene
snapshot. Each entry has a kind, a stable source ID and a compact index local to
that snapshot. Start with the existing packed scene data and typed light lookup.
Analytic lights use their authored identity, an emissive mesh light is an
instance and emitting material slot, and the environment is the aggregate
background source. Triangles are primitives of a mesh light. Tessellation alone
does not change the number of sources. A mesh hit can resolve its catalog entry
and primitive directly so a BSDF sample can evaluate the light proposal.

Keep catalog data, geometry, emission and proposal data in the same snapshot
lifetime. An index may be reused in a later generation. Passes that reuse
samples validate the generation and resolve stable IDs when reuse across
generations is supported. A rejected scene replacement keeps the previous
ready snapshot drawable. A source kind whose emission or sampling contract is
unavailable is handled by the profile's explicit capability and admission
rules. This includes specialized panel luminaires, whose beam proposal needs
its own integration before they can participate in the default selector.

#### Selection, sampling and weighting

| Operation | Contract |
| --- | --- |
| Enumerate sources | Return the source count and checked typed records from the scene snapshot. Graphs can enumerate sources for deterministic summation, diagnostics or custom proposals. |
| Select a source | Given a receiver and a selection random address, return a catalog index and the discrete probability mass (PMF) of choosing it. The selector also evaluates that PMF for a specified source at the original receiver. An empty supported set returns no sample. |
| Sample incident light | Given a source, a receiver and an incident random address, dispatch by light kind. Return the world-space incident direction, incident coefficient before BSDF and visibility, an endpoint or an infinite connection, and the conditional probability and its measure. The sampler never selects a source or tests visibility. |
| Evaluate the incident PDF | Given the original receiver and an emitter hit or environment direction, evaluate the same conditional proposal as incident sampling. The evaluator uses the same proposal parameters and support. |
| Integrate | Evaluate the BSDF and receiver cosine, trace visibility, and weight the result. Integrators can substitute a proposal for a source kind if they supply the corresponding probability evaluation wherever MIS requires it. |

For a continuous incident sample, the probability used by the direct estimator
is the source PMF times the conditional solid-angle density at the receiver.
Convert an area proposal to solid angle using the sampled endpoint geometry.
For a delta source, use a conditional mass of one for its sampled event and
a continuous directional density of zero when comparing with a BSDF proposal.
The measure tag controls which probabilities can be compared in MIS. On a BSDF
hit or environment miss, evaluate the same selector and incident proposal from
the previous receiver. An integrator that explicitly sums all sources uses only
the per-source conditional weights. Zero emission, a masked endpoint under a
profile that samples it, and occlusion give zero contribution with no retry.
Invalid inputs and exhausted budgets use the existing explicit failure channel.

The ray renderer owns both selection and incident sampling. Keep the uniform
catalog selector as the general baseline. Reference capture keeps its existing
distributions as named proposals, including the category draw and conditional
emitter selection. A hierarchical proposal must include the probability of each
decision in its evaluated density. A power table or receiver-dependent light
tree can replace the uniform selector once a representative workload shows a
benefit and matching PMF evaluation is available. The catalog API does not
require a light list scan for every shaded point.

#### Random addresses and implementation order

Use independently addressed slots for source selection, incident sampling and
BSDF continuation. Address ownership belongs to the integrator's sampler
layout, including its pass, bounce and candidate indexing where applicable.
The incident sampler owns the draws within its assigned address range.

| Chosen kind | Draws within the incident proposal |
| --- | --- |
| Directional, point or spot | Zero. Direction and falloff follow from the source and receiver. |
| Environment | Two: a uniform direction for a constant environment, or row and texel of an HDR map. |
| Emissive mesh | Three for the baseline proposal: one for triangle selection and two for the surface point. |

Use only the coordinates required by the selected proposal. Skipping a draw
leaves addresses for subsequent BSDF or roulette decisions intact. Existing
explicit-coordinate and sequential-stream shader calls retain their contracts
during migration. Changes to reference sample addressing or proposal semantics
require the owning sampler version and accumulation identity to reflect the
change.

1. Add kind-owned draws and separate source PMF from conditional incident
   sampling and PDF evaluation over the existing scene layout. Migrate a
   built-in direct-light graph through its ordinary entry point. Use the
   polygonal graph to exercise a custom mesh proposal alongside the default
   proposals for analytic lights and the environment.
2. Migrate the CPU oracle and GPU reference together under the
   [reference acceptance contract](#cpu-and-gpu-reference-implementation-requirement).
   Keep the renderer profiles' documented integrals and coverage explicit.
3. Before adopting a different storage layout or selector, measure variance
   and device time on mixed-light and many-emitter scenes. Keep the uniform
   selector available as a baseline.

Acceptance covers sampled versus evaluated probabilities for mesh endpoints
and environment directions, delta mass versus solid-angle density, zero
incident draws for analytic sources, stable later random addresses, and
mixed scenes where each source can contribute. Exercise empty catalogs,
disabled sources, scene replacement and the applicable ray budgets. Compare
raw linear CPU and GPU results under the same reference proposal and documented
tolerances. Include an authored graph using the existing sampling API in the
compatibility check.

Thanks to Matt Pharr, Wenzel Jakob and Greg Humphreys, *Physically Based
Rendering: From Theory to Implementation*, fourth edition, sections
[12.1](https://pbr-book.org/4ed/Light_Sources/Light_Interface) and
[12.6](https://pbr-book.org/4ed/Light_Sources/Light_Sampling), for the
separation between source selection and per-light sampling and the treatment of
delta distributions. Ludus uses indexed scene snapshots and explicitly
addressed randomness for its CPU and shader paths.

### Directional light angular size

A directional light can have an apparent disk. `DirectLight::AngularRadiusRadians`
gives its angular radius *r* in radians, from 0 to
`MAX_DIRECTIONAL_ANGULAR_RADIUS_RADIANS` (0.5). Only directional lights accept
a nonzero radius. Zero, the default, keeps the delta direction and hard shadows,
so existing lights render unchanged. The Earth Sun and Earth Moon presets set
the radius from the celestial sample that also sizes the sky disk. See
[Celestial directional lights](../development/editor-workspace.md#celestial-directional-lights).

The disk has uniform radiance *L*. `Intensity` stays the illuminance *E* on a
surface facing the disk centre, so *E* = *L* π sin²*r*. Flux is therefore
preserved as the radius changes. A receiver that sees the whole disk above its
horizon gets the same Lambertian illuminance as from the delta light, because
the projected solid angle of the cap is π sin²*r* times the centre cosine.
Occluders now leave a penumbra, and glossy lobes see the disk's spread.

**Reference transport.** The CPU oracle and GPU reference sample the disk
direction uniformly within the cone, after Pharr, Jakob and Humphreys,
*Physically Based Rendering*, 4th ed., §A.5.4. Each sample carries
*L*/pdf = *E* · 2/(1 + cos *r*) along one direction and one shadow ray. The
draw uses two dimensions per depth starting at
`LUDUS_REFERENCE_DIRECTIONAL_DISK_FIRST_DIMENSION`, after the directional
selection dimensions. It uses those dimensions in every light-sampling mode. A
delta light draws nothing, so its addresses and output are unchanged. BSDF
samples never reach the disk. The light is estimated by light sampling alone,
like the delta light, and specular vertices still skip it. Both
implementations draw 1 − cos θ directly, so sin θ keeps its precision for the
Sun's 0.0047 radian disk. The reference kernel version is 13.

**Raster shadows.** A directional shadow-map region whose light has a positive
radius uses percentage-closer soft shadows. This follows Randima Fernando,
"Percentage-Closer Soft Shadows", SIGGRAPH 2005 Sketches. A blocker search over
a golden-angle disk of 16 taps estimates the mean blocker depth. Its radius is
tan *r* times the receiver's depth below the map's near plane. The penumbra
radius is tan *r* times the blocker-to-receiver distance along the light,
converted to texels through the orthographic projection rows. Each of 16
filter taps runs the existing bilinear caster-plane comparison, so grazing
receivers keep their bias. Without blockers, or with a penumbra under one
texel, the lookup is the delta light's bilinear comparison.

The filter radius is clamped to 32 texels. Penumbrae wider than that stay soft
but too narrow. Raster shading still evaluates the BSDF at the disk centre, so
only visibility sees the disk. Lights without a map, and point, spot and area
lights, are unchanged.

**Coverage gaps.** These paths keep a delta direction for now:

- the GPU preview kernel;
- the render-graph scene shader interface (`SampleLight` and `LightInfo`);
- static lighting bakes cooked from LUSCN light records, which store no radius;
- runtime scenes loaded from LUSCN.

`tests/renderer` covers each implemented path:

- *Reference directional disks soften shadows and keep their illuminance on CPU
  and GPU* checks the penumbra width, flux, delta compatibility and matched-sample
  parity in UniformArea and SeparateDirectional modes.
- *a directional disk widens the shadow edge and keeps the lit level* checks the
  raster penumbra and flux.
- Both far-camera acne cases sweep the Sun's radius.

### CPU and GPU reference implementation requirement

Building or extending a reference path tracer requires both a CPU oracle and a
GPU reference implementation. Deliver changes to reference transport, materials,
sampling and accumulation in both implementations in the same change. The CPU
oracle remains independently executable for correctness checks and debugging;
the GPU implementation keeps path transport, shading and accumulation on the
device for practical captures. CPU shading with batched GPU intersection queries
is a traversal variant of the CPU integrator, not the required GPU integrator.
Offline output/progress readback is allowed; a per-bounce CPU transport loop does
not establish GPU implementation coverage.

Both implementations must estimate the same declared integral: frozen scene and
resource versions, camera, material/emitter profile, texture filtering, depth and
range limits, sampler version, seed and sample target. Preserve reproducible
sample addressing and replay within each implementation. Scheduling and
floating-point differences may require documented numerical or statistical
tolerances rather than bit-identical images. Reference acceptance uses raw,
scene-linear, independently sampled outputs without denoising or temporal reuse.

Before claiming a reference feature complete, exercise both production paths on
matched fixtures, compare emission/direct/indirect and total radiance, and check
multiple seeds and depth sensitivity where relevant. Cover invalid contributions,
unsupported content, capacity failures, reset/cancellation and resource lifetimes
in each affected path. Record backend/device/toolchain, profile, sample counts
and comparison tolerances with the evidence. GPU capability rejection remains
explicit; selecting the CPU oracle is a caller choice, not a silent fallback.

This is the acceptance requirement for new work. RT1 pairs the `CpuOracle`
traversal with the [GPU-compute reference](#gpu-compute-reference), which runs
the same transport, shading and accumulation in compute kernels. `NativeQueries`
remains CPU transport with native traversal. The separate
[GPU preview](#gpu-resident-progressive-preview) still needs matched profile,
raw-output and production-path evidence before it can satisfy this requirement.
The [RT1 qualification plan](reference-renderer.md) maps these checks to
fixtures and remaining work. The [GPU coverage ledger](../development/gpu-coverage-ledger.md#ledger)
records paired results by workload, including physical Metal and Vulkan
runs. Each result applies to its tested device, capability and profile.

## L6 implemented scope: RT0 and RT1

RT0/RT1 are an opt-in static triangle query profile and progressive RGB reference
capture. RT2–RT4, temporal effects, GPU-driven submission and virtual residency
remain plans. The scene import workflow is unchanged; configurable raster/ray capacities
are supplied by [L5.1](#l51-budgeted-scene-capacity); this does not yet establish faithful rendering of Staircase2.

RHI owns immutable native BLAS/TLAS incarnations and asynchronous query batches.
Vulkan negotiates API 1.2, buffer device address, acceleration structures, ray
queries and deferred host operations independently of ordinary Vulkan 1.1 raster
startup. Metal checks `supportsRaytracing` and compiles MSL 2.4. Browser/native
adapters without the optional profile reject native queries; preferred requests
preserve raster, required requests fail startup explicitly. Metal additionally exposes
native ray stage/function-table execution on hardware-ray devices supporting function
pointers. The logical RT node selects this separately from inline-query compute or
custom/software compute traversal; see [ray invocation authoring](../development/render-graph-ray-passes.md).
The RHI exposes [R16b refits and compaction](../development/fullscreen-rendering.md#acceleration-structure-refit-and-compaction-r16b),
but the RT0 node does not use them. See [dynamic native ray queries](#dynamic-native-ray-queries). Procedural
primitives, motion and asynchronous compute remain unavailable.

The installed `ludus_compile_ray_queries(TARGET ... NAME ...)` helper cooks the
fixed query kernel with verified Slang/SPIRV-Cross source and binary provenance.
It emits Vulkan SPIR-V 1.5 and MSL 2.4, preserves all five binding decorations,
and checks the 48-byte input / 32-byte result ABI and 64-thread workgroup. Linux
also runs pinned `spirv-val --target-env vulkan1.2`; macOS instead checks structure
and relies on real Metal compilation/reflection and execution, with that narrower
validation recorded in its manifest. Tools are prepared explicitly with
`./scripts/shader-probe bootstrap` and `./scripts/bootstrap-spirv-cross`.

Native scenes retain shared geometry and an ordered instance/opacity table,
including offscreen instances. Arbitrary finite nonsingular affine transforms,
eight-bit visibility masks, closest and any-hit visibility queries are supported.
Candidate acceptance uses explicit opacity/cutoff and optional retained alpha,
UV transform, nearest/bilinear filtering and clamp/repeat addressing. Geometry,
scene and program owners can detach while accepted batches retain their versions.
Polling never waits; shutdown drains accepted work before destroying native state.
Build/read failures and invalid/stale handles are explicit statuses.
Ordered graphs import Ready scenes for compute-stage queries and require a declared
read for each bound scene; see [R16a/R17a graph reads](../development/fullscreen-rendering.md#acceleration-structure-builds-and-graph-reads-r16ar17a).

A ray can exclude one source triangle. Set `RayInput::ExcludedInstancePlusOne`
to the instance index plus one and `ExcludedPrimitive` to its geometry-local
index. Leave both zero for an ordinary ray. These fields use the two former
reserved words. Rebuild the installed query kernel with the matching SDK.
Submission validates the indices against the retained scene. The kernel asks
for opaque candidates too, skips just that pair and keeps testing the interval.
An opaque geometry prefix still bypasses the alpha test. A shadow ray can
therefore find another blocker, including the same primitive on a second instance.

### Reference workflow and frozen profile

After renderer initialization, call `EnableReferenceRendering` **before creating
meshes/material versions**, with positive CPU budget and tile size (1–2048).
Select `NativeQueries` explicitly with a cooked query program and ray-byte budget,
`CpuOracle` explicitly, or `GpuCompute` with its two compute kernels and a GPU
byte budget (see [GPU-compute reference](#gpu-compute-reference)). The CPU oracle
builds a balanced world-space BVH and uses double-precision permuted/sheared
triangle edge tests. No mode performs implicit fallback. Ordinary raster use retains no new CPU geometry or texture bytes.

Create lit L4/L5 material versions and meshes, then an immutable snapshot. Color
textures require `TextureDescription::RetainCpuContent` at upload; RGBA8 unorm/sRGB
initialized mips are retained, attachments/HDR retention are rejected. Capture
admission rejects unavailable mips, unlit surfaces, degenerate triangles,
non-finite or zero-length corner normals and other unsupported content, instead of
quietly replacing them. LOD selection,
bakes, AO, shadow atlases and prefiltered IBL do not enter reference transport.

Shading normals decide which side of a triangle reflects and emits, as in pbrt-v4
(Pharr, Jakob and Humphreys, *Physically Based Rendering*, 4th edition, section 6.5.3,
and `Triangle::InteractionFromIntersection`/`Triangle::Sample`): at every hit and
every sampled emitter point the geometric normal is flipped into the hemisphere of
the interpolated corner normal. Winding that opposes authored normals, and corner
normals on both sides of a face (smoothed normals across a crease), are therefore
admitted; where the interpolated normal cancels, the geometric normal shades.
Reflection is two-sided, as pbrt-v4's diffuse, conductor and layered models are
(sections 9.2 and 14.3): a path that reaches the back of the oriented face scatters
there with both normals mirrored towards the viewer instead of ending. Emission stays
one-sided unless authored two-sided. The CPU oracle, native-query transport,
GPU-compute reference and GPU preview share both rules. Capture profile 7 records
them; comparisons require matching profile versions, so profile 6 captures stay
distinguishable.

`BeginReferenceCapture` copies camera/light/integrator settings and retains the
snapshot. `AdvanceReferenceCapture` advances one bounded stage/tile or polls a
native batch. Even a Ready **setup** has zero samples until advanced. There are
four simultaneous capture slots. With `NativeQueries`, CPU transport/shading submits batched native
queries and explicitly reads their completed results; this implementation is an
offline diagnostic reference, with no GPU-resident transport loop or real-time
path-tracing performance claim. It never hides a wait/readback in raster submission.

The profile uses L4's isotropic single-scattering GGX, correlated Smith, Schlick
Fresnel and Fresnel-weighted Lambert, visible-GGX/cosine mixture sampling with
explicit null events, one light proposal per vertex, power-heuristic MIS and
compensated roulette. The proposal first picks a light uniformly among analytic
lights, emissive triangles and the environment. When it picks an emissive triangle,
a second bounded draw (per-bounce random slot `LUDUS_PATH_RANDOM_EMITTER_SLOT`)
replaces that uniform choice with one from an integer CDF over emitted luminance
times area, after PBR 4e section 12.6.2's power light sampler. Weights are quantized
against 2^24 and every positive one keeps at least one unit, so each emitter's
selection probability is exact and nonzero. Emitter hits look up the same
probability for MIS by binary search over the ascending emitter list. Many small,
bright emitters therefore no longer crowd out large, dim panels (for example the
candle flames and ceiling light of the pbrt-v4 staircase). Analytic lights and the
environment keep their uniform share in this proposal. This is the default SDK
`ReferenceLightSampling::UniformArea` estimator. The
[light-sampling modes](#light-sampling-modes) also cover separate directional
sampling and emissive resampling. Profile version 2 matches L4 point/spot range windows, the squared smooth cone
and the 1e-4 square-meter near-light attenuation floor. Version 1 used a different
spot interpolation and unbounded nonzero-distance attenuation; old captures retain
that profile identity and cannot be compared as the same integral.

Apply the emission and reflection sidedness rules above. Textured RGB decodes
sRGB before fixed-mip filtering. Alpha stays linear. The capture mip overrides
per-material LOD selection, mip interpolation and LOD clamps. The baseline
omits shading-normal energy correction. Energy compensation is available in
the opt-in [multiple-scattering GGX profile](#multiple-scattering-ggx-profile).

Check each extension's admission rules separately for [coated diffuse](#non-scattering-coated-diffuse-reference),
[coated conductors](#coated-conductor-layer), [smooth dielectrics](#smooth-dielectric-reference),
[rough solid glass](#rough-solid-glass), [absorption](#homogeneous-absorbing-medium-reference)
and [single scattering](#homogeneous-single-scattering-medium-reference).
See [feature boundaries](reference-renderer.md#feature-boundaries) before comparing profiles.

The rough-metal white-furnace regression measures the energy missing from the
single-scatter model. It views a white metallic-roughness plane (`metallic = 1`,
`roughness = 1`, hence unit Fresnel and GGX alpha) at normal incidence in a
unit-radiance environment. For light cosine `z`, the BRDF is
`1 / (2π(1 + z))`. Integrating it against the projected hemisphere yields
`1 − ln(2) ≈ 0.30685` in each linear RGB channel. The CPU oracle and GPU-compute
capture each check the direct and total radiance against this expectation using
16 × 16 pixels, 64 samples per pixel, two seeds and depth limits of 1 and 4.
The mean tolerance is 0.02 per channel, and matched CPU and GPU pixels must
agree within an RGB distance of 0.001.
Increasing scene path depth cannot recover scattering between microfacets.

Thanks to Sébastien Lagarde for the lossless furnace setup and rough-surface
comparisons. [*Physically-Based Materials: Where Are We?*, SIGGRAPH 2017,
slides 36–37 and 76–77](https://openproblems.realtimerendering.com/s2017/02-PhysicallyBasedMaterialWhereAreWe.pdf#page=36)

The same paired regression checks the probability of a null BSDF proposal.
With unit GGX alpha and a normal view, the masking-only reflection density is
uniform over the sphere. Half of the proposals go below the plane and remain
null. Each traversal checks that fraction against 0.5 within 0.02 per seed and
depth. This is the below-surface part of the weak white furnace, which checks
first-bounce normalization over both hemispheres before microfacet shadowing.
[Eric Heitz, *Understanding the Masking-Shadowing Function in Microfacet-Based BRDFs*, §3.4, Eq. 36](https://jcgt.org/published/0003/02/03/paper.pdf#page=18)

The opt-in [multiple-scattering GGX profile](#multiple-scattering-ggx-profile)
declares a compensated integral with its own furnace target of one. Before
making compensation the raster default, qualify the same lobe under punctual,
polygonal and environment lighting, including the LTC and environment
preintegrations, and check the appearance of existing materials
([#1365](https://github.com/The-Ludus-Project/Ludus/issues/1365)).

Depth and finite secondary range are declared truncations. Local/world geometry, generated ray origins, UVs and transform components are
bounded to ±1,000,000 for the reference profile. Admission rejects oversized
finite UV scales before address arithmetic; invalid generated origins fail the
uncommitted tile equally in CPU/native mode. Reconstruction error uses a conservative absolute
FP32 affine-product allowance, geometric-normal projection and outward rounding;
near-zero offsets use a minimum normal float to tolerate GPU flush-to-zero.
Traversal uncertainty also includes twice the largest world-space triangle edge
component, multiplied by this profile's `1e-6` allowance on every coordinate axis.
Affine-only component bounds vanish along the normal of a coordinate-zero plane;
the resulting minimum-float offset allowed CPU/native near-zero self-hits in the
full-scene acceptance workload. The extent term preserves positive normal
uncertainty even on those planes and is shared by both traversal modes. Thanks to
Dirk Gerrit van Antwerpen, [*Solving Self-Intersection Artifacts in DirectX Raytracing*,
Error bounds](https://developer.nvidia.com/blog/solving-self-intersection-artifacts-in-directx-raytracing/)
(NVIDIA Technical Blog, 2023), for the cross-axis triangle-extent idea. This
world-space allowance differs from that article's RTX-specific object-space
constants; it is not a proof of robustness for arbitrary unresolved thin geometry
or every native intersector. The shifted-plane GPU regression and prepared-scene
CPU/native acceptance retain the original radiance tolerances.

Two additional rules cover the [Staircase2 replays](../examples/reference-scene.md#recorded-acceptance-and-remaining-gap).

- A straight ray leaving a planar triangle cannot cross it again. Surface
  shadow and continuation rays carry the originating triangle through the CPU,
  native and compute queries. They still use the normal offset for neighbouring
  faces. No minimum distance is added to hide a reported self-hit.
- Overlapping triangles can have different shading even at exactly the same
  point. For a plane with one constant world coordinate, the CPU and compute
  intersections use the coordinate slab equation for distance. Interpolating
  depth separately over each triangle can break an exact tie even in double
  precision. The lowest accepted packed index wins. In native mode the hardware
  closest hit selects the plane. During CPU shading a sorted index of those
  planes lets the renderer check earlier triangles on that exact plane for
  coverage, exclusion and opacity, then use the winning barycentrics. This
  reserves one 32-bit index per triangle and may scan earlier faces on a large
  plane. It builds no CPU BVH and never searches on misses or visibility rays.
  Nearby planes stay distinct. This rule does not resolve arbitrary oblique
  coplanar overlaps.

Philox addresses are `(pixel, committed sample, dimension)` with versioned profile,
sampler and seed. Successful tiles publish compensated raw emission/direct/indirect
sums atomically; a bad contribution fails the tile, preserves committed means and
records its pixel/depth. Increasing only the target continues the same samples.
Changing snapshot incarnation, camera, dimensions, light values, mip, seed or
integrator settings builds a replacement transactionally and increments revision;
failed replacement preserves the previous image. Scene fingerprints are diagnostic
XXH3-128 digests, never identity/reset authority. Retrying the identical failed
request retries its uncommitted sample addresses. Release/disable cancels future
work and retires accepted native uses through completion.

#### Exclude a shadow ray's own endpoint

A shadow ray aims at a point on a light. The surface that holds the point must
not block the ray, but the computed distance to that surface carries rounding
error. The ray therefore ends slightly early, by a bound on that error:

`end = distance × (1 − 2⁻²⁰)`

| Case | Where the visibility ray ends |
| --- | --- |
| A light with a surface: triangles, panels and one-more-vertex connections | The bound above |
| A point or spot light, or a free point such as a diffraction point | One representable step before the point, which has no surface |
| A directional light or environment | The secondary range |

Every path below reads the same fraction,
`LUDUS_REFERENCE_SURFACE_ENDPOINT_FRACTION` in `renderer_gpu_preview_layout.h`:

- RT1: the CPU oracle, both GPU kernels and native queries.
- Render graphs: [`TestVisibility`](shared-scene-shader-contract.md) and
  `TestInteractionVisibility`, for every light sample with a valid `TriangleIndex`.
  The CPU edge-visibility oracle does the same.
- The GPU preview's shadow rays toward emissive triangles.
- The one-more-vertex test oracle, whose connections always join two surfaces.

Only the visibility test ends early.
Medium attenuation and optical connections keep the length to one representable
step before the endpoint.

**Why this size.** The remainder is 16 units of `float32` roundoff. The hit
distance and the segment length round about 13 times between them, and each
error scales with the length. The CPU intersects in `float64`, but it ends at the
same place so that both paths estimate one integral.

**What it costs.** A real occluder inside the remainder is ignored with the light.
That is 2.9 µm at 3 m and 95 µm at 100 m, measured along the ray. An occluder
farther from the light still casts its shadow. On the bare Flower filament, coil
turns inside the remainder add back about 0.2% of the light that they should block.

**What each path lost before.** Each regression lights a receiver 3 m away with a
square wire 2 µm across. The GPU preview uses a grid of 1,024 such wires, because
its output holds 8 bits per channel. The table gives the share of the light that
each path kept while its ray ended one representable step early. All of them now
stay within their test's tolerance.

| Path | Light kept | Test tolerance |
| --- | --- | --- |
| Render graph, compute BVH, from LUSL or Slang | 70.9% | 0.2% |
| GPU preview, software traversal | 88.6% | 1% |
| One-more-vertex oracle, CPU | 97.2% | 0.2% |

The GPU paths round more because they intersect in `float32`. The regressions also
place a blocker 15 µm in front of the wire, which must hide all of its light. On the
GPU paths, a blocker 2.2 µm in front of a point light must hide it too. That blocker
is inside the remainder, so it shows that point lights keep the one-step rule.

**Why not skip the sampled triangle.** On that filament a quarter of the wrongly
blocked `float32` rays hit a neighbouring emitter triangle. Skipping only the
sampled one still lost 1.1% of the light.

**What it does not fix.** `float32` positions far from the world origin cannot hold
micrometre geometry. With the filament 7 m from the origin, shadow rays kept about
96% of the light under every rule tested. Author such emitters near the origin.

Thanks to Matt Pharr, Wenzel Jakob and Greg Humphreys, *Physically Based
Rendering*, 4th edition (2023),
[§§6.8.6–6.8.7](https://pbr-book.org/4ed/Shapes/Managing_Rounding_Error), for ending
shadow rays a fixed fraction before an area light and for bounding the error of a
hit distance. PBRT uses 10⁻⁴. Ludus takes its fraction from the size of the error, so
nearby occluders keep their shadows. The
[bare filament results](../development/benchmark-scenes.md#rt1-and-the-bare-filament)
give the measurements ([#4069](https://github.com/The-Ludus-Project/Ludus/issues/4069)).

#### Light-sampling modes

`ReferenceCaptureDescription::LightSampling` selects the direct-light
next-event estimator. All modes estimate the same truncated integral under the same
`ProfileVersion`, so their means agree statistically, never per pixel. The mode joins
the integral key: changing it replaces the job and restarts accumulation.
`ReferenceCaptureInfo` records it with its sampler version.

| Mode | Sampler | Next-event estimation |
| --- | --- | --- |
| `UniformArea` (default) | 1, 8 dimensions per bounce | One power-CDF triangle, one uniform area sample, one shadow ray. Existing captures stay bit-identical. |
| `ResampledProjectedSolidAngle` | 2, 128 dimensions per bounce | Resampled importance sampling of one triangle from 32 power-CDF candidates with an unshadowed LTC target, then one projected-solid-angle and one LTC sample of it, so up to two shadow rays per vertex. |
| `ResampledFormFactor` | 3, 128 dimensions per bounce | The same estimator with a cheaper target: Hill and Heitz's approximate horizon-clipped form factors instead of clipped polygon integrals, kept positive wherever the triangle is above the horizon, and its own frozen candidate counts. The selected triangle's samples and MIS weights are unchanged. |
| `SeparateDirectional` | 4, version-1 addresses plus one separate dimension per bounce | CPU oracle and GPU compute sample one directional light independently, plus one proposal over the remaining sources. |

`SeparateDirectional` sums two disjoint estimates. It always selects a lone
directional light, or picks uniformly among several and weights the sample by
their count. It traces a shadow ray only when the surface can receive that
contribution. The remaining proposal keeps the version-1 area sampling and
updates the emitter and environment MIS probabilities to exclude directional
lights. The dedicated draw uses one Philox dimension per bounce after the
version-2/3 bounce range. Both paths use the same addresses and can trace up to
two shadow rays per vertex. Purely specular vertices still skip direct-light
sampling. See Pharr, Jakob and Humphreys, [Distant Lights](https://www.pbr-book.org/4ed/Light_Sources/Distant_Lights)
and [Light Sampling](https://www.pbr-book.org/4ed/Light_Sources/Light_Sampling).

The resampled estimator, its random slots and its BSDF-hit MIS are the
[many-area-light resampling review](many-area-light-sampling-reference-review.md).
The category draw at slot 0, analytic lights and the environment are unchanged.

The first three samplers select a typed source and retain its selection
mass before evaluating the incident sample. The category draw still uses slot
0, and the power-CDF triangle draw still uses slot 7 in the uniform-area
proposal. A triangle point or environment direction uses slots 1 and 2.
Analytic lights evaluate deterministically with unit conditional mass. The
resampled category keeps its existing candidate and technique addresses. The
integrator combines the source mass and the matching incident probability in
the existing evaluation order, so this separation does not change the proposal
or require a new sampler version.
- **Receiver.** Each vertex builds its shading frame and the renderer's
  [LTC table](../development/ltc-table.md) lookup at its roughness, view and
  `F0 = 0.04 (1 − metallic) + baseColor · metallic`. The diffuse technique's
  albedo is `baseColor · (1 − metallic) · (1 − F0)`, clamped to 0.01 per channel,
  as in the `ris-projected-solid-angle` template.
- **Light samples.** Each technique's direction is intersected with the selected
  triangle's plane. Emission, sidedness, alpha and the secondary range are
  evaluated at that point, as `UniformArea` evaluates its area sample, and the
  shadow ray [ends just before it](#exclude-a-shadow-rays-own-endpoint).
- **BSDF hits.** A continuation that reaches an emitter is weighted against the
  surrogate density `P̃ (p₀ + p₁)` of the previous vertex. The path keeps that
  vertex's frame, LTC and albedo luminances, and its `Ẑ` once computed, so both MIS
  sites evaluate the same function of the direction from identical inputs.
- **Cost.** A `ResampledProjectedSolidAngle` vertex evaluates up to 41 triangle
  targets (32 candidates, the selected triangle and 8 normalization candidates),
  each with two polygon clips. A `ResampledFormFactor` vertex evaluates its
  candidates' approximate targets without clipping and prepares polygons only for
  the selected triangle and a BSDF hit's
  ([approximate target](many-area-light-sampling-reference-review.md#approximate-target)).
  `NativeQueries` tiles need three queries per path, so a resampled capture
  requires `3 × TilePixels` within `RayCapabilities::MaxRays` and returns
  `Unsupported` otherwise.
- **Probes.** Static-lighting diffuse probes stay on `UniformArea`; their virtual
  first receiver has no stored frame for the BSDF-hit density. Both resampled modes
  are rejected there.

The opt-in Catch2 tag `[.reference-light-sampling-benchmark]` in
`ludus_renderer_render_tests` compares the two modes on 3200 emissive triangles, a
third of them textured. It reports the transport kernel's device time per sample,
shadow rays per pixel, and MAPE and RMSE against a high-sample `UniformArea`
reference, at equal samples and at equal kernel time. It takes 4–7 minutes on Apple
M5 and is not part of the CTest run:

```bash
out/build/macos-clang-development/modules/graphics/renderer/ludus_renderer_render_tests \
  "[.reference-light-sampling-benchmark]"
```

On Apple M5 Metal (macOS 26.6, `macos-clang-development` with Clang 23.1.3 and
Slang 2026.1.2), on October 29, 2026, at 288 × 192:
- **Cost.** One `ResampledProjectedSolidAngle` sample took 17–38 times as much
  kernel time as a `UniformArea` sample: 20–22 ms against 0.9–1.3 ms with direct
  lighting only, and 82–90 ms against 2.3–4.1 ms at depth 4. It traced twice as
  many shadow rays: 0.92 against 0.46 per pixel with direct lighting only, and
  1.98–2.10 against 0.99–1.06 at depth 4.
- **Equal samples.** The resampled mode had lower error in every case, on the GPU
  and on the CPU oracle. With direct lighting only, MAPE fell by 2.0–2.3× and RMSE
  by 1.6–2.3×; at depth 4, by 1.4–1.6× and 1.6–1.9×.
- **Equal time.** `UniformArea` had lower error in every case: 1.7–3.3× lower MAPE
  and 1.8–3.7× lower RMSE, in three runs.

So `ResampledProjectedSolidAngle` is the lower-variance estimator per sample, but not
per unit of time on this workload. The
[review's evaluation](many-area-light-sampling-reference-review.md#rt1-equal-time-evaluation)
has the method, all measurements and the comparison with the template benchmark.

`ResampledFormFactor`, measured the same way on the same day in two runs, has
`ResampledProjectedSolidAngle`'s equal-sample error within 1% for 4.6–5.3 times less
transport kernel time: 2.6–6.5 times a `UniformArea` sample. At equal time it beat
`UniformArea` with specular direct lighting in both runs. It was within timing noise
of `UniformArea` with diffuse direct lighting, and still lost by up to 1.4× at
depth 4. The [approximate target measurements](many-area-light-sampling-reference-review.md#approximate-target-measurements)
have the tables and the `M` and `K` sweep.

CPU budgets cover renderer-owned mesh/material/job arrays and setup scratch,
including simultaneous old/new jobs during reset. They exclude existing renderer
state, RHI CPU upload shadows/registry storage, caller arrays and tool/driver memory.
Native budgets cover device-wide **requested** ray buffer/AS bytes and pending
build scratch, checked again before query submission. `GetRayResourceStats` reports
resident, pending scratch and detached bytes; pipeline/driver allocation and VMA
backing-page overhead are unavailable, not measured zero. These are admission
budgets, not total process/device-memory measurements. Capacity errors never drop
instances, lights, pixels or samples.

### GPU-compute reference

`ReferenceTraversal::GpuCompute` is RT1's GPU implementation. Cook the
`renderer_reference` and `renderer_reference_reduce` recipes with
`ludus_compile_renderer_shaders` and pass both kernels to the three-argument
`EnableReferenceRendering`, with positive CPU and GPU byte budgets, before any
mesh or material version exists. It needs negotiated compute storage but no
native ray queries. Devices without compute reject with `Unsupported`.

`renderer_reference` is the geometric kernel: it compiles none of the optical
connections of a positive `OpticalWavelengthWorld`, so geometric captures do not
carry their interaction regions, field lattices or relay chains in private
memory. Optical captures also need the `renderer_reference_optical` recipe,
passed to the four-argument `EnableReferenceRendering` (trace, optical trace,
reduce, options). Its transport is `renderer_reference_transport.luslh` compiled with
`LUDUS_REFERENCE_OPTICAL_CONNECTIONS` set to one, and it is dispatched only for optical
captures. Without it an optical GPU-compute capture reports `Unsupported`; the
renderer never runs one with the geometric kernel, which marks such a dispatch
invalid. Pipeline preparation compiles every kernel it receives.

Removing the optical state from the geometric kernel changed it as follows. The
kernels were compiled with the pinned slangc 2026.1.2 (`-target spirv -profile
spirv_1_3 -entry TraceMain`). Private memory is the sum of Function-storage
variables after inlining every call, as Mesa does:

| `TraceMain` kernel | SPIR-V assembly lines | Private memory | In arrays |
| --- | ---: | ---: | ---: |
| `79ae887c7`, before the UTD, Fraunhofer and glass-relay connections | 144,709 | 138 KiB | 53 KiB |
| One kernel for both profiles (`e5b0ba580`, spectral) | 215,690 | 368 KiB | 125 KiB |
| Geometric `renderer_reference` | 120,111 | 71 KiB | 26 KiB |
| Optical `renderer_reference_optical` | 215,979 | 368 KiB | 125 KiB |

Setup is the CPU oracle's: the same admitted geometry, materials, retained
texture mip and binned-SAH BVH, packed once in the GPU preview's scene layout. Each
`AdvanceReferenceCapture(capture, surface)` step polls setup or a readback, or
submits an ordered graph for one row band in a frame of `surface`. The transport
pass adds the band's first row to the dispatch-local row before computing the
global pixel index. Each pixel at the image's minimum committed count traces one
sample. It walks the BVH with float32 ports of the oracle's slab and watertight
triangle tests (`ray_bvh_traversal.slang`, shared with render-graph `ComputeBvh`
ray passes). Each edge function is evaluated in a canonical vertex order, so
multiply-add contraction cannot open cracks between triangles that share an edge. The
pass applies the same masked opacity, light proposals, power MIS,
visible-GGX/Lambert sampling and compensated roulette. It adds emission, direct
and indirect transport to Kahan-compensated device sums. Every random value uses
the oracle's Philox address, so both implementations trace matching paths.
Only the final band adds a single-group reduction over the full image. It totals
per-pixel query and event counts into the same 48-byte status record. All bands
therefore read the same minimum, and only that status readback advances
`MinimumSamples`. Stopping between bands preserves the last published counts. The committed sums, 48 of each
pixel's 96 accumulation bytes, are copied back in transfer-sized slices after
power-of-two sample counts, every 16th sample, a failure and the target.
`Ready` follows the final copy; until then `CopyReferencePixels` returns the
previous copy, whose counts can trail `MinimumSamples`.

Commits are per pixel. A nonfinite or negative contribution, invalid ray or BVH
stack overflow leaves that pixel's sums and count unchanged and records its
lowest failing pixel, addressed sample, scattering depth and validation stage.
The stage is retained through device reduction and host readback, including camera,
scene-layout and traversal-capacity errors; a failed GPU path does not report `None`.
The capture fails once the other pixels' sums are read back,
with `CapacityExceeded` for a stack overflow. The identical `Update` retries only
the uncommitted sample addresses; changing only the target continues the
accumulation, and other changes rebuild the job transactionally. `Release`
cancels future dispatches; the RHI retains accepted dispatches and readbacks
through completion. The GPU budget charges the packed scene and texels, the
256-byte parameters, 96 accumulation bytes per pixel and the status record. The
RHI resource budget, storage range and dispatch limits can reject a capture
sooner. Transfer rings, pipelines and driver padding are excluded. The trace kernel
also binds the renderer's 3,407,872-byte LTC table at slot 5, uploaded once when
rendering is enabled and charged to the GPU budget then. It reads the table only
for `ResampledProjectedSolidAngle`, which a parameter flag selects at run time.
A single uniform and binding set are live per job. The renderer retires them
after the band's submission completes, or reuses them for a one-band image.
Recompile older kernels with the matching SDK. Reflection rejects the old
parameter size at `EnableReferenceRendering` with `InvalidDescription`.

Normalized vertex colors and decoded sRGB texels stay in [0,1] in both paths.
The FoundationMath CPU/shader sRGB conversion preserves exact black and white
endpoints: GPU power/division rounding must not turn a white texel into an
out-of-range BSDF base color. Nonfinite inputs still fail validation; radiance
and throughput are not clamped. The white-texture raw-AOV regression covers
this case independently of the supplied Staircase2 World acceptance test.

Float32 is the only departure from the oracle's arithmetic. Slab exits widen by
`1 + 2γ(3)` (Pharr, Jakob and Humphreys, PBRT 3rd edition, section 3.9.2). The
watertight edge test omits the paper's float64 fallback for exactly-zero edges.
Near the edge opposite a triangle's first corner, the two float32 barycentric
quotients can round to a sum above one, which surface reloads such as
`GetSurfaceHit` reject. The traversal therefore clamps both to [0,1] and bounds
the third corner's weight by one minus the second's. The oracle's float64
quotients, cast to float32, already satisfy that bound.
Normalization and the environment CDF also use float32. These can change an
individual path at grazing or near-edge hits; they do not change the declared
integral.

**Row budget.** The automatic schedule shares the 250 ms target of
[render-graph captures](render-graph-frame-capture.md#decision).
On Apple M5 Metal the original full-image dispatches at depth eight measured
as follows for [#3256](https://github.com/The-Ludus-Project/Ludus/issues/3256).
Each row covers three runs of four samples, with all 12 transport passes timed.

| Scene | Image | Median (ms) | Maximum (ms) |
| --- | --- | ---: | ---: |
| Staircase2 | 2048×1152 | 1,036.513 | 1,114.401 |
| Staircase2 | 2048×2048 | 1,927.349 | 2,169.602 |
| Cornell shuffled | 2048×1152 | 254.422 | 303.497 |
| Cornell shuffled | 2048×2048 | 896.639 | 1,063.019 |

The slowest image averaged 517 ns per pixel. Allow 1,100 ns per pixel for
variation across rows, multiplied by `max(8, MaxDepth) / 8` for deeper paths.
Divide 250,000,000 ns by the estimated cost of a row and round down, keeping at
least one row. Split the image into the fewest bands that fit, distributing
rows evenly. At width 2048 and depth eight this permits 110 rows, so the two
images take 11 and 19 bands per sample. A more expensive scene, slower adapter
or single heavy row can still exceed the target. The estimate does not depend
on timestamp support.

`ReferenceRenderingOptions::GpuBandCount` defaults to zero for this schedule.
Positive values request a fixed count capped at the height. The capture reports
the actual count in `GpuBandCount` and cumulative accepted submissions in
`GpuTransportDispatches`, including a partially submitted sample. For a control
on a device that can safely run the full image, set
`LUDUS_REFERENCE_BENCHMARK_BANDS=1` in the benchmark. Remove it for automatic
bands. Use `out/bench/staircase2` or `cornell:shuffled` followed by
`2048 1152 4 8 gpu 3` or `2048 2048 4 8 gpu 3`.

**One band versus automatic bands.** On 2026-12-19 the same benchmark with the
new kernels ran on an eight-core Apple M5 GPU, Metal on macOS 26.6 (25G72),
Clang 23.1.3 Development. Each arrow compares the one-band control with the
automatic schedule. Device times pool every transport dispatch across three
four-sample captures. Wall and host times are medians per capture. Host time sums
the durations of `AdvanceReferenceCapture` calls that submitted a band, excluding
separate setup and polling calls. Wall time includes those calls and readbacks.

| Scene | Image | Dispatches per capture | Median device ms | Maximum device ms | Wall s | Host submission ms |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Staircase2 | 2048×1152 | 4 → 44 | 1,006.345 → 86.477 | 1,129.227 → 134.006 | 9.577 → 10.403 | 20.0 → 366.2 |
| Staircase2 | 2048×2048 | 4 → 76 | 1,770.966 → 85.219 | 1,943.634 → 150.242 | 13.500 → 16.773 | 27.4 → 386.7 |
| Cornell shuffled | 2048×1152 | 4 → 44 | 238.177 → 23.428 | 268.003 → 46.099 | 3.996 → 5.591 | 20.6 → 238.8 |
| Cornell shuffled | 2048×2048 | 4 → 76 | 843.663 → 44.624 | 955.308 → 91.211 | 10.618 → 11.232 | 13.0 → 361.3 |

All 720 automatic dispatches stayed below 250 ms. The additional submissions
cost wall time on this busy host. Other builds were active during both series,
so the wall-time difference includes host scheduling noise. Each saved linear
RGB32F image matched the one-band control byte for byte, and every run matched
the original kernel's radiance checksum. See the
[GPU coverage ledger](../development/gpu-coverage-ledger.md) for backend gaps.

The CPU oracle and the GPU kernel share one BVH. It is built with a 16-bin
surface area heuristic over triangle centroids (Wald, "On fast Construction of
SAH-based Bounding Volume Hierarchies", RT 2007). Leaves hold at most four
triangles. Any range whose remaining SAH splitting could exceed depth 48 falls
back to a balanced median split, so traversal always fits the 64-entry stacks.
Each interior node records its split axis. Both traversals visit the child on the
ray's near side first, so a closest hit there culls the far child sooner. Closest
hits do not depend on node order, except where a box test's rounding decides a
grazing hit or an exact tie on a shared edge. In the staircase2 capture below, one
of 7,168 CPU-oracle pixels changed by 3e-7 luminance. In the GPU capture, 89 of
115,200 pixels changed and the mean luminance moved from 0.427322 to 0.427327.

`ludus_reference_benchmark` (built with the renderer's GPU tests) times a capture
of a cooked LUSCN scene, such as `ludus-cook cook` output for staircase2. It
reports setup-to-first-sample time, total wall time and the device time of the
transport passes. The device time is not inflated by CPU load from other processes.
It also prints a checksum of the converged radiance. Setting
`LUDUS_REFERENCE_BENCHMARK_OUTPUT` to a directory saves the last image as
float32 RGB:

```bash
out/build/macos-clang-debug/modules/content/scene_cook/ludus-cook cook \
  references/resources/scenes/staircase2 out/bench/staircase2
out/build/macos-clang-debug/modules/graphics/renderer/ludus_reference_benchmark \
  out/bench/staircase2 512 225 64 8 gpu 3
```

In place of a scene directory, `cornell:ARRANGEMENT[:TILES]` generates the
Cornell tile room of the
[hit-shading measurements](#measured-hit-shading-cost-and-decision). The
arrangements are `single`, `striped`, `interleaved`, `shuffled`, `only-0` to
`only-4` and `paint`, and TILES is 5 or 10. `paint` puts the
[coated conductor](#coated-conductor-layer) on every wall. `LUDUS_REFERENCE_BENCHMARK_KERNELS` names GPU
transport kernels to compare in one process: `reference`, `repeat-closest`,
`repeat-visibility`, `permuted`, `optical` and `slang`, separated by commas. `optical`
traces geometric captures with `renderer_reference_optical`, so
`reference,optical` measures what the optical connection state costs them. `slang`
traces with the retained Slang original of the LUSL kernels (`renderer_reference.slang`,
and its optical kernel for a positive wavelength), so `reference,slang` times the port. Runs
alternate their order. The benchmark fails when a kernel's checksum or query counts differ from
the first kernel's, and prints each kernel's median per-dispatch transport time
and its paired difference:

```bash
LUDUS_REFERENCE_BENCHMARK_KERNELS=reference,repeat-closest,repeat-visibility,permuted \
  out/build/macos-clang-release/modules/graphics/renderer/ludus_reference_benchmark \
  cornell:interleaved 384 384 64 8 gpu 8
```

On Apple M5 Metal (macOS 26.6, debug build, about 29,000 triangles), the median
BVH needed 7.8–7.9 s of transport device time for 512×225 pixels at 64 samples
per pixel and depth 8. Wall time was 9.5–9.6 s. The SAH BVH with near-first
traversal needs 1.03–1.13 s of device time and 2.6–3.0 s of wall time. Of that
gain, SAH alone gives about 7× and near-first ordering about 10%. Setup to the
first sample grew by about 0.2–0.3 s for the larger CPU build. The CPU oracle at
128×56 and 8 samples went from 9.4–10.0 s to 2.9–3.5 s. Wall time is now mostly
the per-sample dispatch, wait and status readback, not tracing.

On Apple M5 Metal (macOS 26.6, debug build), the
[renderer test](../../modules/graphics/renderer/tests/reference_compute_tests.cpp)
renders the L6 fixture at 16×12 and 64 samples per pixel with both
implementations. The cases are orthographic depth 4 with the emitter and
environment; perspective depth 8 with directional, point and spot lights and
roulette from depth 2; and a single bounce. The largest RGB distance between
CPU and GPU means is zero for every AOV. Closest, null-BSDF and roulette counts
are equal; one of 11,661 visibility queries differed, where a shadow
contribution rounded to zero in one precision. A target-only update equals a
fresh capture bit for bit. The editor's lit viewport fixture, with textures and
point lamps, agrees within 0.002 per pixel. Vulkan and WebGPU compile the
kernels, but their pixel parity is unqualified.

On the same Apple M5 Metal debug build, `ResampledProjectedSolidAngle` is checked
in both implementations by the
[light-sampling unit tests](../../modules/graphics/renderer/tests/reference_light_sampling_tests.cpp),
the [shader parity kernel](../../modules/graphics/renderer/tests/reference_light_sampling_parity_tests.cpp)
and the capture tests in the renderer test above:
- **CPU and GPU.** Raw AOVs agree within the `UniformArea` tolerances: at most
  3.2e-5 RGB distance per pixel at 16×12 and 64 samples per pixel on the L6
  fixture at depth 4 with a sun, the dense glossy sphere at depth 6 and a room
  where most vertices estimate `Ẑ = 0`. Closest, null-BSDF and roulette counts are
  equal; visibility counts differ by at most 3 of 16,160. Matching candidates and
  tickets select the same emitters in both precisions on these fixtures; the
  tests still allow a selection to flip.
- **Against `UniformArea`.** Six seeds of 64 samples per pixel on the CPU oracle
  agree in mean emission, direct, indirect and total radiance at depths 1, 3, 4
  and 6. The largest difference is 1.4 combined seed standard errors (direct light
  in the room); the test allows 5 plus a 2e-4 floor. Primary emission is
  bit-identical. The seed standard error of direct light falls by 1.3× on L6, 1.4×
  on the glossy sphere and 2.6× in the room, and of glossy-sphere indirect light
  by 2×.
- **Edge cases.** An emitter behind every receiver gives zero radiance and no
  shadow rays in both modes and implementations. `Ẑ = 0` applies the inclusion
  bound bit for bit, an empty LTC-space clip disables the specular technique, and
  the light density is bit-identical at both MIS sites. The weights partition
  unity. On the device, 3 of 4,096 drawn receivers differ from the host by more
  than 1e-3 relative in an integral or density above 1e-5; smaller slivers are
  limited by single precision in both.
- **Identity.** `UniformArea` captures on both implementations, including query
  and event counts, are bit-identical to those before the mode was added.

### Multiple-scattering GGX profile

`ReferenceMaterialProfile::MultipleScatteringGgx` is an opt-in RT1 reflection
integral that restores the energy the single-scattering GGX lobe loses between
microfacets. Authored assets keep their material model and parameters. The
profile is a property of the capture, so one scene can be captured with both
integrals and compared:

- `ReferenceCaptureDescription::MaterialProfile` selects it for every traversal.
  It is part of the integral key, so changing it resets accumulation, and values
  outside the enumeration are rejected. `ReferenceCaptureInfo::MaterialProfile`
  and `LUHDR01` flag 1024 record it.
- `ReferenceBsdf::Profile` selects it for direct `EvaluateReferenceBsdf` and
  `SampleReferenceBsdf` calls.
- `SingleScattering` remains the default and is bit-identical to the earlier
  profile. `BeginGpuPreview` rejects the compensated profile as `Unsupported`
  instead of shading single scattering.

**Declared integral.** Every MetallicRoughness, Conductor and
DiffuseConductorMix GGX lobe `f_ss` gains Christopher Kulla and Alejandro
Conty's reciprocal compensation lobe:

```text
f_ms(o, i) = F_ms · (1 − E(μo)) (1 − E(μi)) / (π (1 − E_avg))
F_ms       = F_avg² E_avg / (1 − F_avg (1 − E_avg))     (per RGB channel)
```

`E(μ)` is the unit-Fresnel directional albedo of RT1's own single-scattering
lobe (height-correlated Smith visibility, including its `1e-6` denominator
floor), and `1 − E_avg = 2 ∫ (1 − E(μ)) μ dμ`. The multiplier is the revised
form with `F_avg²` in the numerator. `F_avg = 2 ∫ F(μ) μ dμ` is exact for
Schlick's approximation (`F0 + (1 − F0)/21`). Complex-IOR conductors use
composite Simpson integration over 16 cosine intervals. DiffuseConductorMix
weights the compensated conductor lobe by `Metallic`. For legacy surfaces with
`Metallic < 1` only the specular lobe is compensated; the Fresnel-weighted
diffuse term is unchanged, so no lossless target is claimed for them. Diffuse,
project BRDF, closure-program, coated and dielectric models are unchanged.
Thanks to Kulla and Conty for the lobe and the furnace criterion.
[*Revisiting Physically Based Shading at Imageworks*, SIGGRAPH 2017, slides 9–18 and revised appendix](https://blog.selfshadow.com/publications/s2017-shading-course/imageworks/s2017_pbs_imageworks_slides_v2.pdf#page=12)

**Sampling.** Each GGX proposal keeps its visible-normal sampler with
probability `E(μo)`. It samples the cosine-weighted hemisphere with
probability `1 − E(μo)`, as the legacy diffuse lobe does. Sampling still
consumes exactly three uniform values. Evaluation and MIS use the full mixture
density. Single scattering keeps the visible-normal proposal for the whole
lobe. The compensation lobe of a smooth metal seen near grazing
puts its energy at grazing light directions, where cosine sampling rarely goes.
Light sampling still reaches them, but BSDF-sampled estimates of such a lobe
have high variance.

**Table.** `data/ggx_albedo_table.bin` holds 64 × 64 directional albedos and 64
average deficits in float32, which is 16,640 bytes. Every GPU-compute renderer
uploads it once and charges it to `GpuByteBudget`. Rows are linear in `√α` over
`[0, 1]`; row 0 is a mirror. Columns are uniform in
`x = 1 − √(1 − 2θs/π)`, where `θs = atan2(α sin θ, cos θ)` is the inclination of
the stretched view. This follows the
[grazing-angle experiment](../development/ltc-table.md#can-the-moments-drive-ggx-energy-compensation)
that found the LTC norm too coarse near grazing. Each albedo integrates
512 × 512 midpoint samples in Eric Heitz's visible-normal sample space. Each
deficit is a Stieltjes sum of `(1 − E)` over exact `sin² θ` increments of the
row's own bilinear interpolant. That keeps the normalization consistent with the
lookup and stays accurate where nearly every view inclination falls in the
first column. Storing the deficit rather than `E_avg` keeps the small deficits
of smooth rows precise. Regenerate both files with:

```bash
python3 tools/ggx-albedo/generate_ggx_albedo_table.py --output modules/graphics/renderer/data/ggx_albedo_table.bin --provenance modules/graphics/renderer/data/ggx_albedo_table_provenance.json --strata 512
```

The generator takes about five minutes on eight cores. The build embeds the
binary, and `shaders/ggx_albedo_table_layout.h` describes its layout.

**Evidence.** The CPU oracle and GPU compute evaluate and sample the same
lobe, densities and MIS weights (`reference_bsdf.cpp`,
`renderer_reference_transport.luslh` and `ggx_albedo_table.slang`). The independent
higher-order Smith reference is a float64 random walk on the GGX microsurface.
It follows Eric Heitz, Johannes Hanika, Eugene d'Eon and Carsten Dachsbacher,
[*Multiple-Scattering Microfacet BSDFs with the Smith Model*, SIGGRAPH 2016, sections 4–6](https://doi.org/10.1145/2897824.2925943).
It applies complex-amplitude Fresnel at every event and samples visible normals
with Jonathan Dupuy and Anis Benyoub's spherical caps (*Sampling Visible GGX
Normals with Spherical Caps*, High-Performance Graphics 2023). Its first-order term
matches RT1's single-scattering lobe within 1%, and its lossless walks keep at
least 0.999 of their energy.

| Check | Inputs | Measured | Tolerance |
| --- | --- | ---: | ---: |
| Table against a normal-sampling quadrature (Walter et al., EGSR 2007) | 11 points, including roughness 0.06 at 89.75° and roughness 1 at 0° | within each point's bound; 1 − ln 2 within 1e-5 | 0.0005–0.004 |
| Lossless BSDF furnace, deterministic | roughness 0.045, 0.06, 0.1, 0.25, 0.5, 0.75, 1 × views 0°–89.99° (84 cases) | 0.0036 | 0.01 |
| Same, from the compensated sampler | roughness ≥ 0.25, views ≤ 85° | 0.0003 from the deterministic value | 0.01 |
| Lossless capture furnace, CPU and GPU | 8 roughness/view cases, 16 × 16 px, 64 spp, seeds 23 and 59, depths 1 and 4 | 0.0088 | 0.02 |
| Matched CPU/GPU pixels in those captures | as above | ≤ 0.001 RGB distance | 0.001 |
| Absorbing-metal albedo per channel against the random walk | gold and achromatic, α 0.25, 0.64, 1, views 0°, 45°, 75° | 0.043 (single scattering 0.62) | 0.05 |
| Sampled direction density, MIS density and weight | 4 materials × 3 views | match evaluation | 1e-5 relative |
| Density integral against the accepted fraction | same | within 0.01 | 0.01 |
| Rough-metal scene, CPU against GPU | sphere and wall below, seeds 99 and 131 | RMS ≤ 0.001 | 0.001 |

The lossless capture furnace uses the fully rough normal-incidence baseline and
the Imageworks grazing case among its eight cases. Its environment light
sampling reaches the grazing compensation energy that BSDF sampling misses.

The directional lobe follows James F. Blinn,
[*Models of Light Reflection for Computer Synthesized Pictures*, SIGGRAPH ’77, Fig. 5](https://www.microsoft.com/en-us/research/wp-content/uploads/1977/01/p192-blinn.pdf).
A unit white directional light (RGB 1, 1, 1) stays at a fixed oblique angle,
while the view sweeps through −60°, −30°, 0°, 20°, 35°, 45°, 55°, 65°, 75°, 82°,
86° and 89° in the plane of incidence. Positive angles are on the mirror side.
Each 1 × 1 capture measures `f cos θi` exactly, and the comparison uses the
RGB sum of the intensity `f cos θi cos θv`. The materials are complex-IOR
conductors with α = 0.64. The gold-like one has η = (0.143, 0.374, 1.442) and
k = (3.983, 2.385, 1.603); the achromatic control repeats its green channel.
CPU and GPU captures agree within 1e-4 relative and match `EvaluateReferenceBsdf`.
Values are compensated / single scattering / random walk:

| Material, incidence | Peak | Width at half maximum | Intensity at −60° | At 0° | At 89° |
| --- | --- | --- | --- | --- | --- |
| Gold, 45° | 35° / 35° / 35° | 113.8° / 99.4° / 111.4° | 0.155 / 0.083 / 0.153 | 0.422 / 0.254 / 0.430 | 0.0158 / 0.0155 / 0.0158 |
| Gold, 75° | 55° / 65° / 55° | 105.1° / 83.3° / 100.3° | 0.058 / 0.040 / 0.060 | 0.139 / 0.096 / 0.137 | 0.0239 / 0.0238 / 0.0240 |
| Achromatic, 45° | 35° / 35° / 35° | 113.3° / 99.3° / 111.2° | 0.175 / 0.096 / 0.175 | 0.477 / 0.292 / 0.485 | 0.0177 / 0.0173 / 0.0177 |
| Achromatic, 75° | 55° / 55° / 55° | 105.7° / 84.6° / 101.0° | 0.066 / 0.046 / 0.068 | 0.157 / 0.111 / 0.156 | 0.0256 / 0.0255 / 0.0257 |

Peaks must coincide on the 12-view grid. Intensities must agree within 7%
(measured 4.9%; single scattering is off by up to 46%). Widths must agree within
6° (measured 4.8°; single scattering is off by up to 17°). Normalized RGB must
agree within 0.015 over the slice (measured 0.0096) and within 0.005 at the
mirror view (measured 0.0026). An equal-energy achromatic compensation is
0.0104 from the reference at gold's mirror view, so it fails the mirror check.

The grazing-color sweep uses the same conductors at α = 0.09. Light and view
move together along the mirror direction at 0°, 30°, 60°, 75°, 85° and 89°.
Following Robert L. Cook and Kenneth E. Torrance,
[*A Reflectance Model for Computer Graphics*, SIGGRAPH ’81, pp. 307–316](https://icg.gwu.edu/sites/g/files/zaxdzs6126/files/downloads/A%20REFLECTANCE%20MODEL%20FOR%20COMPUTER%20GRAPHICS.pdf),
the gold highlight's normalized RGB should follow the declared Fresnel
reflectance at `cos θ` and whiten toward grazing. Energy and color have
separate tolerances:

| Angle | Raw RGB `f cos θi`, CPU and GPU | Random walk | Normalized RGB | Normalized Fresnel |
| --- | --- | --- | --- | --- |
| 0° | 9.498, 7.885, 3.184 | 9.498, 7.885, 3.184 | 0.4618, 0.3834, 0.1548 | 0.4618, 0.3834, 0.1548 |
| 60° | 18.68, 15.63, 7.205 | 18.71, 15.65, 7.215 | 0.4500, 0.3764, 0.1735 | 0.4500, 0.3764, 0.1736 |
| 75° | 34.53, 30.29, 17.84 | 35.19, 30.86, 18.15 | 0.4177, 0.3665, 0.2158 | 0.4177, 0.3665, 0.2159 |
| 85° | 76.71, 72.99, 58.68 | 81.42, 77.47, 62.26 | 0.3681, 0.3503, 0.2816 | 0.3681, 0.3503, 0.2816 |
| 89° | 106.6, 105.5, 100.6 | 107.2, 106.1, 101.2 | 0.3408, 0.3374, 0.3218 | 0.3408, 0.3374, 0.3218 |

The largest energy error is 5.9%, at 85°, where higher-order scattering grows
faster than the tabulated lobe (tolerance 8%). Normalized RGB stays within
2.3e-4 of the random walk and 4.3e-5 of the Fresnel expectation (tolerance
0.002). The spread of gold's normalized channels shrinks monotonically from 60°,
and the achromatic control stays neutral to 1e-6.

**Cost.** The rough-metal scene is a gold-like conductor sphere (α = 0.6) in
front of a rough legacy metal wall (roughness 0.8), with a directional light, an
environment and two emitters. It renders at 32 × 24 px, 16 spp and depth 6. In
a release build on the shared Apple M5 (load average about 7), the wall time of
each capture, including scene packing and setup, was:

| Traversal | Single scattering | Compensated | Change |
| --- | ---: | ---: | ---: |
| CPU oracle | 683–690 ms | 723–745 ms | +6% |
| GPU compute | 88–96 ms | 99–101 ms | +8% |

These are three runs of two seeds, excluding the first cold GPU capture. The
added work is two table lookups per evaluation and, for complex-IOR conductors,
17 Fresnel evaluations per channel for `F_avg`.

**Limits.** This is a reference prototype. It has no raster, render-graph or
GPU-preview implementation, and the LTC and environment preintegrations are not
compensated ([#1365](https://github.com/The-Ludus-Project/Ludus/issues/1365)).
The lobe approximates the angular distribution of higher-order scattering.
The table follows RT1's Smith denominator floor, so at α below about 1e-3 and
grazing directions the compensation also restores energy that the floor
removes. RGB optical constants remain a declared proxy for spectral Fresnel.
The CPU and GPU checks are in `tests/reference_multiple_scattering_tests.cpp`
and `tests/reference_compute_tests.cpp`.

#### Raster GGX compensation trial

The [raster trial](https://github.com/The-Ludus-Project/Ludus/issues/1365)
tested legacy metallic-roughness conductors with metallic set to one. The
punctual path uses the reference profile's reciprocal lobe with the dedicated
grazing-resolved albedo table. The broad-light path uses the same RGB
directional compensation albedo and multiplies it by incident irradiance
divided by π. This substitutes a cosine distribution for the incident deficit
term. It preserves uniform-furnace energy when the single-scatter integral is
correct, while reusing the projected polygon or environment cosine integral.
The trial uses the existing single-scatter polygon LTC and separately evaluates
the environment's fixed normal-equals-view split sum. It follows the
[Imageworks compensation analysis](../development/ltc-table.md#can-the-moments-drive-ggx-energy-compensation)
and the broad-lobe treatment discussed in Steve McAuley's
[*A Journey Through Implementing Multiscattering BRDFs and Area Lights*, SIGGRAPH 2019](https://advances.realtimerendering.com/s2019/).

Run `ludus_reference_material_tests '[.raster-ggx-trial]' --durations yes`
for the scene-linear comparison. The punctual sweep uses unit incident RGB
at 0°, −45°, −75° and −89.75° with views at 0°, 45°, 75°, 85° and 89.75°,
and perceptual roughness 0.06, 0.25, 0.5, 0.8 and 1. This includes the
Imageworks grazing regression at roughness 0.06 and 89.75°. Subtracting the
binary32 single-scatter result from the combined result loses the added
lobe at some narrow mirror peaks. Those cases contribute to the total error
only. The two Schlick reflectances are neutral RGB (0.65, 0.65, 0.65)
and colored RGB (0.95, 0.65, 0.24).

The finite-source comparison covers roughness 0.5, 0.8 and 1 and views from
0° to 85°. It normalizes square and elongated rectangular emitters at a
distance of one metre (half-extents 0.65 × 0.65 m and 1.3 × 0.18 m), and
two environment caps (radii 4° and 42°, centered at −35°), to the same
incident cosine-weighted irradiance of 0.25. The environment Lambertian
control compares midpoint quadrature with the analytic projected solid
angle of each cap. The polygon's projected integral is cross-checked
against independent differential-area quadrature. The reference values
are integrals of the CPU BSDF for the paired RT1 profile, using separate
single and incremental multiple-scatter terms and comparing 96² and 192²
strata. The published RT1 captures above establish CPU/GPU agreement for
that profile. The finite-source sweep used CPU integration.

The trial budget was 7% worst-channel total error, 10% worst-channel added
error and 0.005 absolute error in normalized RGB. Radiance denominators
are floored at 0.01 for the total and 0.001 for the added term. Values in
the table are maxima across the two conductors and the stated sweeps.

| Light and single-scatter baseline | Total RGB error | Added RGB error | Normalized RGB error |
| --- | ---: | ---: | ---: |
| Punctual, matched direct GGX | 0.00002% | 0.042% | 0.000001 |
| Polygonal, existing LTC | 103.2% | 27.1% | 0.0392 |
| Environment, independently integrated direct GGX | 6.83% | 16.7% | 0.00494 |
| Environment, ideal split sum with shipped DFG fit | 85.5% | 16.7% | 0.0333 |

At roughness 0.8 and view 75°, the square and elongated rectangles give the
colored metal's red channel added radiances 0.02226 and 0.02215 under RT1.
The broad-lobe approximation gives 0.02008 in both cases. The LTC first lobe
gives 0.04287 and 0.05155, compared with RT1's 0.04442 and 0.05151.
The compact and broad environment give red incremental terms 0.02191 and
0.02130 under RT1. The broad-lobe approximation again gives 0.02008 for both.
The single terms are 0.08639 and 0.07286 when integrated directly and
0.04234 and 0.04293 under ideal split sum.

The grazing shape control uses a unit-radiance 2° cap, roughness 0.5 and a
fixed mirror direction. At normal incidence both axes gave the same RT1
half-maximum width of 38.75°. At a 75° view the widths along and across the
grazing plane were 30.25° and 10.57°. Ideal split sum plus the broad term
gave 36.98° and 36.92°, outside the 6° width budget on both axes. Its
peak RGB sum was 0.00929 in both directions, compared with 0.02825 and
0.02797 for RT1. Integrating the two one-dimensional angular profiles gave
0.00724 and 0.00704 radiance-radians, compared with 0.01687 and 0.00673 for
RT1. The across-plane totals are close while peak and width differ.
The trial integrates the split-sum prefilter at the exact roughness before
sampling or mip quantization. It isolates the fixed normal-equals-view
assumption described by Brian Karis, [*Real Shading in Unreal Engine 4*, slides 29–38](https://cdn2.unrealengine.com/Resources/files/2013SiggraphPresentationsNotes-26915738.pdf).

The position-free Smith check integrates optical depth analytically using
a Laplace transform of the successive collision-depth distributions.
This follows Benedikt Bitterli and Eugene d'Eon,
[*A Position-Free Path Integral for Homogeneous Slabs and Multiple Scattering on Smith Microfacets*, §§4 and 6](https://doi.org/10.1111/cgf.14589).
Across roughness 0.25, 0.8 and 1, views 0°, 45° and 75°, and eight batches of
8,192 paths per case, the lossless furnace returned 1 to the precision shown
in the report. Increasing the truncation from 16 to 32 scattering orders
changed the means by less than 0.001. For complex-IOR gold and −45° incidence,
the paired RT1 lobe differed from the position-free estimate by up to 7.9%
in summed RGB at roughness 0.25 and view 75°. The position-free estimate
there was 0.5592 with standard error 0.00027. This directional difference
exists even when the furnace closes. Use the paired RT1 approximation as
the raster target while retaining the independent Smith result as a
measurement of the target's own error.

The device-cost budget for a trial candidate is one shared 16.25 KiB
directional-albedo table and at most 0.25 ms additional p95 GPU time at
1920 × 1080. The broad approximation uses no additional LTC data or
environment mips. The native test `'[.raster-ggx-trial-gpu]'` compares the
one-directional-light arithmetic and the same arithmetic with the
punctual and broad additions in one linear RGBA8 offscreen pass. On
Apple M5 Metal, three runs of 64 interleaved frame pairs after eight
warmup pairs gave p95 pass time of 0.299 → 0.983 ms and p95 frame time
of 0.319 → 1.004 ms. The added work was about 0.685 ms, above the
0.25 ms budget. The bound table uses 16,640 bytes. The measured pass
contains a full-screen triangle shaded as metal, with precomputed broad
irradiance. This is the cost of the trial shader and its frame setup.
Polygon integration, environment baking, material decoding and a
full World frame require separate measurements on any admitted variant.

On a physical Intel UHD Graphics 620 (8086:3ea0), Vulkan returned both
frame and raster timestamps in three repetitions of the same 1920 × 1080
linear RGBA8 trial. Each repetition alternated draw order for eight warmup
pairs and 64 measured pairs. Both shaders produced opaque samples with
positive RGB. Compensation increased all three channels and used the same
16,640-byte table.

| Run | Baseline frame p95 (ms) | Compensated frame p95 (ms) | Added frame time (ms) | Baseline raster p95 (ms) | Compensated raster p95 (ms) |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1 | 1.39825 | 7.71183 | 6.31358 | 1.12850 | 4.18325 |
| 2 | 1.31075 | 9.56542 | 8.25467 | 1.09942 | 4.56425 |
| 3 | 1.16642 | 10.52160 | 9.35517 | 1.05167 | 3.65167 |

Every repetition exceeded the 0.25 ms frame budget. The frame and raster
columns are independent percentiles. Their difference cannot isolate the
cost of setup. See [Vulkan configuration and raw measurements](https://github.com/The-Ludus-Project/Ludus/issues/3122).

The tested candidate stays in the offline and offscreen trials. Its added
lobe exceeded the finite-light error budget and the frame-time budget
on both physical adapters. The split-sum route also lost the grazing highlight shape. The
Editor World and installed SDK graph replays apply to a candidate that
meets those budgets.

In the offline measured-material comparison, each model was fit independently
to the same MERL directions with the same parameter bounds. For black oxidized
steel, held-out scene-linear RGB RMS error was 21.87% for single scattering and
21.90% with compensation. Its sphere-image error increased from 30.57% to
31.38% under the compact light and decreased from 32.83% to 30.11% under the
broad light. The smoother aluminum bronze control changed by less than 0.02
percentage points in either image. In a blinded review of the matched-exposure
panels, one reviewer tentatively preferred single scattering under compact
light and compensation under broad light for steel. For bronze, the reviewer
preferred compensation under compact light and single scattering under broad
light. The preferences were mixed across lighting conditions in this review.
[Measured-material results](https://github.com/The-Ludus-Project/Ludus/issues/1365#issuecomment-7366722699).

#### White furnace sphere scene

Open `tests/scenes/materials/white-furnace/ludus.project.json` in the Editor.
Choose **World → Open World…** and select `authoring/white-furnace.world.json`.
Keep the project's `assets/` folder with the World. To use the same setup in
another project, import `art/white-furnace.pbrt` into an empty version-1 World
with **Import scene…**.

The saved perspective camera frames one fully rough white metal sphere under
unit white radiance. Use **Reference…** to inspect the result. Single-scattering
GGX loses energy, so the sphere can appear darker than the background. The
unit-radiance target applies to compensated GGX. The automated test below
uses its own orthographic camera and sweeps roughness.

The paired white furnace scene places one smooth-shaded triangle sphere in a
constant linear RGB `(1, 1, 1)` environment. It has no other lights or geometry.
A single orthographic view covers a range of viewing angles across the sphere.
The expected scene-linear radiance is `(1, 1, 1)` for lossless white
metal with compensated GGX at roughness 0.25, 0.5 and 1. A typed Lambertian
sphere with 0.5 reflectance in the same scene must return `(0.5, 0.5, 0.5)`.
[Juan Diego Fdez-Agüera, *A Multiple-scattering Microfacet Model for Real-time Image-based Lighting*, §1.2](https://jcgt.org/published/0008/01/03/)

Each traversal renders 48 × 48 center rays at 128 samples per pixel with seeds
23 and 59 and depth limits 1 and 4. Per-channel means must be within 0.02 of
the analytic target in four projected radial bands ending at 35%, 70%, 89% and
96% of the radius. The analytical check excludes the tessellated silhouette
and checks the white background from 105% of the radius. The raw AOVs distinguish
sphere hits (direct only) from background rays (emission only). CPU and GPU
must also agree within RGB distance 0.001 per pixel in each raw AOV and total
radiance, with complete sample counts and zero invalid contributions.

On Apple M5 Metal with Clang 23.1.3, the maximum per-channel band error was
0.00751 on each traversal. The largest CPU/GPU per-pixel RGB distance was
8.26 × 10⁻⁷.

The procedural fixture is exercised by the CTest case *RT1 white furnace sphere
preserves energy on CPU and GPU*. From a configured native build with GPU-compute
tests enabled, run it with the matching preset.

```bash
ctest --preset macos-clang-development -R 'RT1 white furnace sphere' --verbose
```

### Raw capture and installed SDK

`CopyReferencePixels` copies raw linear means and committed counts without
exposure/tonemapping. Its `Radiance` is the sum of the emission, direct and indirect
means, and a capture file stores the same bits. `CopyReferencePixelRange` copies a run of the same pixels, so an
interactive caller can spread a large image over several frames, as the
[Editor's Reference window](render-graph-frame-capture.md#rt1-display-refresh) does.
[`EncodeReferenceHdr`](../../modules/graphics/renderer/src/internal/reference_services.h)
writes `256 + Width*Height*16` little-endian bytes. Pixels start at the top left
in row order. Each holds three FP32 mean RGB channels and a uint32 committed
count. Keep the original scene, lights and capture settings for reconstruction.
For example, the polarimetric flag alone cannot recover an analyzer axis.

| Header bytes (inclusive) | Contents in order |
| --- | --- |
| 0–7 | Magic `LUHDR01\0` |
| 8–23 | Four uint32 values for schema, lighting profile, sampler and header size |
| 24–47 | Six uint32 values for width, height, target samples, maximum depth, roulette depth and flags |
| 48–79 | Four uint64 values for seed, revision, low scene digest word and high scene digest word |
| 80–95 | FP32 secondary range at 80, uint32 texture mip and light count at 84 and 88, FP32 optical wavelength in metres at 92 (zero for geometric transport) |
| 96–183 | FP32 column-major world-to-clip matrix at 96, camera position at 160 and RGB environment at 172 |
| 184–215 | [Medium](#homogeneous-absorbing-medium-reference) absorption RGB at 184, boundary triangle count at 196, scattering RGB at 200 and phase at 212. Coefficients are FP32 per metre. Count and phase are uint32. Absent fields are zero. |
| 216–231 | [Thin lens](#thin-lens-camera-rays): FP32 aperture diameter and focus distance in world units at 216 and 220 (zero focus is infinity), uint32 blade count at 224 and FP32 blade rotation in radians at 228. Zero without flag 1048576. |
| 232–255 | Reserved, written as zero |

Flags 1 and 64 select CPU oracle and GPU compute respectively. Native
queries clear both bits. Camera flags are center rays (2), orthographic (4),
reverse-Z (8) and infinite far (16). Flag 32 marks a partial capture, 512 a
bounded medium, 1024 the [multiple-scattering GGX profile](#multiple-scattering-ggx-profile)
and 1048576 a [thin lens](#thin-lens-camera-rays).
Samplers 1 (`UniformArea`) and 4 (`SeparateDirectional`) clear flag 128.
Resampled modes 2 and 3 set it. `scripts/reference-hdr` checks these pairings
and reports `light_sampling`, `material_profile` and each camera flag.

Flag 256 selects [optical connections](../development/wave-optics-rendering.md)
with a positive wavelength, sampler 1 and CPU oracle or GPU compute. The
writer records one choice per row. The [capture description](../../modules/graphics/renderer/include/ludus/graphics/renderer/reference.hpp)
defines which combinations the renderer supports.

| Optical setting | Default when clear | Flag values |
| --- | --- | --- |
| Connection | Angular spectrum | 2048 single-edge UTD, 4096 Fraunhofer, 32768 multiple-edge UTD |
| Spectrum | Monochromatic | 8192 visible |
| Path sampling | Camera subpaths | 16384 bidirectional with one light vertex, 262144 bidirectional with longer light subpaths |
| Light sampling | Classical | 65536 wave terms |
| Polarization | Scalar | 131072 polarimetric |
| Edge boundary | Absorbing | 524288 conducting |

The independent [installed SDK fixture](../../tests/sdk_consumer/reference_capture.cpp)
uses only public APIs and FoundationFilesystem atomic publication. Configure
`tests/sdk_consumer/renderer` with the installed SDK, shader compiler, validator
(Linux) and translator paths. Run `ludus_sdk_reference_capture out/reference.luhdr`
for the explicit CPU oracle, or append `native` to require native queries. Convert
without changing radiance with:

```sh
python scripts/reference-hdr out/reference.luhdr --pfm out/reference.pfm --manifest out/reference.json
```

PFM rows are flipped to its bottom-up convention. JSON retains sample count
extrema, settings, digest and capture SHA-256. Partial files remain visibly
marked. The decoder checks header fields, sample counts and finite,
nonnegative RGB.

[`reference_hdr_format.h`](../../modules/graphics/renderer/src/internal/reference_hdr_format.h)
owns the flags and the combinations each one admits. The [Python decoder](../../scripts/python/capture_hdr.py)
shared by `scripts/reference-hdr` and `scripts/compare-render` mirrors that
table, and `test_ray_reference.py` fails when either side changes alone.
The decoder names the reason for each rejection: an unknown bit, a missing
or conflicting flag, a wrong file length, or an invalid count.

| Setting | Admitted combinations |
| --- | --- |
| Any optical setting | Flag 256 with CPU oracle or GPU compute, and no resampled light sampling |
| Connection | One operator |
| Path sampling | One choice. Longer light subpaths exclude polarimetric captures and conducting edges. |
| Conducting edges | Single-edge or multiple-edge UTD |
| Thin lens | Perspective cameras |
| Medium | CPU oracle or GPU compute. An optical medium admits angular-spectrum connections, one wavelength, camera subpaths and classical light sampling, scalar or polarimetric. |

A polarimetric file does not record its analyzer, light polarizer or plate, and
the scene digest excludes them. The decoder lists them in
`unrecorded_settings`, and `compare-render --max-rmse` does not pass such a
file. Compare the capture requests as well.

**Offline round trip.** The CTests `ludus_reference_hdr_reference-hdr` and
`ludus_reference_hdr_compare-render` capture every admitted optical
combination with the CPU oracle, partial and complete, and feed the native files
to each tool. They require every requested setting that the file records, with
exact FP32 values, and the means and counts of `CopyReferencePixels`. The
comparison check needs numpy and Pillow and is skipped without them.

The [reference parity cases](#gpu-compute-reference) make the same native checks on
CPU-oracle and GPU-compute captures, complete and partial. The
**macOS GPU reference oracle** batch job
([`macos_reference.py`](../../scripts/ci/macos_reference.py)) saves those files,
decodes them with both tools and compares each CPU/Metal pair. It fails when the
pairs miss an optical setting, an optical medium or a geometric capture. To repeat
the check on another backend, name an existing directory:

```sh
mkdir -p out/reference-hdr
LUDUS_REFERENCE_HDR_DIRECTORY=$PWD/out/reference-hdr \
  out/build/linux-clang-development/modules/graphics/renderer/ludus_renderer_render_tests \
  "GPU-compute raw AOVs*","*medium events*"
python scripts/python/check_reference_hdr.py reference-hdr --directory out/reference-hdr
python scripts/python/check_reference_hdr.py compare-render --directory out/reference-hdr \
  --max-rmse 0.001 --require-gpu-settings
```

A polarimetric pair is measured, but `compare-render` never reports it as parity
because the files omit its analyzer, light polarizer and plate.

#### Advisory RT1 receiver bias trial

Use the unobstructed [area-light receiver](#partial-area-light-shadows) to ask
whether GPU compute and the CPU oracle estimate the same direct light. This
opt-in experiment leaves the deterministic parity and visibility checks in
place. It adds no CI threshold. On a native test build with compute storage,
run the following from the repository root, substituting your preset and
executable path. The capture directory must be new.

```sh
cmake --build --preset macos-clang-development --target ludus_renderer_render_tests
python3 -m venv out/bias-env
out/bias-env/bin/python -m pip install numpy==2.2.6 scipy==1.15.3
out/bias-env/bin/python scripts/python/test_rt1_bias.py
out/bias-env/bin/python scripts/python/rt1_bias.py out/bias --capture \
  out/build/macos-clang-development/modules/graphics/renderer/ludus_renderer_render_tests
out/bias-env/bin/python scripts/python/rt1_bias.py out/bias --review
```

The native `[.rt1-bias]` case keeps the identity orthographic centre rays,
96 × 64 extent, one bounce, UniformArea sampler, production Philox addresses
and eight samples per pixel fixed. Each of `cpu.luhdrs` and `gpu.luhdrs`
contains 320 consecutive 98,560-byte LUHDR01 captures in seed order. Extract
record *i* at byte offset *i* × 98,560 for `scripts/reference-hdr`. The producer
checks every committed pixel for zero emission and indirect light and exact
agreement of direct and total RGB before export. The report reads scene-linear
red before clamping, reconstruction or display conversion.

`plan.json` precedes capture. Sixteen repetitions each take ten discovery and
ten confirmation runs per path, with CPU seeds 2437000–2437319 and GPU seeds
2437320–2437639. One 16 × 16 crop mean per complete seeded run is one
observation. The nine overlapping crops start at x = 32, 40, 48 and
y = 16, 24, 32, measured from the top left. Discovery chooses the largest
absolute GPU minus CPU mean, retaining its sign. `frozen.json` fixes that crop,
two flanks at (8, 24) and (72, 24), and all tests before the report reads
confirmation pixels. The same selection and tests on discovery data are
exploratory. Zooms and synthetic controls reuse captures and never increase
the run count.

Each control and repetition has its own family of nine two-sided tests.
At each of the three regions a Welch test compares independent paths and two
one-sample t tests compare each path to independent emitter quadrature.
The latter can detect a shared error. Tensor Gauss–Legendre integration
evaluates the two cosines divided by squared distance at pixel centres.
Orders 8 and 16 must agree within 1e-9. Holm controls family-wise error at
0.05 even for dependent regions. The report also gives simultaneous 95%
Bonferroni t intervals. Investigate an adjusted alert whose entire interval
lies beyond ±0.005 scene-linear red. An interval strictly inside those bounds
supports a within-margin call. Other results, including missing uncertainty,
need more evidence. A statistical alert alone does not establish practical size.

The unchanged capture supplies the null control. Doubling GPU residuals
around quadrature preserves the null mean and quadruples variance. A separate
copy multiplies direct red by 1.02 only inside (40, 24). Recovery requires
the exact region, a positive confirmed effect within 0.005 of the predicted
increase, corroborating GPU error against quadrature and a CPU interval
inside the margin. Fewer than 80% recoveries leaves sensitivity inconclusive.
The observed proportions describe these repetitions only.

`native-report.json` retains the camera, profile, scene fingerprint, adapter,
binary digest, wall times, seeds, per-capture hashes, regional means, signed
differences, intervals and adjusted results. Before inspecting it, have a
reviewer run `--review`. The first view presents signed estimates and adjusted
p-values. The second adds intervals, run counts and the margin. Both ask for
one decision per row. The matched cases include a detected injection, a
narrow control and two- and one-run subsets of that control. Subsets are
illustrations selected after inference. `review.json` records elapsed seconds,
false reassurance and spurious escalation against the criteria and quadrature
evidence. A single fixed-order review cannot separate learning from display
effects.

**Qualification on Apple M5, Metal, profile 8.** A focused build of the
fixture used local Development renderer libraries and shaders from the
`792fc671a` checkout. The original quadrature and RT1 parity cases passed.
The 640 captures took 428.6 s and analysis took 38.7 s under concurrent build
load. The largest absolute horizontal or vertical correlation between
adjacent residuals against quadrature, pooled over each path, was 0.0013.
There was no indication of a dominant adjacent-pixel pattern.

| Control | Discovery families with a GPU–CPU alert | Confirmation families with a GPU–CPU alert | Confirmation families with any alert, including quadrature |
| --- | ---: | ---: | ---: |
| Unchanged | 0/16 | 1/16 | 2/16 |
| Fourfold variance | 0/16 | 1/16 | 2/16 |
| Direct red scaled | 16/16 | 16/16 | 16/16 |

All 16 confirmations recovered the injected location and positive sign.
The change predicted by quadrature was +0.009736. Confirmed estimates ranged
from +0.008599 to +0.011162. The left flank produced a false GPU–CPU alert
in one repetition across all three controls, which share that data.
Neither null control produced a pairwise investigation call. At least one
pairwise interval was inconclusive in 6/16 unchanged and 16/16 higher-variance
confirmations. These few trials cannot establish a false-positive rate
advantage for either view.

### Evidence and departures

Unit tests cover deterministic replay, progressive target continuation,
transactional resets, snapshot retention, export/output preservation, BSDF mixture
PDF integration versus accepted mass, furnace energy and null proposals. Physical
Apple M5 Metal execution compares raw direct/indirect/total radiance against the CPU
BVH at 128 samples/pixel with an offscreen emitter and diffuse wall; RGB-vector
distance tolerance is 0.002, with nonzero indirect radiance and zero invalid samples.
Native query tests cover alpha rejection, offscreen instances and detached-owner
lifetimes. A public-only installed-SDK 32×32 capture at 256 samples/pixel also
agreed between CPU/native traversal: maximum RGB-vector error 7.3e-8 and RMS
9.8e-9 on Apple M5; equal scene digests and complete pixel counts were verified. These fixtures establish a baseline, not convergence for the full
reference scene suite or GPU speedups. Linux CI compiles Vulkan, runs validation
layers and preserves raster on software devices without the optional ray profile;
a ray-capable Vulkan hardware qualification remains necessary.

Implementation attribution beside code credits PBRT 4e §6.1/§13.4 for geometric
origin offsets and MIS/roulette, Heitz JCGT 7(4) §3–4/Appendix B for visible-GGX,
Woop/Benthin/Wald JCGT 2(1) §3 for the CPU triangle oracle, Filament §4.4/§5.2.2
for the shared reflection model, W3C CSS Color 4 §10.2 for sRGB transfer, and
Khronos/Apple for native query/build synchronization. The more ambitious plan below
retains future goals; it is not a statement that dynamic scenes, GPU transport,
all parity AOVs, arbitrary content import or full Staircase2 are already qualified.

### Metal compute floating point

The Metal backend compiles every compute library, including the translated
render-graph ray kernels and the native ray library, with `MTLMathModeSafe`
(`fastMathEnabled = NO` before macOS 15). Render-stage libraries keep Metal's
default fast math. The RHI's `ConfigureMetalComputeMath` owns the choice.

With fast math, and also with `MTLMathModeRelaxed`, which keeps infinities and
NaNs, the merged ray kernel of the scene Wave Tracing graph lost private values
of whole SIMD groups at random on an Apple M5. A lost value affected every pixel
of a compute workgroup (one image row) and no failure was reported. The wave
export returned exact zeros, and the grain-mask closure program read its zeroed
roughness register, so a gold lobe came back about 2000 times too bright. The MSL
writes each value before reading it. Changes to unrelated kernel code moved the
fault between the wave and program paths, and removing out-of-line calls made it
worse. About 1-2% of 4 x 4 captures failed. Safe math gave no wrong pixel in
thousands of captures.

`Scene wave graph repeats its wave and closure-program exports bit for bit`
(`ludus_wave_graph_tests`) alternates the default-material wave export and the
program's geometric export on one device and requires every capture to repeat the
first bit for bit. On Metal it runs 16 rounds at 64 x 64 to stress the compiler
regression. With fast math it failed every run, with at least 160 wrong pixels.
Vulkan checks two rounds at 4 x 4, the same extent as the portable wave transport
cases.

Safe math still contracts `a * b + c` when it is written as one MSL expression;
fast and relaxed math also contract across statements. Slang's `precise` does not
reach the translated MSL, so shared code whose bits must match the CPU oracle, which
FoundationMath builds without contraction, keeps the product in its own
translated statement. `TryMutateMetropolisPrimary` gives its step a second use
for this, and the `ludus_renderer_metropolis_parity` case checks the bits.
With contraction disabled on an Apple M5, the unobstructed 64 x 64 wave
capture could latch `WavePropagationCapacity` before reaching the propagation
loop. Separating the statuses showed the light-source escape exhausting its
attempts even though the first probe segment was clear. The C++ oracle and
Slang now use a hit-only BVH walk for escape probes. That walk stops at the
first intersection and leaves region gathering to the propagation loop, where
the triangle IDs are needed to build the transmission mask.
The Metal regression prepends `#pragma METAL fp contract(off)` to the test's
cooked compute shader and requires a complete capture with finite, positive
radiance at every pixel
([#1546](https://github.com/The-Ludus-Project/Ludus/issues/1546)).

Three GPU-transport cases (`L6 depth 4`, one-more-vertex HGS and conditional ReSTIR
final gather) took the same warm wall time with fast and safe math, within run
noise. Those cases include CPU oracle work, so they are not a GPU benchmark.
Measure performance-sensitive compute work before it opts back into fast math.

### Metal compute compile memory

The Metal backend compiles compute libraries for size
(`MTLLibraryOptimizationLevelSize`), except render-graph ray kernels, which use
Metal's default level ([below](#metal-size-optimization-and-out-of-line-calls)).
`ConfigureMetalComputeLibrary` in the RHI's `metal_compile_options.h` sets both the
math mode and the level. macOS's jetsam table
(`com.apple.jetsamproperties.Mac.plist`) gives `com.apple.MTLCompilerService` a
500 MB soft memory limit, which jetsam enforces under memory pressure. A process
above it can be killed partway through a compile, and Metal then reports
"Compilation failed [CompilerError 2]", the compiler service's internal error.

The reference optical kernel reached that limit. On an Apple M5, its pipeline
compile peaked at 451-538 MB in the compiler service at the default level, against
270-388 MB for the geometric reference kernel. On hosted 7 GB macOS runners, the
macOS GPU reference oracle lost optical pipelines on every attempt, and again in a
new process (batch 46349958975, 11 cases). A failed attempt took about as long as a
successful compile.

| Kernel (Apple M5) | Default level | Size |
| --- | --- | --- |
| Optical pipeline compile, peak compiler service memory | 451-538 MB | 339-370 MB |
| Optical pipeline compile time | 10-16 s | 7-10 s |
| Optical GPU binary (binary archive) | 4.0 MB | 2.6 MB |
| Optical transport, `cornell:striped` 128 x 128, 16 spp, 550 nm | 190-201 ms per dispatch | 174-199 ms |
| Geometric transport, `cornell:striped` 256 x 256, 64 spp | 12.1-12.3 ms per dispatch | 10.8-12.9 ms |

Size changes output bits: the `ludus_reference_benchmark` checksums differ from
the default level's, with the same path query counts. All render-graph ray kernels
share one level and all reference kernels share the other, so bitwise comparisons
within each group and repeated captures stay meaningful. With size, all 128 reference oracle and wave graph cases, including
the 16-round bit-for-bit repetition test, passed on an Apple M5. The render-graph
ray, template and frame cases gave the same results as at the default level: five
cases that failed or timed out on that loaded Mac failed the same way at both
levels. Source size alone does not predict
compile memory: larger merged render-graph kernels compile within the limit.
Measure a large new compute kernel's compile peak, for example by sampling the
compiler service's resident memory during a cold pipeline creation, before
relying on the margin.

Inlining a new path stage can take the geometric kernel there too. Homogeneous
single scattering ([#1395](https://github.com/The-Ludus-Project/Ludus/issues/1395))
inlined `TraceMediumScattering` into `TracePath`, with its own shadow traversal
and light evaluations. On an Apple M5, the editor's LUSL kernel then compiled
in 40-59 s at the size level and peaked at 422-482 MB in the compiler service,
against 14-15 s and 250-291 MB before. The macOS ASan job, which runs the editor's
reference capture cases under more memory pressure, lost pipelines in four of
them (batch 49342031061). Keeping `TraceMediumScattering` out of line, with
`[noinline]` in both the Slang and LUSL kernels, brought the compile back to
9-14 s and 318-345 MB. To measure a kernel cold, add a random never-taken branch
to its entry point, so neither cache serves it, and record the peak of the
compiler-service process that compiles it, not of every one on the machine.

Deeper bidirectional light subpaths ([#3420](https://github.com/The-Ludus-Project/Ludus/pull/3420))
did the same to the optical kernel. `ConnectLightSubpath`, its vertex connection and
next-event weight, and `SampleLightSubpathStart` are each called once, so Metal
inlined them all into `TracePath`. On an Apple M5 the optical kernel's cold compile
rose from about 11 s to 44 s at that merge, and its compiler-service peak from about
440 MB to 730 MB. The hosted macOS GPU reference oracle then lost optical pipelines on
every attempt in 29 cases (batches 49707106187 and 49749350931). With those functions
and `TraceMediumLight` out of line in both the Slang and LUSL kernels, the optical
kernel compiles in 12-14 s, against 9-11 s before #3420. Peak resident memory sampled
this way varies by about 50 MB between runs of the same source, so compare compile
times as well, alternating the kernels in one session.

That was not enough on the hosted runner, whose macOS 15 compiler service has less
headroom than the macOS 26 one that measured it. The same 29 cases still failed,
including the geometric repeated-closest diagnostic, whose `TraceMain` had barely
grown, so the limit follows the whole module, every out-of-line function with its
inlined callees, rather than the entry point alone. Medium scattering, triangle
lights and the light subpaths had added call sites for texture reads and BSDF
evaluation, and each copied `ReadTexel`, with its sRGB decode, or
`EvaluateBsdfAndSpecularLobe` (37 KB of MSL) inline. With those two out of line as well, every reference kernel's inlined code is
below the last candidate that passed (7178b0665): 567 KB against 710 KB for the
geometric Slang kernels and 2400 KB against 2425 KB for the optical LUSL kernel. In
alternating cold compiles, each kernel's peak was 20-80 MB below that candidate's.
Compare candidates with this whole-module measure: count each function's MSL once per
inlined copy, from every `[[kernel]]` and `noinline` root.

Shadow segments through clear panes ([#4085](https://github.com/The-Ludus-Project/Ludus/issues/4085))
first added a second traversal to every light sample. Mesa inlines `[noinline]` functions
too, so a cold geometric pipeline pair on lavapipe took 200 s against 161 s. One loop
now serves the any-hit query and the nearest-hit walk with a single inlined traversal,
and `TryCrossShadowInterface` keeps the pane's surface map and transmittance out of line.
The pair then took 181 s against 159 s, and the whole-module MSL measure grew by 3 %.
Metal compile time and memory were not measured for this change.

### Metal size optimization and out-of-line calls

Render-graph ray kernels set `RasterShaderDescription::ShouldUseMetalDefaultOptimization`,
so the RHI compiles them at Metal's default level. These kernels merge every ray program
of a graph and keep path and traversal state live across `noinline` functions. Compiled
for size, that combination returned corrupted values in pixels that varied between
identical runs on an Apple M5 (macOS 26.6).

The guided ReSTIR FG+ temporal and spatial passes reported 2 to 140 pixels with
`SCENE_FAILURE_PRIMARY_MATERIAL`, from reservoirs whose receivers were valid. The RIS
projected-solid-angle kernel reported traversal stack overflow, or a different image,
when its opacity test was inlined. Four cooked kernels that failed were compiled from
unchanged MSL in each configuration:

| Configuration | Failed runs |
| --- | --- |
| Size, `noinline` functions kept | every run of three kernels, 2 of 8 of the fourth |
| Size, every `noinline` function inlined | 0 of 22 |
| Default level, `noinline` functions kept | 0 of 19 |

Waiting for the GPU after every dispatch, raising `maxCallStackDepth` and Metal shader
validation ruled out a missing barrier, the declared call depth and an invalid memory
access. Editing the shader is not a dependable fix: small unrelated changes hid the
fault in one graph and exposed it in the other. Inlining everything is not one either,
because several kernels would pass the 2 MiB artifact limit.

The guided FG kernel peaked at 150 MB in the compiler service at the default level,
against 144 MB for size. Across the 185 cases of `ludus_render_graph_ray_tests`, no
graph kernel's compile exceeded 207 MB. The reference kernels also contain `noinline` functions, but
stay at the size level because the optical kernel does not fit the memory limit
otherwise. Their oracle comparisons have not shown this fault.

### Traversal capability and backend boundary

Start with opaque triangle acceleration structures and shader ray queries on
verified native devices. Expose distinct capabilities for structure build/update,
inline queries, dedicated ray pipelines, procedural intersections and motion;
also query limits, alignment, scratch requirements and shader target support.
`Unsupported`, `NotReady`, capacity failure and device loss remain explicit.
Ray hardware, compute availability and bindless support are separate facts.

Khronos's [ray tracing guide](https://docs.vulkan.org/guide/latest/extensions/ray_tracing.html)
distinguishes shared acceleration structures from query and pipeline execution.
Queries fit ordinary shader passes; dedicated stages offer different scheduling
choices. Begin with query-based compute effects and a loop-based path integrator.
Keep nearest accepted hit and early-exit visibility as separate shader operations.
Native Metal stage execution uses visible function tables for ray-generation,
closest-hit and miss callbacks, plus intersection function tables for alpha acceptance.
Vulkan native stage pipelines remain unavailable. Backend stage support does not
promise a speedup over inline queries. Shader binding tables, native
addresses, hit-group indexing and recursion limits remain backend details;
do not force Metal's model into a Vulkan-shaped public table abstraction.

The existing Vulkan subset does not establish support: negotiate the necessary
extensions/features/dependencies in a separate RHI profile and validate shader
compiler output. [Metal acceleration structures](https://developer.apple.com/documentation/metal/ray-tracing-with-acceleration-structures)
also require device/OS/compiler evidence; the pinned MSL 2.3 raster target is not
proof that a proposed ray shader works. A newer ray target needs an explicit
toolchain/profile change. Ludus's current WebGPU/WebGL paths have no hardware
ray contract. Render-graph ray passes can select the `ComputeBvh` strategy, which
walks the renderer's packed BVH in ordinary compute with the RT1 reference's
traversal; it is another implementation with its own cost, not a hardware
capability or an automatic fallback. Its kernel already compiles to WGSL, but the
graph ray profile does not yet admit browser targets. Do not hide CPU readbacks
behind it.

### Scene and acceleration-structure ownership

Renderer's private ray scene references exact mesh, deformation, transform,
material and texture versions. BLAS (bottom-level acceleration structures)
describe geometry; TLAS (top-level structures) instance those geometries. RHI
owns native structures and authoritative retention; GDI schedules their work.

- Reuse one static BLAS per compatible mesh/geometry version across instances.
  Key it by layout, topology, build flags and opacity classification. TLAS records
  contain stable instance IDs, masks, transforms and bounded shading-table indices.
  A material reload that changes opacity may require a different structure version.
- The ray scene includes offscreen shadow casters and reflection/indirect geometry.
  Camera frustum culling of raster packets must not remove ray-visible instances.
  Streaming regions, ray masks, trace distance and proxy/LOD selection are explicit
  quality policies. Reference captures require a frozen complete declared scene;
  missing geometry/residency is a status, not an invisible approximation.
- Raster and rays use the same selected pose and object transforms. Skin/morph
  evaluation completes before building/refitting its BLAS and before raster use.
  Refit only when supported and topology/build flags permit it. Rebuild after
  measured traversal degradation; animated geometry can make repeated refits slow.
  Bound rebuild work and expose deferrals or quality reductions.
- Keep BLAS geometry mesh-local. Use a declared translation-only render origin
  in world axes for TLAS instances, ray origins and position-dependent shading.
  Subtract that origin from instance translations and positional inputs in
  their wide representation before narrowing to float32. Keep camera rotation
  in ray construction so view rotation alone cannot change acceleration bounds.
  Multiple views can share a compatible TLAS or use different origin versions.
  Validate nonuniform/mirrored transforms and geometric-normal winding;
  singular transforms fail admission. Rebasing invalidates incompatible histories.
- Declare deformation-write to build-read, BLAS-build to TLAS-build and final
  build-write to trace-read dependencies. Scratch reuse waits for completion of
  all overlapping builds, not the end of CPU recording. Cross-queue execution
  requires explicit RHI ownership and completion evidence.
- Compaction or relocation publishes a new ready version after its copy/build
  dependency. Retain every old structure and shading resource until its accepted
  uses complete; TLAS versions retain the BLAS versions they reference. Never
  patch an in-flight TLAS address or replace its shading table in place. Build
  inputs remain alive through builds and longer when later shading reads them.

Start serialized on one queue with static geometry and a full TLAS build when
instances change. Add supported updates, amortized static builds, compaction and
queue overlap individually after measuring build time, traversal time and peak
overlap memory. AS caching is session-local initially; native serialization needs
an explicit device/driver compatibility and content validation contract.

The existing graph ray path still flattens geometry into float32 world-space
triangles. Its [eye-relative camera inverse](shared-scene-shader-contract.md#raygen-and-closest-hit-linking)
improves ray construction, and traversal still uses world-space positions.
Qualify the translation-only origin when defining the instance representation
for [RT1 foliage instancing #3027](https://github.com/The-Ludus-Project/Ludus/issues/3027).
Compare a near-origin control with a jointly translated camera and scene
containing thin geometry. Use identical sampling and test hit identity,
distance, and raw linear CPU-oracle and GPU output. Rotate the view with the
origin held fixed to verify acceleration reuse. Measure build and trace cost
separately, including a view that crosses an origin boundary. Matt Pharr's
test scene recovered nearby detail with translation alone. Rotating geometry
into camera axes widened bounds around axis-aligned triangles and increased
primitive tests.
[Matt Pharr, *Rendering in Camera Space(ish)*, March 2018](https://pharr.org/matt/blog/2018/03/02/rendering-in-camera-space).

### Material and intersection parity

Cook one surface description into raster evaluation and ray evaluation/sampling
variants. Private shader functions define BSDF evaluation, sample and probability
density with matching lobe weights and conventions; a shared name alone does not
prove equivalence. Validate albedo, roughness, normals, UVs, emission, handedness
and texture encoding with raster/ray AOVs (auxiliary output images).

The first reference profile is RGB, triangle surfaces, diffuse/GGX reflection,
opaque and explicitly alpha-masked materials, finite area emitters, analytic
point/spot/directional lights and an environment. Profile 8 adds smooth
transmission with Fresnel, inside/outside index tracking and total internal
reflection ([smooth dielectric reference](#smooth-dielectric-reference)). One
bounded homogeneous absorber attenuates every segment
([homogeneous absorbing medium reference](#homogeneous-absorbing-medium-reference));
[rough transmission](#rough-solid-glass), scattering media, subsurface scattering, hair and spectral
transport are further features.
Raster alpha blending is not a physically specified transmission model. Unsupported
materials make a capture incomplete or fail its requested reference profile;
an error-material preview must never be labeled a reference image.

Retain geometric and shading normals separately, including their front/back-side
meaning. Opacity acceptance uses the declared texture/threshold/LOD policy in
both closest-hit and shadow queries; an opaque early-exit query cannot be reused
for alpha-masked casters without candidate filtering. Two-sided masks and
transmission visibility are distinct policies. Ray texture filtering has no
implicit raster derivatives: initially use an explicit fixed-mip reference policy,
then add verified footprints/ray cones as a named filtering profile. Residency
and mip-policy changes invalidate accumulation; compare like filtering models.
The [footprint probes](#fixed-mip-footprint-probes) measure that baseline and defer
the filtering profile.

Carsten Wächter and Nikolaus Binder's “A Fast and Robust Method for Avoiding
Self-Intersection” (*Ray Tracing Gems*, chapter 6, sections 6.2–6.3) motivates
barycentric hit reconstruction and scale-aware offsets along the oriented
**geometric** normal. Thanks to the authors. A global `0.001` offset, shading-normal
offset or primitive-ID rejection alone is insufficient. Verify the chosen method
under Ludus's transforms/compiler precision; the chapter itself identifies thin
crevices and extreme transforms as limitations. Define normalized directions,
ray interval units and endpoint handling, including offsetting both endpoints
for area-light visibility segments. Expose offset diagnostics instead of scene
authors tuning a hidden epsilon.

#### Fixed-mip footprint probes

RT1 reads one texture mip for the whole capture, `TextureMip`, which is 0 in World
captures. [Issue #1430](https://github.com/The-Ludus-Project/Ludus/issues/1430) proposes a
ray-footprint filter if this policy visibly aliases or blurs a texture at
different depths of one frame. The probes test for an error that remains when
the capture converges.

**Fixture.** An opaque diffuse plane repeats the linear texels (1, 0.5, 0, 0.5) at
1,024 texels per metre with linear filtering. The 64×8-pixel view has the pixel
size of a 2,048-pixel, 90° view. A directional light along the plane's normal gives
uniform irradiance, and a white texture supplies the normalization. One frame
shows a near plane at 0.25 m (0.25 texels per pixel) beside a far one at 5 m (5
texels per pixel). A plane at 1 m whose normal has cosine ⅛ with the view gives
the grazing probe, about 8 texels per pixel along the tilt and 1 across it, with one
capture per stripe direction. The comparator integrates the base level over
each pixel in image space with binary64 ray-plane intersections and 128 midpoints
per axis. It reproduces the eight centre-pixel values that the issue lists.

The table gives the root-mean-square pixel error relative to the white plane, on
Apple M5 Metal at 256 samples per pixel. The CPU oracle's values agree to
0.000003.

| Setting | Near | Far | Grazing, along tilt | Grazing, across tilt |
| --- | ---: | ---: | ---: | ---: |
| Mip 0, expected sampling error | 0.0023 | 0.0178 | 0.0179 | 0.0085 |
| **Mip 0, measured** | **0.0022** | **0.0182** | **0.0178** | **0.0086** |
| Mip 0 at 16 samples, expected / measured | 0.0090 / 0.0087 | 0.0711 / 0.0784 | 0.0716 / 0.0739 | 0.0340 / 0.0320 |
| Mip 0, pixel centres only | 0.0000 | 0.3000 | 0.3080 | 0.0372 |
| Mip 1 | 0.2142 | 0.0372 | 0.0304 | 0.1855 |
| Mip 2 | 0.2864 | 0.0500 | 0.0358 | 0.2511 |

**Decision: defer the footprint profile.** Primary rays are jittered uniformly over
the pixel, so mip 0 estimates the pixel's integral of the base level without
bias. At every probe the measured error is the sampling error that the
comparator's variance predicts, and 16 times the samples divide it by about four.
A run at 1,024 samples halved it again, to 0.0011, 0.0089, 0.0090 and 0.0043. The
trigger, a lasting error of the fixed policy across depths, is not met. The two
controls show that the fixture detects such errors. Pixel-centre rays alias at the
far and grazing probes, and a coarser fixed mip blurs the near one. A footprint
filter would trade the remaining variance for its own bias.

- Keep `TextureMip` at 0 for a comparison target. A coarser mip changes the
  integral.
- `CenterRays` is for comparisons with a raster pass that shades pixel centres. Its
  textured pixels are not a reference for the pixel's average.
- Reopen the decision when a named World capture misses its error target at an
  affordable sample count because of texture variance. That capture must also
  supply the GPU time and mip memory the profile is to save.

The probes cover primary hits on opaque, linearly filtered base colour. They do not
cover alpha masks, normal or roughness maps, whose shading is nonlinear in the
filtered value, or textures seen in reflections. Run
`ludus_renderer_render_tests "[texture-footprint]"`.

### Progressive reference integrator

The [renderer sampling architecture](renderer-sampling.md) defines sample
pattern ownership and the proposal boundary shared with authored shaders.

Jakub Boksansky and Adam Marrs's “The Reference Path Tracer” (*Ray Tracing Gems II*,
chapter 14, especially 14.3.1–14.3.7) supports integrating an inspectable reference
into the existing renderer. Thanks to them: retain their staged primary-ray/AOV
checks, shared scene data and simple iterative transport, while replacing their
DXR-specific setup with Ludus's optional traversal contract. This is a planned
reference implementation, not a claim that their sample or companion code shipped.

1. Freeze a scene snapshot and all exact resource versions. Generate pinhole
   rays from the same camera/projection and viewport conventions as raster,
   sampling within pixel footprints. Compare unjittered center rays first; camera
   near/far clipping is an explicit primary-visibility policy, distinct from
   secondary-ray ranges. A [thin lens](#thin-lens-camera-rays) is optional; shutter/motion
   integration is an extension.
2. Carry radiance, throughput, sample state and previous sampling information in
   a bounded iterative loop. At a hit, evaluate emission, sample a light and its
   visibility, then sample the BSDF to continue. An escaped path evaluates the
   environment. Start with one light sample and one continuation per vertex.
3. Combine light and BSDF sampling with multiple importance sampling (MIS).
   Light selection probability multiplies the light's conditional density;
   convert area and directional densities to the same measure before weighting.
   Evaluate the competing density for BSDF-hit emitters/environment and handle
   delta lights/lobes separately. This avoids double-counting emission and
   excessive noise from choosing only one proposal. Zero-light and zero-density
   cases terminate or contribute zero safely, without invalid arithmetic.
4. Begin compensated Russian roulette after a defined minimum depth; divide
   surviving throughput by survival probability. A finite maximum depth truncates
   transport and introduces bias: report it in metadata and perform depth
   sensitivity checks. Accumulation converges to the declared truncated model,
   not an unqualified physical ground truth. Energy clamps, path regularization
   and roughness modifications belong to separately labeled preview profiles.
5. Accumulate scene-linear, unexposed radiance in FP32 with a defined numerical
   accumulation scheme and checked per-pixel sample counts. Exposure/tone mapping
   operate on the displayed mean, never on accumulated samples. For long exports,
   combine bounded sample batches with a higher-precision offline accumulator;
   document rounding and count limits. Export linear HDR plus the profile metadata.

Anders Lindqvist's “Multiple Importance Sampling 101” (*Ray Tracing Gems II*,
chapter 20, sections 20.1.3–20.2) adds the explicit same-measure and matching-PDF
checks. Thanks to Lindqvist; choose and test a documented heuristic rather than
copying the sample's scene/light assumptions. The [Gems review](renderer-systems-gems-review.md#ray-and-path-tracing-follow-up)
records this revision. PBRT 4th edition, [section 13.4](https://pbr-book.org/4ed/Light_Transport_I_Surface_Reflection/A_Better_Path_Tracer),
provides a further check on emission weights and compensated path termination;
Ludus's RGB/bounded profile differs from its broader transport implementation.

Use deterministic random sample addressing by pixel, sample index and dimension,
with a capture seed and versioned sampler. Work partitioning never enters an
address or the accumulation: the CPU oracle's `TilePixels` sets how many pixels
advance in one step, not the committed bits. The test *RT1 CPU oracle raw AOVs
are bitwise independent of tile size* compares one-pixel, partial, whole-image and
oversized tiles under one- and two-shadow-ray light sampling. Thanks to Aras
Pranckevičius for the cases behind this check. His Daily Pathtracer series shared
one random state between worker threads, which he replaced for its cache
contention ([Part 2](https://aras-p.info/blog/2018/03/28/Daily-Pathtracer-Part-2-Fix-Stupid/));
such a state also ties each sample to thread scheduling. An sRGB conversion inside
its accumulation made the converged image depend on samples per frame
([Part 4](https://aras-p.info/blog/2018/03/31/Daily-Pathtracer-Part-4-Fixes-Mitsuba/)).
Retries reproduce uncommitted samples;
the accepted-work boundary controls accumulation just as it controls other
histories. Store an accumulation key containing camera, viewport/resolution,
scene/pose, lights, materials/textures, origin, sampler and integrator versions.
Reset on any change that alters the sampled integral; changing only display
exposure need not reset unexposed data. Overlays never enter accumulated radiance.
Raw, independently sampled accumulation is the validation output; a denoised
preview is an additional image. The optional graph
[Denoise operation](../development/render-graph-scene-shaders.md#denoise-ray-output-with-oidn)
uses OIDN on linear HDR color before display conversion and leaves the accumulation
unfiltered. Its initial native sharing profile is Metal on Apple silicon. Measure convergence across multiple seeds.
Nonfinite contributions or broken density invariants invalidate a reference
batch and report the offending sample; replacing them with black silently would
bias the result. `ReferenceCaptureInfo::Failure` identifies the rejecting validation
stage, while `FailurePixel`, `FailureSample` and `FailureDepth` locate the path.
These fields are meaningful when `InvalidContributions` is nonzero; a backend
failure can occur without a path-validation record. Previously committed tiles
remain available for partial diagnostic comparisons. CPU and GPU reference paths
bound interpolated vertex RGBA multipliers to their admitted `[0,1]` domain before
shading and opacity tests. A three-term FP32 barycentric sum can otherwise turn
constant white into `1.00000012` and falsely reject a valid BSDF. Nonfinite
interpolation still fails validation; radiance and throughput retain their
existing checks. Capture jobs reserve a bounded residency budget for their pinned
versions and support cancellation, releasing submitted uses through completion.

#### Successive diffuse bounces in a closed enclosure

The `[diffuse-enclosure]` native renderer tests place a perspective camera inside
a two-metre cube. Each face has the same typed Lambertian reflectance ρ and
emits scene-linear RGB radiance E = (1, 0.5, 0.25) inward. The environment is
black, the light list is empty, and the four-metre secondary range exceeds the
cube diagonal. Every direction in the inward hemisphere sees another wall.
Integrating a constant incident radiance against (ρ/π) cos θ therefore
multiplies that radiance by ρ. Applying Kajiya's successive-scattering expansion
gives the contributions E, Eρ, Eρ², … up to Eρᴰ. [James T. Kajiya, *The Rendering Equation*, §3](https://doi.org/10.1145/15922.15902)

At depths 1, 2 and 4, the tests check emission (E), direct (Eρ), indirect
(orders 2 through D) and total against these sums independently on the CPU and
GPU. Matching seeds across depths gives paired estimates for the additional
orders Eρ² and E(ρ³ + ρ⁴). Compensated Russian roulette starts at the second
scattering event. Each backend must record terminations at depths 2 and 4.

The infinite-depth solution is E/(1−ρ). Its difference from the finite-depth
target is exactly Eρ^(D+1)/(1−ρ). The table gives this omitted radiance in
multiples of E at a fixed 32 samples per pixel.

| ρ | Depth 1 | Depth 2 | Depth 4 |
| --- | ---: | ---: | ---: |
| 1/2 | 1/2 | 1/4 | 1/16 |
| 7/8 | 49/8 | 343/64 | 16807/4096 |

To measure sampling uncertainty, each capture averages a 16 × 16 image for
each of six seeds (40–45). At depth 4 the same seeds also run at 8 samples per
pixel. The standard error is the sample standard deviation of the six image
means divided by √6. CPU–GPU and depth comparisons use within-seed differences
before computing that error. Each RGB channel must agree within six standard
errors plus 0.0002 times its emission, capped at 0.03 times its emission to
resolve the smallest fourth-order contribution. Run
`ludus_renderer_render_tests "[diffuse-enclosure]"` to see the raw total mean,
its residual from the finite-depth target, and its standard error. This
comparison with a theoretical radiometric solution follows
[James Arvo, Kenneth Torrance and Brian Smits, *A Framework for the Analysis of Error in Global Illumination Algorithms*](https://doi.org/10.1145/192161.192179).

At depth 4, the following native run measured red-channel total radiance on
the CPU oracle and Metal compute. Residual is the raw mean minus the finite-depth
target (1.9375 or 3.896728515625). Each uncertainty is one across-seed standard
error in scene-linear radiance units.

| ρ | Samples/pixel | CPU residual ± SE | Metal residual ± SE |
| --- | ---: | ---: | ---: |
| 1/2 | 8 | −0.003455 ± 0.006804 | −0.003455 ± 0.006804 |
| 1/2 | 32 | +0.006994 ± 0.004230 | +0.006994 ± 0.004230 |
| 7/8 | 8 | −0.002439 ± 0.006190 | −0.002439 ± 0.006190 |
| 7/8 | 32 | +0.008056 ± 0.001432 | +0.008056 ± 0.001432 |

#### Bounded single-path diagnostic replay

`Renderer::TraceReferencePath` (`reference_path_trace.hpp`) replays one addressed
pixel and sample synchronously through the RT1 CPU oracle on a frozen
`ReferenceCapture` without modifying accumulated pixels, sample identity or
capture counters. GPU-side bounded invocation instrumentation remains scoped to
[#1410](https://github.com/The-Ludus-Project/Ludus/issues/1410).

- **Scope and labels:** Every `ReferencePathTraceResult` carries
  `IsScopeSingleSample = true`, the exact capture revision, seed, pixel, sample,
  `MaxDepth`, `RouletteDepth`, sampler version, byte count, replay duration and
  truncation/cancellation flags. The Editor's **RT1 ray path** tab and
  installed-SDK consumer share the static label helpers
  (`GetReferencePathSegmentKindName`, `GetReferencePathInteractionKindName`,
  `GetReferencePathTerminationName`, `GetReferencePathLightKindName`,
  `GetReferencePathDiffReasonName`).
- **Provenance and filtering:** Each `ReferencePathSegment` records ray kind
  (`Primary`, `Shadow`, `Continuation`), world-space origin/direction/interval,
  endpoint, hit `SourceId`/instance/primitive, emitter `SourceId`, termination
  reason, `ParentSequence`, `ParentSourceId` and `ParentInteraction`
  (Whitted 1980, Figs. 2–3; Gribble et al. 2012, Fig. 1).
  `FilterReferencePathSegments` filters by emitter/surface `SourceId`, segment
  kind and interaction kind (Reiner et al., EG 2012, §4.3), counts unresolved
  truncated prefixes separately, and reports `ExtraBytes` and
  `LookupNanoseconds`.
- **World overlay binding:** `BuildRt1RayPathOverlay` reuses `RayPathOverlay`
  over the live viewport without requiring recapture for camera navigation.
  Selecting a segment row highlights only that segment (and its upstream parent
  provenance segment) while dimming others to separate crossing 2D projections.
  Any World or capture revision mismatch clears the overlay and marks the record
  **STALE**.
- **Depth limit vs occlusion vs truncation:** A vertex stopped at `MaxDepth` sets
  `Termination = DepthLimit` and `IsDepthLimited = true`. A capped or cancelled
  run marks dropped descendants with `HasUnrecordedDescendant = true` and leaves
  the diagnosis open/unresolved.
- **Offline paired-event diff sketch (IEEE CG&A 35(1)):** Before wiring any
  paired-view Editor controls, `CompareReferencePathRecords` compares two
  bounded records (blocker-present vs blocker-absent, or two admitted `MaxDepth`
  settings) offline to report the shared prefix length and first resolved
  divergence (`VisibilityChanged`, `DepthLimitChanged`, `HitSourceChanged`, etc.)
  or `Truncated` when incomplete:

  | Seq | Shared prefix | Control (clear / depth 3) | Comparison (occluded / depth 1) | Resolution |
  | --- | --- | --- | --- | --- |
  | `0` | Match | `Primary · Hit surface` (reflector) | `Primary · Hit surface` (reflector) | Agree |
  | `1` | Match | `Continuation · Hit surface` (receiver) | `Continuation · Hit surface` (receiver) | Agree |
  | `2` | **First diff** | `Shadow · Visible (clear)` | `Shadow · Occluded (blocked)` (or `Depth limit`) | `Visibility changed` (or `Depth limit changed`) |
  | `2` | Truncated | `Primary · Hit surface` (descendant truncated) | `Shadow · Occluded (blocked)` | `Truncated (unresolved)` |

  This follows Paul, Rohrer and Nebesh's design-first visualization workflow and
  Munzner's nested validation model before committing to dedicated Editor UI.

### Hybrid and real-time transport

Introduce effects in order: selected shadow visibility, then roughness-aware
reflections, then indirect diffuse, each with its own quality and fallback policy.
Raster provides primary visibility and the attributes needed to launch secondary
rays. Hit shading uses the same ray-scene tables; screen-only geometry/material
data is inadequate for an offscreen hit. Assign contributions explicitly so
reflection/probe blending and partial shadow replacement do not double light.

Trace into effect-specific linear signal buffers with validity, normal/depth,
roughness, motion and any required hit-distance guides. Define whether signals
contain albedo, their exposure domain, motion direction/units and guide spaces.
Keep reconstruction behind concrete pass functions with those contracts. Reproject
using actual previous camera/object/deformation data; reject disocclusions and
incompatible material/light/geometry versions. Reflection motion may require hit
surface motion in addition to the primary surface. A stable camera alone does not
make a lighting history valid. Bound history memory separately for each view.

The first RT2 effect is the [hybrid shadows template](../development/render-graph-scene-shaders.md#shadow-analytic-lights-with-rays):
raster first hits and one shadow ray for each of up to 16 contributing analytic
lights per pixel. Its regression compares an offscreen blocker's shadow with a
geometric projection, the default graph's shadow map and the paired RT1 direct
output. A second `[hybrid-shadows]` fixture compares the default graph's directional
atlas with the same graph selected by RT2 activation. It fixes the camera over
a tessellated curved receiver and nearby blocker, with light angles of roughly
63° and 21° above the receiver's center tangent. The unoccluded render keeps the
same geometry and light, with raster shadow casting disabled. The ratio to this
control isolates shadow visibility from the receiver's changing direct response.
The fixture checks interior false occlusion and false light against independent
rays on the tessellation and measures the signed contact-edge displacement in
screen pixels separately. It exercises Automatic on a device without enabled
native rays and ForceRaster when the device still exposes them.

The directional atlas uses a 1024 × 1024 slot with a one-texel gutter. The
effective comparison tolerance adds the 0.001 normalized light-depth bias,
projected receiver depth uncertainty, and the dot product of the absolute
stored caster slope and projected texel uncertainty for each filter tap.
The slope also reprojects sampled depth to the receiver's position in the map.
The fixture measures the combined effect of these terms on visibility. Lance
Williams's 1978 study motivates measuring both self-shadowing and changes at the
contact. [Casting Curved Shadows on Curved Surfaces, pp. 270–274](https://cg.informatik.uni-freiburg.de/intern/seminar/shadowMapping_1978_Williams.pdf)

On Apple M5 with Metal, the default graph and ForceRaster give identical linear
output. All 5,520 lit probes at the steep angle and all 3,720 at grazing
incidence retained full visibility. The fixture permits no lit probe to lose
over 5% visibility. Before
[#4868](https://github.com/The-Ludus-Project/Ludus/issues/4868), the resolve
extended one facet's plane over the next, and 62 grazing probes beside a
tessellation seam were partly shadowed. Comparing on the plane the receiver
lies on removed that loss without moving the contact edge. Both
angles had zero falsely lit probes. The contact edge moved
0.156 pixels inward at the steep angle and 0.051 pixels at the grazing angle,
within a 1.5-pixel limit.

Hard punctual shadows need no history or reconstruction filter.

#### Partial area-light shadows

The `[hybrid-shadows]` area-light fixture
([`hybrid_area_shadow_tests.cpp`](../../modules/graphics/renderer/tests/hybrid_area_shadow_tests.cpp))
places a Lambertian receiver plane under a one-sided, 0.8 m square mesh emitter of
4.4 nits, 1.1 m away. Two opaque planar blockers sit 0.25 m and 0.5 m in front of the
emitter. The emitter and blockers lie behind the orthographic camera's near plane,
so every pixel sees the receiver. Four positions of the far blocker move its
projection beside, then over, the near blocker's. An unobstructed scene and a
near-blocker-only scene are the controls.

The oracle backprojects both blockers from each receiver point onto the emitter
plane, clips them to the emitter and subtracts their union by inclusion-exclusion.
It integrates the receiver cosine over the visible part with the closed-form
point-to-rectangle form factor. A CPU case checks it against a 1024 × 1024 visibility
quadrature that intersects each emitter sample's segment with the blocker planes;
they agree within 0.084% of the unoccluded integral. During the motion, the clipped
projections go from separate to overlapping at 3,016 of the 6,144 pixels. Thanks to
George Drettakis and Eugene Fiume for computing an area emitter's visible polygons
from a receiver point and its diffuse illumination in
[A Fast Shadow Algorithm for Area Light Sources Using Backprojection, SIGGRAPH ’94, pp. 223–230, §2](https://www-sop.inria.fr/reves/Basilic/1994/DF94/sig94.pdf).

Measured on Apple M5 with Metal, 96 × 64 linear output and centre rays:

| Route | Samples per pixel | Mean signed error | RMS error | Largest error | Overlap-pixel mean signed error |
| --- | ---: | ---: | ---: | ---: | ---: |
| RT1 GPU compute, every scene | 1,024 | −1.1e-4 to −1.4e-5 | 0.0028–0.0050 | 0.026 | −3.1e-4 to −5.2e-5 |
| RT1 CPU oracle, one blocker and full overlap | 256 | −1.3e-4 to 7.7e-5 | 0.0087–0.0094 | 0.047 | −1.4e-4 |
| Tiled vbuffer NEE, raw first frame | 1 | −0.0032 to 0.0015 | 0.089–0.159 | 0.52 | −3.6e-4 to 0.0059 |
| Tiled vbuffer NEE, Accumulate after 256 frames | 256 | −7.3e-5 to 1.1e-4 | 0.0056–0.0100 | 0.049 | −1.9e-5 to 1.8e-4 |

No RT1 or accumulated pixel lies outside about seven standard errors of the oracle
(0.04 for GPU RT1, 0.07 for the CPU oracle and the accumulated hybrid image). The
accumulated hybrid image and GPU RT1 differ by at most 2.1e-4 in mean. The hybrid
route subtracts the overlap once: its error over overlapping pixels is no larger
than elsewhere.

The template's reconstruction is its Accumulate running mean. A scene revision
starts a new mean, so a fresh graph given only the final revision reproduces the
moved graph's frames bit for bit at every checkpoint. Over the 1,464–3,018 pixels
whose oracle radiance changes by more than four codes at a motion step, RMS error
against the new oracle is 0.17–0.20 in the first frame, 0.022–0.025 after 64 frames
and within the declared 0.02 tolerance by frame 128. Against the previous position's
oracle it stays at 0.083–0.089 after 256 frames, so no old lighting is blended in.

ForceRaster selects the default graph, and Automatic does so where native rays are
unavailable. That fallback's unshadowed polygon integral follows the oracle within
0.016 in the unobstructed control. It then multiplies by one cube-map caster's
visibility. The caster's faces store linear depth, and its range stops at the scene
bounds, so its near plane sits 1.4 cm in front of the emitter
([Mesh-light shadows](../development/render-graph-authoring.md#mesh-light-shadows))
and both blockers, 0.22 m and 0.47 m in front of the caster, cast shadows. Before
that change, a near plane of a hundredth of the emitter's tens-of-metres culling reach
hid both blockers: mean visibility exceeded the oracle's by 0.23–0.33 and by up to
0.89 at a pixel. The emitter's penumbra spans hundreds of shadow texels. The
resolve estimates it from light points on the caster's disk, here the 0.45 m
equal-area disk in the emitter's plane: its search and filter taps are cube
directions, spread by the blockers' heights above that plane, with each blocker layer
filtered at its own height and each light point weighted by its form factor at the
receiver. Its filter used to stay within the four-texel face gutter, which left
nearly hard shadows: darker than the oracle inside the caster's own shadow and
lighter outside it. Visibility error against the oracle, over the near-blocker control
and the four motion steps:

| Raster fallback visibility error | Gutter-clamped filter | Light-disk filter |
| --- | ---: | ---: |
| Mean signed | −0.095 to 0.005 | −0.0070 to 0.0073 |
| RMS | 0.32–0.41 | 0.063–0.088 |
| Mean false light (positive error per pixel) | 0.096–0.147 | 0.023–0.034 |
| Mean false darkening (negative error per pixel) | 0.14–0.21 | 0.020–0.037 |
| Largest false light / false darkening | 0.81 / 0.83 | 0.43 / 0.30 |
| Mean false light where the oracle sees at most half the emitter (684–1,578 pixels) | 0.019–0.095 | 0.029–0.039 |

The remaining error is the round disk against the square emitter and the per-pixel
dither of twelve filter taps. The fixture bounds the mean signed error, mean false
light and darkening, RMS and false light over the half-shadowed pixels at about one
and a half times the light-disk values. A fallback that ignores the blockers fails
the false-light bounds, and the gutter-clamped filter fails the RMS and false-darkening
bounds.

| Tiled vbuffer NEE timing, 21 samples | Median | p95 |
| --- | ---: | ---: |
| Far-blocker move to drawable revision, CPU wall time including acceleration update and polling | 22.1 ms | 40.0 ms |
| `tiles` emitter table, GPU timestamps | 0.043 ms | 0.093 ms |
| `prefix` tile CDF, GPU timestamps | 0.010 ms | 0.026 ms |
| `shade` with emitter and BSDF rays and the fused running mean, GPU timestamps | 0.105 ms | 0.179 ms |

The timings come from the opt-in `[.benchmark][hybrid-shadows]` case on a heavily
loaded machine.

#### Roughness-aware reflections

The [hybrid reflections template](../development/render-graph-scene-shaders.md#trace-rough-reflections)
traces one ray per pixel from the first surface's GGX specular lobe and accumulates
it. The `[hybrid-reflections]` fixture
([`hybrid_reflection_tests.cpp`](../../modules/graphics/renderer/tests/hybrid_reflection_tests.cpp))
places a metallic receiver of reflectance 0.9 at z = 0.5, facing the orthographic
camera. A 3.2 m square Lambertian panel of albedo 0.8 faces it from z = −0.4, and a
black, two-sided 0.3 m × 0.6 m blocker sits 0.1 m in front of the panel. Both lie
behind the near plane, so the receiver shows the panel, the blocker's silhouette and
its shadow on the panel only by reflection. One directional light of 11 lux reaches
the panel's front at about 11° and only the receiver's back, so the receiver has no
direct light. The states are receiver roughness 0.2 and 0.5, then four blocker
positions 0.2 m apart at roughness 0.35. The environment is black.

The oracle integrates the receiver's reflection in float64 over 256 × 256 stratified
microfacet normals, drawn with density D(h) cos θₕ by the inverse CDF of Walter et al.
It intersects each reflected direction with the blocker and panel planes, and
projects the blocker along the light onto the panel for the shadow. Halving the
strata per side changes no probe by more than 0.0014 at either roughness control. It is evaluated at 384 probes,
one per 4 × 4 pixel block. Thanks to Bruce Walter, Stephen R. Marschner, Hongsong
Li and Kenneth E. Torrance for the GGX distribution and its sampling in
[Microfacet Models for Refraction through Rough Surfaces, EGSR 2007, §5.2](https://www.cs.cornell.edu/~srm/publications/EGSR07-btdf.pdf),
and to Eric Heitz for the height-correlated masking-shadowing term and the
visible-normal proposal in [Understanding the Masking-Shadowing Function in
Microfacet-Based BRDFs, JCGT 3(2), 2014](https://jcgt.org/published/0003/02/03/) and
[Sampling the GGX Distribution of Visible Normals, JCGT 7(4), 2018](https://jcgt.org/published/0007/04/01/).

RT1 traces two scattering events without roulette. Measured on Apple M5 with Metal,
96 × 64 linear output and centre rays:

| Route | Samples per pixel | Compared with | Mean signed error | RMS error | Largest error |
| --- | ---: | --- | ---: | ---: | ---: |
| RT1 GPU compute, every state | 1,024 | Oracle probes | −2.6e-4 to 4.2e-4 | 0.0031–0.0068 | 0.023 |
| RT1 CPU oracle, roughness 0.2 and last motion step | 256 | Oracle probes | −3.6e-4 to −2.3e-4 | 0.0064–0.0099 | 0.044 |
| Hybrid reflections, raw first frame | 1 | RT1 GPU image | −0.0016 to 0.0019 | 0.097–0.21 | 0.49 |
| Hybrid reflections, Accumulate after 256 frames | 256 | Oracle probes | −1.1e-4 to 7.3e-4 | 0.0060–0.0126 | 0.053 |
| Hybrid reflections, Accumulate after 256 frames | 256 | RT1 GPU image | −1.1e-4 to 4.7e-4 | 0.0069–0.0145 | 0.061 |

No RT1 or accumulated value lies outside about seven standard errors of the oracle
or of RT1, with a per-sample standard deviation bounded by 0.25. RT1 GPU and CPU
differ by at most 1.3e-4 in mean. Raw error grows with roughness, from RMS 0.097 at
0.2 to 0.21 at 0.5, as the lobe spreads.

A scene revision starts a new mean, so a fresh graph given only the final revision
reproduces the moved graph's frames bit for bit at every checkpoint. Each motion
step changes 978–984 pixels by more than 12 codes in the RT1 images. Over them, the
RMS error against the new RT1 image is 0.21–0.22 in the first frame, 0.052–0.057
after 16 frames and 0.028 after 64, and reaches the declared 0.02 tolerance by frame
128. Against the previous position's RT1 image it stays near 0.10 after 256 frames,
so no old reflection is blended in.

ForceRaster selects the default graph, and Automatic does so where native rays are
unavailable. That graph reflects only the environment and sky, so the receiver is
black: the panel's reflection, 0.37–0.45 in mean over the probes, is missing in every
state. Hybrid reflections is the route that shows offscreen geometry.

| Hybrid reflections timing, 21 samples per run, two runs | Median | p95 |
| --- | ---: | ---: |
| Blocker move to drawable revision, CPU wall time including acceleration update and polling | 6.1–6.3 ms | 6.2–6.8 ms |
| `shade` with shadow rays, the reflection ray and the fused running mean, GPU timestamps | 0.13–0.24 ms | 0.17–0.24 ms |

The timings come from the opt-in `[.benchmark][hybrid-reflections]` case. The shade
pass's GPU time varied between the two runs with the device clock.

#### Bounded one-bounce indirect diffuse

The [hybrid indirect diffuse graph](../development/render-graph-scene-shaders.md#trace-one-diffuse-bounce)
estimates the first diffuse interreflection from raster first hits. At the first
surface it adds one next-event estimate of direct light. At a cosine-weighted
secondary hit it estimates the next light connection with the diffuse lobe,
then weights that estimate by the receiver's diffuse BRDF times π. The effect
uses up to one surface and two visibility queries per pixel. Accumulate shares
the shade dispatch and retains a fixed-view scene-linear mean. An accepted
scene or view update resets the sample count and its history. An accumulation
readback becomes available when the drawable revision produces a completed
frame. Until then, a completed display image can retain its previous revision.

The `[hybrid-indirect-diffuse]` fixture uses a fixed orthographic camera, a neutral
diffuse receiver, an offscreen colored reflector and a one-sided mesh emitter
facing the reflector. A black blocker moves between them. The emitter faces away
from the receiver, so the RT1 direct and emission channels are zero at the
probes. The RT1 CPU oracle and GPU compute evaluate two scattering events, and
the test compares their one-bounce indirect output with RT2's raw first sample
and running mean. An emitter-only edit comes before the blocker edit. The test
submits an old-revision frame before staging each edit, checks the output revision
and accumulation boundary, and compares each new checkpoint with a fresh graph
at that revision. It reports error over changed and stable receiver pixels and
the first checkpoint to reach the declared RMS tolerance.

On Apple M5 with Metal, at 96 × 64 and center rays, the 256-sample CPU oracle
and the 1024-sample GPU RT1 capture differed by at most 1.1e-4 in mean signed
red radiance. The raw hybrid frames had RMS errors of 0.061–0.245, and the
256-frame running means had RMS errors of 0.0043–0.0173 against GPU RT1.
Changed-region RMS fell to 0.0177 after the emitter edit and 0.0195 after the
occluder edit at frame 256, within the declared 0.02 tolerance. Stable-region
RMS was 0.0067 and 0.0111. The fresh graph reproduced the sampled checkpoints
exactly. The previous output revision remained available until the first new
frame, when the new history held one sample per pixel.

The running mean uses 196,608 bytes at that extent. Over four 21-frame
measurements, emitter edit to drawable publication took 2.77–4.11 ms at the
median and 6.15–12.75 ms at p95, including preparation and polling. The fused
ray shade and reconstruction took 0.15–0.26 ms median and 0.25–0.29 ms p95 in
GPU timestamps. ForceRaster rendered the same inputs using the default raster
graph. Automatic fallback is exercised on Vulkan devices with native rays
unrequested.

The offline comparison traces cosine-weighted walks from the same emitter and
places one point light at each unblocked reflector hit. It checks visibility back
to regular probes and to probes 15 mm from the reflector. The near probes use an
independent cosine-hemisphere integral. The virtual-light run reports budgets of
64, 256 and 1024 source paths, the number of point lights and visibility tests, the
signed error against RT1 and the near-surface peak error. It measures the lost
radiance when the inverse-square denominator is clamped at an 80 mm distance.
Thanks to Alexander Keller for the virtual point light construction and the
discussion of its near-source singularity in
[Instant Radiosity, SIGGRAPH 1997, pp. 49–56](https://doi.org/10.1145/258734.258769).
At 64, 256 and 1024 source paths, it retained 49, 194 and 761 virtual lights
and checked about 5.9k, 23k and 91k visibility segments. Mean signed red error
against GPU RT1 stayed within 0.0025 at the regular probes. Near the reflector,
the largest errors were 5.60, 12.39 and 2.69 before clamping, and 1.29, 1.36 and
1.37 after. Clamping also removed 0.82–1.62 mean red radiance at those probes.
That near-field trade-off keeps virtual lights as an offline comparison.

[Issue 1248](https://github.com/The-Ludus-Project/Ludus/issues/1248) tracks the
RT2 acceptance evidence across the World viewport, installed SDK and Vulkan.

Start with ordinary sampling plus a modest, inspectable temporal/spatial filter.
ReSTIR DI (direct light sampling), GI (indirect paths) and PT (path resampling)
are different upgrades. Reservoir reuse requires specified target densities,
weights, sample identity, visibility revalidation, age limits and bias policy;
do not substitute “reuse the last ray” for an estimator. The May 2026 paper
[ReSTIR PT Enhanced](https://research.nvidia.com/labs/rtr/publication/lin2026restirptenhanced/)
by Daqi Lin, Markus Kettunen and Chris Wyman identifies contemporary work on
reconnection, correlation and reuse cost. Its abstract is discovery evidence,
not a completed algorithm review or a Ludus speedup. Review the full estimator
and validate it against the independent reference before adopting it. The [Guided ReSTIR FG+ graph template](../development/render-graph-restir-templates.md#use-the-built-in-guided-restir-fg-template)
implements a bounded reflective/static-history photon pipeline with separate path
and caustic reservoirs. Its owning guide states the material, sampling, memory and
qualification limits; it is not a completed dynamic/transmissive reference pair.
The
[many-area-light resampling review](many-area-light-sampling-reference-review.md)
proposes RIS over emissive triangles with projected solid angle/LTC sampling,
first as a `ris-projected-solid-angle` render graph template and then as an
explicit second RT1 light-sampling profile. Both are implemented; the RT1 profile
is [`ResampledProjectedSolidAngle`](#light-sampling-modes) in the CPU oracle and the
GPU-compute reference, and `UniformArea` remains the default reference oracle.

Keep a single loop kernel initially. A wavefront implementation can later split
intersection, hit shading and shadow work into compact queues when divergence
and occupancy measurements justify added dispatches/storage; PBRT's
[chapter 15](https://pbr-book.org/4ed/Wavefront_Rendering_on_GPUs) is a follow-up
source. Queue bounds are correctness contracts: process bounded tiles or return
an explicit incomplete result instead of dropping paths. Sorting, ray reordering,
adaptive sampling and reduced resolution need independent quality/cost evidence.
Fix sampling variance and AS build/traversal costs before adding a general GPU
work scheduler. No vendor denoiser or resampling SDK is a mandatory dependency.

### Qualify wavefront hit shading

Mark Lee, Brian Green, Feng Xie and Eric Tabellion's
[Vectorized Production Path Tracing](https://doi.org/10.1145/3105762.3105768)
(HPG 2017, §§5–8, Table 2 and Figure 8) grouped MoonRay hits by shader
instance, then ordered them within those groups for light-set and texture
locality. On four production scenes, its AVX2 CPU path ran 1.28–2.31× as fast
as the scalar path. Queuing, sorting and layout conversion took 6.86–18.99% of
vectorized render time. The large secondary-ray sorting experiment lost overall
once the authors included sorting cost and intermediate ray state memory.

Defer a Ludus scheduler change until profiling identifies hit shading as a
substantial cost and shows a plausible gain from grouping work. The
[GPU-compute reference](#gpu-compute-reference) runs closest-hit traversal,
material evaluation, shadow queries and accumulation in one transport dispatch.
Its existing benchmark reports aggregate transport device time, capture wall
time and query counts. The Staircase2 measurements above found that per-sample
submission, wait and readback dominated wall time after the BVH improvement.
Use a backend profiler or a separate diagnostic run to attribute traversal and
shading costs and inspect active lanes or register pressure where the device
exposes those counters. Start with Staircase2, a single-material Cornell
control and Cornell variants that rearrange the same material assignments
while holding geometry and lighting fixed. Use a release-optimized build on
the target GPU and verify timestamp coverage before using the reported sum.

If profiling supports an experiment, first compare the existing loop with a
bounded hit-shading queue in input order. Then compare that queue with hits
bucketed by material execution path to isolate the effect of grouping. Keep
the same traversal, scene, camera, depth, seed and sample addresses across
variants. Time all dispatches, including queue construction and draining, and
report first-sample and total capture latency, peak queue bytes and high-water
entry counts. Advance the variant only if repeated paired runs show a gain
after those costs and the single-material control stays within its timing noise.
Check raw emission, direct, indirect and total radiance against the
[CPU oracle contract](#cpu-and-gpu-reference-implementation-requirement).
Exercise partially filled queues and capacity exhaustion, and verify that
every admitted sample is committed exactly once on successful completion.

#### Measured hit-shading cost and decision

**Decision: do not prototype a hit-shading queue.** Traversal takes almost all
of the transport dispatch on Staircase2. Everything else, including hit shading,
takes about 5%, so grouping hits by material cannot recover enough to pay for a
queue. This decision completes issue
[#1250](https://github.com/The-Ludus-Project/Ludus/issues/1250). Revisit it
only if a scene's measured non-traversal share is large.

A small, independent data point agrees. Aras Pranckevičius rebuilt a
sphere-only path tracer breadth-first, with ray buffers per bounce. On a GTX
1080 Ti the D3D11 version reached 644 Mray/s against 778 Mray/s for the
one-pass kernel, after replacing per-ray global atomics with one reservation
per thread group and staging rays in groupshared memory. The CPU version reached 156 against 187 Mray/s; he suspected ray-buffer
bandwidth ([Daily Pathtracer 11](https://aras-p.info/blog/2018/04/19/Daily-Pathtracer-11-Buffer-Oriented/)
and [12](https://aras-p.info/blog/2018/04/25/Daily-Pathtracer-12-GPU-Buffer-Oriented-D3D11/)).
His scene had three simple materials and no hierarchy, so the result measures
queue overhead rather than the benefit of grouping hits.

The renderer timestamps cover one transport dispatch, so the benchmark compares
it with diagnostic kernels cooked from the same source.
`renderer_reference_repeat_closest` traces every closest-hit query twice, and
`renderer_reference_repeat_visibility` does the same for every visibility query.
The repeated query must return the same hit, or the capture fails. The added
device time estimates each traversal class's cost while the paths stay unchanged.
The remainder of the dispatch is camera rays, shading, light sampling and
accumulation. `renderer_reference_permuted` is the coherence control after
Foley and Sugerman: threads take pixels in a fixed pseudorandom order, and every
pixel still commits its own addressed sample. All three diagnostic kernels
reproduced the reference checksum and closest and visibility query counts in
every run, so they render the same image and commit each sample exactly once.
The production `renderer_reference` Metal source is unchanged.

Setup: Apple M5 Metal on macOS 26.6, a `macos-clang-release` build, 64 samples
per pixel, depth 8 and roulette from depth 3. The benchmark alternates the four
kernels in one process and reverses their order on every other run. Staircase2
ran at 512×225 for 10 runs per kernel and the Cornell rooms at 384×384 for 8. The
GPU timing batches timed every transport and reduction dispatch. Other processes
shared the machine and its GPU; Staircase2's reference dispatch took 31 ms here,
about twice the earlier 1.03–1.13 s per capture. Values are medians, with
interquartile ranges of the paired per-run differences in brackets.

| Scene | Reference dispatch | + repeated closest | + repeated visibility | Remainder | + permuted |
| --- | ---: | ---: | ---: | ---: | ---: |
| Staircase2, 28,831 triangles | 31.2 ms | +17.5 [16.2, 17.9] | +12.3 [11.8, 12.8] | 1.4 ms (5%) | +3.3 [1.9, 4.3] |
| Cornell, diffuse walls (`single`) | 18.4 ms | +9.6 [9.4, 10.1] | +5.2 [4.7, 5.8] | 3.7 ms (20%) | +3.6 [2.8, 4.9] |
| Cornell, `striped` | 22.9 ms | +8.4 [8.1, 9.7] | +4.9 [4.4, 5.8] | 9.7 ms (42%) | +9.7 [9.3, 10.3] |
| Cornell, `interleaved` | 23.4 ms | +8.5 [7.9, 9.9] | +4.7 [4.5, 5.4] | 10.2 ms (44%) | +7.1 [7.0, 7.7] |
| Cornell, `shuffled` | 22.9 ms | +8.2 [7.7, 8.4] | +4.1 [3.9, 4.6] | 10.6 ms (46%) | +7.0 [6.8, 8.0] |

The Cornell room is generated by the benchmark. It holds 1,082 triangles in fixed
positions, with two diffuse blocks and one ceiling light. Its walls are split
into 10×10 quads. The `striped`, `interleaved` and `shuffled` arrangements put
each of five materials on a fifth of every wall: diffuse, metallic-roughness,
gold conductor, coated diffuse and thin dielectric. They use vertical stripes,
alternation that gives every neighbouring quad a different material, and a fixed
random order. With one material on every wall, the remainder per closest-hit query
was 14, 11, 11, 57 and 5 ns respectively, so the coated diffuse random walk is the
expensive path. The mixed rooms spent 26–28 ns per query. A divergence-free
mixture of the five would cost about 20 ns, so material divergence costs about
2–3 ms of a 23 ms dispatch. That is at most 13% in a room built to provoke it. The
`single` room and the identical diffuse-only room differ by 2 ms in remainder,
which bounds the resolution of this subtraction.

The measurements support these conclusions:

- **Hit shading.** Staircase2 spends at most about 1.4 ms of a 31 ms dispatch
  outside traversal. Even a free scheduler would gain at most that. MoonRay's
  queuing, sorting and layout conversion took 6.86–18.99% of render time, which
  exceeds this bound.
- **Material coherence.** The three mixed arrangements cost the same within
  noise, so contiguous materials on screen do not make shading cheaper. After
  the first bounce, rays are incoherent in every arrangement. Permuting pixels costs
  3.3 ms on Staircase2 and 3.6 ms on the diffuse room, which is the traversal
  coherence cost. It costs 7–10 ms on the mixed rooms, so fully divergent primary
  hits add up to 6 ms. The unpermuted kernel does not have that divergence.
- **Traversal.** Traversal remains the cost to reduce. On Staircase2 a closest
  query costs about 44 ns, and a visibility query about 44 ns. Wall time is
  dominated by per-sample submission and readback: 6.9 s per capture against
  2.0 s of transport. See the
  [resumable traversal evaluation](https://github.com/The-Ludus-Project/Ludus/issues/1887).

Limits of the method:

- A repeated query finds its nodes already in cache. That understates
  traversal cost and overstates the remainder, so the remainder is an upper
  bound on hit shading.
- Inlining a second traversal can raise register pressure for the whole kernel.
  Metal reported 1,024 threads per threadgroup and a 32-lane SIMD for all four
  kernels, but Apple GPUs expose neither register counts nor active-lane counters
  without Xcode's GPU tools. Active-lane and register-pressure measurements
  remain unavailable on this machine.
- Opacity tests during traversal count as traversal. No other backend or GPU
  has been profiled. A device with expensive shading relative to traversal
  should repeat this measurement before reopening the queue question.

#### Divergent paths in hybrid effects

The decision above covers the reference transport kernel, where every path
uses the same traversal and material loop. A hybrid effect can mix screen-space
and ray-scene tracing, and several hit-lighting routes, in one dispatch. Eric
Charpenay's GPC 2026 talk, *From Sakai to Havana: Efficient RTGI for Assassin's
Creed Black Flag Resynced* (slides 40–41,
[archive](https://graphicsprogrammingconference.com/archive/2026/)), describes
that case. Its specular GI marched the depth buffer and traced the ray scene in
one shader. A second shader lit on-screen hits, off-screen hits and misses, and
its register use lowered occupancy. Writing per-path pixel lists and running
each path as a separate indirect dispatch cut tracing time by up to 25%,
depending on hardware, and halved lighting time on PS5. The talk's diffuse GI
already used that structure.

Each Ludus [hybrid template](#hybrid-and-real-time-transport) traces only the
ray scene from raster first hits, and lights every hit the same way in one shade
dispatch. On their small fixtures that dispatch takes 0.1–0.26 ms at the median,
so no path is worth splitting yet. Revisit the split when one effect continues a
screen-space trace with rays
([#1509](https://github.com/The-Ludus-Project/Ludus/issues/1509)) or chooses
between a probe lookup and full hit lighting
([#2386](https://github.com/The-Ludus-Project/Ludus/issues/2386)). Measure it as
above: keep the rays, scene and samples fixed, time list construction and every
dispatch, and compare with the fused shader on the target GPU.

### Ray milestones and evidence

These optional milestones depend on explicit compute/material/attachment and RHI
extensions; they do not claim any existing R1 backend already traces rays.

| Phase | Deliverable | Acceptance |
| --- | --- | --- |
| RT0: scene/query foundation | Optional native capability profile, static triangle BLAS/TLAS, retained tables, primary and visibility queries | Raster/ray instance, position, normal, UV and depth agreement; offscreen hits; build/read/lifetime stress; unsupported devices preserve raster |
| RT1: progressive reference | CPU oracle and GPU reference implementations of the same frozen RGB surface profile, light/environment/BSDF sampling, MIS, raw accumulation and HDR export | Matched raw CPU/GPU emission/direct/indirect/total comparisons; furnace/Cornell/emissive fixtures, sampling/PDF normalization, multiple seeds/depths, no double lighting; unsupported content and overflow are visible |
| RT2: hybrid effects | Bounded shadows, reflections and then indirect diffuse with reconstruction/fallbacks | Raw and reconstructed images compared to RT1; moving/disoccluded/reloaded scenes, per-view history, build/ray/filter median and tail times |
| RT3: dynamic scene scaling | Skinned/morphed BLAS, measured refit/rebuild, optional compaction and scheduling | Pose parity, changing topology/opacity, extreme/mirrored transforms, thin geometry, streaming/rebase/loss and peak overlap memory |
| RT4: high-end real-time PT | Reviewed resampling, reconstruction and optional wavefront/ray-pipeline variants | Scene suite at fixed resolution/quality budget; temporal artifacts and error versus RT1; measured target-GPU benefit and disabled-mode support. See [wavefront hit-shading qualification](#qualify-wavefront-hit-shading). |

Track AS resident/scratch/pending bytes, build/refit/compaction costs, traced
ray classes, path-depth distribution, opacity candidates, NaN/invalid-PDF counts,
sample counts, rejected histories and incomplete tiles. Actual hardware traversal
statistics may be unavailable; distinguish estimates from measured counters.
Inspect instance/primitive IDs, barycentrics, geometric/shading normals, ray offsets,
BSDF/light PDFs, MIS weights, direct/indirect/emission AOVs and raw/filtered error.
Selected-pixel path logging is bounded and opt-in. Reference scene fixtures and
statistical image tolerances matter more than reproducing one vendor's exact
floating-point image. No synchronous shipping-frame readback is required.

#### Dynamic native ray queries

Use `DynamicRayScene` from `ludus/graphics/renderer/dynamic_ray_scene.hpp`
between frames on a native inline-query device. This opt-in API takes local
triangles and instance placements. The existing flattened preview and RT1
transport paths keep their own preparation and material contracts.
The replay submits one snapshot per edit in the
[presentation phase](frame-update.md#presentation-and-rendering) after
World extraction. Its step index selects the pose. Elapsed host time
measures work and never drives animation.

1. Give each compatible local geometry a stable ID. Point repeated rigid
   placements at one table entry. Give independently posed actors separate
   entries even when they share the bind mesh. Use the raster palette and
   influences. Supply any morph as the summed, weighted displacement in bind
   metres. The renderer normalizes weights as it does for raster, adds the
   displacement and then calls `TrySkinVertex`.
2. Set `RegionWorld` and `OriginWorld` in double precision. The translation
   passed to the scene is their difference plus the local translation.
   Rebase ray origins the same way. Each placement has a stable nonzero
   `SourceId`. Masked geometry uses scalar instance opacity and cutoff.
   Textured cutouts require the lower-level RHI opacity table.
3. Queue the complete resident set with a strictly increasing generation
   and a device-wide budget in bytes. The call consumes all borrowed inputs
   and starts local builds. Poll once per frame until Ready. Submitting a
   newer generation cancels publication of the previous request, even if
   the new request fails. Earlier accepted output stays available throughout.
4. Submit `GetScene()` to `SubmitRayQueries` and save the report generation.
   Resolve closest hits with `GetSourceId(generation, hit.Instance)`.
   A zero result means the mapping is stale or invalid. Primitive indices
   refer to the original triangle list. Recreate the scene after device loss.

The cache compares the index sequence, vertex count, opacity classification
and final local positions. Unchanged geometry keeps its BLAS. Changed
positions alone allow a native refit. Any new BLAS incarnation, changed
instance count or changed per-slot BLAS binding forces a new TLAS.
Transform, visibility mask or scalar coverage changes alone allow TLAS refit.
Without update support changed structures rebuild. `ShouldRebuild` forces a
fresh local tree or a full frame for measurement. Preparation still evaluates
and compares all submitted vertices on the CPU.

`GetReport()` counts unique BLAS operations and indicates the TLAS operation.
Peaks include simultaneous native ray allocations across the device,
including retained old generations. The estimate adds each new build's
scratch requirement to the pending scratch sampled before submission.
Do not add the two separate maxima to infer the simultaneous peak.
These quantities exclude host copies, driver metadata and allocator padding.

##### Replay the mixed motion sequence

Build `ludus_dynamic_ray_check` and `ludus_dynamic_bvh` with tests and the
native shader tools enabled. Run CTest with
`-V -R '^ludus_dynamic_(ray_scene|bvh)$'`. The deterministic RHI tests
in `ludus_renderer_tests "[rt3]"` also inject pending work, failure and loss.

For the saved World run, set `LUDUS_RT3_DIRECTORY` to an empty writable
directory and run `ludus_editor_tests "[rt3-world]"`. The test reopens a
saved four-cube World and writes its cooked `scene.luscn`. Two placements
share a rigid mesh. The replay attaches independent two-joint surfaces to
the other two placements at runtime. Configure a standalone copy of
`tests/sdk_consumer/dynamic_ray` with the installed Ludus prefix and pinned
shader tools, then pass that directory of captured data as the sole argument
to `ludus_dynamic_ray_check`. Both paths use the same cooked transforms and
source IDs. This is a native query replay, separate from viewport drawing.

Each `frame` line gives route, step, BLAS builds, refits and reuses, TLAS
build and refit flags, preparation, trace and total nanoseconds, then
resident, scratch and simultaneous peak bytes. Times are host elapsed,
including polling, submission and readback. Each frame uses the same 2,048
closest and 2,048 visibility rays. Compare identities and distances within
0.1 mm against a full rebuild. Independent exhaustive triangle tests check
the two actors. A failed replacement must leave the preceding query results
intact. Replaying the insertion, teleport, return and removal probes checks
both occupied and vacated regions.

##### Compare the update policies

Use a Development build with Info logging. Run the following from the
repository root. The first executable is the installed consumer and the
second is the source build's software control. Omit `--world` to use the
in-memory triangle fixture.

```bash
python3 tests/sdk_consumer/dynamic_ray/measure.py \
    "$consumer/ludus_dynamic_ray_check" "$renderer/ludus_dynamic_bvh" \
    out/rt3-results --world "$LUDUS_RT3_DIRECTORY" --runs 11
```

The script warms each executable once and writes every measured revision
to `native.csv` and `software.csv`. It requires complete logs. The nearest-rank
p95 covers every edit after the initial publication, including regrouping
and waiting for the first valid query results. Parity checks and failure
injection run outside the timed interval. The fixed route order and host
scheduling affect short timings. Compare repeated runs on the same device.

| Route | Work on a pose change |
| --- | --- |
| 0, full | Rebuild all local geometry and the scene for the parity control |
| 1, refit | Refit the moving actor when legal and rebuild the scene over its new handle |
| 2, threshold | Rebuild that actor when its joint moves at least 0.75 m from rest |
| 3, grouped | Combine the two settled actors, then split before animation and topology changes. Keep the repeated rigid mesh instanced |
| 4, actor | Always rebuild the moving actor and reuse the other geometry |

The held-out fold adds a lateral morph to the outer rows. For each of the
six pose edits, count a rebuild as worthwhile only if the actor-only rebuild
reduces **both** median trace and median total by over 10% versus refit.
Count other rebuilds as avoidable and skipped worthwhile rebuilds as misses.
This diagnostic excludes compulsory topology and mask rebuilds. Require
repeatable improvements in p95 and on the held-out fold before adopting a
trigger. Native trace includes host submission and readback.

The software control isolates the 128 triangles of the moving actor.
It compares a fresh binned surface-area heuristic (SAH) build, bottom-up
refit, and refit plus one postorder pass of at most 16 improving rotations.
Each tree must cover every primitive once, contain its descendants and
match exhaustive intersections. Each class uses 128 lanes in a fixed order.
The `rays` rows report class (closest, visibility or scattered), node tests,
primitive tests, leaf-count standard deviation and trace nanoseconds.
The following `tree` row reports method, step, rotations, unit-cost SAH,
endpoint overlap, preparation, repair, publication, trace and total
nanoseconds, peak live array bytes and temporary index bytes. The live
estimate covers old and new triangle, order and node arrays. It excludes
stack and allocator overhead. The software timings exclude pose evaluation,
quality inspection and the exhaustive oracle.

The script compares the refitted tree's SAH, endpoint overlap and closest
node tests with median native trace time across the same six poses. These
are diagnostic correlations on a small sample. Native implementations
choose their own hierarchies.

In the [Apple M5 World replay](https://github.com/The-Ludus-Project/Ludus/issues/1249#issuecomment-8162089610),
legal refit reduced peak simultaneous native bytes from 114,080 to 85,024.
The timing order changed between runs. The threshold rebuilt unnecessarily
on both folds and missed an opportunity on return to rest. The held-out
rotation reduced closest node visits but nearly doubled visibility visits.
Keep legal refit as the default and leave these alternatives in the replay.

The saved World exposed missed opaque hits beside masked geometry on Metal.
For scenes with masked instances, Metal requests explicit candidate filtering
throughout the inline query dispatch. Opaque instances and opaque triangle
prefixes pass that filter directly. Run `ludus_editor_dynamic_ray_world`
to repeat the regression with the cooked cube mesh.

## Debug drawing, sprites, text and fonts

Debug submissions contain explicit view mask, space, depth mode, color domain,
width units and lifetime. Start with lines, boxes, axes, spheres and labels.
Reserve a frame arena; persistent commands use generation-checked handles and
bounded lifetime, while each worker has a private append buffer with deterministic
merge. Optional overflow drops complete commands and increments counters.

Portable thick lines expand into triangles. Clip world segments against the
near plane before perspective divide; handle zero-length segments, finite joins,
caps and minimum physical width. World-unit and physical-pixel width are distinct.
Depth-tested, always-on-top and two-pass x-ray modes are explicit variants.
Hardware wide lines are optional because API limits and raster rules differ.
Translucent overlays preserve order; opaque depth-tested primitives may batch
under the ordinary compatibility rules. Geometry is shared across views where
possible, but clip/width expansion can be per view. Debug work must not modify
scene visibility, lighting or temporal history.

Text shaping, script/direction runs, cluster identity, font bytes and rasterization
remain with the existing Text owner. UI/paragraph code owns bidi itemization,
fallback, line breaking and carets; renderer never maps one Unicode code point to
one quad. Submit shaped glyph IDs/positions with a font version and **physical**
raster size. Preserve original cluster provenance for inspection.

The first text adapter uses size-specific grayscale coverage, an append-only
bounded R8 atlas, transparent gutters and no mipmaps, plus adjacent instanced
quads in painter order. R8 sampling and streaming atlas writes are explicit RHI
prerequisites; RGBA replication is a declared transitional variant if necessary.
Atlas coordinates stay stable until a version reset; submitted pages/regions
remain leased. Missing/not-ready glyphs have a visible deterministic fallback,
and atlas pressure is reported. Reuse layouts and glyph cache entries; do not
reshape/rasterize static labels every frame. MSDF or analytic outline rendering
is a separate measured option for large/transformed text, preserving shaping and
the application contract. Never assume subpixel LCD rendering survives browser
composition or arbitrary display orientation.

Preserve the selected [GraphicsText ownership](../../.kiro/specs/text-font-rendering/design.md#1-decisions-and-dependency-direction):
GraphicsText owns glyph preparation/cache, CPU atlas shadows and ordered text
lists. Its Renderer adapter contributes generic leased quad packets to the frame
plan; Renderer owns composition, and RHI owns GPU resources. Do not create a second
glyph cache inside Renderer or make CPU Text depend on graphics. The standalone
text milestone and its narrow coverage interface remain a valid independent
consumer; moving its uploads into shared GDI services is an explicit integration
change with the same readiness and lifetime guarantees. Its pinned shader build
path need not be replaced merely to share packet submission.

Sprites and screen quads reuse the submission allocator but keep independent
material/texture semantics. Nine-slice and layout remain UI policy. Batching across
a different scissor, blend mode, atlas page or layer is forbidden. Filtering
gutter/mipmap policy belongs to the atlas's content type; font rules do not
automatically apply to sprites or lightmaps.
[Atlas-backed sprites](#atlas-backed-sprites) describes the implemented path.

The Aurelio Reis chapter (*Game Programming Gems 8*, 1.1) supports separating
fixed quad geometry from glyph-instance data, but its constant-array/console
constraints are historical. Thanks to Reis: measure one-glyph, short-label and
large-overlay cases before choosing a packing/instance path. An optimization
must preserve painter order and the Text shaping contract.

Manny Ko's atlas chapter (*Game Engine Gems 3*, 9.4–9.5) sharpens the cook/runtime
boundary. Thanks to Ko: reserve filtering footprints **before** packing, report
occupancy including gutters, and validate chart seams. Use shelves for mutable
rectangular glyph pages and an offline chart packer for lightmaps; only measured
offline packing loss justifies irregular bitmask packing. Lightmap mip generation
must respect chart adjacency and mip-safe padding (or a clamped LOD policy).
Glyph coverage uses transparent borders; unrelated sprites use their own edge
extrusion. Diffusing unrelated glyphs or colors across atlas cells is invalid.

### Atlas-backed sprites

The World demo draws its player and guards from a cooked atlas in the game, the
Editor's World viewport and Play. Four owners take part:

| Owner | Responsibility |
| --- | --- |
| [SpriteFormat](../../modules/content/sprite_format/include/ludus/content/sprite_format/luspr.h) | LUSPR version 1 record layout and [limits](content-resources.md#limit-ownership), shared by the cooker and the runtime |
| [SpriteAtlas](../../modules/content/sprite_atlas/include/ludus/content/sprite_atlas/sprite_atlas.h) | Validating reader, clip timing and problem descriptions; a separate writer target packs the pages |
| [GraphicsSprites](../../modules/graphics/sprites/include/ludus/graphics/sprites/sprites.hpp) | Pixel snapping, whole-number scale, mirroring, trimmed offsets and the layer sort |
| [OverlayRenderer](../../modules/graphics/renderer/include/ludus/graphics/renderer/overlays.hpp) | Vertex arena, colour and coverage pages, blending and draw runs |

Cook a sheet with `ludus-cook sprites ROOT RECIPE OUTPUT`. The recipe names a PNG
grid, its frame count, the pivot, the filter, the gutter and the clips. Its
page-extent limit starts another page when the frames do not fit. `--check`
compares an existing atlas without writing it, and `--untrimmed` cooks whole
cells for comparison. See [Actor sprites](../examples/world-demo.md#actor-sprites)
for a complete recipe.

**Slots and mirroring.** Slots are zero-based and row-major from the sheet's
top-left corner. In a sheet of three columns and two rows, slot 2 to slot 3 moves
from cell (2, 0) to cell (0, 1). Mirroring reverses the columns within the cell
about the pivot, so the row and the slot stay the same. Only a clip marked `loop`
wraps from its last frame to its first. An explicit reference to a slot past the
last frame is an error: a repeating sampler would hide it. The row-transition
checks follow Cyan's *UV-based nodes*, section "Flipbook"
([article](https://cyangamedev.wordpress.com/2020/01/14/uv-based-nodes/)). Thanks
to Cyan for the worked grid arithmetic.

**Filtering and gutters.** The cooker decodes sRGB, multiplies colour by coverage
in linear light and encodes the result again. Pages are sampled through an sRGB
view, so decoding precedes filtering and a transparent edge cannot add its hidden
colour. The gutter repeats each frame's own edge texels, and the packer reserves
it before placing the frame. The atlas stores one filter. `nearest` keeps texels
square at every whole scale. `linear` keeps one extra texel of the source cell
around the visible texels, so the filtered silhouette matches the untrimmed one.
Pages have no mip levels: sprites draw at one or more pixels per texel. A scene
that minifies sprites needs a mip policy first.

**Placement.** `TryPlaceSprite` projects the pivot with the frame's final
World-to-clip matrix, rounds it to a pixel corner and picks the nearest whole
number of pixels per texel. The camera and the actors keep fractional positions.
Each quad covers its frame's rectangle, offset from the pivot by whole source
texels.

**Order and batching.** `AppendSprites` sorts by layer, then by order within the
layer, and keeps equal entries in input order. A change of scissor, blend mode,
atlas page or layer opens a new run. Sprites are an overlay over the opaque
scene, so opaque geometry never covers them. Effects drawn with the scene, such
as the World demo's spawn dust, lie beneath them.

**Pairing with the view.** `RasterViewport::UpdateWithOverlay` makes a view and
its sprites drawable together. Until both are ready, and after either fails, the
previous pair stays on screen. The World demo starts no newer view while one is
still preparing. When an upload takes longer than a frame, that frame repeats the
last image: about one frame in ten on llvmpipe.

**Editor viewport.** The World viewport draws the same atlas, placement and
Reinhard tone curve as the game when it shows the unlit Albedo view. It turns off
spatial antialiasing there, since that filter would blend pixel edges the game
keeps sharp. Other views, ray inspection and the browser Editor draw actors as
the coloured quads they are picked by.

While the Sequencer shows a sample, actors are also drawn as those quads, at the
sample's pose. Their sprites return when the sample is cleared.

While a sprite upload is pending, the viewport keeps the last drawable view and does
not start another one, so continuous navigation cannot keep replacing the upload.
The latest camera follows once that view is ready.

#### Editor, Play and installed player

On Linux with software Vulkan (llvmpipe), the same World was drawn in the Editor's
World viewport, in Play and by a player built against the installed SDK. That
player ran from another folder with the SDK and its build tree moved away. The
World holds four sprites on fixed slots over two layers, two of them mirrored.

The test allows a difference of two codes in each eight-bit channel. All three
images were identical at 577 × 754 pixels (three pixels per texel) and at
450 × 424 pixels (two per texel), after resizing the same viewport between them.
The corner under the Editor's axis gizmo is not compared. In Play and in the
installed player, a walking guard also stepped from slot 2 to slot 3 and wrapped
from slot 5 to slot 0. A World being edited shows the clip's first frame.

![Marker sprites at two scales in the Editor, Play and the relocated installed player; the grey player covers a guard, and mirrored cells keep their pink corner on the outer side](../assets/renderer/sprite-marker-comparison.png)

Metal, Direct3D 12, WebGPU and physical Vulkan adapters have not run this
comparison. The [GPU coverage ledger](../development/gpu-coverage-ledger.md#ledger)
lists those gaps. To repeat the comparison with an installed player, set
`LUDUS_TEST_WORLD_DEMO_PLAYER` to its path:

```bash
LUDUS_TEST_WORLD_DEMO_PLAYER=/path/to/ludus_world_demo xvfb-run -a -s '-screen 0 1600x1000x24' \
  env QT_QPA_PLATFORM=xcb out/build/linux-clang-development/apps/editor/ludus_editor_tests '[sprites][.play-native]'
```

#### Trimmed frames

Each frame record stores its atlas rectangle and that rectangle's offset inside
the source cell. The comparison cooked the World demo's 3 × 2 sheet of 32-texel
cells both ways, with a one-texel gutter. The scene draws six sprites, one per
slot and three of them mirrored, over two layers.

| Measurement | Whole cells | Trimmed |
| --- | ---: | ---: |
| Pages | 1 | 1 |
| Page texels | 6,936 | 4,096 |
| Occupied texels, including gutters | 6,936 (100%) | 4,054 (98.97%) |
| Frame texels | 6,144 | 3,442 |
| File bytes | 28,004 | 16,644 |
| Batch breaks | 1 | 1 |
| Fragments at one pixel per texel | 6,144 | 3,442 |
| Fragments at two pixels per texel | 24,576 | 13,768 |

Every pixel matched at both scales, mirrored and unmirrored. Trimming fills 44%
fewer fragments and needs 41% fewer page texels, so recipes trim by default.
Whole cells pack without waste because they are all the same size; occupancy
alone would have favoured them. This sheet fits one page either way, so it shows
no difference in batch breaks. `ludus_world_frame_renderer_tests` repeats the
pixel comparison and the counts.

Thanks to **Andrew Maximov** (Naughty Dog), *The Technical Art of Uncharted 4*,
SIGGRAPH 2016 Talks, slides 124 and 127, crediting effects artists
**Raymond Popka** and **Lauren Simpson**. Their effects pipeline stored each
flipbook frame's visible local bounds in a texture, which the vertex shader used
to shrink the particle quad. Adding per-frame texture coordinates let them repack
the flipbooks at half the size with little or no resolution loss. The talk
reports no overdraw measurement. Ludus stores the bounds in the frame record
instead and builds the quad on the CPU, so snapping can use whole source texels.
[Talk page](https://advances.realtimerendering.com/other/2016/naughty_dog/index.html)

#### Optional normal maps

Version 1 stores no normals. Its header reserves a normal page count, which must
be zero. If [#2663](https://github.com/The-Ludus-Project/Ludus/issues/2663) finds
that painted normals are worth their cost, a later version can add one linear
normal page per colour page. Those pages would share the colour pages' extents,
rectangles and offsets, one normal frame per animation frame. The records above
then stay as they are. A renderer would negate the tangent-space X component of a
mirrored sprite. That issue still owns the art comparison, the green-channel
convention and the decision whether to add the map.

## Inspection, budgets and optimization gates

Expose counters for extraction/culling/sorting/recording time, visible/culled/LOD
counts, batches/instances, triangles, binding/pipeline switches, upload bytes,
pipeline misses, light-list/shadow overflow, atlas occupancy, peak frame arena,
GPU memory categories and pending retirement. GPU pass timings are optional and
report unavailable distinctly from zero; asynchronous readback never stalls a
shipping frame. Report median and tail frame times with resolution, scene,
adapter/driver/backend/tool pins, frames in flight and cold/warm state.

Give every pass/resource/view a bounded label and each packet a source ID.
Inspect why an object was culled, which pipeline/version bound, exact texture
ranges, light selection, shadow ownership, viewport mapping and history resets.
Provide modes for direct CPU draws, unsorted packets, disabled batching, frozen
LOD, no shadows, constant materials, overdraw, normals, depth, cluster occupancy,
lightmaps, atlas pages and linear/output color checks. Capture the immutable
frame plan and reproducible resource revisions; native GPU captures supplement
that record. Do not build a second command serializer to obtain basic tracing.

Optimization acceptance compares image correctness and memory/latency as well as
throughput. Turn on a new path only after representative scenes show an improvement
at acceptable tail latency and maintenance cost. Keep opt-outs for investigation.
GPU-driven geometry, async compute, virtual textures and virtual shadow maps need
separate proposals with residency, synchronization, capability fallback and
debugging evidence. Ray/path tracing follows the optional RT0–RT4 plan above.
These are modern candidates, not unconditional
definitions of a good low-level renderer.

### Modern technique selection

The [SIGGRAPH 2025 Advances course](https://advances.realtimerendering.com/s2025/)
includes production work on stochastic many-light rendering, ray-traced world
lighting and order-independent transparency. The program establishes relevant
research directions; it does not establish their suitability or cost for Ludus.
The following choices are engineering judgments, with future algorithm reviews
required before implementation.

| Option | Adopt when | Contract required first |
| --- | --- | --- |
| Clustered forward | Many local lights and varied materials make per-object lists expensive | Conservative 3D assignment, checked lists and transparent coverage |
| Deferred/visibility buffer | Expensive opaque shading/overdraw dominates and bandwidth/material indirection wins in comparison | Separate transparent path, material reconstruction, derivative/MSAA rules |
| GPU visibility/indirect | CPU submission/culling dominates after ordinary batching | Stable object IDs, output capacity, conservative occlusion, direct reference mode |
| Bindless/mesh shaders | Verified target limits and workload justify reduced binding or geometry work | Descriptor/version retirement and authored portable shader variants |
| Temporal upscaling/TAA | Shading cost or image quality warrants history complexity | Motion vectors for camera/object/deformation, disocclusion, exposure and jitter conventions; per-pixel reactive weights for surfaces without motion; resolve placed before depth- and motion-dependent post-processing |
| Hybrid ray tracing / real-time path tracing | Dynamic scenes need quality beyond bake/probe/direct-light approximations | RT0–RT4: shared ray scene, retained structures, independent reference, reviewed estimators and reconstruction budgets |
| Virtual textures/shadows | Measured working set exceeds conventional residency | Page-table versions, feedback latency, initialization, eviction proof and coarse fallback |
| Async compute | Actual queue overlap improves total time without excessive bandwidth contention | Cross-queue dependencies, ownership and completion proof in RHI |
| Frame interpolation or extrapolation | A GPU-bound packaged target misses its frame-rate budget at an accepted render scale. Interpolation requires the game to accept added display latency; extrapolation requires it to accept errors from predicted motion and camera | Motion for geometry and for non-geometric appearance such as shadows, disocclusion from both rendered frames (from past frames and an enlarged render window for extrapolation), UI composed after interpolation, screen-space distortion and edge effects after interpolation or described to it, physical motion only, paced presentation and measured input-to-display latency |

Jessica Hansen's GPC 2026 talk on Arm's *Neural Dawn* bears on three of these rows.
Its Android pipeline runs Unreal Engine's MegaLights at 720p with one light sample
per pixel and no stock denoiser. A learned joint denoiser and upscaler produces
1440p, and frame interpolation doubles 30 FPS to 60 (slides 13, 16, 38–47 and 72).
Spatial filtering follows temporal accumulation, because accumulating at render
resolution before upscaling left aliased shadow edges (bonus slides 79–80). Its
interpolated frames warp with both motion vectors and optical flow, because motion
vectors miss moving shadows (slides 59–62). Paced presentation adds latency in
exchange for even intervals (slide 68). Ludus's
[hybrid shadows](../development/render-graph-scene-shaders.md#shadow-analytic-lights-with-rays)
ray-shadow only the first 16 contributing analytic lights. The stochastic alternative is
[#3719](https://github.com/The-Ludus-Project/Ludus/issues/3719), and the joint
reconstruction comparison is [#2480](https://github.com/The-Ludus-Project/Ludus/issues/2480).
The talk's networks run through the Vulkan-only `VK_ARM_tensors` and
`VK_ARM_data_graph` extensions (slide 4), and the RHI has no tensor dispatch. A
learned comparator is therefore an optional Vulkan route beside a portable fallback.

Alekseenko and Kutdusov's GPC 2025 talk on *Warhammer 40,000: Space Marine 2*
and *RoadCraft* reports how the same temporal input shipped across FSR, DLSS,
XeSS and PS5 Pro MFSR, with TAA and FSR 1 as the fallback. Moving upscaling from
the end of the frame to before post-processing removed ghosting under motion
blur, depth of field, bloom and barrel distortion. Post-processing then ran at
output resolution, and its cost rose from 1.12 to 2.15 ms on Xbox Series X
(slides 6–13). A later spatial upscale after post-processing lost quality
beyond about 1.1× and saved nothing below it (slide 14). Per-material reactive
and transparency masks, tuned by artists, handled particles, transparency and
trails. The same masks gave a soft history reset on an equipment swap, because a
full reset converged visibly (slides 16–26 and 42–45). Jittered depth made
large-footprint effects such as light shafts, the bloom mask and depth of field
flicker. Each of those inputs received its own reduced TAA (slides 33–37).
Frame generation also needed distortion vectors, physical-only motion and an
attenuated vignette (slides 47–62). Ludus has no temporal resolve yet. The
render-graph [upscaling presets](../development/render-graph-authoring.md#upscaling-presets)
are authoring-only and declare no reactive input. The resolve-side cases are in
[#1513](https://github.com/The-Ludus-Project/Ludus/issues/1513). The secondary
spatial ratio is in [#3224](https://github.com/The-Ludus-Project/Ludus/issues/3224),
and interpolation is in [#3727](https://github.com/The-Ludus-Project/Ludus/issues/3727).
[GPC 2025 archive](https://graphicsprogrammingconference.com/archive/2025/)

Wu et al.'s *GFFE: G-buffer Free Frame Extrapolation for Low-latency Real-time
Rendering* (arXiv:2406.18551v1, 2024) predicts frames from the two latest rendered
frames, so a generated frame does not wait for the next rendered one (§3.1). It
reads only color, depth, motion vectors and camera matrices. A per-pixel history of
world positions separates static from moving fragments, which move linearly in
world space; higher-order fits did worse (§4.1, Eq. 1, §6.1). A layered background
buffer fills disocclusions with surfaces seen in earlier frames (§4.2). The
rendered viewport grows to cover the area that a linearly predicted camera will
reveal (§4.3, Eq. 5). A small network then corrects shading. Removing it cost
0.27 dB PSNR and slightly improved LPIPS (Table 7). The full pipeline took 6.62 ms
at 1080p on an RTX 4070 Ti Super with TensorRT FP16 (Table 5). The paper measures
no input-to-display latency, memory use or camera-cut handling. Its generated frame
shows a predicted camera, not newly sampled input. It names unseen disocclusions,
effects without depth such as UI and particles, and shading changes inside
disocclusions as failure cases (§7.3). For Ludus, extrapolation changes the latency
condition of the row above, not its prerequisites. It needs the same physical
motion, depth and history resets as [#1513](https://github.com/The-Ludus-Project/Ludus/issues/1513),
and none of them exist yet. Its geometric stages are ordinary compute, without the
tensor dispatch that the RHI lacks, and RHI presentation feedback can measure the
latency it saves. [#3727](https://github.com/The-Ludus-Project/Ludus/issues/3727) compares it with interpolation when a named target cannot
accept added latency. [arXiv:2406.18551](https://arxiv.org/abs/2406.18551)

Optional advanced features must preserve scene/view/material identities and expose
their own diagnostic data. A tiny scene, simple UI or limited GPU should not pay
mandatory constant costs for a technique chosen to scale a different workload.
The [contextualized research plan](renderer-systems-gems-review.md#review-order-and-completion-criteria)
orders architecture/lifetime and shader-debugging reviews before advanced scaling.
Record the consulted source sections and a concrete contract change or experiment
before promoting a program description into an implementation decision.

## Interactive World viewport

The primary editor viewport renders the selected project's current World/level
extraction and current camera through the ordinary renderer. World ownership,
entity-to-mesh/material extraction, selection and camera controls belong above
GraphicsRenderer; the renderer consumes `Snapshot` and `ViewDescription`, just
as a game runtime does. It must not substitute a fixed acceptance scene or an
offline capture for the selected World.

`RasterViewport` packages that existing raster path into GPU output textures.
Its `ViewportColorMode::Linear8` mode supports unlit textured snapshots using a
linear RGBA8 scene attachment; the default prefers HDR for lit snapshots when
enabled. Unlit textured material programs cannot draw into HDR attachments.
Initialize views/lighting on the renderer, then initialize the viewport with
physical dimensions and exposure. On a World edit, publish a complete replacement
snapshot; on a camera change, supply its current `WorldToClip` and camera values.
`Update` atomically prepares the latest snapshot/view and preserves the prior
view on rejection. `Render` draws that view and tone-maps it on GPU; it requires
no reference input retention, BVH, compute or ray-query capability and has no
sample target or convergence state. Poll Pending resource/view setup before
rendering. No driver shader compilation occurs in the per-frame draw path.

Browser consumers can initialize with `shouldPresentToSurface = true` to composite
the encoded display texture into the acquired surface in the same submission.
Surface and viewport extents must match. This uses the renderer's ordinary
composition shader and applies no second tone map or encoding. The default
texture-only mode retains the native Qt interop contract below.

Acquire a completed `ViewportImage` with a `ViewportFrame` lease. Two leased
images apply backpressure and neither may be overwritten. The image is top-left,
physical-pixel RGBA8Unorm carrying **sRGB-encoded tone-mapped RGB**, matching the optional PT image convention.
The consumer must not apply a second tone map or encoding. A Qt adapter must negotiate the exact logical
GPU device and retain an RHI interop lease through foreign sampling completion,
then return the renderer frame lease. There is no CPU image presentation fallback.
For resize prepare a candidate viewport, swap when Ready, and retire the old
viewport after its consumers finish. Reset the viewport before its borrowed
Renderer/device; RHI interop leases independently retain external backing.

Raster mode uses authored materials, direct lights, environment and admitted
bakes/shadows. The default clustered deferred graph evaluates direct mesh area lighting, shadowed by cached cube shadow maps,
from emissive triangles, merged into convex polygons where coplanar, using polygon integrals and fitted LTC specular,
for the records a conservative world-space culling grid lists at each pixel. Other
raster profiles retain their existing emission behavior. Emissive indirect transport
is still a separate lighting capability; see the [default raster contract](../development/render-graph-authoring.md#default-clustered-deferred-lighting).
The World viewport can explicitly request a camera **Work Light** for editing. It is evaluated during final raster
resolve and uses the same camera update path as exposure. It remains outside the extracted light list, light budgets,
shadows, bakes and diagnostics. Choose optional GPU path tracing explicitly when emissive/indirect transport is wanted;
do not make it the prerequisite for ordinary scene navigation.

Native acceptance changes a snapshot's material color and its camera while
retaining a prior GPU image, verifies visible content changes and culling,
checks two-image backpressure and stale identities, and uses no tracing setup.
This establishes the renderer output contract. Selected-project loading,
interactive UI controls and Qt GPU presentation require the editor integration
and RHI native-sharing bridge; renderer fixture acceptance alone does not claim
those end-to-end checks are complete.

## GPU-resident progressive preview

`Renderer::EnableGpuPreview` explicitly enables optional GPU preview before mesh
and material creation. It requires negotiated compute, storage buffers and
StorageVertex support. Choose the installed `renderer_gpu_preview` recipe for
native ray queries, or `renderer_gpu_preview_software` for explicit triangle
traversal in the compute shader. The software recipe performs linear work per ray.
Use `renderer_gpu_preview_image` for presentation and pass the independently
reflected descriptors. Native Metal cooking requires the pinned SPIRV-Cross
translator. WebGPU and WebGL2 reject this path with `Unsupported`.

Native-query artifacts additionally require native BLAS/TLAS traversal. Their
first acceptance covers native Metal; other backends require their own pixel
qualification. The installed reference-scene sample checks exported authored-emission
pixels with the software recipe on Vulkan; dense-scene accuracy and performance
require separate qualification. Triangle graph kernels may also explicitly select
the software compute ABI described in [render-graph authoring](../development/render-graph-ray-passes.md#reuse-ray-callbacks-in-compute-pipelines);
that path creates no native structures and does not use opacity ranges. No automatic
traversal or CPU transport/readback fallback is selected.

CPU setup freezes the existing snapshot, retained normals/UVs/materials and one
retained RGBA8 texture mip, builds the static binned-SAH BVH, and packs GPU buffers.
Shared texture content is packed once, in a separate read-only buffer so the
geometry/BVH and texel payload each respect the R4 storage-range limit. `BeginGpuPreview` then owns that immutable
scene independently of caller snapshot/mesh/material owners.

Native previews build one nonopaque geometry range in CPU BVH order (layout A)
and one identity TLAS instance. Empty Worlds use an empty TLAS. Opaque-only
scenes still force opaque traversal. The [opacity experiment](#opacity-layout-decision)
can opt a test renderer into layout B, which groups triangles by authored alpha
mode within the same BLAS. Only mixed scenes then have two geometry ranges,
an opaque prefix and a masked suffix. `RayGeometryDescription`'s
`OpaqueTriangleCount` declares that prefix; zero preserves ordinary alpha-filterable
geometry. Native query results still expose the full geometry-local triangle index,
independent of the driver's range-local primitive IDs. The matching SDK query shader
reads the prefix count from private metadata preceding the existing triangle-UV table.

The renderer's packed indirection preserves original shading, material, emitter and
visibility identities independently of the CPU oracle's unchanged BVH order.
Software GPU reference packing also retains that original BVH order. The native
indirection's first word stores the masked range's primitive base. Each indirection word's Z
component keeps the unpartitioned BVH leaf order, so compute traversal can share the packed scene
with native opacity ranges. This is private preview kernel ABI version 8; recook preview and graph
shaders with the matching runtime/SDK.
In layout B, native geometry opacity bypasses opaque candidates for first-accepted-hit visibility
queries. Mixed-scene closest-hit queries retain forced nonopaque traversal and
commit opaque-range candidates directly without material/alpha lookups; masked
candidates evaluate the same fixed-mip texture, tint, vertex alpha and inclusive
cutoff in both queries. Automatic opaque closest-hit acceptance failed the stronger
CPU-oracle image tolerance on native Metal, so it is not enabled for mixed scenes. One
native BLAS build admits or rejects the combined ranges under the existing budget;
its input, structure and scratch charges remain under the existing lifetime ledger.
Bindings publish after native builds reach Ready and retain exact versions through
GPU completion. No per-pixel CPU transport or accumulation arrays enter GPU setup.
The retained-input setup machinery is shared with RT1; selecting its CPU-oracle
input retention internally does not execute its CPU tracing loop.

A compute dispatch performs closest/visibility native acceleration-structure queries,
shared material opacity filtering,
RGB GGX/Lambert sampling, analytic-light/emissive-triangle/constant-environment sampling, MIS,
roulette and compensated accumulation. It uses RT1's addressed Philox dimensions
and world-space origin error allowance. A second ordered raster pass draws one
fullscreen quad; its fragment shader reads compute-written display colors by pixel
coordinate into an RHI attachment texture. Current preview admission retains the
2^24-pixel bound. The graph declares storage history, compute-to-fragment visibility
and the sampled texture export. No ray, radiance, counter or pixel readback occurs in these
renderer APIs. GPU numerical failure makes an error pixel magenta; CPU progress
reports completed dispatches, not observed valid sample counts or convergence.

The native opacity regression (`[opacity]` in `ludus_renderer_render_tests`)
compares empty, opaque-only, masked-only and mixed native-preview scenes against
raw linear CPU-oracle and software GPU-reference RGB and displayed pixels at
64×64 and 16 samples, with matched seed and camera.
Linear channel tolerance is 0.001 radiance units plus 0.5% of the reference channel;
display tolerance is two RGBA8 levels. A private test-build accessor reads completed
accumulation while retaining the frame; builds with tests disabled omit the accessor. Its mixed fixture contains both rejecting and accepting masked surfaces,
distinct emissive materials and directional shadows. `[opacity-budget]` exercises
combined-range budget rejection and resource cleanup. The
`[scene-shader][opacity]` unit test verifies stable original identities and that GPU
partitioning leaves the CPU BVH order unchanged.

To benchmark the production preview path, choose a new output directory and
an idle physical adapter with native inline ray queries and GPU timing.

```sh
python3 scripts/python/benchmark_ray_opacity.py \
  --executable out/build/<native-build>/modules/graphics/renderer/ludus_renderer_render_tests \
  --output out/opacity/paired --runs 4
```

The runner first executes the ordinary 64×64 CPU-oracle and GPU-reference
regression separately for both layouts. It requires a successful exit and a
receipt from every preview and reference traversal. A skipped test cannot
qualify a measurement. The timed runs use the same executable and compiled
shader. A is the original single nonopaque BLAS in CPU-BVH primitive order
with the original uniform traversal flags. B is the partitioned layout.
Only the test fixture can enable B. Before recording a preview receipt it
checks that the shader's mixed-range flag is set only for the mixed scene
in B. Standalone `[opacity]` tests exercise both layouts by default.
`LUDUS_OPACITY_BASELINE=1` selects A alone and `LUDUS_OPACITY_SCENE` selects
`empty`, `opaque`, `masked` or `mixed`.

Use an even number of paired runs per scene. Odd runs execute a repeat of A,
then A/B. Even runs execute B/A, then a repeat of A. The repeat lives in
`control-N`, A in `before-N` and B in `after-N`. Keep the entire attempt,
including the executable and `measurement.json`. The runner refuses to reuse
a directory. After an interruption, choose a new path and keep the failed
attempt for diagnosis.

Each benchmark scene uses 512×512 pixels, depth and roulette depth two,
seed one and 48 samples. The first eight frames warm up the device.
Each scene writes the following files.

- `.rgba` holds the final RGBA8 image. Each `.linear.bin` pixel has two
  binary32 float4 records (mean RGB and committed count, then compensation
  and history tag). Every pixel needs finite RGB and exactly 48 samples.
- `.gpu.bin` holds 40 binary64 device-clock intervals in nanoseconds for
  preview compute and output raster together. `.wall.bin` holds 40 uint64
  submit-to-completion intervals. `.setup.bin` holds one uint64 interval
  from `BeginGpuPreview` to native readiness, after enable-time prewarming.
  All intervals must be positive and finite. Missing GPU times fail the run.
- The native receipts identify the invocation, scene, layout, actual workload,
  backend, driver and adapter identity. The runner checks that all processes
  used one adapter and records the executable and file hashes. The
  [offline comparator](../../scripts/python/compare_ray_opacity.py) checks the
  complete set again before reporting results. For example, to replay two
  pairs from an attempt captured with `--runs 2`, run the following from the
  repository root.

```sh
python3 scripts/python/compare_ray_opacity.py \
  --before out/opacity/two/before-1 out/opacity/two/before-2 \
  --after out/opacity/two/after-1 out/opacity/two/after-2
```

**Interpreting the result ([#4265](https://github.com/The-Ludus-Project/Ludus/issues/4265)).**
In `comparison.json`, inspect the per-pair quality deltas and the per-run and
pooled medians for each layout and control. GPU and wall `run_p95_ms` use the
38th smallest warm interval of each run. Their `p95_ms` ranks all warm frames
for that scene and layout together. Setup has no frame percentile.

The comparison requires identical display bytes and linear differences within
0.001 plus 0.5% of the absolute baseline channel for every A/A and A/B pair.
Quality failure returns a nonzero exit code. The predeclared minimum useful
mixed-scene GPU ratio is 1.05. For both median and p95, every paired A/B
ratio must exceed that minimum and the worst variation in either direction
among A/A repeats and the unchanged empty and masked controls. If either order
misses the threshold, retain the baseline. A completed experiment can therefore
exit successfully with no speedup claim. Inspect the spread and repeat the
study independently before changing a default.

For historical RGBA8 captures, add `--legacy-display-only` to the comparator.
The runner's `--baseline-executable <saved-unmodified-tests>` also selects this
mode for older whole-scene executables. Both report only display differences.
They cannot establish raw equivalence or a timing result.

On 2026-10-26, an 8-core Apple M5 GPU on macOS 26.6, Clang 23.1.3 and the
Development profile produced the following original-executable comparison. The
unchanged executable was retained from base `8e35d219`, and the opacity implementation
was benchmarked at `9b94fc10` before integration with newer `develop` changes. Each row pools five
alternating runs of 40 warm frames. The editor viewport was closed. GPU intervals
include compute and the output raster pass. The mixed fixture has 6,144 triangles:
one opaque layer, one rejecting masked layer and one accepting masked patch,
with emissive materials, a directional light and two-bounce transport.

| Scene | Original executable GPU median (ms) | Opacity ranges GPU median (ms) | Original/ranges |
| --- | ---: | ---: | ---: |
| Empty | 0.956 | 0.986 | 0.970× |
| Opaque only | 3.529 | 4.120 | 0.857× |
| Masked only | 5.440 | 5.426 | 1.003× |
| Mixed | 6.152 | 5.461 | 1.127× |

These measurements do **not** establish a reliable speedup. A separate five-pair
same-kernel layout comparison gave mixed medians of 2.264 versus 4.919 ms, the
opposite direction. Its unchanged opaque control varied from 1.006 to 4.234 ms
between runs. Background GPU activity and frequency variation confound these
process-level measurements; more isolated device measurements are required before
claiming acceleration or a regression. Individual timings and setup/wall medians
remain in the runner's JSON report rather than being discarded.

After integration at `6a149003`, three further alternating layout pairs measured
mixed medians of 6.652 versus 6.305 ms (5.2% less GPU time). The unchanged masked
control measured 5.889 versus 5.058 ms, while opaque measured 3.441 versus 3.860 ms.
Those larger control changes leave the acceleration claim unresolved. The final
repetition retained bit-identical RGBA8 and the same raw RGB error bounds below.

All four scenes produced bit-identical RGBA8 output in both final comparisons.
The same-kernel comparison also retained raw linear readbacks: empty, opaque-only
and masked-only RGB were bit-identical; mixed maximum absolute RGB difference was
1.78814e-7, RMSE 6.72124e-10 and mean signed difference -9.09495e-13. Independent
CPU-oracle regressions passed the stated per-channel tolerance at 64×64 and 16
samples. An earlier automatic-opaque closest-hit variant failed that stronger
regression and was rejected; the final visibility optimization preserves the
existing closest-hit traversal mode. Thin/near-edge native FP32 precision and
arbitrary-scene convergence remain independent qualification limits below.
The harness retains raw readbacks and individual timing samples under its chosen
output directory; generated/machine-local evidence is not source-controlled.

### Opacity layout decision

**Use layout A.** In [#4632](https://github.com/The-Ludus-Project/Ludus/issues/4632),
the partition failed to demonstrate a repeatable mixed-scene gain on the
eight-core Apple M5 (Metal, macOS 26.6 build 25G72). These measurements
establish neither a speedup nor a regression. They say nothing about other
adapters or sub-triangle masks.

On 2026-12-30 UTC, three independent captures used the same Development
executable from [`fadbb3364`](https://github.com/The-Ludus-Project/Ludus/commit/fadbb33640a43394812ef7dacc9645c1537154ba)
(Clang 23.1.3, Slang 2026.1.2) and the four-pair command above. The first
capture caught more desktop activity. The next two started with the GPU
idle in six of eight one-second samples each. Peak pre-run utilization was
36%, 7% and 11% respectively. CPU builds continued in the background
(4, 4 and 7 Ninja processes). Device clocks and scheduling were uncontrolled.
Each capture used a fresh directory. Before each repeat, a separate terminal
session ran `compare_ray_opacity.py` on the previous capture. All three
offline replays matched their saved reports byte for byte.

Both layouts passed the CPU oracle and GPU reference checks in every
attempt. All four scenes had zero changed RGBA8 channels and zero maximum
absolute linear RGB error in every A/A and A/B pair. Each timed pixel had
48 committed samples. There were no failed captures.

Each row below gives the mixed GPU A/B ratios in pair order (A/B, B/A,
A/B, B/A). Each ratio must exceed both 1.05 and the largest control ratio
in that attempt for that metric. The four pairs show the spread across
runs. The 40 warm frames within a pair are correlated.

| Session prefix | GPU statistic | Pair 1 | Pair 2 | Pair 3 | Pair 4 | Worst control |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| `3c8fea03` | Median | 1.060 | 1.064 | 0.626 | 1.155 | 3.830 |
| `3c8fea03` | p95 | 1.067 | 1.313 | 0.655 | 1.057 | 4.182 |
| `62ec1520` | Median | 1.064 | 1.589 | 1.181 | 1.022 | 1.999 |
| `62ec1520` | p95 | 1.068 | 2.121 | 1.231 | 0.982 | 2.312 |
| `0feb78c7` | Median | 0.934 | 1.011 | 1.015 | 0.942 | 3.277 |
| `0feb78c7` | p95 | 0.717 | 1.118 | 0.821 | 0.855 | 2.692 |

The second attempt illustrates the risk of pooling. Its mixed GPU median
fell from 7.163 to 6.537 ms, yet pair 4 missed 1.05 on both measures.
In the third attempt every median ratio missed 1.05. The largest variation
in each row came from a repeat of A itself.

| Session prefix | Mixed GPU median A / B (ms) | GPU p95 A / B (ms) | Wall median A / B (ms) | Setup median A / B (ms) |
| --- | ---: | ---: | ---: | ---: |
| `3c8fea03` | 5.911 / 6.574 | 7.701 / 8.417 | 6.956 / 8.391 | 22.810 / 19.383 |
| `62ec1520` | 7.163 / 6.537 | 10.975 / 8.816 | 8.573 / 7.449 | 27.296 / 26.963 |
| `0feb78c7` | 7.002 / 7.368 | 10.552 / 10.607 | 8.321 / 8.680 | 20.303 / 24.663 |

For these pooled summaries, GPU and wall times use 160 intervals per
layout and attempt. Setup uses four observations. To check a saved
attempt, set `attempt` to its directory and run the following in Bash.

```bash
python3 scripts/python/compare_ray_opacity.py \
  --before "$attempt"/before-{1..4} --after "$attempt"/after-{1..4} > replay.json
cmp "$attempt"/comparison.json replay.json
```

### Visibility queries and transport experiments

Visibility queries use the same native traversal and candidate alpha acceptance as
closest-hit queries, but consume only committed hit/miss status. They skip committed
primitive/range remapping, distance and barycentric reads. The closest-hit result
and preview ABI remain unchanged. Ray-path capture variants retain full shadow-hit
extraction so diagnostic records still contain committed identity and distance;
normal rendering keeps the visibility-only fast path. Explicit software graph traversal retains its
existing hit/miss/failure contract. The diagnostic recipe
`renderer_gpu_preview_visibility_full` shares the production integrator but restores
full committed-hit extraction for shadows; it exists for reproducible A/B evidence.
Generated Metal has one set of committed primitive/geometry/distance/barycentric
reads in the production kernel (closest-hit), versus two sets in that diagnostic.

Committed native barycentrics are clamped to the closed triangle, as the GPU-compute
reference's traversal does: both to [0,1], and the third corner's weight to at most
one minus the second's. The hardware rounds the two coordinates separately, so on
Metal a hit near the edge opposite a triangle's first corner occasionally summed just
above one. A graph pass that records the hit and rebuilds it later with
`GetSurfaceHit` then rejected it as `SceneData`. The Veach and Guibas template
latched one such pixel on a wall's top edge in a few revisions; the
`[native-barycentrics]` ray test renders two of them. The clamp moves a coordinate
by at most its rounding error.

Run the frame-interleaved visibility benchmark with:

```sh
python3 scripts/python/benchmark_ray_visibility.py \
  --executable out/build/<native-build>/modules/graphics/renderer/ludus_renderer_render_tests \
  --output out/visibility/interleaved --runs 5
```

Both immutable pipelines and scenes are prepared on one device/queue/surface before
timing. Every sample pairs full-hit and visibility-only frames, alternates AB/BA,
and reverses the initial order between independent processes. No image readback or
file I/O occurs between timed pairs. Each scene uses 512×512 pixels, depth two,
seed one and 128 samples, discarding the first 16 pairs. A tessellated receiver and
opaque or accepting masked slats create blocked and unblocked shadow rays; masked
and mixed scenes add a fully rejecting masked layer. Materials are nonemissive,
with one directional light and constant environment. Opaque has 3,072 triangles;
masked and mixed each have 5,120. Empty is the no-geometry control.

The runner freezes and hashes its executable, preserves individual GPU/wall timings,
records AB/BA order and the CPU gap from the first completion observation to the
second submission, and checks complete per-pixel sample coverage. Its JSON reports
paired ratios, separate AB/BA ratios and run medians. The 95% percentile bootstrap
resamples independent process run medians, not correlated frames. GPU intervals
include compute and output raster and do not isolate traversal. Final RGBA8 and raw
linear readbacks happen after timing. The private little-endian artifact protocol
uses each scene's `.configuration.bin` (version, extent, target samples, warmup
samples as four uint32 values), `.order.bin` (uint8 baseline-first flags) and
`.gap.bin` (uint64 nanoseconds), with each variant's `.gpu.bin`, `.wall.bin`,
`.rgba` and `.linear.bin` using the formats described above. Existing output
directories are rejected to preserve evidence.

On 2026-10-26, two five-process repetitions on the same 8-core Apple M5 GPU,
macOS 26.6, Clang 23.1.3 Development build based on `0fbb4f29` gave the following
results. Each process contributes 112 balanced AB/BA pairs per scene (1,120 total
pairs per row). Times are medians of process GPU medians; reductions and intervals
use process median paired ratios, so they need not equal the ratio of those times.

| Scene | Full hit (ms) | Visibility only (ms) | Paired GPU time reduction | 95% run-bootstrap full/visibility ratio |
| --- | ---: | ---: | ---: | ---: |
| Empty | 0.2492 | 0.2515 | -1.13% | 0.9871–0.9923× |
| Opaque | 1.3071 | 1.2916 | 1.19% | 1.0108–1.0129× |
| Masked | 2.3816 | 2.3204 | 2.54% | 1.0256–1.0265× |
| Mixed | 2.5444 | 2.4810 | 2.47% | 1.0249–1.0256× |

Both submission orders retained gains on geometry scenes: median AB/BA ratios
were 1.0110/1.0130× opaque, 1.0241/1.0285× masked and 1.0231/1.0278× mixed.
The empty control was slower overall, with order sensitivity (0.9823/1.0003×).
The largest recorded CPU pair gap was 1 microsecond. This is a modest measured
improvement on these Metal fixtures, with an approximately 1% empty-scene cost;
it is not qualification of other scenes, GPUs or native backends.

Across all ten processes, every scene retained bit-identical normalized raw RGB
and RGBA8 output. The ordinary `[visibility]` regression separately compares both
kernels at 64×64 and 16 samples, verifies complete sample coverage, then compares
the fast path with independent CPU-oracle and software GPU-reference raw RGB at
the existing 0.001 absolute plus 0.5% relative channel tolerance. It also requires
zero invalid reference contributions and visibility-query coverage on geometry
scenes. Run this ordinary mode independently of benchmark mode, which omits oracle
renders during timing. Neither denoising nor temporal reuse establishes parity.

The opt-in `renderer_gpu_preview_hit_cached` recipe experiments with per-hit material
word-address and interpolated-UV reuse. The default preview, reference integral,
packed-scene ABI and candidate acceptance remain unchanged. `HitMaterial` is local
to one intersection; it introduces no persistent history, host allocation or GPU
buffer. Map transforms, fixed-mip filtering, decoding and normal mapping retain
the existing texture helper, including its out-of-line SPIR-V filter. The material
word constants are shared by the host packer and shader readers.

Generated-code inspection at base `44d7510a` found three separate primary-hit UV
interpolations for emission, base color and surface maps. The default artifact has
8,745 SPIR-V instructions, 907 static `OpLoad` and 354 `OpAccessChain` instructions;
the opt-in artifact has 8,571, 874 and 321 respectively. The default retains the
original counts. These are module-wide static instruction counts, including local
loads and branches, not measured device-memory traffic. Translated Metal source
is 160,150 versus 158,462 bytes. SPIRV-Cross still marks the texture helper
`always_inline`; downstream driver optimization can eliminate source redundancy.
Fewer intermediate instructions do not establish faster GPU execution.

Use the same interleaved harness with the cache experiment selected:

```sh
python3 scripts/python/benchmark_ray_visibility.py --experiment hit-cache \
  --executable out/build/<native-build>/modules/graphics/renderer/ludus_renderer_render_tests \
  --output out/hit-cache/interleaved --runs 5
```

The experiment prepares default/uncached and opt-in/cached pipelines together and
uses the same matched-sample AB/BA protocol, warmup, timing scope, executable hash,
complete sample-coverage checks and independent-process bootstrap described above.
Artifacts use `uncached/` and `cached/` variant directories. Four untextured controls
are joined by `textured-nearest` and `textured-linear` scenes with retained sRGB base
and emission maps, a linear normal/roughness/metallic map, explicit mesh UVs, negative
V scale, repeated U and clamped V. Each textured scene has 5,120 triangles. Its
emissive surfaces exercise mesh-light sampling too. The ordinary `[hit-cache]`
regression compares final RGBA8 A/B output, raw RGB, and the independent CPU oracle
and software GPU reference at 64×64/16 samples, with the same documented channel
tolerances. Benchmark mode omits oracle rendering during timing.

On 2026-10-27, five independent processes on an 8-core Apple M5 GPU,
macOS 26.6 and Clang 23.1.3 Development measured 112 balanced AB/BA pairs after
16 warmup pairs per process: 560 measured pairs per scene. Positive savings mean
the cached recipe used less GPU time. Each row uses the median of process median
matched-frame ratios; the bootstrap resamples those five process medians.

| Scene | Paired GPU time saved | 95% run-bootstrap uncached/cached ratio |
| --- | ---: | ---: |
| empty | 0.76% | 1.0009–1.0106× |
| opaque | -2.33% | 0.9760–0.9803× |
| masked | -0.39% | 0.9918–1.0015× |
| mixed | -0.74% | 0.9846–1.0003× |
| textured-nearest | -0.04% | 0.9948–1.0003× |
| textured-linear | 0.31% | 0.9985–1.0067× |

All six scenes retained bit-identical normalized raw RGB and RGBA8 across all five
processes. The ordinary regression also passed independent CPU/software-GPU parity.
The maximum recorded CPU gap within a pair was 2.754 ms (empty control); the
largest geometry-scene gap was 0.186 ms. Individual gaps and both order-specific
ratios remain in the JSON report; no additional timings were discarded. The
textured-linear median gain is small and its interval includes no gain; opaque
rendering has a repeatable regression. This does not establish a general speedup.

Two earlier variants were also measured and rejected. Resolving material addresses
through the texture filter reduced static loads from 907 to 805 but regressed the
opaque fixture by 2.40% over five runs. Adding lazy UV evaluation and per-filter
metadata caching regressed opaque by 4.21% and textured-linear by 1.77% over three
runs. The final implementation keeps the texture-filter boundary unchanged. A
separate three-run repetition of that narrow implementation also measured an
opaque regression (2.44%) and only 0.23% textured-linear savings. These results
motivate the opt-in status rather than a default performance claim.

The recipe remains an opt-in experiment. Native backend qualification and a
representative measured improvement are required before default activation.

The `pass-timings` benchmark experiment uses the existing RHI per-pass probes to
measure the named `GPU preview transport` compute operation and `GPU preview image`
raster operation separately. Both variants use the same production shader with
material caching disabled. `unprobed` keeps the frame probe alone; `profiled` also
arms `ArmGpuPassTimings` before submission and polls `GetGpuPassTimings` after
completion. Their matched AB/BA frame intervals expose the observed instrumentation
overhead, independently of the per-pass durations. Run:

```sh
python3 scripts/python/benchmark_ray_visibility.py --experiment pass-timings \
  --executable out/build/<native-build>/modules/graphics/renderer/ludus_renderer_render_tests \
  --output out/ray-pass/interleaved --runs 5
```

It reuses all six opaque/masked/textured fixtures, sample addresses, warmup and
independent-process repetitions above. The ordinary `[ray-pass-timings]` regression
checks the same shader with probes off/on, sample coverage and independent CPU/
software-GPU reference parity. Benchmark mode validates exactly one compute and
one raster interval per profiled frame, their distinct nonzero scope identities,
stable names/precision, zero dropped records, and explicit Available states with
finite nonnegative durations. A quantized zero is retained and counted. Unsupported
per-pass sampling skips the ordinary hardware test, but fails a requested benchmark;
unavailable, disjoint, missing or unexpected data never becomes a CPU-time fallback.

These intervals include GPU stalls. Metal raster timing is the elapsed envelope of
vertex/fragment stages, which can overlap other operation envelopes. The report
therefore retains each raw duration and, when the RHI supplies validated clock
alignment, their overlap and the output's end-time tail after compute. The latter
is `max(0, outputEnd - transportEnd)` on the calibrated clock, not raster shader
busy time. Overlap/tail statistics use only aligned samples and always report their
count and the largest clock-mapping uncertainty. Missing alignment leaves these
statistics absent while raw GPU durations remain available. Pass durations are
not an additive partition of frame time. The [profiling contract](profiling-final.md)
owns backend stage, clock-calibration and uncertainty details.

In each `profiled/` directory, `.transport.gpu.bin` and `.output.gpu.bin` contain one
little-endian binary64 nanosecond duration per measured sample. `.pass-info.bin`
contains seven explicit 64-bit words: version 1 (uint64), transport/output tick
nanoseconds (binary64), their valid-bit counts (uint64), and their scope identities
(uint64). Zero precision fields mean unknown; identities remain process/device
local. `.pass-names.bin` contains transport then output UTF-8 names, each prefixed
by its uint32 little-endian byte length, without a terminator. `.pass-intervals.bin`
has six uint64 little-endian words per sample: transport start/end, output start/end,
clock uncertainty in nanoseconds, and a 0/1 alignment-availability word. Unavailable
intervals contain zero timestamp/bound words and are not interpreted as zero overlap.
The JSON preserves per-run metadata, names, precision, zero-duration/alignment counts,
pass medians and process-bootstrap intervals, plus the original frame and image
checks. No image readback or file I/O occurs between paired submissions; counter
resolution happens after completion and its CPU cost is visible in the pair gap.

Measurement on 2026-10-27 used Apple M5 (8 GPU cores), macOS 26.6,
Clang 23.1.3 `RelWithDebInfo` (`-O2`), the then-default 64×1 visibility-only / uncached
shader, 512×512 pixels and 128 samples (16 warmup). Five independent processes
contributed 112 matched AB/BA pairs per scene each. The source base was
`02df0b37e3e2283f88a86ea1a012e2794a8905d6`; the frozen executable SHA-256 was
`7da4672c54616f898f58905a7f9145e64914aa5594b579c00eb3c0875cc30e91`. Values below are medians of
process medians; bracketed ranges are 95% process-bootstrap intervals for raw
pass durations. Durations and overlap/tail are in milliseconds.

| Scene | Transport [95% interval] | Output envelope [95% interval] | Overlap | Output tail | Aligned samples | Max clock uncertainty (µs) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| empty | 0.5345 [0.3561, 0.6879] | 0.5906 [0.3935, 0.7491] | 0.5075 | 0.0499 | 558/560 | 0.667 |
| opaque | 1.8432 [1.3666, 2.6971] | 1.8757 [1.3445, 2.7698] | 1.8361 | 0.0629 | 560/560 | 5.125 |
| masked | 3.4468 [2.6952, 6.2121] | 3.4984 [2.7276, 6.2898] | 3.4346 | 0.0664 | 560/560 | 9.000 |
| mixed | 3.6646 [3.2291, 6.2483] | 3.6408 [3.2203, 6.3440] | 3.5853 | 0.0670 | 559/560 | 17.730 |
| textured-nearest | 4.2184 [3.6288, 5.0066] | 4.2706 [3.6437, 5.2127] | 4.2063 | 0.0612 | 559/560 | 8.938 |
| textured-linear | 4.8813 [4.5703, 8.0433] | 4.8721 [4.5881, 8.0585] | 4.7998 | 0.0742 | 556/560 | 13.667 |

All 3360 profiled frames retained valid GPU pass durations; eight lacked validated
clock alignment and were excluded only from overlap/tail statistics. Tick precision
was 1 ns with 64 valid bits and no zero-duration samples. The large raster envelope
mostly overlaps transport; neither it nor the output tail identifies raster shader
busy time. Absolute times vary substantially between processes, so these are
observed workload intervals rather than uncontended hardware costs.

Matched frame overhead point estimates ranged from −0.71% to +0.60%; every
95% process-bootstrap unprobed/profiled ratio interval included 1. This does not
establish zero probe overhead. Median inter-frame pair gaps were 0.012–0.020 ms
across scene/process combinations; the JSON retains AB/BA splits and gaps for
order-bias inspection. Every displayed RGBA8 channel and raw linear RGB value
was identical between unprobed and profiled variants, with complete sample
coverage. The ordinary regression separately checks the independent CPU oracle
and software GPU-reference outputs at 64×64 / 16 samples using the tolerances above.

The standalone native-preview transport uses an 8×8 workgroup. Dispatch and image
admission use the supplied compute artifact's reflected X/Y dimensions, including
partial edge groups; Z must be one. Zero dimensions reject as `InvalidDescription`,
and workgroup volume/dimensions or dispatch counts exceeding device limits reject
as `Unsupported`. Authored render-graph callback entry points default to 64×1 and can opt into
8×8 through the scene compute state; see the authored-graph experiment below. This experiment qualifies the standalone preview workload, with
performance evidence from the M5 backend below.

Reproduce workgroup comparisons against the former 64×1 shape with:

```sh
python3 scripts/python/benchmark_ray_visibility.py --experiment workgroups \
  --workgroup 8x8 \
  --executable out/build/<native-build>/modules/graphics/renderer/ludus_renderer_render_tests \
  --output out/workgroups/confirmation --runs 5
```

`--workgroup` also accepts `32x1`, `128x1` and `64x1`; the last is an A/A control.
Both `baseline/` and `candidate/` use frame and pass probes. The same 512×512,
128-sample, 16-warmup fixtures alternate AB/BA at matched pixel/sample addresses;
processes reverse their initial order. The report retains both sets of raw pass
records and independently computes paired transport and full-frame ratios, order
splits and 95% process-bootstrap intervals. Quantized-zero transport durations
remain valid raw measurements; pairs containing one cannot form a ratio and are
counted explicitly. A run with no positive pairs has no transport ratio. Image
readback and file writing follow the timed sequence.

Generated-code inspection on the pinned Slang/SPIRV-Cross toolchain found identical
175,969-byte MSL for 32×1, 64×1, 128×1 and 8×8, including the proposed production
recipe (SHA-256 `da66fc86c67d5eda31ecd44ac3a409fb92fdd47cb00a897bf7b8a0623b754893`).
All SPIR-V artifacts had 9,377 instructions and 144,872 bytes; only the local-size
execution mode differed. Reflection matched each intended shape. There was no
threadgroup memory or barrier in the emitted MSL. The native pipeline receives the
reflected group size at dispatch; this change does not add a compilation occupancy
hint or change transport arithmetic. Native register/spill statistics were
unavailable because the local offline Metal compiler was not installed. Thanks to
**Apple**, [*Scale compute workloads across Apple GPUs*, WWDC22](https://developer.apple.com/videos/play/wwdc2022/10159/),
for the workload-specific threadgroup-size guidance used to select this experiment.

Measurement on 2026-10-27 used Apple M5 (8 GPU cores), macOS 26.6 and Clang
23.1.3 `RelWithDebInfo` (`-O2`). A three-process-block screen rotated 32×1, 128×1,
8×8 and a 64×1/64×1 control; 32×1 and 128×1 showed small/inconsistent changes,
while 8×8 improved transport and full-frame intervals across every nonempty fixture.
An independent five-block confirmation alternated 8×8 and the A/A control, reversing
initial AB/BA order per block: 560 matched measured pairs per scene and experiment.
The final source base was `94fa8ef9b26a5d3f081721baebebaa3402213b7a`; the frozen
executable SHA-256 was `75368d6d70c41d82097e1ecdf5b74c987edd703c329f4cfcc5e22124864f5f7a`.
No other builds or GPU tests from this experiment ran during timed submissions.
Raw duration columns are medians of process medians; percentage reductions are
medians of matched-frame ratios, with 95% process-bootstrap intervals in brackets.
Positive percentages mean less elapsed GPU time.

| Scene | 64×1 transport (ms) | 8×8 transport (ms) | Transport reduction [95% interval] | Full-frame reduction [95% interval] | A/A transport reduction |
| --- | ---: | ---: | ---: | ---: | ---: |
| empty | 0.5271 | 0.5204 | 1.51% [1.22%, 1.53%] | 1.30% [1.08%, 1.37%] | 0.14% |
| opaque | 1.6577 | 1.5675 | 5.23% [4.92%, 5.50%] | 5.13% [4.69%, 5.41%] | -0.12% |
| masked | 2.9145 | 2.7124 | 7.06% [6.82%, 7.20%] | 6.78% [6.63%, 7.49%] | -0.28% |
| mixed | 2.9202 | 2.6693 | 8.99% [8.49%, 9.32%] | 8.77% [7.72%, 9.07%] | -0.26% |
| textured-nearest | 3.5355 | 3.0704 | 12.07% [12.03%, 13.32%] | 12.15% [11.81%, 13.37%] | 0.31% |
| textured-linear | 4.0648 | 3.5850 | 10.92% [10.59%, 11.08%] | 10.80% [10.64%, 10.94%] | -0.56% |

Every nonempty scene improved in all five independent runs and both frame-order
splits; transport and full-frame confidence intervals exclude no change. All A/A
control transport intervals include no change, with point estimates from −0.56% to
+0.31% for nonempty scenes. The confirmation retained 3360 pairs for each experiment
and complete sample coverage. Every raw accumulation file and displayed RGBA8 image
was byte-identical between its paired variants. The earlier screen showed occasional
one-ULP raw RGB drift (maximum 2.98×10⁻⁸), including in the A/A control; no displayed
channel changed. This observation is recorded rather than increasing any reference
comparison tolerance. GPU elapsed intervals include stalls and overlapping raster
envelopes as described above; these gains do not establish native shader busy time
or reduced register pressure. Performance on other adapters and authored graph
estimators remains unqualified.

At 64×64 / 16 samples, every tested shape passed the existing independent raw
CPU-oracle and software GPU-reference tolerances for all six fixtures. A separate
67×67 / 16-sample diagnostic exercises partial edge groups: native shape comparisons
and the software GPU reference agree, while the CPU oracle differs in nine channel
comparisons at pixel 1888 (x=12, y=28) across the nonempty fixtures, with maximum
absolute RGB difference about 0.0341. The same failure signature occurs in the
64×1/64×1 control and all candidate shapes; it is retained as a baseline reference
precision limitation, and tolerances are not increased. Set
`LUDUS_WORKGROUP_ODD_EXTENT=1` when running `[workgroups]` to reproduce that diagnostic.

The explicit quality profile admits at most four live jobs, 4096 requested
samples, depth eight, the reference secondary-distance/camera bounds and a fixed
texture mip. It has no denoising, motion history, transmission, spectral transport,
coating model. Native acceleration structures are mandatory. Up to 128 authored directional,
point and spot lights are admitted without dropping entries. Baked/shadow atlas
inputs reject with `Unsupported`; lighting comes from the admitted
emissive surfaces and caller-supplied constant environment. This is a finite-depth
preview of the prepared RGB profile, not general PBRT fidelity. FP32 BVH triangle
intersection remains subject to thin/near-edge precision qualification. The
existing native-query Staircase2 parity gap remains independent of this path.

The GPU budget also charges native structure inputs, BLAS/TLAS storage and build
scratch conservatively until the preview retires. Native ray capability rejection
preserves ordinary raster rendering. Mixed-hardware projects select an authored
raster graph on unsupported devices; see [renderer selection](../development/render-graph-ray-passes.md#support-developers-and-players-without-rt-hardware).

Enable-time CPU budget covers retained renderer geometry, preview state, BVH and
packing/zero-initialization scratch. RHI-retained source texels/registries and
driver staging are separate. GPU budget covers shared quad/index bytes, immutable
scene/uniform buffers, 32 accumulation bytes and 16 display-color bytes per pixel,
and two RGBA8/private-depth output allocations (16 bytes per pixel together).
It excludes RHI registries, staging, shaders/pipeline objects and driver padding.
Negotiated storage-range, dispatch and attachment limits can reject a scene
before resource creation. Jobs share the budget; cancelled jobs with acquired
frames or pending producers still count. PollGpuPreview/Begin reclaim cancelled
completed jobs; cancellation cannot bypass the in-flight GPU byte budget. Setup allocates and uploads; frame execution rebuilds a small
GDI plan and uploads no scene or pixel data.

Use `PollGpuPreview` for asynchronous enablement. After `BeginGpuPreview`, poll
`GetGpuPreviewInfo`, dispatch with `AdvanceGpuPreview`, and acquire an image with
`AcquireGpuPreviewFrame` when producer completion is known. `Pending` progress
may still expose the preceding complete image. The output is top-left physical
pixels, opaque RGBA8Unorm, exposure multiplied into linear radiance, Reinhard
compression then sRGB encoding. The consumer must not apply that conversion a
second time. Exposure/camera/content changes create a new job and restart
accumulation; resize uses the same replacement workflow.

Each job has two images. `GpuPreviewFrame` is an opaque ownership lease on one
complete texture incarnation. The renderer never overwrites an acquired image;
if both images are leased, dispatch returns `NotReady`. Acquire cannot issue a
second lease for the same image. Cancel the job with `Release(GpuPreview&)`;
acquired frames keep its GPU resources alive until they are returned. Stale
copies reject, and generations do not wrap. Reset/destruction invalidates all
renderer identities; RHI's accepted GPU uses retire through producer completion.

For Qt sharing, import this exact RHI texture on the same native logical device/backend.
Matching a physical adapter alone does not permit direct texture sharing.
Order Qt sampling after the returned producer token, and independently retain its
native backing with the RHI interoperability service. Return the renderer frame
only after every external GPU consumer has completed and released its RHI lease.
Renderer frame ownership is not a cross-device import, foreign-queue semaphore,
Qt completion token or permission to destroy/mutate the borrowed texture.
The RHI/Qt bridge remains a separate prerequisite; this renderer change alone
cannot claim an editor viewport is connected or teardown is cross-queue safe.

The native acceptance compares the small emissive/indirect fixture against the
CPU oracle at matched seed/depth/128 samples, checks opaque output and error
pixels, preserves a leased image across later accumulation, exercises two-image
backpressure and cancelled/stale ownership. The installed-SDK sample's `gpu` mode
exports a texture through public RHI readback **only for offline acceptance**;
interactive rendering/presentation must retain the GPU image instead. On native
Metal the full prepared Staircase2 scene (28,831 instanced triangles), 64×64,
32 samples, depth four, seed 871 produced 4,072 nonblack pixels and no magenta
error pixels. Its display comparison to the matched CPU capture had maximum
channel error 14/255, RMS of per-pixel maximum channel error 0.2923/255, with
3/4096 pixels above two display levels. This qualifies GPU execution and lighting
of the full scene; it does **not** qualify dense-scene pixel parity. The scene
fingerprint matches the CPU capture. The RGB output SHA-256 (including alpha) was
`e702b19b7f3f7235cbc6860e66c98c2279c1d81d743016d592679e2e974935dc`.
See the [scene workflow](../examples/reference-scene.md#gpu-preview-acceptance).

### Render-graph ray scene capacity

Each render-graph ray pass is one preview job. Passes of one graph update that
read the same scene data share the first pass's uploaded scene
(`GpuPreviewGraphInvocation::SceneSourceOrNull`): its packed triangles, BVH,
surfaces, lights, environment, texels and native geometry are stored once and
charged to the preview and RHI budgets once. The last job released frees the
copy. Each pass still keeps its own parameters, accumulation, images and TLAS.
Before this sharing, a template with three ray passes uploaded three copies, so
every byte ceiling admitted a third of the scene it could hold.

A sharing pass also skips building and packing the scene when its capture
differs from the first pass's only in its view: the camera, the launch extent
and the accumulation target (`AreSceneCapturesEqual` in
`gpu_preview_services.h`). `PackGpuScene` writes those into the job's uniform
alone (`WriteGpuPreviewCaptureUniform`), never into the packed words, so the
pass takes the first pass's packed uniform, writes its own view fields and
waits for that scene while it prepares. Any other difference still builds,
fingerprints and packs the pass's own scene, which must then match the shared
one. Passes of one graph usually differ in their view: a buffer dispatch
launches 1x1 with a neutral orthographic camera, and image passes have their
own extents and accumulation targets. Before this, each such pass rebuilt the
CPU scene and BVH, fingerprinted and packed it, and then discarded the packed
words after comparing them with the shared record. The Sample project's Sponza
World with `graphs/Main` (three ray passes) packed its scene three times on the
worker, about 30 s each, and presented its first frame after about 158 s
(issue 2941). Measured with the `[.world-open-timing]` case on an Apple M5 Mac
under a shared build load on December 5, 2026, that World prepared its scene
three times (43 s, 72 s and 35 s, mostly the CPU BVH) and presented its first
frame at 166 s; with sharing it prepared once (24 s) and presented at 37 s, and
its longest editor stall fell from 10.9 s to 3.7 s.

Measured on Intel Sponza's glTF triangles with Metal on October 29, 2026:

| Cost per triangle | Bytes | What it holds |
| --- | --- | --- |
| Packed GPU scene | about 322 | 16 float4 words per triangle, 3 per BVH node (about 1.03 nodes per triangle) and one order word |
| CPU scene estimate | 364 | `ReferenceTriangle`, two BVH nodes and three index words, reserved before the build |
| CPU fingerprint stream | 228 | Serialized triangle identity, checked against the scratch remaining after the scene |

The first 999,981 triangles pack to 321,543,168 bytes; 1,999,967 pack to
644,522,080 bytes. Independent byte ceilings bound scene preparation:

| Ceiling | Owner | Scene limit |
| --- | --- | --- |
| `CACHE_IDENTITY_BYTES`, 1 GiB on 64-bit hosts | Raster renderer (`render_graph_scene_resources.cpp`) | Current/pending/idle mesh and texture identity copies; 32-bit hosts retain 128 MiB |
| `RENDER_GRAPH_RAY_CPU_BYTES`, 6 GiB on 64-bit hosts | Renderer (`render_graph.hpp`) | Scene estimate plus fingerprint, packing and native-input scratch |
| `RENDER_GRAPH_RAY_GPU_BYTES`, 6 GiB on 64-bit hosts | Renderer (`render_graph.hpp`) | Current and replacement scenes, images, native structures and pending GPU holds |
| `rhi::StorageLimits::ResourceBytes` | The device creator | All logical RHI buffers and textures on the device. The 512 MiB default holds about 1.6 million triangles; the Editor viewport adds a separate 1 GiB raster/target allowance to the graph-ray GPU budget (7 GiB on 64-bit hosts) |

The former 2 GiB CPU ceiling rejected the full 3,747,018-triangle Sponza on
its first pass: `CpuScratch` needed 854,313,156 bytes with 783,538,976 left after
the 1,363,925,720-byte scene estimate. The 64-bit policy now admits that setup
and reserves GPU headroom for two complete scenes during replacement. On M5
Metal, one complete diagnostic scene charges 2,147,831,068 GPU bytes; two
exceed even 4 GiB before adding larger per-pass images or material texels. These
are ceilings, not eager allocations or measurements of free RAM/VRAM. 32-bit
hosts retain the 2 GiB CPU/GPU ceilings; device storage-buffer ranges and
physical allocation failures still apply independently. The viewport's shared
and offscreen devices use the same policy in `MakeViewportDeviceDescription`.
Native ray scenes also admit aligned opacity/UV tables up to 256 MiB, subject
to the device buffer range and byte budget. Float32 offsets remain exact because
UV offsets count float4 words and alpha scalar offsets are four-aligned. The
former 64 MiB scalar ceiling rejected full Sponza's 114 MiB UV table. The
viewport allows 512 MiB of RHI host metadata, including overlapping native UV
records and temporary opacity arrays during replacement. The raster identity
cache likewise needs more than its former 128 MiB for the complete mesh/texture
set; its independent 1 GiB native ceiling admits retained asset versions. The
raster emitter-record ceiling is 32,768: Sponza authors 8,098 emissive light-bulb
triangles, exceeding the former 4,096-record bound, and the Sample project's Bistro
needs 17,571 records, exceeding the later 8,192-record bound once the mesh-light
culling grid made that many affordable to shade. Admission retains the
authored emitters and their existing diffuse/LTC evaluation.
The Sample project's Sponza World is larger: its 32 instances hold 5,744,350
triangles and 6,311,727 BVH nodes, with 58 distinct material textures. Under the
former 4 GiB CPU ceiling its `graphs/Main` ray scene was refused with `CpuScratch`
needing 2,255,633,248 bytes and 1,765,697,512 left after the scene estimate. Of
that scratch, 1.87 GB was the packed triangles, BVH, order, visibility words and
World Atmosphere tables; 356 MB was a second copy of the texels. Texels were not
expanded: the GPU layout stores four RGBA8 texels per float4 word.
`FreezeMaterialGraphRayScene` now freezes each distinct texture once, directly in
that layout (`ReferenceJob::ShaderTexelWords`); materials that share a texture
share its words, and `PackGpuScene` uploads them in place instead of copying them
for the upload. The scene estimate charges the frozen words once, and admission
charges scratch only for texels that packing still copies. That removed the
second copy, leaving Sponza 66 MB short: 1,865,562,784 scratch bytes against
1,799,246,184 left after a 2,495,610,056-byte scene. The 64-bit ceiling is
therefore 6 GiB, the same as the GPU ceiling, so this World prepares with room
for larger viewports' accumulation images. Like the other ceilings it limits
admission, not what is allocated.

Renderer ray scene/scratch/preview byte rejections report the exceeded ceiling,
required bytes and available bytes in `RenderGraphReport::SceneDiagnostics`.
Native/RHI and raster cache failures can report only their status.

A graph remembers the scene inputs it refused for a fixed ceiling: a
`CapacityExceeded` ray pass whose diagnosis is `CpuScene`, `CpuScratch`,
`DeviceStorageRange` or no byte ceiling. It keeps them per ray launch extent,
for up to four extents. `RenderGraph::Update` refuses the same content
(`contentRevision`, or the scene revisions), coverage policy and ray Atmosphere
at a remembered extent again at once, with the same report, instead of building
the ray scene and BVH again. Building that scene for a large World takes seconds
on the caller's thread. The editor offers its World again for every camera
revision, and a candidate generation waiting for a scene asks for it on every
tick, so a refused World was rebuilt again and again and stalled the editor for
the whole session (issue 2735). Other content replaces the remembered inputs.
Refusals that depend on what else is alive, such as `RhiResources`,
`GpuPreview` or an allocation failure, are prepared again when offered.

A large ray scene prepares off the caller's thread. A scene of at least
`GPU_PREVIEW_WORKER_SCENE_TRIANGLES` (16,384) triangles finishes on the
renderer's worker lane: the BVH, emitter selection, environment distribution,
camera, fingerprint and packed words. `BeginGpuPreview` reserves the job at once
and it stays `Pending` until those stages are done; then the owner thread admits
it against the GPU, RHI and scratch ceilings and creates its buffers. Nothing it
prepares is visible to the drawable scene before the candidate is `Ready`.

The copy of the graph's borrowed inputs into the owned scene
(`FreezeMaterialGraphRayScene`) transforms every triangle, so for a large World
it takes seconds too. A caller that can keep its inputs alive passes a
`RenderGraphInputRetention` to `RenderGraph::SetInputRetention` (or
`RenderGraphActivation::SetInputRetention`). The graph then retains the inputs
of an Update that hands them to a large scene, the worker makes the copy, and
the graph releases them on its owner thread as soon as the copy no longer reads
them. Only the graph's World-feature tables are copied during Update, because
the next Update replaces them. The editor's World preview retains Qt shared
copies of its extraction and packed items, so retention copies no scene data.
Without a retention, the copy runs during Update and is checked against the CPU
ceiling there.

Smaller scenes, and builds without threads such as the browser editor, run the
same stages on the caller's thread. A released job cancels a preparation that
has not started and frees its copy and retained inputs. A started one stops at
its next checkpoint (large BVH nodes and stage boundaries) and is discarded, so
a renderer destroyed meanwhile waits for one short stage.

So `RenderGraph::Update` returns `Pending` while such a scene prepares, and
`Poll` publishes it. An `Update` with the same content, coverage policy, ray
Atmosphere and extents keeps the preparing scene instead of starting over: the
editor sends a camera revision for every frame of navigation, and each one
would otherwise restart seconds of work. `Poll` prepares the newest of those
cameras once the scene publishes. A refusal found after `Update` returned
reaches the caller through `Poll`, with `RenderGraphFailureStage::RayScene`.
The graph remembers it like a refusal `Update` found itself; a refusal that
depends on what else is alive is remembered for one `Update` only, so the next
offer reports it without preparing the scene again. A candidate generation with
no drawing generation then asks for the scene again
(`RenderGraphCandidateState::NeedsUpdate`) instead of failing, and the editor
offers the drawing graph its World again; either `Update` reports the refusal
with its repair message.

The `[scene-preparation]` regressions in `render_graph_ray_tests.cpp` hold the
worker to observe `Pending` while camera revisions join the preparing scene and
a retention is held and then released once, and refuse a scene on the worker to
check that `Update` repeats that refusal. Another counts `PackGpuScene` runs for
a graph whose buffer dispatch and image pass share one scene but launch
different views, on the caller's thread and on the worker: the scene packs
once, and the image pass still renders at its own extent.
The hidden editor case `[.world-open-timing]` reports the longest event-loop
stall while a World opens
([Measure a World open](playable-world-workflow.md#measure-a-world-open)).

The `[scene-capacity]` regression in `render_graph_ray_tests.cpp` prepares a
generated 102,400-triangle scene ([importable as a test scene](scene-source-format.md#engine-test-scenes))
through the three-pass `ComputeBvh`
line-sampling template. It checks that the graph's logical RHI bytes grow by
less than two packed copies. The hidden `[.line-traversal-performance]`
measurement selects an explicit device budget; full-scene viewport acceptance
uses the Editor's device policy.


The optional editor tests prepare the supplied glTF through the production
import/catalog path and require all 3,747,018 triangles. Use a **new**, isolated
output project, leaving supplied resources and existing projects unchanged:

```sh
QT_QPA_PLATFORM=offscreen \
LUDUS_FULL_SPONZA_PROJECT="$PWD/out/full-sponza" \
LUDUS_FULL_SPONZA_ENTRY=/absolute/path/to/main_sponza/NewSponza_Main_glTF_003.gltf \
  out/build/macos-clang-development/apps/editor/ludus_editor_tests '[.prepare-full-sponza]'

QT_QPA_PLATFORM=offscreen \
LUDUS_SPONZA_TEST_PROJECT="$PWD/out/full-sponza" \
LUDUS_SPONZA_TEST_RUNTIME=/absolute/path/to/authored-ray-graph.lurgrt \
  out/build/macos-clang-development/apps/editor/ludus_editor_tests '[.sponza-ray-project]'

LUDUS_SPONZA_TEST_PROJECT="$PWD/out/full-sponza" \
LUDUS_SPONZA_NATIVE_IMAGE="$PWD/out/sponza-native.png" \
  out/build/macos-clang-development/apps/editor/ludus_editor_tests '[.full-sponza-native]'
```

The authored-graph test checks camera navigation, a content replacement above
2 GiB of logical RHI resources, and preservation of the last frame while pending.
The native test requires a shared-device Qt presentation host. It presents the
ordinary raster profile first, then the declared flat-color diagnostic ray
profile, navigates and resizes, checks image variation/error pixels and verifies
that graph presentation performs no CPU image readback. The diagnostic ray
profile displays authored base-color averages; it adds no lights to compensate
for the supplied glTF's zero-intensity punctual sources. This is viewport and
capacity acceptance, not lighting fidelity or steady-state frame-rate evidence.


## Material and lighting fidelity

This implemented RGB surface milestone extends L4/L5 materials and both reference
paths. It preserves the baseline untextured-parameter programs and does not infer
new scene lights or convert raster transparency into glass transmission.

Prewarm `renderer_surface.slang` (bounded forward) or
`renderer_clustered_surface.slang` (all-light clustered forward), using
`VertexMain`, `FragmentMain` and `ShadowMain`. The lit/clustered baseline sources
also use those PascalCase entry names. Source builds supply the FoundationMath
and RHI shader include directories; installed SDK shader sources share one
directory. Both profiles retain the existing sixteen-attribute mesh ABI.

Set `LitMaterialDescription::SurfaceMap` to a ready sampled **linear
Rgba8Unorm** texture. The fixed packed layout uses RG for tangent normal XY
(`2*channel-1`, positive Z reconstructed), B for perceptual roughness multiplier,
and A for metallic multiplier. `NormalScale` in [0,8] scales reconstructed XY,
then renormalizes; zero disables normal detail while preserving parameter sampling.
Roughness retains the 0.045 floor. For a roughness/metallic-only map, use strength
zero. This is a separate data texture: base color still decodes its own sRGB
encoding and alpha remains opacity. Do not feed an ordinary RGB normal map or
ORM map without packing its channels to this contract.

The map shares the base UV transform, sampler and raster LOD. Ray paths instead
use the capture's fixed `TextureMip`; that initialized mip must exist and have
retained CPU content in **both** input textures. CPU retention supplies immutable
setup bytes, not a GPU transport/readback fallback. Mip filtering is the declared
filtered-channel model, without footprint-aware ray filtering or specular AA. The
[footprint probes](#fixed-mip-footprint-probes) record why.

The World raster upload builds successive floor-halved levels from the retained
material image. Each level uses equal-area box footprints that cover the entire
parent level, so an odd final row or column contributes with its fractional
overlap. The discussion of texture minification in [Mehdi NS's texture filtering
notes](https://mehdins.wordpress.com/2017/08/29/notes-on-anti-aliasing-texture-filtering-part-3/)
prompted the review of this path against the offline texture cooker.
The [normal-map minification benchmark](../development/benchmark-scenes.md#measure-normal-map-minification)
compares the shipped packed-channel filter with an experimental slope-variance fit.

Creation retains an exact texture view and rejects sRGB/data-format mismatch,
attachments, unavailable resources and incompatible shader programs explicitly.
Null preserves constant parameters and the mesh normal. Failed creation preserves
material/report outputs; accepted asynchronous candidates retain the normal
poll/publish/release contract.

GPU normal-frame math belongs to FoundationMath; the renderer owns channel decoding
and BRDF/material evaluation. Raster derives the UV frame from fragment position/UV
derivatives; rays derive it from transformed triangle edges. Both normalize edge
magnitudes, reject relatively singular UV frames, orthogonalize tangent against the
shading normal and preserve mirrored UV handedness. Degenerate frames preserve
the original normal. This UV-derived basis is **not MikkTSpace**: tangent-baked
assets need a matching conversion/profile before claiming exact source fidelity.
Ray offsets and visibility remain geometric-normal operations, and continuations
below the viewer's side of the oriented geometric normal are null events. Shading-normal energy correction is still absent;
this is the declared RGB reflection profile, not unrestricted physical fidelity.

The forward profile extends the 1040-byte uniform to 1056 bytes and binds the map
at slot 6. The clustered profile extends 8800 to 8816 bytes, binds the map at 7,
and shares the existing nearest shadow sampler for cluster indexing. It stays
within RHI's eight-binding limit while retaining base, bake, shadow and cluster
inputs. Uniform names, offsets, shapes and shadow subsets are independently checked.
Older baseline layouts stay admitted and reject non-null maps with `Unsupported`.

GPU reference rendering now copies all normalized authored analytic lights into
its budgeted scene buffer, uniformly selects among them, finite triangle emitters
and a positive constant environment, and uses unit MIS weight for delta lights.
Within the emitter share, both GPU kernels pick triangles from the packed
power-weighted CDF (emitter word Y), matching the CPU proposal described above.
Shadow rays [end before the light endpoint](#exclude-a-shadow-rays-own-endpoint). Raster, CPU reference
and GPU reference use the same units, inverse-square floor, range window and
squared cone. No lighting selection truncates the reference integral. Existing
baked/shadow-atlas reference rejection remains explicit.

Pending raster viewport uploads keep the prior drawable view until preparation
succeeds; a failed candidate is discarded and reported once. Update reports describe
the accepted candidate, including Pending, rather than the last presented image.
A regression observes old packets during pending/failure and new packets only after
success. The closest-hit shader explicitly restricts primitive-index tie breaking
to equal distances, supplementing its existing closest-distance intersection bound.

The private GPU kernel uniform grows from 208 to 224 bytes, adding an integer
`SurfaceLayout` record for surface stride, analytic-light offset and kernel ABI 2.
Old cooked kernels are rejected by reflected uniform-size admission before scene
allocation; they must be recooked with the installed sources. A regression verifies
this rejection, so an old six-word surface decoder cannot silently consume the new
eight-word records. Unsupported runtime layout produces an error pixel.

Reference `ProfileVersion` is 2. LUHDR file schema remains 1, and so does the
addressed sampler version of the default `UniformArea` light sampling
(`ResampledProjectedSolidAngle` captures record sampler 2); the decoder retains
profile versions 1/2 as distinct metadata. Maps extend the
canonical scene fingerprint with normal strength, image layout and immutable bytes;
unmapped scene fingerprints remain stable. Comparisons require matching profile
versions. Changing a material/map creates a new snapshot/integral and restarts
accumulation; old accepted captures and leased viewport images retain their inputs.

Acceptance covers independent packed-channel decoding, rim/zero-strength and
invalid-output preservation; mirrored/tiny/degenerate UV frames; incompatible
program and sRGB-map rejection; complete native raster/clustered/CPU/GPU comparisons
for directional, point and off-axis spot illumination; and texture-owner destruction
before rendering/capture. Numerical pixel expectations are derived independently,
not merely compared between two shader variants. Emitted WGSL/GLES layout checks
cover all profile entries. These small fixtures establish the declared contract;
full Staircase2 native-query parity and source-PBRT fidelity remain unqualified.

The larger compute artifact is stored byte-for-byte in one generated `.cpp` when
its textual UTF-8 source reaches 60000 bytes, with only an external array declaration
in the generated header. This avoids C++'s giant-literal limit and repeated header
parsing while retaining exact source, line diagnostics and manifest hashes. The
installed CMake helper owns compilation of the generated companion; no runtime
concatenation, file loading or shader compiler is introduced.

Thanks to Google/Filament's authors, [*Physically Based Rendering in Filament*,
§4.4, §5.2.2 and §5.7](https://google.github.io/filament/main/filament.html), for the
reflection/photometric conventions and tangent-normal surface-detail model. The
packed layout, UV-derived frame and bounded immutable admission are Ludus choices.


### Typed diffuse and conductor reference materials

Reference profile 5 extends `ReferenceBsdf`, `LitMaterialDescription` and
`SceneShaderMaterial` with format-owned `MaterialScattering` parameters. The
legacy default retains GGX/Schlick plus Fresnel-weighted diffuse. `Diffuse`
evaluates Lambertian reflectance without an added dielectric specular lobe and
samples the cosine hemisphere. `Conductor` uses retained RGB complex-IOR Fresnel,
GGX with directly supplied alpha, correlated Smith masking and visible-normal
sampling with its matching PDF. Below-surface proposals remain null events;
there is no retry, energy clamp or hidden change to conductor alpha. Storage
preserves `AlphaU` and `AlphaV` as positive widths in the tangent and bitangent
directions. The two directions lie in the final shading plane. The renderer
projects the interpolated mesh tangent into that plane, normalizes it and
constructs the bitangent from the signed cross product. Degenerate tangents
use the normal-derived basis. Equal widths use the existing isotropic conductor
evaluation and sampling.

The conductor PDF is per unit solid angle about the reflected direction. For a
fixed unit view direction `v` and a valid unit light direction `l`, the half
direction is `h = normalize(v + l)`. Convert a visible-normal density `p_h`
to a light-direction density with `p_l = p_h / (4 * abs(dot(v, h)))`.
The CPU and Slang GGX evaluators use the reduced form
`D(h) / (2 * (viewCosine + lambdaView))` before lobe weighting, where `D` is
the GGX normal distribution, `viewCosine = dot(n, v)` for shading normal `n`,
and `lambdaView = sqrt(viewCosine² * (1 - alpha²) + alpha²)`. The factor
`dot(v, h)` cancels against the same factor in the visible-normal density.
Use the returned directional PDF directly for MIS with another solid-angle
proposal.

For unequal widths, evaluate `D(h) = 1 / (pi alphaU alphaV q²)` where
`q = (h.x / alphaU)² + (h.y / alphaV)² + h.z²` in the tangent frame. The
projected Smith length of any direction `w` is
`length(alphaU * w.x, alphaV * w.y, w.z)`. Use this length in the
height-correlated visibility denominator and in place of `lambdaView` in
the reflected-direction density above. Stretch and unstretch each axis
separately in the visible-normal disk sampler. Proposals outside the surface
hemisphere contribute zero and retain their probability. The isotropic
multiple-scattering compensation table applies only to equal-width GGX.
Unequal-width materials use single scattering in either reference profile.

The imported `AnisotropicMetal` model keeps the base-color Schlick Fresnel
of a pure metallic-roughness material. LUSCN v17 stores the resolved GGX
widths and signed rotation in the existing typed material record. The angle
in turns rotates from the tangent toward the signed bitangent, so mirrored
tangents reverse the rotation in world space. See the
[glTF profile](../development/best-effort-scene-import.md#gltf-anisotropy)
for admission and fallback behavior. The
[rectangular-light trial](../development/ltc-table.md#brushed-metal-under-a-rectangle)
compares the paired RT1 response with area quadrature and explains why
the raster resolve still uses an isotropic fit.

The directional regression uses widths 0.25 and 0.7 and an equal-width
control. It checks brush rotation, mirrored tangents, and invariance when
swapping the widths and turning the tangent frame by 90°. For the PDF probes,
binary64 central differences with a step of `1e-5` radians recover the
solid-angle Jacobian along two orthogonal tangents to the light direction.
CPU and GPU PDF values must agree with the Jacobian-converted visible-normal
density within a relative tolerance of `2e-5`.

The weak white furnace integrates both hemispheres on a 384 × 512
cosine-azimuth midpoint grid, with a total-mass tolerance of 0.002. It compares
the upper-hemisphere mass with accepted proposals from the CPU sampler and
from paired RT1 captures. The paired environment captures use 16 × 16 pixels,
64 samples per pixel, two seeds, and a tolerance of 0.018 for acceptance rate
and 0.001 for raw pixel radiance. The uniform and equirectangular environment
samplers normalize the azimuth pair before scaling it by the latitude radius.
This preserves the sampled latitude and solid-angle density while keeping the
incident direction within the transport unit-length tolerance. On Intel UHD
Graphics 620 with Mesa 26.2.4, a 1,024-direction shader probe measured a maximum
squared-length error of `1.08e-4` before normalization. The shader evaluates
sine and cosine in the nearest quadrant and normalizes the resulting pair.
The probe measured a maximum squared-length error of `2.38e-7` and a
maximum azimuth-vector error of `1.83e-7` against CPU sine and cosine. The
visible-normal disk sampler uses the same shader azimuth function.

Thanks to Eric Heitz, [*Understanding the Masking-Shadowing Function in
Microfacet-Based BRDFs*, §§3.4 and 5.4](https://jcgt.org/published/0003/02/03/paper.pdf),
for tangent-frame Smith masking and the weak white furnace.
See [Mehdi NS, *Introduction to the Jacobian and its use in graphics*, example 2](https://web.archive.org/web/20170911052112/https://mehdins.wordpress.com/2017/09/04/introduction-to-the-jacobian-and-its-use-in-graphics/)
and [Walter et al., *Microfacet Models for Refraction through Rough Surfaces*, Eq. 14](https://www.graphics.cornell.edu/~bjw/microfacetbsdf.pdf).

#### Disk-warp versus spherical-cap proposals (#3141)

`ReferenceVisibleNormalProposal` selects between Heitz's projected-disk warp
(`DiskWarp`, the default) and Dupuy and Benyoub's spherical-cap construction
(`SphericalCap`, *Sampling Visible GGX Normals with Spherical Caps*,
High-Performance Graphics 2023,
<https://arxiv.org/abs/2306.05044>, Listing 1) for directional (anisotropic) GGX
lobes in `CpuOracle` and `GpuCompute`. Both keep widths, BSDF evaluation,
reflected-direction PDF, MIS weights, null-event retention, and the three fixed
random dimensions (`sample.Y` for disk radius squared or cap height, `sample.Z`
for the unit azimuth) unchanged. Isotropic GGX lobes are unaffected. The private
RT1 kernel ABI advances to 27 (`LUDUS_REFERENCE_SPHERICAL_CAP_VNDF_FLAG`).

An analytic normal-view control supplements the oblique and grazing
weak-white-furnace checks. When the view aligns with the geometric normal, the
visible-normal law reduces to Henrik Engstad's projected GGX density
([*Elliptic Stretch*](https://engstad.github.io/elliptic-stretch.html)), whose
closed-form upper-hemisphere acceptance fraction is
`1 / sqrt((1 + alphaX²) * (1 + alphaY²))` with slope widths directly and
rejected reflections retained in the denominator. Swapping widths leaves total
mass invariant; oblique and frame-orientation probes remain required to detect
swapped tangent axes.

For elongated lobes such as `(0.05, 0.95)`, uniform cosine-azimuth quadrature
on the reflected hemisphere exhibits a sharp ridge (sum error up to `0.007` at
384 × 512). `IntegrateReflectionMassStretched` integrates the same binary64
density over the stretched half-vector hemisphere `h = normalize(A h_s)` with
`D(h) dω_h = (|A h_s| / π) dω_{h_s}`, keeping total-mass error below `6e-6`
across every tested width pair and grazing angle.

| Widths `(αx, αy)` | View | Analytic / quad upper | Null | CPU disk / cap | GPU disk / cap (128²) |
| --- | --- | ---: | ---: | ---: | ---: |
| `(0.25, 0.70)` | normal | `0.794772` | `0.205228` | `0.794861` / `0.794861` | `0.794434` / `0.794434` |
| `(0.70, 0.25)` | normal | `0.794772` | `0.205228` | `0.794861` / `0.794861` | `0.794434` / `0.794434` |
| `(0.49, 0.51)` | normal | `0.799962` | `0.200038` | `0.799683` / `0.799683` | `0.800537` / `0.800537` |
| `(0.05, 0.95)` | normal | `0.724095` | `0.275905` | `0.724365` / `0.724365` | `0.723633` / `0.723633` |
| `(0.05, 0.95)` | grazing along | `0.845449` | `0.154550` | `0.845337` / `0.845490` | `0.845337` / `0.845093` |
| `(0.05, 0.95)` | grazing across | `0.988343` | `0.011657` | `0.988342` / `0.988342` | `0.988525` / `0.988281` |
| `(0.70, 0.70)` | normal (iso) | `0.671141` | `0.328859` | `0.671875` / `0.671875` | `0.671875` / `0.671875` |
| `(1.00, 1.00)` | normal (iso) | `0.500000` | `0.500000` | `0.500000` / `0.500000` | `0.500000` / `0.500000` |

CPU values use 256 × 256 midpoint samples (`max |error| = 0.000734` over 30
regimes). GPU values run directly through `material_scattering.slang` on Apple
M5 Metal (`max |error| = 0.001017` for `DiskWarp`, `0.003590` for
`SphericalCap` at `(1.00, 1.00)` oblique due to a midpoint stratum boundary).
Paired RT1 captures (`16 × 16`, 64 spp, seeds 23, 59 and 97) agree within
`0.001` between CPU and GPU and within `0.015` between the two proposals.

`ludus_reference_benchmark` timed both proposals on the cooked Khronos
`AnisotropyRotationTest.glb` scene (LUSCN v17, 6 objects, 13,876 triangles,
depth 4) on Apple M5 (Metal 4, macOS 26.6):

| Workload | `DiskWarp` median | `SphericalCap` median | Closest queries (disk / cap) |
| --- | ---: | ---: | ---: |
| GPU 256 × 256, 64 spp (5 runs) | 4.538 ms/dispatch (290.5 ms) | 4.902 ms/dispatch (313.8 ms) | 4,756,000 / 4,756,109 |
| GPU 512 × 512, 32 spp (5 interleaved pairs) | 4.342 ms/dispatch (277.9 ms) | 5.279 ms/dispatch (337.9 ms) | 9,511,683 / 9,511,777 |
| CPU 128 × 128, 16 spp (3 runs) | 622.3 ms | 794.0 ms | 297,173 / 297,311 |

Normalized by the proposal-independent reduction pass, `SphericalCap` ran 3.8%
slower at 256 × 256 (4.59× vs 4.42×) and 10.7% slower at 512 × 512 (1.66× vs
1.50×) when selected through the runtime branch in the reference kernel.
`DiskWarp` therefore remains the default proposal for directional GGX;
`SphericalCap` stays available via `ReferenceVisibleNormalProposal::SphericalCap`
for reproducible comparisons.

Repeating the qualifying `DiskWarp` candidate through
`tests/sdk_consumer/project_brdf_world/verify.py --anisotropy` on the same
Khronos `AnisotropyRotationTest.glb` World and relocated macOS SDK (Apple M5,
Metal 4, macOS 26.6) produced bit-identical Editor and relocated-SDK raw RGB
outputs (`editorPixelError = 0.0` in all four view/light cases, tolerance
`0.03`):

| Traversal | Case | Editor vs SDK | SDK vs CPU RT1 | GPU RT1 vs CPU RT1 |
| --- | --- | ---: | ---: | ---: |
| `ComputeBvh` | `saved-first` / `saved-second` | `0.0` / `0.0` | `0.00360` / `0.00300` | `0.00298` / `0.00018` |
| `ComputeBvh` | `oblique-first` / `oblique-second` | `0.0` / `0.0` | `0.00169` / `0.00234` | `0.00097` / `0.00307` |
| `Default` (inline ray) | `saved-first` / `saved-second` | `0.0` / `0.0` | `0.00355` / `0.00285` | `0.00298` / `0.00018` |
| `Default` (inline ray) | `oblique-first` / `oblique-second` | `0.0` / `0.0` | `0.00127` / `0.00268` | `0.00097` / `0.00307` |

#### Controlled anisotropic surfaces

The regression above fixes the shading frame and tests the lobe. Three more
RT1 cases fix the surface and test the frame that reaches the lobe. Each uses a
white pure metal with widths 0.4 along the brush and 0.15 across it, and
compares the CPU oracle and the GPU path tracer with binary64 frames and
quadrature that call no renderer code
(`modules/graphics/renderer/tests/anisotropic_surface_oracle.h`).

| Surface | Expected frame | Controls |
| --- | --- | --- |
| Smooth cylinder, no normal map | Radial normal, axial tangent, circumferential bitangent | A second mesh with the brush turned 90°, and the same two meshes under a turned, unequally stretched and mirrored texture chart |
| Flat patch with a smooth tilt map | Authored tangent projected into the plane of the mapped normal, then turned by the material rotation | Orthogonal brushes side by side, both without the map, equal widths under the map, and a mirrored tangent frame |
| Flat patches tilted 4° and 55° | Constant along the patch | Brushes at 0°, 30° and 90°, and equal widths |

Fixed probe rays aim every pixel at a chosen surface point from a chosen view.
On the cylinder those points lie where the radial line meets a facet, so the
interpolated normal is exactly radial. On the patch they are texel centers,
where bilinear filtering returns the stored normal. Two independent
measurements follow from each probe:

- **Evaluation.** Seven directional lights sweep the lobe with one
  deterministic sample each. The brush angle that best explains the seven
  responses is the evaluated tangent frame.
- **Sampling.** Environments that hold a constant, two linear and three
  second-order gradients return the energy, mean and second moment of the
  sampled raw lobe. Every sampled direction is weighted by the evaluated
  density, so a frame that sampling and evaluation did not share would bias
  the moments. Each view places the mirror direction on +Z, which keeps the
  mean small and the second moment well conditioned.

A second moment is an ellipse. Its axis lengths are *moment widths* in units of
projected direction, not GGX alpha, and its axis is defined modulo 180°. The
tests therefore bound the moment widths, their ratio and the axis separately,
and compare all of them with a 256 × 256 directional quadrature at the same
view. At the 55° view an equal-width lobe is no longer round, so the
equal-eigenvalue control applies only near the normal. One further case drives
the sampling and evaluation helpers directly at eight cylinder azimuths, both
handednesses and three brush angles. It recovers each frame from a ring of
sixteen samples and sixteen densities.

Largest errors on an Apple M5 with Metal. Each entry is the larger of the CPU
and GPU errors, and the sampled errors of the two differ by at most 1%:

| Surface | Evaluated response | Evaluated axis | Sampled energy | Moment width | Width² ratio | Sampled axis |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Cylinder | 6.7e-5 | 0.003° | 0.59% | 0.62% | 2.0% | 0.37° |
| Patch | 1.4e-6 | < 0.001° | 0.81% | 0.59% | 1.4% | 0.35° |
| Tilted patches | 9.4e-7 | < 0.001° | 0.30% | 0.44% | 0.93% | 0.31° |

The first two surfaces use 32,768 samples per probe and the third 131,072, so
the last four columns are sampling noise. The tests allow 0.2% and 0.05° for
evaluation. For sampling they allow 1% energy, 4% width, 8% ratio and 1.5° on
the first two surfaces, and half to two thirds of that on the third. At the
near-normal view, the 0.4 and 0.15 brush has moment widths 0.485 and 0.252,
which is why the tests never compare a moment width with an authored alpha.

The World and installed SDK receive the same surfaces through glTF. See
[controlled brushed surfaces](../development/best-effort-scene-import.md#controlled-brushed-surfaces).

Thanks to Song De Ma and Andre Gagalowicz,
[*Determination of Local Coordinate Systems for Texture Synthesis on 3-D Surfaces*, §3(a), Eurographics '85](https://diglib.eg.org/items/559d548b-55bf-4474-a137-315a8029d61d),
for separating a surface's parametric directions from its orthonormal frame;
to Jan Kautz and Hans-Peter Seidel,
[*Towards Interactive Bump Mapping with Anisotropic Shift-Variant BRDFs*, §§3 and 6, Graphics Hardware 2000](https://jankautz.com/publications/towardsHWWS00.pdf),
for varying the frame and the normal per pixel; and to Abhijeet Ghosh,
Tongbo Chen, Pieter Peers, Cyrus A. Wilson and Paul Debevec,
[*Estimating Specular Roughness and Anisotropy from Second Order Spherical Gradient Illumination*, §§4 and 5, EGSR 2009](https://vgl.ict.usc.edu/Research/SpecularRoughness/egsr2009-final.pdf),
for measuring a lobe's second moment from spherical gradients. Ludus measures
its own evaluated lobe with them and fits no captured material.

CPU/native-query reference transport evaluates the CPU implementation;
GPU-compute reference transport evaluates the corresponding Slang implementation.
The authored graph's standard BSDF helpers use the same model selection. Existing
custom BRDFs remain author-owned. The GPU material records extend the existing
indexed read-only scene storage table, selected by each triangle's resolved
material binding. Eta/model, K/alpha and coating metadata have shared named word
addresses; the private scene-kernel ABI advances to 10. The table requires one
storage binding and does not require a descriptor array of constant buffers or
bindless textures. Existing resource retention and producer/consumer completion
rules continue to protect the complete accepted snapshot.

The source-preserving profile is an RGB proxy. Profile 5 retained coating parameters
with approximate shading; profile 6 adds the bounded non-scattering layered model
below. Raster lit shaders retain their approximation. Spectral PBRT equivalence is
not claimed.
References: thanks to Matt Pharr, Wenzel Jakob and Greg Humphreys,
[*Physically Based Rendering*, fourth edition, §9.3](https://pbr-book.org/4ed/Reflection_Models/Specular_Reflection_and_Transmission),
for complex-IOR Fresnel, and the existing Heitz visible-GGX sampling reference.

Acceptance uses independent complex-amplitude Fresnel calculations, Lambertian
throughput identities, invalid-input output preservation, source-material asset
round trips and a mixed diffuse/conductor scene comparing raw CPU/GPU reference
AOVs. Full staircase2 source-PBRT fidelity and the previously recorded dense
native-query qualification gap remain separate acceptance items.

### Opaque clear-coat raster trial

The experimental World output and the installed shader recipe
`renderer_clustered_clear_coat_trial` use the clustered forward lighting
interface. They read the isotropic GGX alpha, relative IOR and optical thickness
of opaque coated-diffuse slots from the same cooked material as the reference.
The color pass uses the existing shadow recipe and texture, normal-map, light
and environment inputs. Graph **Final output** continues to use the selected
graph's shader recipes.

The direct term adds an exact dielectric Fresnel and correlated Smith GGX
reflection to a Lambertian substrate. For each of the incident and outgoing
directions, the substrate term uses macroscopic Snell refraction, Fresnel
transmission and Beer attenuation. The exit carries the radiance factor
`1 / eta²`. At matched IOR, the coat reflection vanishes and the two absorption
distances reduce to the reciprocal of the incident and outgoing cosines.
The approximation omits rough transmission and internal returns. For
environment specular it reuses the split-sum GGX filter with the coat alpha and
normal-incidence Fresnel. It approximates the incidence cosine of environment
and baked irradiance as 2/3. These approximations can affect near-grazing
bright substrates and narrow environment highlights.
[Drobot and Micciulla, SIGGRAPH 2017, slides 38 and 45–54](https://www.activision.com/cdn/research/s2017_pbs_multilayered_slides_final.pdf#page=38)

The lacquered-wood fixture compares identical black, wood and bare wood patches
in scene-linear output. Black isolates the direct interface. Wood minus black
isolates the substrate, and the bare wood patch tracks the uncoated baseline.
The predeclared budgets are 15% substrate error with a 0.015 scene-linear
scattering floor, highlight full width at half maximum within 10% or one
degree, and added GPU frame time within both 0.25 ms and 10% at 1080p.

On Apple M5 Metal, readback before tone mapping measured the red channel in a
linear RGBA8 attachment. The direct reference was the converged layered CPU
evaluator. The named typed-material test independently checked the paired GPU
transport. For the highlight scan, the unit-direction sweep crossed the mirror
axis perpendicular to the view-normal plane.

| Measurement | Roughness-only raster | Clear-coat trial | Layered reference |
| --- | ---: | ---: | ---: |
| Worst direct substrate error across six probes | 875% | 46.9% | Baseline for error |
| Black highlight width, normal view | 38.00° | 38.00° | 38.25° |
| Black highlight width, grazing view (cosine 0.28) | 10.55° | 10.91° | 10.76° |
| Unit environment, normal view, black patch | 0.0392 | 0.0314 | 0.0355 |
| Unit environment, normal view, wood minus black | 0.4627 | 0.1490 | 0.1609 |
| Unit environment, grazing view, black patch | 0.2275 | 0.1137 | 0.1138 |
| Unit environment, grazing view, wood minus black | 0.3686 | 0.1137 | 0.1255 |

The GPU timing used 12 alternating blocks of 20 measured frames at 1920×1080 per
variant, with three warm-up frames per block. Two runs produced median paired
differences of −0.789 ms and +0.095 ms. A same-shader control measured +0.009 ms.
The spread limits the performance conclusion to this fixture and device. The
prototype stays opt-in because the direct substrate error exceeds the 15% budget.

A separate experiment fitted one reciprocal power lobe to the substrate while
holding coat reflection fixed. Its two coefficients take eight bytes and need
no table. With alpha 0.6, IOR 1.5 and optical thickness 0.125, worst held-out
substrate error increased from 21.4% to 28.5%. The fit fell back to the attenuation
model below cosine 0.2, and matched IOR reduced to the same absorption model.
Held-out directions stayed within the fitted domain. About 29% of threads used
the fallback in a 2,073,600-thread Metal compute microbenchmark covering cosines
from 0.05 to 1. The median paired GPU dispatch difference was −0.031 ms, within
the +0.033 ms same-kernel control. The quality result excludes the fitted lobe
from the raster recipe.
[de Dinechin and Belcour, I3D 2022](https://arxiv.org/abs/2203.11835)

Reciprocity probes swap two distinct directions and remove the lighting cosine.
The raster residuals were 0.00187 sr⁻¹ for the coat and 0.00467 sr⁻¹ for the
substrate. The layered substrate residual was at most 0.000086 sr⁻¹ in the
fitted-lobe trial (tolerance 0.025 sr⁻¹). The independent cosine-weighted white-furnace
integrals stayed below one for normal and grazing incidence in the trial and
reference (energy tolerance 0.02). At matched IOR, the integrated substrate
reflectance was 0.7040 and 0.5105 for the trial, and 0.7044 and 0.5108 for the
reference. The coat reflection was zero in both cases.
[Weidlich and Wilkie, Eurographics 2011](https://doi.org/10.2312/EG2011/tutorials/t5)

Run `ludus_renderer_render_tests "[raster-clear-coat]"` on a supported native
raster device. Set `LUDUS_CLEAR_COAT_ANGULAR_SWEEP=1` for the width measurements
or `LUDUS_RENDERER_BENCHMARK=1` for the 1080p timestamp comparison. The timing
helper's first variant is `renderer_clustered_authored`; its second is the trial.
The fit and reflectance integrals run with `ludus_renderer_render_tests "[.clear-coat-fit]"`.

The native Editor test **Material document edits a coated-diffuse slot with
World history and preview** verifies the published World revision. Set
`LUDUS_CLEAR_COAT_REPLAY_DIRECTORY` to export its cooked before-and-after
snapshots with scene and World digests. In that directory, run
`ludus_sdk_renderer_authored_consumer before.luscn after.luscn` built against the
installed SDK. The replay renders the selected slot with its saved camera and
lighting and checks the scene-linear output changes after the edit.

### Non-scattering coated-diffuse reference

Reference profile 6 evaluates staircase2's `Wood` and `FloorTiles` as an isotropic
rough dielectric interface above a textured Lambertian base. Their direct GGX alpha
values are 0.1 and 0.01 (`remaproughness=false`), with default coating IOR 1.5 and
optical thickness 0.01. The intervening medium has zero scattering albedo and unit
extinction in optical-depth coordinates: zero albedo still absorbs light. Every
internal crossing applies `exp(-thickness / abs(directionTangent.z))`.

CPU and GPU implement Fresnel reflection/refraction, total internal reflection,
correlated Smith GGX, visible-normal sampling, internal interface/base reflections
and absorption. The interfaces remain colocated at the shading point, as in PBRT's
layered BSDF approximation; this does not add geometric refraction or transmission
through the opaque base. The internal random walk has PBRT's default ten-event
limit and compensated roulette after event three. It does not consume scene path
depth or trace scene intersections. This finite limit is part of the declared
profile, not a claim of an infinite-depth layer solution.

For a coating with IOR contrast and an exactly black resolved base color, both
reference paths evaluate only interface reflection and its existing MIS density.
Continuation still samples the dielectric interface. A transmission proposal
terminates with zero weight before the internal walk. This preserves the
probability of absorption. The shortcut adapts the black-albedo specialization in
Michał Drobot's [*Practical Multilayered Materials in Call of Duty: Infinite Warfare*](https://research.activision.com/publications/archives/practical-multilayered-materials-in-call-of-dutyinfinite-warfare),
SIGGRAPH 2017 Physically Based Shading course, slide 51. See the [Metal dispatch benchmark](../development/benchmark-scenes.md#measure-the-black-coating-shortcut-on-metal)
for timings at matched black-hit coverage and the raw radiance comparison.

The sampler returns a complete continuation `Weight` and a separate directional
`MisPdf`. A layered sample's proportional `Evaluation` retains a valid `f*cos/pdf`
ratio but its PDF must not drive external MIS. Direct-light evaluation estimates
the layered BSDF, with an independently addressed approximate directional PDF for
MIS. Both light-sampled and BSDF-hit contributions use those same semantics.
Legacy/diffuse/conductor sampling and their exact proposal PDFs remain available.

`ReferenceBsdfRandomContext` uses the caller's Philox key and logical receiver/path
address. `Scope` identifies the path, `Event` its sample and `Dimension` the scene
bounce/material event (0 through 255). Each event reserves 256 internal dimensions;
evaluation, PDF estimation and continuation use distinct key domains from
`coated_diffuse_layout.h`. The reference tracer supplies its pixel, committed sample
and scene bounce. Internal branching cannot shift the outer sampler's dimensions.
Null proposals, absorption and depth/roulette termination retain their probability
mass; there is no retry, energy clamp or roughness remapping.

LUSCN v7 and its existing indexed GPU table already carry alpha, IOR and thickness;
no format extension is needed for this restricted medium. The cooker resolves
explicit scalar `eta`/`thickness` and rejects scattering albedo, scattering textures,
anisotropy, smooth interfaces, IOR below one, and nondefault `maxdepth`/`nsamples`.
An explicit RGB zero albedo and default controls are admitted. The best-effort pbrt
importer types the same admitted coatings, accepting any `nsamples` because it only
changes the estimator's variance, and leaves the others on legacy terms with
`MATERIAL_APPROXIMATED` ([best-effort import](../development/best-effort-scene-import.md#how-it-is-approximated)).
Storage may retain
parameters outside the renderer's supported profile; reference material admission
rejects those inputs. Shader packages must be rebuilt for scene-kernel ABI 11 and
reference kernel ABI 5. Capture profile 6 separates these results from older
coating approximations and restarts accumulation under the new integral.

The authored shader interface exposes `CoatingEta` and `CoatingThickness`.
Use `EvaluateStandardBsdf` with `CoatingRandomContext` and
`SampleStandardBsdfTransport` together for layered reference transport. The latter
returns direction, complete throughput weight and the external MIS density.
The original direction-only helpers retain their compatibility approximation for
coatings; re-evaluating a sampled layered direction cannot reconstruct its internal
path weight. Ordinary raster and GPU preview shading remain approximate.

Thanks to Matt Pharr, Wenzel Jakob and Greg Humphreys,
[*Physically Based Rendering*, fourth edition, §9.7 and §14.3](https://pbr-book.org/4ed/Light_Transport_II_Volume_Rendering/Scattering_from_Layered_Materials),
and pbrt-v4 revision `b0bdf461ba5dd6504b70ebf0932acc0fe7aa744f`, for the adapted
dielectric and layered estimators. The implementation specializes their two-sided
layer model to a rough isotropic top interface, opaque diffuse base and zero
medium scattering, using RGB channels and Ludus Philox streams. The Apache-2.0
license is retained in `third_party/pbrt/LICENSE.txt` and installed with the SDK.

Evaluation weighs its exit connections by densities of the same internal
direction, a departure from pbrt-v4 that removes a bias in its value. See
[exit connection weights](#coated-conductor-layer).

Validation includes independent black-base Fresnel and no-IOR-contrast absorption
limits, internal-path replay, output preservation, source-parameter round trips,
PBRT BSDF/continuation measurements, and matched raw CPU/GPU captures containing
textured coatings at both staircase2 alpha values. Full scene geometry/traversal
parity, spectral textures and texture footprint filtering remain separate limits.
The frozen PBRT fixture uses 131072 samples per alpha/reflectance pair; the Ludus
regression uses 32768 independent samples and accepts each continuation and
MIS-density mean within six combined standard errors plus an absolute `1e-5`
rounding allowance. Each BSDF value mean stays within 2.5% of pbrt-v4's, whose
exit connection weights bias it. It also checks accepted-sample probability, mean
reciprocity and energy no greater than one within sampling error. The mixed textured scene
retains the existing raw linear CPU/GPU RMS tolerance of `1e-3`.

The independent measurement harness uses PBRT's own build/toolchain outside the
engine dependency graph. To reproduce the fixture in
`modules/graphics/renderer/tests/reference_material_tests.cpp`, construct
`CoatedDiffuseBxDF` with eta 1.5, alpha 0.1 or 0.01 on both axes, scalar base
reflectance 0.2, 0.6 or 0.9, thickness 0.01, albedo/g zero, maxDepth 10 and nSamples
one. Evaluate in radiance mode at `wo=(0.6,0,0.8)` and
`wi=(-0.4,0,sqrt(0.84))`. For each pair, vary `GetOptions().seed` from zero through
131071 and measure `f`, `PDF`, and `Sample_f`'s `f*abs(wi.z)/pdf` ratio. One external
PBRT `RNG(871)` stream supplies three uniforms per continuation sample and advances
across all six pairs in the fixture's order. Null proposals contribute zero to the
mean; divide by the total sample count. Record each mean and its standard error
`sqrt((mean(square)-square(mean))/count)`, plus the accepted-sample fraction.
CPU/GPU branch replay is checked separately from agreement of independent sample
means; numerical/statistical acceptance never uses tone mapping or denoising.

### Coated conductor layer

`MaterialModel::CoatedConductor` (tag 13, LUSCN v15) is opaque metallic paint: one
ordered layer of a rough dielectric coat over an opaque rough conductor, with a
non-scattering absorbing medium between them. Thanks to Michał Drobot,
[*Practical Multilayered Materials in Call of Duty: Infinite Warfare*](https://blog.selfshadow.com/publications/s2017-shading-course/drobot/s2017_pbs_multilayered.pdf#page=39),
SIGGRAPH 2017 Physically Based Shading course, slides 39 and 45–48, for metallic
paint as a coat over a conductor. The layer reuses the
[coated-diffuse walk](#non-scattering-coated-diffuse-reference) with the conductor
of [typed reference materials](#typed-diffuse-and-conductor-reference-materials)
as its substrate. It is pbrt-v4's `CoatedConductorBxDF`
(`LayeredBxDF<DielectricBxDF, ConductorBxDF, true>`) with zero medium albedo, at
revision `b0bdf461ba5dd6504b70ebf0932acc0fe7aa744f`.

**Parameters.** The record stores the coat in the coated-diffuse fields and the
conductor in the conductor fields:

| Field | Meaning |
| --- | --- |
| `AlphaU` | Isotropic GGX alpha of the coat, at least `LUDUS_COATING_MIN_ALPHA` (0.001). |
| `CoatingEta` | Real index of the coat, at least 1. |
| `CoatingThickness` | Optical thickness of the medium, as for the coated diffuse. |
| `AlphaV` | Isotropic GGX alpha of the conductor, in [`MIN_MATERIAL_ALPHA`, 1]. |
| `Eta`, `K` | Complex index of the conductor relative to the outside, as an RGB proxy. |

Inside the layer the conductor lies beneath the coat, so the evaluator divides its
index by the coat index, as pbrt-v4's `CoatedConductorMaterial` does. The base
colour, metallic and roughness fields are the raster approximation; reference
evaluators read only the scattering fields.

**Integral.** For outgoing and incident directions $\omega_o$ and $\omega_i$
above the shading normal, the layer's value is pbrt-v4's layered BSDF $f(\omega_o,
\omega_i)$. A random walk estimates it: coat reflection, plus paths that transmit
through the coat, alternate between the conductor and the underside of the coat,
and transmit out. Each crossing of the medium multiplies by
$\exp(-\tau/|\cos\theta|)$. The walk has the coated diffuse's ten-event limit and
roulette after event three, and it does not consume scene path depth. Both
interfaces are single-scattering GGX under every `ReferenceMaterialProfile`;
the multiple-scattering compensation lobe is not applied inside the layer. The
layer reflects only: it declares no transmission or delta event.

- **Continuation weight.** `SampleReferenceBsdf` samples the coat. A transmitted
  proposal walks the layer by sampling the conductor's visible normals and the
  coat's reflection and transmission, until the walk exits. `Weight` is the product
  of $f|\cos|/p$ along that internal path. `HasProportionalPdf` is set, so
  `Evaluation.Pdf` must not drive external MIS.
- **MIS density.** `MisPdf` and `EvaluateReferenceBsdf`'s density are the coated
  diffuse's estimate: $0.9\,(p_r + \hat p_{TRT}) + 0.1/(4\pi)$. Here $p_r$ is
  the coat's reflection density. $\hat p_{TRT}$ is pbrt-v4's MIS-weighted estimate
  of the transmit-reflect-transmit density, with the conductor's visible-normal
  density in place of the cosine density. Evaluation, density and continuation use
  the distinct random domains of `coated_diffuse_layout.h`.
- **Exit connection weights.** Evaluation reaches the coat's exit from the
  substrate in two ways: through the presampled exit proposal, and by sampling
  the substrate and evaluating the exit. pbrt-v4 weighs the first by densities of
  the internal direction and the second by `exitInterface.PDF(-w, wi)`, the
  density of the *outside* direction. Those weights need not sum to one, so its
  value is biased and not reciprocal: at a light cosine of 0.08 the forward and
  reverse values differed by 3% for a coated diffuse and by 8% for a coated
  conductor, unchanged at a hundred internal events. Ludus weighs the second
  strategy by the exit proposal's density of the same internal direction, for
  both substrates. The two values then agree within sampling error, and the
  evaluated albedo agrees with the sampled one. The sampler and the MIS density
  estimate keep pbrt-v4's form. Coated-diffuse values move by up to 1.7% from
  pbrt-v4's measurements in the oracle fixture.
- **Index-matched limit.** A coat of index 1 neither reflects nor refracts. The
  layer is then the bare conductor times
  $\exp(-\tau/\cos\theta_o - \tau/\cos\theta_i)$, evaluated in closed form
  with the conductor's exact proposal density instead of the walk.
- **Admission.** The model offers continuous reflection and an internal walk
  (`IsCoatedModel`, the same capabilities as the coated diffuse). Graphs that
  request the fixed-dimension reflection requirement reject it before they trace:
  Rao-Blackwellized Metropolis fails with `FixedDimensionMaterial`. Guided ReSTIR
  FG+ and One More Vertex NEE reject coated materials as primary materials. The
  general graphs reach the layer through the scene interface's coating-aware
  `EvaluateStandardBsdf` and `SampleStandardBsdfTransport`. Scene kernel ABI 20
  adds the model; rebuild ray graph shader packages. The Steinberg
  physical-optics graph uses the record's metallic-roughness approximation.

The CPU oracle (`reference_coating.cpp`) and the GPU reference kernels
(`coated_diffuse.slang`, used by the LUSL kernel and its Slang oracle and by the
scene interface) share the walk. Each substrate operation has the same arithmetic
in both languages. The coated diffuse's operations are unchanged.

The tests check these properties:

- **Index-matched limit.** At coat index 1, thickness 0 and 0.2, coat alphas 0.001
  and 0.5 and conductor alphas 0.05, 0.3 and 0.8, the value and density equal the
  bare gold conductor's times the absorption, within a relative `1e-4`. The pairs
  are normal, mirror-adjacent, off-specular and grazing (cosine 0.05 and 0.1). A
  stratified 96×96 continuation sweep has the conductor's sampled albedo and null
  mass within `5e-3`.
- **White furnace.** A coat of index 1.5 over a white conductor (extinction 1000)
  keeps both its sampled and its evaluated directional albedo at most one within
  six standard errors. The cases are five coat and conductor alpha pairs from
  0.001 to 0.6 and view cosines 1, 0.5 and 0.1, with 32,768 samples each. The
  evaluated albedo at cosine-distributed light directions agrees with the sampled
  albedo within `0.01`, the truncation difference of the two estimators, plus six
  combined standard errors. Near-smooth interfaces (alphas 0.001) reflect at
  least 0.999 at view cosines of 0.5 and above.
- **Reciprocity.** A gold conductor under the coat gives $f(\omega_o,\omega_i)$
  and $f(\omega_i,\omega_o)$ means that agree per channel within six combined
  standard errors plus a relative `1e-5`. Each of seven direction pairs, from
  grazing cosine 0.05 to near normal, uses 32,768 samples. Gold stays red over
  blue near normal incidence.
- **CPU/GPU parity.** The typed-material reference parity case adds metallic
  paint on the sphere, the wall and the textured, masked quad. The quad has coat
  index 1.33 and thickness 0.03. Raw linear CPU and GPU radiance meets the same
  bounds as the other typed materials: RMS at most `1e-3` and a per-pixel mean
  difference at most `1e-3`.
- **Graphs.** Wave Tracing renders an index-matched coated conductor equal to the
  bare conductor control in its geometric-optics export, within a relative `1e-3`,
  and a coat of index 1.5 stays finite and positive. Rao-Blackwellized Metropolis
  rejects the layer with the fixed-dimension material reason.

The furnace albedos measure the layer's single-scattering GGX loss, not a
defect. A bare white conductor of alpha 0.6 reflects 0.59 at normal view, as an
independent integration confirms, and the layer at coat index 1 reflects the
same. At grazing view, light leaves the coat near its critical angle, where
single-scattering microfacet transmission sends tilted-facet refractions below
the surface. A near-smooth layer (coat alpha 0.001) then reflects 0.915 at view
cosine 0.1. The ten-event walk accounts for 2.6% of that loss, and the loss
grows with the coat alpha: 0.835 at alpha 0.01.

No pbrt-v4 build ran for this layer. The shared walk's independent check remains
the coated diffuse's frozen pbrt measurement, and the conductor substrate is
checked against the bare conductor limit, energy and reciprocity.

**Cost.** `ludus_reference_benchmark` measured the generated Cornell room with
every wall quad one material: the bare gold conductor (`cornell:only-2`), the
coated diffuse (`cornell:only-3`) and metallic paint (`cornell:paint`, the coated
diffuse's coat over the same gold, both alphas 0.09). GPU captures are 256×256 at
64 spp and depth 8, with the median of five runs in each of two alternating
rounds. CPU oracle captures are 64×64 at 16 spp, the median of three. The
measurements used an Apple M5 on macOS 26.6 and a development build, on a shared
machine at load averages of 60 to 75.

| Walls | GPU transport per dispatch | Scene queries | CPU oracle total | Mean luminance |
| --- | --- | --- | --- | --- |
| Bare conductor | 15.0–15.5 ms | 21.8 M | 0.88 s | 0.1904 |
| Coated diffuse | 17.1–17.2 ms | 14.3 M | 1.56 s | 0.1583 |
| Metallic paint | 29.2–29.6 ms | 18.0 M | 3.79 s | 0.1716 |

Per scene query, the paint's transport costs about 1.4 times the coated
diffuse's and 2.3 times the bare conductor's. The conductor substrate replaces
one cosine sample with a visible-normal sample and evaluates complex-index
Fresnel at every internal event and connection. The layer stays one ordered coat
over one substrate; extending its representation (several coats, a scattering
medium, artist reflectivity and edge tint) is left until a workload needs it.

**Author it.** A scene source writes `"model": "coated_conductor"` with a
[`coat` and a `conductor`](scene-source-format.md#coated-conductor), and names
the repair for each invalid field. The engine test scene
`materials/metallic-paint-panel.luscene.json` puts a metallic-paint panel (coat
index 1.5, alpha 0.05, thickness 0.01 over gold of alpha 0.09) beside a
bare-gold control in the varnished-wood panel's layout. The control's
index-matched coat leaves the bare conductor, so the two panels differ by the
coat alone. World creates the model from a slot with
[Make Coated Conductor…](../development/editor-workspace.md#make-metallic-paint-from-world)
and edits both layers through the Material document's shared instance and
per-slot override. pbrt-v4's `coatedconductor` imports as the typed layer when
the layer is admitted; other inputs keep the conductor's metallic approximation
and are named in the
[import report](../development/best-effort-scene-import.md#how-it-is-approximated).
Artist-facing reflectivity and edge-tint parameters are
[#2337](https://github.com/The-Ludus-Project/Ludus/issues/2337).

### Smooth dielectric reference

Reference profile 9 renders pbrt-v4's smooth `dielectric` and `thindielectric`
materials, such as the glass balustrade beside the staircase. `Dielectric` is the
interface of a nonabsorbing medium with one declared real index: `n_d` in every
`Eta` channel and its Abbe number in `K[0]` (see
[dispersive dielectrics](#dispersive-dielectrics)), with zero `K[1..2]`. A closed mesh
bounds the medium, and its oriented front side faces the outside. `ThinDielectric`
is an infinitesimally thin slab of that index. Reference admission accepts equal RGB
indices, an admitted Abbe number or zero, zero extinction and GGX alpha below
`LUDUS_SMOOTH_INTERFACE_ALPHA` (pbrt-v4's `EffectivelySmooth` threshold, 0.001).
Solid glass also accepts equal GGX widths from that threshold through 1.
Channel-wise indices, absorption inside the medium, rough thin slabs and anisotropic
rough transmission remain unsupported.

For smooth glass both lobes are directional deltas. Sampling reflects with probability equal to the
unpolarized Fresnel reflectance and otherwise refracts by Snell's law; total
internal reflection reflects every sample. Selecting a lobe with its own Fresnel
probability cancels that factor, so a reflected sample carries weight one and a
refracted sample `1 / eta^2`, the radiance scaling of pbrt-v4's
`TransportMode::Radiance`. A thin slab reflects with
`R + T^2 R / (1 - R^2)`, the sum of its internal reflections, and otherwise passes
the ray undeviated with weight one. `EvaluateReferenceBsdf` returns zero value and
density for every direction pair.

The reference tracers keep the pbrt-v4 two-sided convention. Each hit mirrors its
normals towards the viewer, and `ReferenceBsdf::IsViewerInside` records that the
viewer was behind the oriented front side, so refraction uses the inverse relative
index. A refracted continuation must leave on the far side of the geometric
surface; any other lobe stays on the viewer's side. Specular vertices skip
next-event estimation, because no light proposal can reach a delta direction.
Emission or environment found after a specular bounce takes full weight instead of
a MIS weight (`ReferenceBsdfSample::IsSpecular`), also under `OpticalWavelengthWorld`,
whose wave connections carry all other light but cannot reach a delta direction. Emissive meshes and the
environment light a surface behind glass only by BSDF sampling, as in pbrt-v4; other lights follow
[Delta lights through clear panes](#delta-lights-through-clear-panes).
Delta bounces count towards `MaxDepth` and roulette like any other event.
`Metropolis` captures report `Unsupported` for dielectrics.

Scene assets need no format extension: LUSCN v7 already stores the model tag,
`Eta`, `K` and alpha, and readers accept tags 4 and 5. The record's legacy base
colour, metallic and roughness keep the previous opaque approximation, a smooth
dark reflector with base colour `DIELECTRIC_FALLBACK_REFLECTANCE` (0.04). Raster
shading defaults to these legacy fields. The [clear-glass raster trial](#clear-glass-raster-trial)
is an opt-in exception for clustered deferred views. The typed `pbrt-reference-materials-v2`
cooker and best-effort importer preserve isotropic roughness on solid glass.
Only the best-effort path can replace unsupported widths with smooth glass,
reporting `ROUGH_TRANSMISSION_APPROXIMATED`. `LIGHTING_PROFILE_VERSION` 8
separated these captures from the opaque approximation, and version 9 separates
them from captures whose panes blocked delta lights. Cooked World lighting of an
earlier version is baked again.

#### Delta lights through clear panes

No BSDF-sampled path reaches a directional, point, spot or analytic area light,
and a specular vertex samples no light. With shadow rays that stop at glass, as in
pbrt-v4, one clear pane therefore removes all of that light from the surfaces
behind it. RT1 instead continues the shadow segment of these lights straight
through every `ThinDielectric` surface and multiplies the light sample by each
slab's transmittance, `1 - (R + T^2 R / (1 - R^2))`, at the angle between the
segment and the pane's shading normal. A thin slab does not bend light, so the
straight segment is the exact unreflected path and adds no noise. Pane masks
and surface maps apply as they do to a camera ray. This is the
default and has no capture setting: a scene without panes keeps its previous
result, and no other estimator covers the path, so nothing counts it twice.

The route covers surface, medium and diffuse-probe lighting, static lighting bakes
and the ray-path debugger. The debugger records a segment that crossed only panes as
visible. A blocked one names the opaque surface that stops the light, or else the
first solid glass, and measures its distance from the receiver. These cases keep
their earlier results:

- Emissive meshes and the environment reach surfaces behind glass by specular
  continuation. Their shadow rays still stop at glass, because a second route
  would count their light twice.
- Solid `Dielectric` glass and water bend light, so they still block these lights.
  `ReferenceCaptureInfo::GlassBlockedLightSamples` counts the path samples that
  lost light this way, and the World **Reference capture** window warns when it is
  nonzero. An opaque surface on the same segment is an ordinary shadow and is not
  counted. The connection through curved or thick glass is
  [#1956](https://github.com/The-Ludus-Project/Ludus/issues/1956).
- Light reflected by a pane onto another surface remains missing for these lights.
- `OpticalWavelengthWorld` captures, polarized ones included, and strand captures
  keep opaque shadow segments.
- The [GPU preview](#gpu-resident-progressive-preview) and render-graph `TestVisibility` keep
  opaque shadow rays.

A segment crosses at most `LUDUS_REFERENCE_MAX_SHADOW_INTERFACES` (64) dielectric
triangles; a longer one counts as blocked by glass. `VisibilityQueries` counts a
segment once, however many panes it crosses.

The goal of connecting receivers to lights through glass follows Guillaume Loubet,
Tizian Zeltner, Nicolas Holzschuch and Wenzel Jakob,
[Slope-Space Integrals for Specular Next Event Estimation](https://rgl.epfl.ch/publications/Loubet2020Slope)
(ACM Transactions on Graphics 39(6), 2020). The paper solves connections through
refracting and reflecting interfaces; the undeviated pane is a Ludus special case
and not a method of the paper.

#### Rough solid glass

RT1 samples the visible GGX normal with the same two random dimensions as
the [coating](#non-scattering-coated-diffuse-reference) interface and uses the
remaining draw to choose the Fresnel branch. The relative index inverts on exit.
The single-boundary weight is the radiance BSDF times the absolute outgoing
cosine divided by its directional density, including the transmission Jacobian.
An equal-index boundary passes straight through. Rejected microfacet directions
and geometric-side failures contribute zero without a retry.

Both sides use continuation only. No shadow ray connects through the boundary.
The public evaluation and MIS density are zero for this strategy, and
`IsSpecular` signals that an emitter or environment hit receives full weight.
This flag does not imply a delta distribution for rough glass. The render graph
helper `FollowSpecularChain` stops before a rough boundary because it reserves
only one random draw per event. Use `SampleDielectricTransport` with three draws
there. Optical wave relay and polarimetric captures require smooth glass.

The `[reference-compute][dielectric]` slab test compares the two paths with
a white emitter behind solid glass, front and back GGX widths 0.3 and 0.6,
index 1.5, 16 × 16 orthographic pixels, 64 samples per pixel, seed 23 and
maximum depth six. On Apple M5 Metal, mean linear red radiance was
0.5910894074 versus the CPU oracle’s 0.5910894631. Mean absolute pixel
error was 6.98 × 10⁻⁸ against a tolerance of 0.01, with zero invalid
contributions. This checks transport parity on the slab. The Flower
import checks cover geometry, emission and material widths separately.

#### Adjoint scattering conventions

Write both directions pointing **away** from the surface. The direction toward
the previous camera vertex is $v$, and the next ray points along $l$. Ordinary
radiance uses solid angle, with geometric projected solid angle
$d\mu(w) = |n_g \cdot w|\,d\omega(w)$ as the surface scattering measure. $n_g$ is the
oriented geometric normal and $n_s$ the shading normal. The camera evaluates
radiance flowing from $l$ to $v$. The adjoint for a light subpath transposes the
radiance kernel in $\mu$. [Veach, Chapter 5 §§5.2–5.3](https://graphics.stanford.edu/papers/veach_thesis/)

For one lossless smooth dielectric interface with matching normals, let
$\eta_v$ and $\eta_l$ be the indices on the two ray sides. Snell's law conserves
$\eta\sin\theta$. Its differential form preserves $\eta^2\,dμ$ across the
interface. The delta selector has discrete masses $R$ and $1-R$, where $R$ is
unpolarized Fresnel power reflectance. Reflection stays on the same geometric
side and carries conditional weight one in either mode. Transmission crosses the
surface and carries $(\eta_v/\eta_l)^2$ on a camera path and one on a light path,
after division by the branch probability. Total internal reflection has mass
one for reflection. Equal indices give straight-through transmission with mass
and weight one. The camera coefficient for an air-side ray entering index 1.5
glass is $4/9$ and the reverse coefficient is $9/4$. Using those coefficients
for light transport would respectively lose 55.56% and add 125% of the
transmitted power. Their product is one, so a parallel slab can hide the error.
[Veach, Chapter 5 §5.2](https://graphics.stanford.edu/papers/veach_thesis/)

For opaque diffuse reflection, write $g(w)=n_g\cdot w$ and $s(w)=n_s\cdot w$
on the positive hemispheres. Require $g(v),g(l),s(v),s(l)>0$. For diffuse
albedo $\rho$, the camera evaluates $(\rho/\pi)s(l)$ per solid angle, so its
radiance kernel in $\mu$ is $f_R(l \to v)=(\rho/\pi)s(l)/g(l)$.
The importance kernel is $f_I(l \to v)=(\rho/\pi)s(v)/g(v)$, and
$f_I(v \to l)=f_R(l \to v)$. When multiplying the shading-cosine camera
coefficient by an importance correction, the ratio in this notation is
$s(v)g(l)/(g(v)s(l))$. Matching normals reduce it to one. The projected
camera product cancels $g(l)$ before division. A future importance sampler
must reject zero/negative cosines before division and handle the interior
grazing limit explicitly. The standalone ratio can diverge even when the
cosine-weighted product has a finite limit where factors cancel. Clamping
the ratio would alter the estimator. Geometric tangency has zero admitted mass. The tilted
diffuse control has $n_g=v=(0,0,1)$ and $n_s=l=(0.6,0,0.8)$, so using the
untransposed kernel overweights that light-side direction pair by $25/16$.
[Veach, Chapter 5 §5.3](https://graphics.stanford.edu/papers/veach_thesis/)

RT1 uses the radiance sampler in `reference_dielectric.cpp` and
`dielectric.slang` from the CPU and GPU camera continuation. Both use the
shading frame for the Snell/diffuse directions and the geometric normal for
side admission and ray offsets. For diffuse direct lighting and continuation,
the camera uses the shading cosine after geometric admission. The standalone
BSDF evaluation takes the shading frame, so the path owns geometric admission.
The [bidirectional optical connection](../development/wave-optics-rendering.md#bidirectional-optical-connections)
uses a source ray to the first rough surface, then evaluates the same camera
scattering integral there. If glass is the first hit, the light-vertex strategy
has no contribution. Camera paths and optical relays handle those glass events.
General importance-mode scattering for tilted normals and transmissive light
subpaths remains outside these profiles.

At grazing angles, a reflected direction about an interpolated normal can
fall below its own geometric face. RT1 drops that continuation, which can
produce a sharp linear throughput transition as the eye crosses the
admission boundary. The authored ridge in `adjoint-scattering.pbrt` sweeps a
view across two faces with a shared 83° vertex normal. Three emissive bands
encode intervals of the escaped ray direction. The verifier independently
intersects the triangles, interpolates their normals and predicts both the
side test and the band. The Editor CPU, Editor Metal and installed Metal
captures check stable pixel footprints from the same saved World in raw linear
radiance. It also measures both single-interface weights,
Fresnel branch frequencies, straight-through transmission and total internal
reflection in that World. The Metal fixture produced full marker radiance on
admitted probes and zero on 14 stable probes on the rejected face. Both faces
kept full marker radiance in the face-normal control.

This isolated drop is enough to motivate the scoped comparison in
[#1928](https://github.com/The-Ludus-Project/Ludus/issues/1928). A material
profile change would need its own comparison on an authored normal-mapped
World, with reciprocity, raw linear energy and cost evidence.
[Reshetov, Soupikov and Mark, *Consistent Normal Interpolation*](https://doi.org/10.1145/1882261.1866168)

#### Clear-glass raster trial

The single-pass clustered deferred configuration can draw opaque-coverage
typed `Dielectric` and `ThinDielectric` in an experimental screen-space pass.
Set `ViewDescription::RasterClearGlassThicknessMetres` to a positive thickness
up to one metre. Zero uses the opaque raster profile. Every solid dielectric
in the view shares this thickness approximation, in world metres. Thin
dielectrics use the same Fresnel model and transmit without displacement. The
reference material and cooked scene format carry their existing contracts.

1. Draw opaque and masked geometry into the G-buffer, omitting the selected
   glass packets. Resolve lighting into one `RGBA16Float` pre-glass scene-color
   attachment in scene-linear space. Keep the G-buffer's opaque depth available
   as a separate read dependency.
2. Begin the output pass with distinct color and depth attachments. A fullscreen
   draw copies opaque color and depth and applies the graph's tone curve if
   enabled. Glass triangles then test against and write the output depth.
   Each covered pixel overwrites color using its own Fresnel-weighted sum,
   with blending disabled. This leaves the nearest pane visible regardless of
   draw order and preserves foreground occlusion. Overlays run afterward.
3. Glass samples the same immutable pre-glass color and opaque depth for every
   draw. Fresnel reflection uses the World's constant RGB environment value.
   Dielectric IOR is the RGB reference's index at the d line. For a solid pane,
   trace the entry direction through a parallel slab by Snell's law. The exit
   direction is the incident direction. Intersect it with a plane through the
   unrefracted opaque depth sample and parallel to the glass. Project that hit
   and fetch the nearest pre-glass texel. On missing depth, an invalid projection,
   or a candidate with foreground depth, use the undistorted texel.

The Fresnel weights sum a lossless slab's internal reflections and assign all
transmitted orders to the first exit's location. This approximates higher-order
images as well as curved glass, a camera inside a volume, nonparallel surfaces,
and discontinuous background depth. A second pane is absent from the shared
background, even when two panes overlap in the view. Raster glass still casts
its opaque shadow. Reflection omits spatial/directional HDR detail and local
reflection. Colored medium attenuation, rough transmission and per-pane blend
passes are outside this trial.

The trial requires Metal or Vulkan, a single clear-and-store clustered deferred
color/depth pass, and a Final view with Atmosphere and skin diffusion disabled.
A rejected view keeps its last drawable generation. An opted-in view with no
visible typed glass skips the pass. The scratch allocation is retained for reuse
at the same extent, with logical cost 12 bytes per pixel (`RGBA16Float` and its
RHI-owned `Depth32Float`), including the private depth even though it has no
consumer. The allocation report counts these bytes, and the GPU scope
`Deferred/ClearGlass` covers the background copy and glass geometry.

The 96 × 64 qualification fixture compares the centre scanline of a closed
0.20 m and 0.45 m slab at index 1.5, at incidence angles of 0°, 60° and 75.5°.
GPU compute runs the existing reference kernel through Vulkan on Mesa llvmpipe
and the CPU oracle traces the same centred rays. With tone mapping disabled,
the transmitted feature stayed within 0.96 pixels of the independent entry
and exit Snell construction in all three paths. Across the bright plateau
samples, maximum raster errors against either reference were 0.0131 for red
reflection and 0.0049 for green transmission on the unit linear scale. At the
60° overlap, the reference moved the feature farther than at the single pane.
The trial kept the single-pane location. Removing the backplate left the
trial's clear background plus reflection, and an offscreen lookup kept the
undistorted source.

The World viewport rendered the imported Staircase2 balustrade at 1280 × 720
through Vulkan on Mesa llvmpipe. Switching the trial off restored the baseline
pixels. The installed-SDK app rendered the same saved World's cooked scene,
verified against the editor export manifest's SHA-256.

The packaged 640 × 360 Vulkan runs used three warm frames and the median of
eleven completed timed frames. The overlapping panes on Intel UHD Graphics 620
took 27.47 ms with opaque glass and 30.47 ms with the trial. The saved Staircase2
World on the llvmpipe software adapter took 1.81 s and 1.33 s in one run. Each
trial added 2,764,800 logical attachment bytes. These timings describe the named
views and adapters.

Retain the prototype as opt-in. Promotion depends on the packaged Metal
measurement and an authored-shot tolerance for overlap and screen-edge fallback.
See [the Staircase2 qualification workflow](../examples/reference-scene.md#try-clear-glass-in-the-world-viewport-and-sdk).

Brinck's glass (*The Technical Art of Uncharted 4*, SIGGRAPH 2016 Talks,
slides 67–81) has the same solid and thin-shell split. It adds a medium tint,
an opaque surface layer for labels and grime, and an environment lookup for a
second refractive layer such as wine in a glass. For alpha-blended windows it
divides specular by transparency, so that only diffuse fades. These are
candidates after the promotion decision in
[#1387](https://github.com/The-Ludus-Project/Ludus/issues/1387). A tint would
derive from the [absorbing medium reference](#homogeneous-absorbing-medium-reference)
and the declared thickness. The blending rule applies once the deferred profile
admits lit blended materials. [Talk page](https://advances.realtimerendering.com/other/2016/naughty_dog/index.html)

#### Dispersive dielectrics

A dielectric declares a wavelength-dependent index the way optical glass catalogues
do: the index `n_d` at the Fraunhofer d line (587.5618 nm) and the Abbe number
`V_d = (n_d - 1) / (n_F - n_C)`, between the F (486.1327 nm) and C (656.2725 nm)
lines (`content::scene_format::DielectricDispersion`). `V_d` is zero for a
nondispersive index, otherwise in `[MIN_DIELECTRIC_ABBE_NUMBER, MAX_DIELECTRIC_ABBE_NUMBER]`
(5 to 1000) with `n_d > 1`. The index at a vacuum wavelength `lambda` is the two-term
Cauchy equation through `n_d` with that `n_F - n_C`:

```text
n(lambda) = n_d + (n_d - 1) / V_d * ((lambda_d / lambda)^2 - 1) / ((lambda_d / lambda_F)^2 - (lambda_d / lambda_C)^2)
```

`ComputeDielectricIndex` in `material.h` is the CPU definition and
`shaders/dielectric.slang` its GPU twin. The catalogue pair was chosen over pbrt-v4's
tabulated spectra and over Sellmeier coefficients: it is two numbers in the existing
record (LUSCN keeps its layout, `K` was zero for every dielectric), every glass
catalogue lists it, and an author can type it. Against Schott's published Sellmeier fits over
380–780 nm, the two Cauchy terms through the catalogue pair stay within `3e-4` in
index for the crown N-BK7. For the dense flint SF11 they stay within `2e-3` above 450 nm,
but fall `0.012` short at 380 nm. Anomalous dispersion and absorption bands are out
of scope.

Spectral paths (`ReferenceOpticalSpectrum::Visible` and the wave-tracing template's
`WT_SPECTRUM` `1`) refract, reflect and [relay](../development/wave-optics-rendering.md#spectral-optical-connections)
at `n(lambda)` of their sampled wavelength (`ReferenceBsdf::WavelengthNanometers` on
the CPU oracle). RGB transport carries no wavelength and explicitly uses `n_d` for
every channel: a zero wavelength selects it. RGB captures of a dispersive glass are
therefore identical to those of the nondispersive glass with the same `n_d`, and the
prism test checks that bit for bit.

The pbrt importers convert a dielectric's `"spectrum eta"`: one of pbrt-v4's named
glasses (`glass-BK7`, `glass-BAF10`, `glass-FK51A`, `glass-LASF9`, `glass-F5`,
`glass-F10`, `glass-F11`) uses `n_d` and `V_d` read from pbrt-v4's tabulated spectra,
and `(wavelength nm, index)` pairs are interpolated linearly at the F, d and C
lines. The typed cooker rejects an unknown name, a table not spanning 486–656 nm, an
index rising with wavelength or an Abbe number outside the admitted range. The
best-effort importer keeps the nondispersive default 1.5 with `SPECTRUM_APPROXIMATED`
instead.
LUSCN readers before this change accept the record, and their reference
evaluators reject the nonzero `K[0]` rather than ignoring it.

Evidence, on an Apple M5 with Metal: `reference_material_tests.cpp`
(`[dispersion]`) checks each wavelength's refraction against Snell's law at the
Cauchy index solved independently in float64. `reference_compute_tests.cpp`
(`[dispersion]`) renders a white strip through a flint prism (pbrt-v4's
`glass-F11`, `n_d` 1.784743 and `V_d` 25.7) with a 25° apex under orthographic rays.
It compares each column with the analytic sensor-weighted spectral integral of the
two interfaces' Fresnel transmittance over the wavelengths that land on the strip,
within four standard errors plus 0.01. The columns sweep from violet to red, red and
blue differing by more than 0.1. A nondispersive control shows no tint, and CPU and
GPU agree within one sample's contribution. `wave_scene_graph_tests.cpp`
(`[dispersion]`) renders the same prism with the template.

`shaders/dielectric.slang` is the GPU twin of `src/reference_dielectric.cpp`.
The CPU sampler is checked against an independent float64 Fresnel/Snell oracle,
total internal reflection, the thin-slab series, index-matched pass-through and
rejected inputs. Both tracers measure an emitter seen through a slab and a thin
pane against the analytic transmitted fractions `T^2 (1 + R^2 + R^4)` (depth six)
and `(1 - R) / (1 + R)`, and the raw CPU/GPU parity scene adds a glass sphere and
a thin pane.

Thanks to Matt Pharr, Wenzel Jakob and Greg Humphreys,
[*Physically Based Rendering*, fourth edition, §9.3 and §9.5](https://pbr-book.org/4ed/Reflection_Models/Dielectric_BSDF),
and pbrt-v4 revision `b0bdf461ba5dd6504b70ebf0932acc0fe7aa744f`
(`DielectricBxDF`, `ThinDielectricBxDF`, `FrDielectric`, `Refract`; Apache-2.0,
`third_party/pbrt/LICENSE.txt`), for the adapted smooth dielectric estimators and
the specular-bounce MIS convention of §13.4.

### Thin-lens camera rays

`ReferenceCaptureDescription::Lens` gives a perspective capture an ideal thin lens.
`ReferenceThinLens` holds the aperture diameter and focus distance in world units and
the aperture's shape. `GameplayCamera`'s
[`CameraOptics`](camera-systems.md#physical-camera-model) supplies the same values from a
focal length and an f-number. A zero diameter, the default, is the pinhole camera and
leaves its rays, random dimensions and image unchanged.

Each camera ray takes the pinhole ray of its film point, finds where that ray meets the
plane of focus, and leaves a uniformly sampled point of the aperture towards it. The
aperture point uses two dedicated random dimensions. The aperture is a disk or a regular
polygon of 3 to 32 blades from FoundationMath's
[aperture sampler](../modules/foundation/math.md#aperture-sampling). The near and far
planes keep their depths for every ray. A pixel is therefore the mean radiance over its
footprint and the aperture. Opening the aperture changes defocus alone: the reference has
no exposure, vignetting, distortion or diffraction in this lens.

The CPU oracle, GPU compute and native ray queries share the integral, and strand captures
use the same camera rays. Changing the lens restarts accumulation. A positive aperture is rejected with an orthographic camera or
fixed probe rays. `CenterRays` removes pixel jitter and still samples the aperture. The
raw capture [records the lens](#reference-workflow-and-frozen-profile).

Evidence, on lavapipe: `reference_compute_tests.cpp` (`[thin-lens]`) compares raw CPU and
GPU means for a circular lens focused in front of the scene and for a rotated five-blade
lens focused at infinity. It also measures how far a small emitter spreads when it is out
of focus. The spread and total energy on both paths match the predicted circle of
confusion within 10%, about five times the sampling error.
`reference_strand_capture_tests.cpp` compares the two paths for a strand in and out of
focus. Physical adapters are
[gap rows](../development/gpu-coverage-ledger.md#ledger).

![Five dark strands at 1.1, 1.5, 2, 3 and 5 world units, left to right. The pinhole image is sharp everywhere. Focusing at 2 units keeps only the middle strand sharp on the CPU oracle and on the GPU path tracer. Focusing at 5 units moves the sharp strand to the far right](../assets/renderer/thin-lens-strands.png)

The strands above use a six-blade aperture 0.18 units wide. The CPU images are 320 × 180
with 64 samples per pixel. The GPU image, from lavapipe, is 160 × 90 with 16 samples. It
differs from a CPU image with the same settings by at most 0.00013 in linear radiance.

Thanks to Matt Pharr, Wenzel Jakob and Greg Humphreys,
[*Physically Based Rendering*, fourth edition, §5.2.3](https://pbr-book.org/4ed/Cameras_and_Film/Projective_Camera_Models#TheThinLensModelandDepthofField),
for the aperture and focus-plane construction.

### Homogeneous absorbing medium reference

RT1's first participating-media profile is one bounded homogeneous absorber.
`ReferenceCaptureDescription::MediumOrNull` borrows a
`ReferenceMediumDescription`: world-space boundary triangles (at most
`MAX_REFERENCE_MEDIUM_TRIANGLES`, 4096) and a linear RGB absorption coefficient
per world metre, finite and at most `MAX_MEDIUM_ABSORPTION_PER_WORLD` (10000).
Begin and Update copy it, and it joins the integral key, the scene fingerprint
and the raw capture. A null medium is vacuum and leaves every earlier capture
bit for bit. An optional scattering coefficient adds
[single scattering](#homogeneous-single-scattering-medium-reference). Multiple
scattering, emission, density grids and overlapping or nested media are outside
this profile and are the follow-up work of the participating-media plan.

The boundary is pbrt-v4's invisible `interface`: it neither scatters nor occludes,
and it is not part of the snapshot, so raster, GPU preview and render-graph passes
never see it. It must be closed and consistently oriented, with its oriented front
side (counterclockwise corners) facing the outside. Admission sorts the directed
edges and requires every edge to appear once with its reverse once, on
bit-identical corners. Disjoint closed pieces form one medium. Admission rejects an
open, nonmanifold or inconsistently wound boundary, degenerate corners, corners
beyond `MAX_REFERENCE_MEDIUM_COORDINATE_WORLD` (1,000,000 m) and invalid absorption
with `InvalidDescription`.

Both tracers follow every camera, continuation and light-visibility segment through
the boundary's ordered crossings. A crossing against the outward normal enters the
medium and one along it leaves. The inside count at the camera follows from every
crossing of its primary ray, so a pinhole or orthographic origin inside the medium
needs no extra input. Each path carries the count at its current vertex. Shadow rays
start with the receiver's count and need no traversal change, because the boundary
does not occlude. With crossing signs `s_i` at distances `t_i` inside a segment of
length `L`, the length inside is `w(L) L - Σ s_i t_i`, where `w(L)` is the count at
the segment end. That form keeps float32 accuracy on long escaping segments. Each
segment multiplies the path throughput, or the pending light contribution, by
`exp(-σ_a · inside)` per channel, applied before the emission it reaches. A count
outside {0, 1} fails the path with `ReferenceFailure::InvalidMediumCrossing`
(GPU failure code 18) instead of guessing. Overlapping media and a ray through an
unresolved boundary edge produce such a count.

Each crossing uses the float32 watertight edge test of the BVH traversal, in its
canonical vertex order. A tie rule decides exactly zero edge functions: the
triangle that traverses the shared edge in the edge's lexicographic direction
class keeps the hit when its winding agrees. Exactly one of the triangles meeting
at an edge then counts a ray through it, as rasterization's top-left rule assigns
shared edges. Center rays through box-face diagonals exercise this rule. The CPU
oracle (`reference_medium.cpp`) and the GPU kernel
(`shaders/reference_medium.slang`) repeat the same float32 arithmetic in the same
triangle order. The CPU evaluates `exp` in float64 and rounds the result. Every
segment tests every boundary triangle, so cost grows linearly with the boundary.
The GPU kernel reads the medium after the packed scene words, at the offset and
triangle count in `Parameters.Tile.yz`: two header words, the absorption and then
the scattering coefficient with the phase model in `w`, before the boundary corners.

Supported traversals are `CpuOracle` and `GpuCompute`. `NativeQueries`, the GPU
preview and the optical combinations outside
[Polarized medium scattering in optical captures](#polarized-medium-scattering-in-optical-captures)
report `Unsupported` for a capture with a medium, so an application selects one of
the two supported paths
explicitly; there is no fallback. Every `ReferenceLightSampling` mode is
supported, because transmittance only scales the visibility of each light sample.
`EncodeReferenceHdr` sets LUHDR flag 512 and writes the absorption at bytes
184–195, the boundary triangle count at byte 196, the scattering coefficient at
bytes 200–211 and the phase model at bytes 212–215 (0 `Isotropic`, 1 `Rayleigh`).
Earlier files and absorbing media leave the scattering coefficient zero, and
files written before the phase models leave the phase zero.
`scripts/reference-hdr` validates them and records `medium` in its manifest.

Cooked scenes carry the medium as a LUSCN v12 `MediumInterface` material whose
objects are the boundary, and the authored source as a
[`medium_interface` material](scene-source-format.md#medium-interface). The
[installed-SDK reference-scene sample](../examples/reference-scene.md#absorbing-medium-capture)
turns those objects into the capture's medium. The Editor authors a medium as a
World's [Absorbing Medium](../development/editor-workspace.md#absorbing-media) box,
whose extraction generates the closed boundary for **Reference…** captures.

**Evidence.** On Apple M5 Metal (macOS 26.6, debug build), the `[medium]` cases of
the [renderer test](../../modules/graphics/renderer/tests/reference_compute_tests.cpp)
capture 16×16-pixel matched scenes with both implementations:

- **Different segment lengths and RGB coefficients.** Orthographic center rays
  see an emitter through 1 m or 0.25 m of absorber with `σ_a = (0.5, 1, 2)`.
  Each pixel's emission matches `L_e exp(-σ_a d)` within a relative 1e-4 plus
  1e-7. The extended fixture also checks a ray through 0.25 m of absorber,
  0.5 m of vacuum and another 0.75 m of absorber. It must match the solid
  1 m control even when the farther box comes first in the triangle list.
- **Vacuum.** Zero absorption, and no medium at all, both reproduce the
  unattenuated emitter bit for bit on both implementations.
- **Camera inside the medium.** Orthographic origins inside a box match
  `exp(-3 σ_a)`. A jittered pinhole inside it stays within the analytic range set
  by its field of view.
- **Light paths.** A point light lights a Lambertian wall through a slab that the
  camera rays also cross. Next-event estimation matches the closed form with both
  attenuations, and also with zero absorption. With an opaque blocker, the wall's
  shadowed pixels are exactly zero.
- **Admission and failures.** Open, inconsistently wound, empty and oversized
  boundaries and invalid absorption are rejected. A medium change replaces the
  integral. Two nested boxes fail both implementations with
  `InvalidMediumCrossing` before any sample commits.

The largest RGB distance between CPU and GPU means is zero in every case. Closest
and visibility query counts and scene fingerprints are equal. Vulkan and WebGPU
compile the kernel, but their pixel parity is unqualified.

Thanks to Julian Fong, Magnus Wrenninge, Christopher Kulla and Ralf Habel,
[*Production Volume Rendering*, SIGGRAPH 2017 course, §§2.3.1, 3.2 and 3.4](https://doi.org/10.1145/3084873.3084907),
for the closed-form homogeneous transmittance and for transmittance accumulated over
ordered boundary crossings.

### Homogeneous single-scattering medium reference

`ReferenceMediumDescription::ScatteringPerWorld` gives the
[homogeneous medium](#homogeneous-absorbing-medium-reference) a linear RGB
scattering coefficient per world metre, finite and at most
`MAX_REFERENCE_MEDIUM_SCATTERING_PER_WORLD` (10000). Transmittance then uses the
extinction `σ_t = σ_a + σ_s` on every segment. A zero coefficient keeps every
absorbing capture bit for bit: the same samples, queries and scene fingerprint.

The declared integral is first-order (single) scattering with the normalized
phase function of `ReferenceMediumDescription::Phase`, after the first-order
integrators of
[Fong et al., *Production Volume Rendering*, SIGGRAPH 2017 course](https://doi.org/10.1145/3084873.3084907).
Each camera and continuation segment through the medium draws one event:

- **Distance.** The event is uniform in distance over the segment's span from
  its first boundary crossing to its last. The span starts at the origin when the
  origin is inside, and ends at the segment end when that is inside. The density
  is `1 / span`. An event in a gap between two disjoint pieces adds nothing.
- **Estimate.** The event weighs the path throughput by the transmittance to it,
  `σ_s` and the span, and each light sample by the phase function at the angle
  between the light's propagation and the path's. `Isotropic` (the default) is
  `1 / (4π)`; `Rayleigh` is `3 (1 + cos² θ) / (16π)`. Next-event estimation then draws one light
  sample with the vertex light selection, and, under `SeparateDirectional`, one
  more directional sample. The resampled modes draw emissive triangles from the
  power CDF at a medium event, because their resampling needs a surface receiver.
- **Visibility.** The shadow ray starts at the event itself, without an offset.
  The event's inside count follows from every crossing of the light ray. Surfaces
  occlude it, and the medium attenuates it up to the light.
- **Buckets.** An event on the primary segment adds to `Direct`, and later events
  add to `Indirect`.
- **Excluded.** Paths never continue from a medium event, so multiple scattering
  is excluded from the declared integral. There is no MIS: the phase function is
  never sampled, so light sampling is the only technique.

A path's medium events use their own random dimensions,
`LUDUS_REFERENCE_MEDIUM_FIRST_DIMENSION` plus eight per depth (distance,
selection, emitter, two incident draws, two disk draws and the directional
selection). Adding scattering therefore leaves every surface draw unchanged.

The CPU oracle (`QueueMediumScattering` in `reference_path.cpp`) queues the
shadows with the vertex's other visibility rays. The GPU kernel
(`TraceMediumScattering` in `renderer_reference_transport.luslh`, repeated in the
Slang differential oracle) traces them in the same order. Both skip a shadow whose
contribution is zero, so their visibility query counts agree. Shared span and
attenuation arithmetic lives in `reference_medium.cpp` and
`shaders/reference_medium.slang`. The supported traversals are those of the
absorbing profile. The Editor's Absorbing Medium box and the LUSCN medium
interface do not author scattering. Optical captures support the medium as
[Polarized medium scattering in optical captures](#polarized-medium-scattering-in-optical-captures)
describes.

**Evidence.** On Apple M5 Metal (macOS 26.6, debug build), the `[medium]` cases of
the [renderer test](../../modules/graphics/renderer/tests/reference_compute_tests.cpp)
capture 16×16 orthographic center-ray images with both implementations.
The medium has `σ_a = (0.2, 0.4, 0.1)` and `σ_s = (0.5, 0.3, 0.8)`, under a
directional light of irradiance 2. Each statistical case captures 12 seeds
(1395–1406) of 8 samples per pixel. Every capture checks CPU/GPU parity, with
equal closest and visibility query counts and per-pixel radiance within 1e-5.
Each pixel's seed mean on each implementation then matches the expected
`Direct` value within five standard errors of that mean plus a relative 1e-4.

- **Zero scattering.** An explicit zero coefficient reproduces the absorbing
  capture bit for bit, with equal queries and fingerprint. A positive coefficient
  changes the fingerprint and adds visibility queries.
- **Constant total distance and the camera-side control.** In a one-metre slab lit
  from behind, every event's camera and light paths cross the slab once. The
  estimate `σ_s E D exp(-σ_t D) / (4π)` then has zero variance, with
  `UniformArea` and `SeparateDirectional`. Lit from the camera side, the attenuating
  distance varies with the event, and the closed form is
  `σ_s E (1 - exp(-2 σ_t D)) / (8π σ_t)`.
- **Illuminated length.** Light arrives 60° off axis past a black half plane that
  no camera ray reaches. Each ray's lit interval follows from a ray/plane
  intersection, as in
  [Max, *Atmospheric Illumination and Shadows*, SIGGRAPH ’86](https://doi.org/10.1145/15886.15899).
  The image spans fully shadowed, partly shadowed and fully lit rays. Moving the
  blocker edge from x = −1.5 to −1.8 m changes the lit length as the closed form
  predicts. The emitter behind the slab keeps its `exp(-σ_t D)` background
  transmission.
- **Finite box.** Sheared orthographic rays cross a box obliquely, one box
  holding the camera origins. Light leaves each event through a side face or the
  near face, as in the finite-box scene of
  [Velinov and Mitchell, TVCG 29(7), I3D ’22](https://farpeek.com/TVCGBoxMedium.pdf).
  Composite Simpson quadrature, split where the exit face changes, gives the
  expected values.
- **Emissive triangles and the environment.** An emissive quad and a constant
  environment light the slab under `UniformArea`, `ResampledProjectedSolidAngle`
  and `SeparateDirectional`, with matched CPU and GPU images.
- **Mutation.** Scaling the CPU phase function by 1.01 fails both the closed-form
  and the parity checks.

**Error per GPU second.** The hidden `[.medium-baseline]` case is the baseline
for later light-distance proposals. It captures the camera-side slab on the GPU
after a warm-up and reports the RMS relative error of the 16×16 `Direct` image
against the closed form. The time is the capture's wall clock, including
submission and readback. On Apple M5 Metal (debug build, seed 1369):

| Samples per pixel | RMS relative error | Seconds | 1 / (error² · seconds) |
| ---: | ---: | ---: | ---: |
| 16 | 0.118 | 0.084 | 860 |
| 64 | 0.061 | 0.290 | 937 |
| 256 | 0.026 | 1.124 | 1285 |

Efficiency rises with the sample count because fixed per-capture costs shrink
relative to sampling. A proposal that samples distance toward the light
must beat these values at equal samples per pixel.

The conditional sections of issue #1395 remain future work: punctual-light
analytic solutions (Pegoraro et al., EGSR ’10), equiangular and product distance
sampling (Kulla and Fajardo, EGSR ’12; Villeneuve et al., EGSR ’21), and the
closed-form box difference estimator (Velinov and Mitchell, TVCG 29(7)). They
need a punctual-light profile or a qualified variance comparison first.

### Polarized medium scattering in optical captures

An optical capture (`OpticalWavelengthWorld > 0`) carries the
[single-scattering medium](#homogeneous-single-scattering-medium-reference) for
monochromatic camera subpaths with `Classical` light sampling through the
`AngularSpectrum` operator, on `CpuOracle` and `GpuCompute` (issue #2958). Every
other optical combination with a medium reports `Unsupported`: edge diffraction
operators, the visible spectrum, bidirectional subpaths and wave-aware light
sampling.

- **Connections.** A medium event ends coherence as a rough vertex does. Its light
  sample connects optically, through `EvaluateOpticalLightConnection` or the
  distant connection with the next-event coherence dimensions. The medium attenuates
  the connection along its straight segment. A surface vertex's optical light
  connection is attenuated in the same way, so absorbing media now also work in
  optical captures.
- **Polarization.** A polarimetric capture scatters the path's measurement
  covector through the phase matrix of the event's `WavePhaseModel`, the
  [declared Mueller matrix](../development/polarimetric-wave-tracing.md#phase-matrices-of-volume-events)
  in the s/p frames of the plane that holds the light's propagation and the path's.
  It then measures the light, with its polarizer, as at a surface vertex.
  `Isotropic` is the `Depolarizing` model, and `Rayleigh` the `Rayleigh` model. The
  scalar phase function stays in the throughput, so a scalar capture with a
  `Rayleigh` medium estimates its phase function without the matrix.
- **GPU.** The second medium header word's `w` holds the phase model.
  `GetMediumPhaseModel` in `shaders/reference_medium.slang` reads it, and
  `TraceMediumLight` evaluates the phase, the matrix and the optical connection in
  the order of the CPU oracle's `QueueMediumLight` and `QueueMediumShadow`. The
  scene fingerprint names the phase only for a scattering `Rayleigh` medium, so
  every isotropic capture keeps its fingerprint.

Skin subsurface scattering stays rejected for optical captures. Its diffusion
profile and Lambertian exit have no individual volume events for a phase matrix to
act on; issue #3525 tracks admitting skin to optical captures.

**Evidence.** On Apple M5 Metal (debug build), with the slab, coefficients and
12 × 8 samples per pixel of the
[single-scattering evidence](#homogeneous-single-scattering-medium-reference)
under a directional light at `α` = 30° and 60° from the slab normal, every capture
checks CPU/GPU parity (equal query counts, per-pixel radiance within 1e-5). Each
pixel's seed mean on each implementation matches its closed form within five
standard errors plus a relative 1e-4. With `μ = −cos α` and
`J = (1 − e^(−σ_t D (1 + 1/cos α))) / (σ_t (1 + 1/cos α))`:

- **Rayleigh in RGB.** `Direct = σ_s E · 3 (1 + μ²) / (16π) · J`. The phase changes
  the fingerprint.
- **Rayleigh degree of polarization.** Following Strutt (1871) and Chandrasekhar,
  *Radiative Transfer* (1950), section 17, an analyzer across the scattering plane
  reads `σ_s E · 3 / (16π) · J` and one in the plane `σ_s E · 3 μ² / (16π) · J`. The
  matched captures' per-pixel degree of polarization equals `(1 − μ²)/(1 + μ²)`
  within 1e-4 on both implementations. A CPU mutation that skips the Rayleigh matrix
  fails 2,242 of these checks.
- **Depolarizing control.** A scalar optical capture of the isotropic medium matches
  the isotropic closed form. Its polarimetric capture reproduces it bit for bit
  without an analyzer, and gives exactly half with an analyzer along x or y.
- **Kernel size.** The changes reach only the RT1 reference kernels, not the
  render-graph ray kernels and their 2 MiB artifact cap, and add no `[noinline]`.
  Compiled to SPIR-V with the build's own commands, `renderer_reference` grows from
  2,522,480 to 2,523,380 bytes and `renderer_reference_optical` from 8,648,116 to
  8,682,144 bytes (+0.39%).

### Reference skin subsurface scattering

A [`skin` material](scene-source-format.md#skin) with a positive scattering
distance carries light below its surface in the `CpuOracle` and `GpuCompute`
reference tracers. Both implement the same estimator in the same change: the CPU
oracle in `reference_subsurface.cpp` (its exit probes in `reference_scene.cpp`)
and the GPU kernels in `shaders/reference_subsurface.slang`, which the LUSL
recipe and its Slang differential oracle share. Path transport, shading and
accumulation stay on the device.

**Declared integral.** Outgoing radiance at a front-facing skin point `x_o` is the
surface lobes plus

```text
L_d(x_o, w_o) = ∫_A Σ_c A_c S_c(x_o, x_i) R_c(|x_i - x_o|) ∫ (1 - F(w_o', w_i)) / π L_i(x_i, w_i) cos θ_i dw_i dA(x_i)
```

over the connected skin region `A` of `x_o`, per RGB channel `c`:

- `R_c` is Per H. Christensen and Brent Burley's normalized diffusion profile,
  `(e^(−r/d) + e^(−r/(3d))) / (8πdr)`, with the channel's authored scattering
  distance `d` in world metres
  ([technical memo 15-04](https://www.seanet.com/~myandper/abstract/memo1504.htm)),
  truncated at `20d` and renormalized by the energy it keeps there, 0.99905.
  `r` is the world-space distance between the points.
- `A_c` is the base colour at `x_o`, texture and vertex colour included.
- `S_c` allocates the diffuse budget between the two sides of a locally planar
  thin feature. See [Finite-slab correction](#finite-slab-correction).
- The surface lobes at `x_o` are the metallic/roughness dielectric's specular
  lobe (and, with `MultipleScatteringGgx`, its compensation), plus the diffuse
  lobe of every channel whose distance is zero.
- The exit lobe is white Lambertian, scaled by the metallic/roughness diffuse
  term's Fresnel transmission `1 − F` (Schlick, reflectance 0.04, at the half
  vector). `w_o'` is the entry view rotated into the exit's frame by the
  smallest rotation between the two oriented geometric normals, or a half turn
  about the entry frame's first tangent when they are opposed, so a flat region
  keeps the metallic/roughness term and a thin slab's far side transmits.

A zero distance is the metallic/roughness material: the same fingerprint,
random addresses and pixels. As the distance shrinks, the profile approaches a
delta and the skin's flat-surface radiance approaches that material's.

**Region.** Triangles of one positive-distance skin instance that share a
bit-identical corner position, transitively, form one region; its identity is the
lowest triangle index (`BuildReferenceSubsurfaceRegions`). Light never crosses to
another instance or to a disconnected piece of the same mesh, even when they
touch. UV seams with duplicated vertices stay connected. Masked opacity does not
limit the probes.

**Sampling and densities.** With probability 0.5 a skin vertex scatters below
its surface; otherwise its surface lobes scatter at `x_o`. Each event divides its
throughput by its probability. The subsurface event follows Alan King,
Christopher Kulla, Alejandro Conty and Marcos Fajardo,
[*BSSRDF Importance Sampling*](https://doi.org/10.1145/2504459.2504520)
(SIGGRAPH 2013 Talks), and the probe of pbrt-v3, section 15.4:

1. Choose the frame's normal (probability 0.5) or one of its tangents (0.25
   each), a channel uniformly among the positive distances, and a radius from
   that channel's truncated radial density. The density is an exact mixture of
   two exponentials (weights 1/4 and 3/4, decay lengths `d` and `3d`), so the
   radius is inverted in closed form. The angle is uniform.
2. Trace the chord through the disk point along the axis, inside the sphere of
   the largest truncation radius, and count the region's hits in BVH order.
   Choose one uniformly; no hit ends the path as a null sample.
3. The exit's area density sums, over the three axes, the axis probability
   times `|n_i · axis|` times the mean of the channels' truncated profiles at the
   exit's radial distance about that axis, divided by the number of region hits
   on that axis's own chord through the exit. Ludus counts each axis's chord;
   pbrt-v3 reuses the sampled axis's count. The result is the exact one-sample
   balance heuristic.
4. The continuation weight is `A_c S_c(x_o, x_i) R_c(r) / p_A(x_i)` per channel. The exit
   then lights the path with next-event estimation and continues with cosine
   sampling, at the same depth: the entry-to-exit transport is part of one
   scattering event.

The event draws its eight dimensions from
`LUDUS_REFERENCE_SUBSURFACE_FIRST_DIMENSION + 8 * depth`
(`renderer_reference_layout.h`), after every light-vertex dimension; next-event
estimation and the continuation at the exit use the depth's ordinary bounce
dimensions. A probe stack overflow fails the path with
`TraversalCapacityExceeded`; nonfinite densities or weights fail it with
`InvalidBsdfSample` or `InvalidThroughput`. Probe traversals are not counted in
`ClosestQueries`.

**GPU layout.** The reference kernel reads the subsurface block after the
packed scene words, at the one-based word offset in `BoundsMinimumWorld.w`: one
word per instance with its distance, then four region identities per word. The
kernels call the same probe walk as `ray_bvh_traversal.slang`'s, without
closest-hit culling, so both implementations visit hits in the same order.

**Profiles.** Positive-distance skin requires `CpuOracle` or `GpuCompute`, the
`UniformArea` or `SeparateDirectional` light estimators, no medium and no optical
wavelength. `NativeQueries`, the resampled estimators, a medium and a positive
`OpticalWavelengthWorld` report `Unsupported`; there is no fallback. GPU previews
and render-graph ray scenes shade skin as its surface lobes, like the forward
raster profiles. A back-facing skin hit scatters by its surface lobes.

**Limits.** The finite-slab correction assumes the neighbourhood is locally flat.
Curvature, grazing rays, folds, open seams and varying thickness can depart
from that slab integral. A region still uses the original Euclidean profile
for lateral spread. The model omits a ballistic lobe, angle-dependent medium
scattering and refraction, and material parameters for separate volume
absorption and scattering.

#### Finite-slab correction

At each sampled skin entry, an inward geometric-normal segment queries the
nearest triangle of the same subsurface region. It ignores distances below
`0.0001d_max`. A boundary with an outward normal within 60° of the segment
direction supplies thickness `t`. An exit behind the entry plane whose normal
opposes the entry normal is a transmitted exit. Without a qualifying boundary,
the reflecting side keeps the half-space profile and the transmitted weight
is zero. The measurement consumes no random dimensions and the original probe
density stays in the denominator.

The fit uses effective optical depth `τ = 8t/d_max`, where `d_max` is the
largest authored channel distance. For the slab fixture this yields the
comparator's 200 m⁻¹ extinction.

**Meaning of base colour.** Base colour `A` is the diffuse albedo of a
half-space at every thickness. The comparator medium of a channel is the
homogeneous, isotropic, index-matched one whose half-space has the same axial
radiance as Ludus's diffuse at normal incidence:

```text
α H(1)² / 8 = 0.96 A
```

`α` is the medium's single-scattering albedo, `H` is Chandrasekhar's function
for that albedo and 0.96 is the exit lobe's normal-incidence Fresnel
transmission. Base colours 0.27, 0.40, 0.53 and 0.79 stand for `α` = 0.8, 0.9,
0.95 and 0.99. The [narrow-spot study](#narrow-spot-reflection-study) matches
the half-space's total reflected power instead, `A = 1 − sqrt(1 − α) H(1)`.
A Lambertian exit cannot match both quantities, because the medium's exit
radiance varies with angle. The slab fixtures measure axial radiance, so this
fit matches that.

**Fit.** `s = sqrt(1 − α)` comes from `A` in closed form through
Hapke's rational approximation of `H`. The two fractions are in units of `A`:

```text
k = min(1, s sqrt(3 − s² (4.1 − 2.905 s²)))      decay rate per optical depth
g = exp(−5.204 s)                                light returned by both faces
q = exp(−kτ) / (1 − g exp(−2kτ))                 light crossing the slab
d = 0.05 + (1 − k)(0.808 − 0.309k)
P = k (3.452 − 1.984k + 1.131k²) / d
D = k (4.016 − 3.715k + 3.384k²)

R = 1 − D exp(−kτ) q − (1 − D/(1 − g)) exp(−(1.777 + 0.272k)τ)
T = P (q − exp(−(k + d)τ)/(1 − g))
```

`R` does not decrease with thickness and approaches one, the half-space. Both
fractions are smooth. The [calibration script](../../scripts/python/skin_slab_fit.py)
holds the comparator, the calibration cells, the refit (`--calibrate`) and the
sweep below. Its comparator doubles thin layers in 16 angles after Hansen and
Travis, so its cells carry no sampling error. It matches the random walks of the
[plane-parallel comparison](#plane-parallel-slab-comparison) at `α` 0.8, τ 1
and `α` 0.95, τ 10. The constants are empirical and describe a synthetic medium.
Characterizing human skin needs measured optical coefficients.

For a slab, the original profile integrates to one on the near face and to
`Q = 1 − CDF(t)/CDF(20d_c)` on the far face of each channel. The near-face
scale is `R` and the far-face scale is `min(Q, T)/Q`, or zero when the channel's
tail vanishes. The cap at `Q` avoids amplifying a nearly vanished channel
profile. A smooth weight returns both fractions to the half-space's between
`t/d_max` = 6 and 8, where the thickness probe ends. By then (τ = 48) the fit has
nearly arrived there itself, except for base colours close to one.

**Energy.** The two faces satisfy `A (R + T) ≤ 1`: they never return more than the
incident light. `R + T` itself may exceed one, up to 1.23 at base colour 0.8,
because a thin slab transmits light that a half-space would absorb. The bound
lowers `T` for base colours above about 0.83 at intermediate depths. There the
medium's own axial radiance, carried by two Lambertian exits, would exceed the
incident power.

**Validity range.** The sweep covers `α` ∈ {0.1, 0.3, 0.5, 0.7, 0.8, 0.9, 0.95,
0.98, 0.99} and base colours {0.85, 0.9, 0.95, 1} at τ ∈ {0.25, 0.5, 1, 2, 3, 5, 10,
15, 20, 25, 32, 64}. `α` ∈ {0.9, 0.95, 0.99} and τ ∈ {15, 20, 25} were held out of
the calibration. Errors are fit minus comparator in the radiance factor `πL/E`.
The declared tolerance is 0.0063, the paired fixture's 0.006 radiance at 3 W/m².

| Region | Largest reflected error | Largest transmitted error | Status |
| --- | ---: | ---: | --- |
| Base colour ≤ 0.79, τ ≤ 10 | +0.0028 | −0.0027 | Within tolerance |
| Base colour ≤ 0.79, 15 ≤ τ ≤ 32 | +0.0001 | +0.0010 | Within tolerance |
| Base colour ≤ 0.79, thick blend (τ = 64) | +0.0001 | −0.0001 | Within tolerance |
| The 54 held-out cells of those rows | +0.0028 | −0.0027 | Within tolerance |
| Base colour 0.85 | −0.0026 | −0.0127 (τ 5) | Transmission unreliable at τ 5 |
| Base colour 0.9 | −0.0028 | −0.0391 (τ 5) | Transmission unreliable at τ 5–10 |
| Base colour 0.95 | −0.0027 | −0.0586 (τ 5) | Transmission unreliable at τ 5–15 |
| Base colour 1 | +0.0025 | −0.0755 (τ 10) | Transmission unreliable from τ 5 |

Judge reflection at every tested base colour. Judge transmission up to base
colour 0.79. Above it, the energy bound makes the far face too dark, and the
sweep has no cell between 0.79 and 0.85. The range covers flat slabs lit and
viewed along the normal. The [sweep data](../assets/renderer/reference-skin-slab-sweep.json)
list every cell, and `scripts/python/test_skin_slab_fit.py` checks them against
the constants that the CPU oracle and the GPU kernel share.

The earlier fit read base colour as `α` below `t/d_max` = 1.25 and as the
half-space albedo from 4 on. A slab of base colour 0.8 therefore jumped from
0.26 to 0.77 in the radiance factor as it thickened. Thin features now
reflect more than under that fit. [Issue #3793](https://github.com/The-Ludus-Project/Ludus/issues/3793)
records the change. Skin studies below that name an earlier revision used the
earlier fit. Their half-space results are unaffected.

Thanks to Bruce Hapke for the closed-form `H` and its inversion:
[*Bidirectional reflectance spectroscopy: 1. Theory*, JGR 86(B4), 1981,
pp. 3039–3054](https://doi.org/10.1029/JB086iB04p03039). Ludus replaces its value at
`α` = 1 with the exact one and corrects the root. Thanks to James E. Hansen and
Larry D. Travis for the doubling method: [*Light scattering in planetary
atmospheres*, Space Science Reviews 16, 1974, pp.
527–610](https://doi.org/10.1007/BF00168069). Thanks to Craig Donner and Henrik Wann
Jensen for treating reflection and transmission jointly at finite-slab
boundaries. Their multipole model also changes the lateral profile. Ludus uses
the fitted fractions with its existing lateral kernel. [*Light Diffusion in
Multi-Layered Translucent Materials*, SIGGRAPH 2005,
§3](https://cseweb.ucsd.edu/~henrik/papers/layered/). The sweep follows the
diaphaneity diagrams of F. Lefaucher, J. R. Frisvad and M. Hébert: grid albedo and
optical depth, then compare an analytic slab model with a reference in
reflectance/transmittance space. [*Diaphaneity diagrams for analyzing the validity
range of analytic optical models*, MAM 2026, §§2–3, Fig.
2](https://www.imm.dtu.dk/~jerf/papers/diaphdiag.pdf).

#### Baseline diffusion and parity evidence

**Evidence.** On Apple M5 Metal (macOS 26.6, `macos-clang-profile`), the
`[skin][reference-compute]` cases of the
[renderer test](../../modules/graphics/renderer/tests/reference_compute_tests.cpp)
capture 64×2-pixel orthographic centre-ray images of a skin slab with base colour
(0.8, 0.6, 0.4), roughness 0.5 and distances (40, 20, 10) mm, with 256 samples
per pixel and six seeds, on both implementations:

- **Zero-scatter limit.** Zero distance reproduces the metallic/roughness
  material's pixels and fingerprint bit for bit at depth 3 under a directional
  light and an environment.
- **Spatial response.** A wall shadows the slab from a 45-degree directional
  light. Each 8-pixel bin's seed mean matches the metallic/roughness surface
  lobes plus the flat diffuse times the profile's quadrature-integrated fraction
  beyond the shadow edge, within six seed standard errors plus 0.2 % of the
  brightest bin. The same holds at a thousandth of the distances, where the image
  approaches the metallic/roughness one.
- **Regions.** A shadowed quad beside a lit one stays exactly black as a separate
  instance and as a disconnected piece of the same mesh 1 mm away; the same
  pieces sharing their edge carry light across.
- **Thin slabs.** A slab lit only from behind shows its front
  `1 − CDF(t)/CDF(20d)` of the front-lit diffuse: red 0.945 measured against
  0.940 at 5 mm, and 0.566 against 0.566 at 50 mm. Zero distance stays black.
  The profile thus transmits almost the full diffuse through a thin feature while
  still reflecting it, so the backlit-ear decision needs a dedicated
  thin-feature or energy-conserving transmission model.
- **Paired AOVs.** In a lit room with a white wall, an emitter and an environment,
  at depths 1 and 4 with `UniformArea` and `SeparateDirectional`, the CPU and GPU
  seed means of emission, direct, indirect and total radiance agree within five
  standard errors. Matched seeds agree within 3e-3 of the brightest pixel on
  average and 5e-2 at most, and their query counts within 0.1 %. A few paths in
  32768 diverge where binary32 and binary64 rounding decide a threshold, such as
  an exit at the truncation radius. The LUSL kernel and its Slang original
  commit identical pixels.
- **Admission.** The resampled estimators and a medium report `Unsupported` for
  positive-distance skin and admit zero distance. A rejected update (an
  unsupported estimator, or a dense skin grid beyond the 64 MiB CPU budget,
  `CapacityExceeded`) keeps the completed capture's revision and pixels. The
  baseline fixture did not exercise native-query rejection.

**Baseline character bust.** The editor's `[reference-compute][skin-bust]` case imports
the [engine's bust](scene-source-format.md#character-bust) with its key and fill
lights into a World, applies **Make Skin** (human skin's (1.50, 0.94, 0.57) mm),
and captures the World's presented scene through `ViewportReferenceCapture`
from the key light's side and from behind it, against the metallic/roughness
slot. On Apple M5 Metal at 96×96 pixels, depth 3:

| View | Samples | CPU/GPU mean pixel difference | Skin / metallic-roughness image luminance |
| --- | --- | --- | --- |
| Front-lit | 64 | 2.9e-7 of the brightest pixel | 1.001 |
| Front-lit | 1024 | 8.4e-7 | 0.997 |
| Backlit | 64 | 7.0e-8 | 1.076 |
| Backlit | 1024 | 1.0e-7 | 1.040 |

The CPU and GPU image totals agree within 1e-5. Front-lit, the skin moves light
along the surface and softens the shading without changing its total. Backlit,
the ear's pocket and rim and the silhouettes, dark on the metallic/roughness bust,
glow red-orange, and the image gains about 4 %. At 64 samples the skin images are
dominated by variance: half of the events scatter below the surface, and the
tangent probes of a nearly flat neighbourhood rarely hit it.

#### Surface-area integration under retessellation

The [retessellation study](../../tests/sdk_consumer/skin_retessellation/verify.py)
compares two closed 6 m × 6 m × 1 m slabs with the same skin optics as the
front-lit slab above. The 72 front triangles have equal areas in one mesh and a
10,000:1 area ratio in the other. Matching subdivisions on the side walls preserve
the closed connected region. A 64-sided aperture projects a 10 mm radius spot
from the centre of a 36 mm square emitter onto the slab. The finite emitter widens
the spot's support to 18.5 mm and the surrounding surface stays in geometric
shadow. The camera and light stay fixed across the study. The leak control moves
the slab's right edge to 39 mm from the spot centre and adds a separate patch in
the same mesh across a 1 mm gap. The dark probes are within the scattering radius
and the same probes in the connected slab see diffusion in geometric shadow.

The native Editor captures each cooked fixture through **Reference…**'s capture
pipeline with both `CpuOracle` and `GpuCompute`. It checks that the positive-distance
`Skin` slot rejects `NativeQueries`. The installed `reference_scene` app loads the
same LUSCN bytes and replays the first seed in both admitted modes. The comparison
reads complete scene-linear LUHDR, verifies the camera and profile metadata, and
compares every raw RGB pixel. The Metal check runs in the macOS native check plan.

The detector averages matched front-plane pixel cells in six radial bins out to
0.5 m and integrates RGB radiance using the cells' equal world-space areas. The
total includes surface reflection in the spot. A separate spill integral starts
at 30 mm, clear of directly lit pixel footprints. These are fixed-view reflected
energy measurements in radiance × m². Six matched seeds at 64 samples per pixel
give the standard error of each mean and of the paired differences. Retessellation
and CPU/GPU parity each use five paired standard errors plus a rounding floor.
Five paired standard errors for each energy integral must resolve a 5% change.
The measured uncertainty covers sampling of the selected diffusion integral.
The slab's finite aperture, angular viewing response, radial binning and the
diffusion model's physical limits are shared by both tessellations.

Run the study with a native Metal Editor test build, `ludus-cook`, and
[`reference_scene`](../examples/reference-scene.md) built against an installed SDK:

```sh
python3 tests/sdk_consumer/skin_retessellation/verify.py \
  --cook <build>/modules/content/scene_cook/ludus-cook \
  --editor-tests <build>/apps/editor/ludus_editor_tests \
  --sdk-capture <sdk-consumer-build>/reference_scene \
  --output out/skin-retessellation
```

Each run retains the cooked scenes, raw captures and `evidence.json` with
per-channel means, paired errors, profile admission and leak probe counts.

On physical Apple M5 Metal (macOS 26.6, Clang 23.1.3, Development),
the largest retessellation shift across the fixed-view RGB energy integrals
and spill integrals was `1.42e-8` relative. The largest relative standard
error of those paired differences was `1.87e-8`. The largest radial-bin
shift was `8.15e-10` in scene-linear radiance. CPU/Metal differences across
the energy and spill integrals stayed below `1.20e-7` relative. The absolute
estimates varied more across seeds, with standard errors of 4.2–5.6% for
total energy and 8.9–10.3% for spill.

All 24 disconnected probes were exactly black in both modes in the Editor
and the standalone SDK app. The same probes on the uniform slab received
scattered light. The installed SDK replay differed from the Editor by at most
`4e-8` of peak radiance per RGB component across the three fixtures.

Thanks to Nathan A. Carr, Jesse D. Hall and John C. Hart for the surface-area
invariant in [*GPU Algorithms for Radiosity and Subsurface Scattering*,
GH '03, §4, Eqs. 5–10 and §4.1](https://people.computing.clemson.edu/~geist/seminar/p51-carr.pdf).
The study applies it to RT1's normalized diffusion and surface queries.

#### Plane-parallel slab comparison

The baseline slab study isolates the thickness effect seen in the backlit ear.
Both slabs use base colour (0.8, 0.6, 0.4), roughness 0.5 and scattering
distances (40, 20, 10) mm. The 5 mm and 50 mm boxes differ only in thickness.
The camera views the central face at normal incidence. Each capture uses one
directional light normal to the faces, with RGB irradiance (3, 3, 3), a
black environment and a maximum path depth of one. Front lighting measures
reflection and rear lighting measures transmission at the same camera. Each
box extends 3 m either side of its centre, beyond the 0.8 m maximum profile
radius from any camera sample. The black opaque metallic/roughness control isolates the front
dielectric lobe, which is subtracted from the front-lit result. The
zero-distance skin control uses the original base colour and returns the
expected front diffuse. Both controls give exactly zero in the rear-lit view.

The independent comparator uses a laterally infinite homogeneous slab with
index-matched, non-reflecting interfaces and vacuum outside except for the
incident beam. Extinction is 200 m⁻¹ in each channel, giving optical depths
of 1 and 10. Scattering is isotropic, with single-scattering albedos (0.8,
0.6, 0.4) and absorption coefficients (40, 80, 120) m⁻¹. These are declared
synthetic coefficients. Ludus authors a surface base colour and diffusion
distances here, which do not uniquely determine volume coefficients. The
comparison includes the effect of the chosen optical parameters and boundary
conditions. This baseline reads base colour as the single-scattering albedo. The
[current fit](#finite-slab-correction) reads it as the half-space's diffuse
albedo and compares with the matching medium instead. The Ludus diffuse retains its normal-incidence dielectric factor
of 0.96.

The comparator launches 1,048,576 normally incident walks per thickness and
channel. It samples exponentially distributed free paths, then absorbs or
scatters at each collision. Each scattering event scores the phase density
times the uncollided escape probability toward each axial detector. The
detectors integrate over the laterally uniform slab and report scene-linear
radiance in the normal direction. Swapping the illuminated face and keeping
the camera fixed gives the same transmission by slab symmetry. First-scatter
radiance is checked against the closed forms for reflection and transmission.
Pure absorption gives zero scattered radiance at both thicknesses. Ballistic
transmission is a collimated term with irradiance fraction `exp(−τ)`, about
0.368 and 0.0000454 at these optical depths. The scattered radiance reported
here excludes that analytic term. The scattering-order formulation and
random walk follow Pat Hanrahan and Wolfgang Krueger, SIGGRAPH ’93, §§5–6,
pp. 169–171. [*Reflection from Layered Surfaces due to Subsurface Scattering*](https://www.cs.cornell.edu/courses/cs667/2004sp/readings/hanrahan-krueger.pdf)

On Apple M5 Metal (macOS 26.6), the CPU oracle and GPU-compute captures
used the same six seeds at 256 samples per pixel over 64×2 orthographic centre
rays. Each entry is a raw scene-linear radiance mean ± one standard error
(across seed means for Ludus and individual walks for the comparator).
The signed model errors Δ are the Ludus means minus the comparator mean.

| Thickness | Lighting and signal | Channel | Plane-parallel | CPU diffusion | GPU diffusion | Δ CPU / Δ GPU |
| --- | --- | --- | ---: | ---: | ---: | ---: |
| 5 mm | Front, reflected | R | 0.157392 ± 0.000217 | 0.74179 ± 0.00665 | 0.741777 ± 0.00665 | +0.584399 / +0.584386 |
| 5 mm | Front, reflected | G | 0.0958913 ± 0.000154 | 0.555167 ± 0.00501 | 0.555147 ± 0.00501 | +0.459275 / +0.459256 |
| 5 mm | Front, reflected | B | 0.0539235 ± 0.000107 | 0.368634 ± 0.00308 | 0.368608 ± 0.00309 | +0.31471 / +0.314685 |
| 5 mm | Rear, transmitted | R | 0.141431 ± 0.000204 | 0.693181 ± 0.004 | 0.693181 ± 0.004 | +0.551751 / +0.551751 |
| 5 mm | Rear, transmitted | G | 0.0848589 ± 0.000141 | 0.491035 ± 0.00331 | 0.491035 ± 0.00331 | +0.406176 / +0.406176 |
| 5 mm | Rear, transmitted | B | 0.0469029 ± 9.55e-05 | 0.293095 ± 0.00217 | 0.293095 ± 0.00217 | +0.246192 / +0.246192 |
| 50 mm | Front, reflected | R | 0.243619 ± 0.000261 | 0.74179 ± 0.00665 | 0.741777 ± 0.00665 | +0.498171 / +0.498158 |
| 50 mm | Front, reflected | G | 0.127485 ± 0.000167 | 0.555167 ± 0.00501 | 0.555147 ± 0.00501 | +0.427682 / +0.427663 |
| 50 mm | Front, reflected | B | 0.066565 ± 0.000111 | 0.368634 ± 0.00308 | 0.368608 ± 0.00309 | +0.302069 / +0.302043 |
| 50 mm | Rear, transmitted | R | 0.00175524 ± 2.17e-05 | 0.415244 ± 0.00267 | 0.415244 ± 0.00267 | +0.413489 / +0.413489 |
| 50 mm | Rear, transmitted | G | 0.000315758 ± 6.19e-06 | 0.190084 ± 0.00127 | 0.190084 ± 0.00127 | +0.189769 / +0.189769 |
| 50 mm | Rear, transmitted | B | 0.000101954 ± 2.58e-06 | 0.0523708 ± 0.000364 | 0.0523708 ± 0.000364 | +0.0522689 / +0.0522689 |

The CPU and GPU means differ by at most about 2.6e-5 scene-linear radiance units.
The fixture also checks raw pixel and AOV parity at the tolerances above.
The comparator reflects more as the slab thickens. Its red transmission
falls by a factor of 81, versus 1.67 for normalized diffusion.
The signed errors exceed six combined standard errors in every channel
and measurement.

Run the fixture with
`ctest --test-dir <build> -V -R "Reference skin slab reflection and transmission"`.
Its output includes the means, the two sampling errors and the signed
model differences.

**Backlit-ear decision.** For the selected slab material, a thin-feature model
must reduce far-side diffuse transmission as optical thickness grows and
share its energy budget with front reflection. The baseline profile keeps the
full half-space reflection even when it sends substantial diffuse light to
the opposite face. The 4% backlit bust brightening therefore leaves the ear's
true transmitted amount unresolved. Use the slab comparison for the controlled
thickness trend and calibrate the optical coefficients and interfaces before
using absolute values as skin targets. Validate the hemispherical energy budget
and recapture the authored ear for the visual decision.

#### Nearest-exit sampling on the slab

[Study #2548](https://github.com/The-Ludus-Project/Ludus/issues/2548) asks whether
biasing a walk toward escape makes the independent comparator cheaper. The
baseline transmission gap motivated the finite-slab correction measured below.
This experiment changes only the sampling of the offline control.

Use the plane-parallel geometry, extinction, boundary and 3 W/m² axial beam
above. Raise the single-scattering albedo to 0.95 in **all** trials to stress
long walks (190 m⁻¹ scattering, 10 m⁻¹ absorption). Keep the detector at the
front. By reciprocity, launch along its inward normal and score normal
illumination from either face. Depth `z` runs from 0 to optical thickness
`τ`. The 50 mm front-lit case targets reflection and the 5 mm backlit case
targets transmission. The 25 mm backlit stress case conditions the first
collision on `z < τ/2`, so the nearest exit always points away from the useful
light at that collision. Its two means are conditional. They cannot be
compared directly with the full 25 mm capture.

**Proposal and score.** Draw independent uniform variates. The first flight is
normal with depth `−log(1−u)`. For the conditional case use
`−log(1−u(1−exp(−τ/2)))` under both laws. At each interior collision, absorb
with probability 0.05. On scattering, add
`3 w (exp(−z), exp(z−τ)) / (4π)` to the reflected and transmitted axial
radiance before choosing the next direction. Start with `w = 1`. These
next-event estimates exclude the ballistic beam.

- The ordinary walk samples a uniform sphere. The guided walk reselects
  the nearest face at every scatter (front on a tie), chooses its hemisphere
  with probability 0.6 and the opposite one with probability 0.4. Within
  each, the absolute normal cosine is uniform on [0, 1] and azimuth is
  uniform on [0, 2π). The slab integrates out azimuth. For hemisphere
  probability `p`, the solid-angle density is `p/(2π)`. Multiply `w` by
  `1/(2p)` for the continuation. Ordinary sampling has `p = 0.5`.
- Both laws sample independent optical lengths with density `exp(−s)`
  for `s ≥ 0`. Advance by signed cosine times length. Reaching either
  plane terminates the path, with no internal reflection or extra score.
  The flight likelihood ratio is one for both collisions and the entire
  escape tail `exp(−distance to boundary)` along the ray. Absorption also
  cancels. There is no weight clamp or depth cutoff.

The nearest-face choice adapts [Meng, Hanika and Dachsbacher, *Improving the
Dwivedi Sampling Scheme*, §3.1](https://doi.org/10.1111/cgf.12947).
Recomputing a plane is cheap here. The two hemisphere probabilities isolate
direction selection from changes to free flight.

Run `python3 scripts/python/skin_slab_walks.py` to repeat the study and
`python3 scripts/python/test_skin_slab_walks.py` for the sampling checks.
The [trial data](../assets/renderer/reference-skin-slab-walks.json) record
seeds, counts, CPU seconds, score sums and diagnostics. For each slab the
ordinary reference uses 16 independent batches of 524,288 walks. Require
its standard error (SE) to be below 0.5% of each mean. Compare each method
with it using 16 more independent trials per method, alternating which
runs first. Use 0.2 seconds of single-process CPU time per trial, finishing
the last 256-walk block. Counts vary by machine. Report the mean of trial
means ± their sample standard deviation divided by four. Require agreement
within four combined SEs (root sum of squared SEs). RMSE uses each timed
trial's deviation from the independent reference mean, including reference
noise. All radiance values are in W/(m² sr).

| Slab | Walk | Reflected | Transmitted | RMSE R / T |
| --- | --- | ---: | ---: | ---: |
| 50 mm | Reference | 0.488938 ± 0.000181 | 0.024408 ± 0.000047 | — |
| 50 mm | Ordinary | 0.488240 ± 0.000384 | 0.024372 ± 0.000212 | 0.001642 / 0.000822 |
| 50 mm | Nearest | 0.488588 ± 0.000820 | 0.024871 ± 0.000442 | 0.003195 / 0.001774 |
| 5 mm | Reference | 0.226870 ± 0.000100 | 0.206623 ± 0.000095 | — |
| 5 mm | Ordinary | 0.226695 ± 0.000198 | 0.206461 ± 0.000177 | 0.000786 / 0.000703 |
| 5 mm | Nearest | 0.226958 ± 0.000262 | 0.206664 ± 0.000284 | 0.001019 / 0.001099 |
| 25 mm, near first | Reference | 0.499812 ± 0.000148 | 0.125950 ± 0.000068 | — |
| 25 mm, near first | Ordinary | 0.499067 ± 0.000372 | 0.125925 ± 0.000311 | 0.001624 / 0.001204 |
| 25 mm, near first | Nearest | 0.501226 ± 0.000582 | 0.126125 ± 0.000439 | 0.002662 / 0.001708 |

Flights include the initial beam and the final flight. Exits are raw counts as
percentages of launched walks, including ballistic escape. The remainder
ended in absorption. Peak weight is the largest cumulative likelihood ratio
seen on any flight, including those that escaped.

| Slab | Walk | CPU s | Walks | Flights/walk | Front / rear exits | Peak weight |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| 50 mm | Ordinary | 3.210 | 674,048 | 9.445 | 53.50% / 1.93% | 1.00 |
| 50 mm | Nearest | 3.212 | 611,584 | 7.523 | 64.09% / 1.56% | 276.49 |
| 5 mm | Ordinary | 3.202 | 3,178,240 | 2.438 | 30.16% / 62.26% | 1.00 |
| 5 mm | Nearest | 3.203 | 2,487,808 | 2.329 | 31.41% / 61.64% | 18.19 |
| 25 mm, near first | Ordinary | 3.208 | 864,256 | 7.493 | 55.69% / 10.04% | 1.00 |
| 25 mm, near first | Nearest | 3.208 | 756,224 | 6.219 | 64.52% / 8.08% | 113.25 |

**Decision.** Keep the ordinary walk as the offline comparator. On Apple M5
(macOS 26.6, CPython 3.12.15), all timed means were within 2.36 combined
SEs of the independent reference. Its largest relative SE was 0.192%.
The nearest-face proposal shortened walks but completed fewer of them
per CPU second. Its measured RMSE was higher for both detectors on all
three slabs. On the opposite-exit control it reduced rear exits from
10.04% to 8.08% and raised transmitted RMSE by 42%. These timing results
apply to this Python implementation. The maxima describe observed tails,
not bounds on future weights.

Retain this proposal as a control for the separate
[Dwivedi study](https://github.com/The-Ludus-Project/Ludus/issues/2550).
The comparison leaves the paired reference tracers and the editor's
front/back bust captures unchanged. The
[standalone bust](../development/hair-skin-standalone-qualification.md)
uses clustered-deferred raster diffusion, so these timings do not predict
game performance.

#### Dwivedi guiding on the thin slab

[Study #2550](https://github.com/The-Ludus-Project/Ludus/issues/2550)
tests whether guiding **both** the direction and the free path improves
equal-time estimates of escaping light. Run
`python3 scripts/python/skin_dwivedi.py` for the offline trial and
`python3 scripts/python/test_skin_dwivedi.py` for deterministic checks.
The [trial data](../assets/renderer/reference-skin-dwivedi.json) include the
seed, counts, score sums, iteration tails and CPU time of every batch.

**Measurements.** Use the same index-matched 5 mm slab and 3 W/m² normal
beam as the nearest-exit study, at albedo α = 0.95. Launch at the origin of
the front face. Measure total escape probability and hemispherical reflected
and transmitted flux per unit launch area, including the ballistic beam.
Also tally scattered flux reaching either plane within three radial bins
around the beam, [0, 2.5), [2.5, 7.5) and [7.5, ∞) mm. These are integrated
bin contributions, with no division by ring area. Each path ends on escape
or absorption. Compare methods separately for the physical phase function
(1 + h cos θ)/(4π), with h = 0 and 0.9 (mean cosine 0 and 0.3 respectively).
The previous axial radiance measurements use a different detector.

**Sampling.** Use optical units (one mean free path is 5 mm). All timed
walks sample the physical first flight and absorb at each collision with
probability 1 − α. The ordinary walk samples the phase function about the
incoming direction and an independent unit exponential flight. For each
guided walk draw that same physical pair with probability 0.8. Otherwise
select the nearer face, front on a tie, and use one of two proposals.

- Nearest samples a uniform hemisphere toward the face and the physical
  flight. This recovers the previous 60/40 law for isotropic scattering and
  keeps the phase function in the physical branch for forward scattering.
- Dwivedi samples cosine μ relative to the outward face normal with density
  α/(2r), where r = 1 − βμ, then an exponential flight of rate r. Both
  guides sample azimuth uniformly. Solve α atanh(β) = β for the nonzero
  root by bisection once per trial (β ≈ 0.3794852).

Thanks to Eugene d’Eon and Jaroslav Křivánek,
[*Zero-Variance Theory for Efficient Subsurface Scattering*, SIGGRAPH 2020
course notes, §6.6, equations 65–69](https://eugenedeon.com/pdfs/zv2020.pdf#page=23),
for the exponential half-space proposal. Here it guides a finite slab even
in the forward case. Its derivation assumes isotropy. The mixture preserves
the physical law through a likelihood correction, without any zero-variance
assumption.

For either branch multiply weight by p / (0.8p + 0.2q), using the joint
direction and flight densities of the physical law p and guide q. For a
collision at optical length s the Dwivedi joint density is α exp(−rs)/(4π).
At a boundary distance d integrate all flights reaching the boundary, giving
α exp(−rd)/(4πr). The physical exit tail is exp(−d) times the phase density.
A correction is at most 1.25 per flight. There is no cumulative clamp or
iteration cutoff. A successful exit contributes the final weight to escape
and three times that weight to its flux bins.

**Checks.** Independently sample the reference direction by rejection from
the global sphere, weight by α at every collision and follow each photon
until escape. Use 16 independent 131,072-path batches per phase. Require a
standard error (SE) below 0.5% of each reference mean. Rotate timed method
order for 16 trials each, with independent seeds. Include guide setup in each
0.3 second process CPU budget, finishing the current 256-path block. Compare
trial means against the reference within four combined SEs, using the root
sum of squared SEs. The variance below is the sample variance of the 16
escape estimates. Flight counts include the first beam and any escape
flight. Average p99 over trials and report the largest observed count.

| Mean cosine | Walk | Escape | Front / rear (W/m²) | Inner / middle / outer (W/m²) |
| --- | --- | ---: | ---: | ---: |
| 0 | Reference | 0.92417 | 0.90478 / 1.86774 | 0.75074 / 0.64014 / 0.27898 |
| 0 | Ordinary | 0.92387 | 0.90420 / 1.86742 | 0.74890 / 0.64149 / 0.27734 |
| 0 | Nearest | 0.92438 | 0.90629 / 1.86684 | 0.75215 / 0.64098 / 0.27827 |
| 0 | Dwivedi | 0.92341 | 0.90274 / 1.86750 | 0.74783 / 0.63810 / 0.28031 |
| 0.3 | Reference | 0.92405 | 0.64295 / 2.12919 | 0.66487 / 0.66358 / 0.33974 |
| 0.3 | Ordinary | 0.92414 | 0.63988 / 2.13256 | 0.65942 / 0.66560 / 0.34122 |
| 0.3 | Nearest | 0.92422 | 0.64202 / 2.13065 | 0.66538 / 0.66485 / 0.33997 |
| 0.3 | Dwivedi | 0.92352 | 0.64052 / 2.13003 | 0.66395 / 0.66116 / 0.34085 |

| Mean cosine | Walk | CPU s | Paths | Escape variance × 10⁶ | Flights p99 / max | Mean setup µs |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| 0 | Ordinary | 4.819 | 755,712 | 1.06 | 9 / 25 | 0 |
| 0 | Nearest | 4.824 | 537,600 | 4.52 | 8 / 24 | 0 |
| 0 | Dwivedi | 4.829 | 437,248 | 5.02 | 9 / 27 | 28.94 |
| 0.3 | Ordinary | 4.826 | 487,936 | 4.41 | 9 / 25 | 0 |
| 0.3 | Nearest | 4.822 | 370,432 | 7.40 | 8 / 22 | 0 |
| 0.3 | Dwivedi | 4.848 | 289,792 | 5.70 | 9 / 21 | 34.61 |

**Decision.** Retain the ordinary offline walk. On an Intel Core i5-8265U
with CPython 3.14.4 the largest reference relative SE was 0.206% and every
timed result was within 2.76 combined SEs. The Dwivedi mixture completed
about 58–59% as many paths as ordinary sampling. It increased escape variance
in both cases without reducing p99. It had lower observed variance in the
outer isotropic bin, which alone does not justify a change. These results
apply to the stated mixture and CPU implementation. A different guide or
a thicker slab can change the comparison. The Editor and installed game
retain their existing skin paths. Any change to reference transport still
requires both CPU and GPU implementations with matched raw captures.

#### Reused skin exits

[Study #2549](https://github.com/The-Ludus-Project/Ludus/issues/2549) asks
which sampled skin exits remain valid when a neighbouring pixel or the next
frame reuses them, and whether one reused exit is cheaper than a second fresh
exit. It uses the paired estimator above without changing it. The CPU harness
in [`reference_skin_exit_reuse_tests.cpp`](../../modules/graphics/renderer/tests/reference_skin_exit_reuse_tests.cpp)
calls the production sampler and evaluates every exit with
`EvaluateReferenceSubsurfaceExit`, which `SampleReferenceSubsurfaceExit` now
also uses for its own weight. The split keeps the CPU oracle's operations and
their order, so its pixels are unchanged and the GPU kernels need no twin.

**Integrand.** Each pixel's entry `x_o` is a front-facing camera hit on
positive-distance skin. The study estimates the subsurface term of the declared
integral at depth one under one directional light:

```text
f(x_o, x_i) = A S(x_o, x_i) R(|x_i - x_o|) (1 - F(w_o', l)) / π · E max(0, n_i · l) V(x_i, l)
```

The camera rays, surface lobes and light are identical for every estimator.
Raw radiance is scene-linear. Bias and variance are reported in Rec. 709
luminance.

**Estimators.** Every pixel draws one fresh exit per frame with the
production sampler and lights it with one visibility ray.

- **Fresh** uses that exit. **Fresh pair** adds a second independent exit, the
  matched-candidate baseline.
- **Spatial** adds the exit of a fixed neighbouring pixel, with the light it
  cached. Both exits are scored with the balance heuristic over the two
  proposals: `f(a) / (p_o(a) + p_n(a)) + f(b) / (p_o(b) + p_n(b))`. The
  borrowed exit keeps its point and its light sample, so the shift is the
  identity in area measure with a unit Jacobian. Only the entry-dependent
  factors are re-evaluated: `S`, `R`, the transported view's Fresnel factor and
  the density of the receiving entry's three probe axes.
- **Temporal** adds the pixel's own exit from the previous frame with its
  cached light. The same entry gives both exits the same density, so the
  balance heuristic is their average.

After an edit, the previous frame's exit is either kept with its cached light
(**stale**), discarded (**reset**), or relit by one new visibility ray
(**revalidated**). The slab edit inserts an occluder between the light and
half of the slab after the skin triangles, so every exit keeps its triangle.
The bust edit turns the key light by 30° about the vertical axis.

Two negative controls check what a careless reuse would do. **Unweighted
spatial** divides the borrowed exit by the neighbour's own density, as if no
shift were needed. **Leaking spatial** evaluates a borrowed exit from another
region with the half-space profile, as if the region test were absent.

**Fixtures.** The slabs are the paired tests' boxes, base colour
(0.8, 0.6, 0.4) and distances (40, 20, 10) mm, under an RGB irradiance of 3.
A row of 32 orthographic entries, 1.1 mm apart, crosses the centre. Pixels
borrow in mutual pairs, so the two pixels beside x = 0 borrow from each other.
The configurations are a 5 mm slab lit from behind (the thin backlit feature),
a 50 mm slab lit from the front, and a 5 mm slab split at x = 0 by a 1 mm gap
into two regions of one instance. The bust is the engine's Infinite head with
its glTF node transform and key light, Make Skin's (1.50, 0.94, 0.57) mm and a
constant (0.8, 0.6, 0.4) albedo instead of the scan's colour map. A 48 × 48
orthographic grid, 5.3 mm apart, covers its bounding sphere from the key light's side and
from behind. Bust pixels borrow from the pixel to their right, or else to
their left.

**Independent density and support check.** Before any timing, the harness
integrates an area density written from this section's declaration in
binary64. It uses its own frame, truncated profile and axis probabilities and
only the probe's region hit counts from the renderer. It covers the front and
back faces in polar midpoint cells about an entry 1.65 mm left of the gap, out
to the 0.8 m truncation sphere, and the left piece's gap wall. It then
compares each of 17 face, radius and piece bins with 10⁶ sampled exits.
The production float32 density agreed with the binary64 integration to
`4.5e-7` relative at all 224,532 quadrature points. No point with positive
transport lacked proposal density, and no point on the right piece had either.
The 17 bins' sampled frequencies agreed with their integrals within 1.65
standard errors. The integrated exit probability was 0.30443, against 0.30472
sampled. Each sampled exit's weight equalled its re-evaluated
`Transport / DensityArea` exactly, except one of 304,715 exits whose
recounted chord missed a triangle edge that the disk point's chord had met.

**Measurements.** The run used an Apple M5 under macOS 26.6 (25G72), with a `macos-clang-profile`
build on a host shared with other jobs (load average 40–57). Costs are
therefore the median over trials of each estimator's wall time per pixel
estimate. Each trial times one short block per estimator, so preemption
inflates few trials. Each slab configuration uses 1,024 trials,
and each bust view uses 128. A trial runs a history frame, a frame of every
estimator, and the edited frame. The reference is four independent fresh exits
per pixel and trial. Bias is the pixel-mean signed difference from that
reference, ± its standard error. Variance is the mean per-pixel variance of
one estimate. Image variance is the variance of each trial's image-mean
luminance, which includes the correlation reuse introduces between pixels. Cost is
the time per pixel estimate, including the shared fresh pass. Matched-work
variance scales the per-pixel variance by the estimator's cost over the
fresh pair's, assuming variance falls inversely with work.

Same-frame estimators, scored against the static reference:

| Configuration | Estimator | Bias ± SE | Largest pixel score | Variance | Image variance | Exits / evaluations / rays | µs | Matched-work variance |
| --- | --- | ---: | ---: | ---: | ---: | :---: | ---: | ---: |
| 5 mm backlit | Fresh | +4.47e-04 ± 1.1e-03 | 3.05 | 0.0313 | 0.000924 | 1 / 1 / 1 | 1.66 | 0.0155 |
|  | Fresh pair | +9.82e-04 ± 8.5e-04 | 2.53 | 0.0157 | 0.000499 | 2 / 2 / 2 | 3.35 | 0.0157 |
|  | Spatial | +4.78e-04 ± 8.5e-04 | 2.89 | 0.0156 | 0.000961 | 1 / 4 / 1 | 2.53 | 0.0118 |
|  | Temporal | +6.86e-05 ± 8.4e-04 | 2.92 | 0.0156 | 0.000495 | 1 / 2 / 1 | 2.19 | 0.0102 |
| 50 mm front-lit | Fresh | +2.88e-04 ± 1.6e-03 | 3.82 | 0.0695 | 0.0021 | 1 / 1 / 1 | 1.56 | 0.0334 |
|  | Fresh pair | -2.72e-04 ± 1.3e-03 | 3.78 | 0.0347 | 0.00115 | 2 / 2 / 2 | 3.25 | 0.0347 |
|  | Spatial | +3.53e-04 ± 1.3e-03 | 4.94 | 0.0349 | 0.00216 | 1 / 4 / 1 | 2.39 | 0.0256 |
|  | Temporal | +3.77e-04 ± 1.3e-03 | 2.98 | 0.0345 | 0.00101 | 1 / 2 / 1 | 2.07 | 0.022 |
| 5 mm, two regions | Fresh | -5.58e-04 ± 9.6e-04 | 3.67 | 0.0241 | 0.000763 | 1 / 1 / 1 | 1.30 | 0.012 |
|  | Fresh pair | -7.10e-04 ± 7.4e-04 | 3.74 | 0.012 | 0.000381 | 2 / 2 / 2 | 2.60 | 0.012 |
|  | Spatial | -4.68e-04 ± 7.6e-04 | 4.24 | 0.0128 | 0.00078 | 1 / 4 / 1 | 1.88 | 0.00926 |
|  | Temporal | -2.54e-04 ± 7.4e-04 | 3.11 | 0.0121 | 0.00038 | 1 / 2 / 1 | 1.67 | 0.00773 |
| Bust front-lit | Fresh | +2.62e-03 ± 3.5e-03 | 3.56 | 0.583 | 0.00116 | 1 / 1 / 1 | 67.94 | 0.294 |
|  | Fresh pair | +3.01e-04 ± 2.7e-03 | 4.06 | 0.288 | 0.000539 | 2 / 2 / 2 | 134.74 | 0.288 |
|  | Spatial | +2.99e-04 ± 3.5e-03 | 3.56 | 0.562 | 0.00131 | 1 / 4 / 1 | 108.60 | 0.453 |
|  | Temporal | +2.07e-03 ± 2.7e-03 | 3.56 | 0.293 | 0.000537 | 1 / 2 / 1 | 88.26 | 0.192 |
| Bust backlit | Fresh | +7.13e-05 ± 8.7e-05 | 2.79 | 0.000363 | 8.21e-07 | 1 / 1 / 1 | 49.83 | 0.000194 |
|  | Fresh pair | +7.46e-06 ± 6.4e-05 | 2.36 | 0.000161 | 3.39e-07 | 2 / 2 / 2 | 93.53 | 0.000161 |
|  | Spatial | +4.72e-05 ± 8.2e-05 | 2.95 | 0.000311 | 7.17e-07 | 1 / 4 / 1 | 74.64 | 0.000248 |
|  | Temporal | -6.35e-06 ± 6.4e-05 | 2.39 | 0.000158 | 3.8e-07 | 1 / 2 / 1 | 60.58 | 0.000103 |

Matched-work variance is per-pixel variance × µs / fresh pair's µs. The
negative controls are untimed:

| Configuration | Unweighted bias ± SE | Largest pixel score | Variance | Leaking bias ± SE | Largest pixel score |
| --- | ---: | ---: | ---: | ---: | ---: |
| 5 mm backlit | +5.46e-04 ± 8.5e-04 | 2.93 | 0.0157 | +4.78e-04 ± 8.5e-04 | 2.89 |
| 50 mm front-lit | +6.06e-04 ± 1.3e-03 | 4.85 | 0.038 | +3.53e-04 ± 1.3e-03 | 4.94 |
| 5 mm, two regions | -2.00e-03 ± 7.7e-04 | 9.51 | 0.0135 | +1.66e-02 ± 1.3e-03 | 12.06 |
| Bust front-lit | -4.23e-03 ± 3.7e-02 | 9.28 | 82.1 | +2.99e-04 ± 3.5e-03 | 3.56 |
| Bust backlit | -1.10e-04 ± 7.9e-05 | 3.62 | 0.000286 | +4.72e-05 ± 8.2e-05 | 2.95 |

What reuse rejected, and which history the edit made stale:

| Configuration | Entries | Regions | Borrowed exits | Other region | Outside support | Visibility mismatches | History exits | Stale visibility | Stale light |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 5 mm backlit | 32 | 1 | 16,395 | 0 | 0 | 0 | 16,324 | 4,057 | 4,057 |
| 50 mm front-lit | 32 | 1 | 16,395 | 0 | 0 | 0 | 16,324 | 4,142 | 4,142 |
| 5 mm, two regions | 32 | 2 | 11,890 | 603 | 0 | 0 | 11,840 | 2,740 | 2,740 |
| Bust front-lit | 461 | 1 | 46,699 | 0 | 188 | 0 | 46,777 | 3,467 | 44,643 |
| Bust backlit | 461 | 1 | 45,683 | 0 | 461 | 0 | 45,398 | 2,502 | 2,870 |

Frame two after the edit, against the edited reference:

| Configuration | Edited mean | Stale bias ± SE | Largest pixel score | Reset bias ± SE | Revalidated bias ± SE | Reset / revalidated variance |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 5 mm backlit | 0.0476 | +2.33e-02 ± 7.1e-04 | 9.23 | -6.22e-04 ± 8.2e-04 | -3.13e-04 ± 6.3e-04 | 0.0174 / 0.00877 |
| 50 mm front-lit | 0.0756 | +3.72e-02 ± 1.1e-03 | 10.88 | +3.23e-05 ± 1.2e-03 | -8.19e-04 ± 9.6e-04 | 0.0404 / 0.02 |
| 5 mm, two regions | 0.0343 | +1.69e-02 ± 6.1e-04 | 15.72 | -3.76e-04 ± 6.8e-04 | -4.14e-04 ± 5.2e-04 | 0.012 / 0.00597 |
| Bust front-lit | 0.706 | +2.39e-02 ± 2.7e-03 | 14.37 | +1.47e-03 ± 3.5e-03 | +1.44e-03 ± 2.7e-03 | 0.568 / 0.283 |
| Bust backlit | 0.00931 | -4.49e-03 ± 1.8e-04 | 9.46 | -3.90e-04 ± 2.8e-04 | -2.28e-04 ± 2.1e-04 | 0.00359 / 0.00176 |

**Decision.** Ludus keeps one fresh exit per pixel and frame, as before. No
transport changes, so the CPU oracle and the GPU kernels stay paired as they
were. The fresh estimator measured here is the production sampler that
World captures in the Editor and SDK `reference_scene` captures call. Both
captures therefore keep the same admitted profile: normalized diffusion,
three-axis probes and connected-region support. The
[retessellation study](#surface-area-integration-under-retessellation) shows that
the Editor and installed SDK produce the same pixels with that profile.

- **Validity.** A reused exit stays unbiased only under three conditions.
  It must lie in the receiving entry's region. Its MIS weight must use the
  receiving entry's own three-axis density, which is zero beyond that entry's
  support (188 and 461 bust exits). Its cached light must be reset or traced
  again after an edit. Without the region test, the two-region slab is biased
  by +0.0166 ± 0.0013. Without the receiving density, it is biased by
  −0.0020 ± 0.0008 (9.5 standard errors at one pixel), and the bust's
  variance grows by a factor of 146. History kept across an edit is biased
  in every configuration, by 9–16 standard errors at the worst pixel. The
  identity shift keeps the exit point and light direction, so no borrowed
  light sample's visibility disagreed with a new ray.
- **Spatial reuse.** On the slabs, whose 1.1 mm pitch is far below the red
  distance, spatial reuse halves per-pixel variance at 72–76% of a fresh pair's
  cost. It does not reduce image variance, however, because the paired pixels
  then share the same two exits. On the bust, the 5.3 mm pitch exceeds the 1.5 mm red distance. Few
  borrowed exits then have useful density at the receiving entry, so per-pixel
  variance falls only 4% (front-lit) and 14% (backlit). The matched-work
  variance becomes 1.57 and 1.54 times the fresh pair's.
- **Temporal reuse.** Reusing the pixel's previous exit matches a fresh
  pair's per-pixel and image variance at 65% of its cost. It combines
  information the progressive reference already accumulates: the previous
  frame's exit counts once in that frame's sample. Accumulating reused
  estimates would count each exit in two frames without adding independent
  exits. After an edit, revalidating history halves the variance of resetting
  it, at the cost of one ray per pixel.

A temporally reused skin exit therefore helps only an estimator that does not
accumulate frames. Spatial reuse helps only where pixels are much finer than
the scattering distance. Any such path must apply the three validity
conditions above. It also needs the paired CPU oracle and GPU-compute
implementation and the raw parity evidence that the
[CPU and GPU reference rule](#cpu-and-gpu-reference-implementation-requirement)
requires.

Thanks to Mirco Werner, Vincent Schüßler and Carsten Dachsbacher for reusing
subsurface exits between pixels and frames, and for showing that a shifted
exit is valid only once the receiving pixel re-establishes its reconnection,
visibility and support. Their paper is [*ReSTIR Subsurface Scattering for
Real-Time Path Tracing*](https://github.com/MircoWerner/ReSTIR-SSS),
Proceedings of the ACM on Computer Graphics and Interactive Techniques 7(3),
2024. This study keeps the identity shift and one borrowed exit rather than
their resampled reservoirs. Eric Veach and Leonidas J. Guibas's
multi-sample balance heuristic, from [*Optimally Combining Sampling
Techniques for Monte Carlo Rendering*](https://doi.org/10.1145/218380.218498),
SIGGRAPH 1995, §3, weights the two exits.

The [measurements](../assets/renderer/reference-skin-exit-reuse.json) record
every estimator's mean, bias, standard error, variances, costs and query counts,
the reuse diagnostics and the density bins. Run the regression cases with
`ludus_renderer_tests "[skin-exit-reuse]"`. Repeat the study with an optimized
build:

```sh
LUDUS_SKIN_EXIT_REUSE_EVIDENCE=out/skin-exit-reuse.json \
  <build>/modules/graphics/renderer/ludus_renderer_tests "[.skin-exit-reuse-study]"
```

#### Scattering-order diagnostic

The offline comparator additionally tallies hemispherical escape power by
zero, one, exactly two, and at least three medium collisions. Zero-event
transmission is ballistic. The analog walks assign the incident power to one
exit or to absorption, and the check sums both exits and absorption to the
incident 3 W/m². The [raw order measurements](../assets/renderer/reference-skin-slab-orders.json)
include the standard error of each bucket. All orders use the
same index-matched boundary and optical coefficients. The axial detector scores
scattered radiance separately from hemispherical escape power.

For each RGB channel, the diagnostic fits a multiplier of the exactly-two-event
escape power to the three-or-more bucket at normal incidence and 5 mm.
Reflection and transmission are fitted separately, and the combined prediction
is capped by the power left after ballistic escape and the first two orders.
The 50 mm and 1 m thicknesses and a 60° incident beam at 5 mm check how the fit
transfers. Errors are in W/m² for 3 W/m² of incident power and have the sign
estimate minus all-order comparator.

| Control | Reflected error (R, G, B) | Transmitted error (R, G, B) |
| --- | --- | --- |
| 50 mm, normal | `(-0.12689, -0.02477, -0.00402)` | `(-0.00299, -0.00023, -0.00003)` |
| 1 m, normal | `(-0.12685, -0.02474, -0.00403)` | `(+0.00000, +0.00000, +0.00000)` |
| 5 mm, 60° | `(+0.01102, +0.00422, +0.00153)` | `(-0.00742, -0.00375, -0.00083)` |

The red channel underestimates reflected power by about 4.2% of incident
power on both thick controls. That exceeds the diagnostic tolerance of 1.5%.
The production fit therefore uses the converged all-order axial comparator.
The two-event study follows [Nicolas Holzschuch and Jean-Dominique Gascuel,
*Double- and Multiple-Scattering Effects in Translucent Materials*, IEEE CG&A
33(3)](https://doi.org/10.1109/MCG.2013.19).

Run `ludus_renderer_render_tests "Plane-parallel skin comparator resolves escape and absorption by scattering order"`
for the complete order breakdown. The paired slab cases check base colour
(0.8, 0.6, 0.4) at 5, 15, 25, 50 and 160 mm and the held-out base colours
(0.788, 0.534, 0.401), `α` = (0.99, 0.95, 0.9), at the held-out 100 mm. A 1 m case checks
the original half-space profile. Each has its own CTest case and the renderer's
existing reference-case deadline. The fixture finds each channel's `α` with its own
solution of Chandrasekhar's equation and walks that medium. Radiance must
agree within 0.006 scene-linear units plus six combined standard errors. The
combined diffuse face power must not exceed the incident power beyond its
sampling error. The fixture also checks raw CPU/GPU AOV parity across six matched
seeds. The lit-room fixture checks depths 1 and 4. Set
`LUDUS_SKIN_BUST_CAPTURES` to an existing directory when running the
`[skin-bust]` editor test to write the front-lit and backlit views as PNG and raw
LUHDR01 at 1,024 samples per pixel.

#### Metal finite-slab validation

On Apple M5 Metal (macOS 26.6, 25G72), the CPU oracle and GPU-compute renderer
passed every slab case and the original 1 m half-space and shadow-edge controls
at commit `d20b2abaf` with kernel version 24, built with the `macos-clang-debug`
preset. Each case measured 64×2 pixels at 256 samples per pixel over six
matched seeds. The last row uses a held-out albedo and depth.

| Thickness | Red base colour | Reflected, comparator | CPU | Metal | Transmitted, comparator | CPU | Metal |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 5 mm | 0.8 | 0.2515 | 0.2516 | 0.2516 | 0.2301 | 0.2326 | 0.2326 |
| 15 mm | 0.8 | 0.5288 | 0.5376 | 0.5376 | 0.3286 | 0.3294 | 0.3294 |
| 25 mm | 0.8 | 0.6392 | 0.6486 | 0.6486 | 0.2551 | 0.2576 | 0.2576 |
| 50 mm | 0.8 | 0.7171 | 0.7256 | 0.7255 | 0.1073 | 0.1099 | 0.1099 |
| 160 mm | 0.8 | 0.7346 | 0.7418 | 0.7418 | 0.0028 | 0.0029 | 0.0029 |
| 100 mm | 0.788 | 0.7227 | 0.7305 | 0.7305 | 0.0181 | 0.0185 | 0.0185 |

The [full RGB measurements](../assets/renderer/reference-skin-slab-metal.json)
include the signed errors and standard errors for both tracers. The largest
CPU/Metal mean difference was 0.000026. The largest difference from the
comparator was 0.0094 scene-linear radiance units, with a combined standard
error of 0.0058. Most of the reflected difference is shared sampling error: these
seeds also place the red half-space at 0.7418 against an exact 0.7334. The
[offline sweep](#finite-slab-correction) measures the fit itself without that noise.

The lit-room fixture passed its raw emission, direct, indirect and total AOV
checks at depths 1 and 4 with `UniformArea` and `SeparateDirectional`. The
Slang-original and LUSL kernels committed identical pixels. The admission
fixture passed its unsupported light estimator, medium and optical wavelength
checks. Both tracers preserved the active capture after a rejected update.
A separate admission case on the same Apple M5 uses the packaged ray-query
shader and requests inline ray queries. With the same slab and `UniformArea`
capture, native queries admit zero-distance skin and report `Unsupported` for
positive-distance skin. The case checks the adapter capability before setup
and requires setup to succeed before testing either material.

#### Current character bust and ear

The editor's character bust was captured at 96×96 pixels, 1,024 samples per pixel,
depth 3 and seed 1373 using the same World import, case lighting and camera as
the baseline. The run used the `[skin-bust]` case of `ludus_editor_tests` on Apple
M5 Metal at commit `d20b2abaf` with kernel version 24. The table sums scene-linear
Rec. 709 luminance over the whole image.

| View | Skin CPU | Skin Metal | Metallic/roughness Metal | Skin / control | CPU/Metal mean pixel difference, relative to brightest pixel |
| --- | ---: | ---: | ---: | ---: | ---: |
| Front | 633.700095 | 633.707786 | 634.571867 | 0.9986 | 1.00045e-06 |
| Back | 33.806347 | 33.806414 | 32.919603 | 1.0269 | 1.97401e-07 |

| Backlit view | Skin CPU oracle | Skin Metal | Metallic/roughness Metal |
| --- | --- | --- | --- |
| Bust | ![Backlit skin bust on CPU](../assets/renderer/reference-skin-bust/back-skin-cpu.png) | ![Backlit skin bust on Metal](../assets/renderer/reference-skin-bust/back-skin-gpu.png) | ![Backlit control bust on Metal](../assets/renderer/reference-skin-bust/back-control-gpu.png) |
| Visible ear | ![Backlit skin ear on CPU](../assets/renderer/reference-skin-bust/back-ear-skin-cpu.png) | ![Backlit skin ear on Metal](../assets/renderer/reference-skin-bust/back-ear-skin-gpu.png) | ![Backlit control ear on Metal](../assets/renderer/reference-skin-bust/back-ear-control-gpu.png) |

The visible ear crop covers columns 38–45 and rows 34–44, zero-based from the
upper left. Its raw luminance totals are 8.751719 on the CPU oracle,
8.751757 on Metal and 8.309143 for the Metal control.
The skin crop is 5.33% brighter than the control, with the warm contribution visible
inside the ear and along its edge. The full backlit image gain is 2.69%. It was about
4% before any thickness correction and 1.53% with the first fit. The front view
now matches the control to 0.14%, where the first fit lost 2.42%. Both changes follow
from reading base colour as the half-space's diffuse albedo.

The [raw RGB totals and capture hashes](../assets/renderer/reference-skin-bust/linear-totals.json)
include the full images and the ear region. The front-lit captures are available
for [CPU skin](../assets/renderer/reference-skin-bust/front-skin-cpu.png),
[Metal skin](../assets/renderer/reference-skin-bust/front-skin-gpu.png), and the
[Metal control](../assets/renderer/reference-skin-bust/front-control-gpu.png).

#### Vulkan finite-slab validation

On a physical Intel UHD Graphics 620 (Mesa 26.2.4, Ubuntu 26.04.1), the same
cases passed at commit `38e49961c` with kernel version 24, built with the
`linux-clang-development` preset. Seeds, samples and tolerances match the
[Metal run](#metal-finite-slab-validation).

| Thickness | Red base colour | Reflected, comparator | CPU | Vulkan | Transmitted, comparator | CPU | Vulkan |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 5 mm | 0.8 | 0.2515 | 0.2516 | 0.2516 | 0.2301 | 0.2326 | 0.2326 |
| 15 mm | 0.8 | 0.5288 | 0.5376 | 0.5376 | 0.3286 | 0.3294 | 0.3294 |
| 25 mm | 0.8 | 0.6392 | 0.6486 | 0.6486 | 0.2551 | 0.2576 | 0.2576 |
| 50 mm | 0.8 | 0.7171 | 0.7256 | 0.7256 | 0.1073 | 0.1099 | 0.1099 |
| 160 mm | 0.8 | 0.7346 | 0.7418 | 0.7418 | 0.0028 | 0.0029 | 0.0029 |
| 100 mm | 0.788224 | 0.7227 | 0.7305 | 0.7305 | 0.0181 | 0.0185 | 0.0185 |

The largest CPU/Vulkan mean difference was 0.000029, and the Vulkan and Metal means
differ by at most 0.000006. The largest difference from the comparator was the
same 0.0094 as on Metal, at 25 mm. Reflected plus transmitted light stayed within
the incident light in every channel. The 1 m control returned exactly zero light
to its unlit side.

At the authored distances, each bin of the shadow-edge profile agrees between the CPU
oracle and Vulkan within 0.000004. At a thousandth of them, the largest difference is
0.0012, in the narrow transition where a few paths decide the result. Both
implementations pass the analytic edge check.

The lit room ran six seeds at depths 1 and 4 with both light-sampling modes. Every
seed's image means agree within 0.00006 per channel for direct light and total
radiance, and within 0.0000002 for indirect light. No camera ray sees the emitter,
so emission is zero. The scene has no directional light, so the two modes return
the same values. The Slang-original and LUSL kernels committed identical pixels.

The [raw Vulkan measurements](../assets/renderer/reference-skin-slab-vulkan.json)
hold every slab channel, shadow-edge bin and lit-room seed. To repeat the run, name
the driver so that the loader cannot select a software adapter:

```sh
VK_DRIVER_FILES=/usr/share/vulkan/icd.d/intel_icd.json ctest -V \
  --test-dir out/build/linux-clang-development \
  -R 'ludus_renderer_reference: Reference skin'
```

The first run compiles each reference kernel in the driver. On this machine, one
compile takes several minutes and about 3 GB of memory. The lit-room case prepares
two kernels and exceeded its 300-second CTest limit until the driver's shader cache
held both. It then passed in 53 seconds.

The [character bust](#current-character-bust-and-ear) was replayed at the same commit
through the `[skin-bust]` case of `ludus_editor_tests`: 96×96 pixels, 1,024 samples
per pixel, depth 3 and seed 1373. The columns match the Metal table above.

| View | Skin CPU | Skin Vulkan | Metallic/roughness Vulkan | Skin / control | CPU/Vulkan mean pixel difference, relative to brightest pixel |
| --- | ---: | ---: | ---: | ---: | ---: |
| Front | 633.700131 | 633.703706 | 634.571699 | 0.9986 | 1.80215e-06 |
| Back | 33.806343 | 33.806546 | 32.919483 | 1.0269 | 3.78828e-07 |

The visible ear totals 8.751718 on the CPU oracle, 8.751725 on Vulkan and 8.309035
for the Vulkan control, the same 5.33% gain as on Metal. The two CPU images are
identical to the ones shown above, and no 8-bit channel in the Vulkan images differs
from Metal by more than one level. The
[raw Vulkan totals and capture hashes](../assets/renderer/reference-skin-bust/linear-totals-vulkan.json)
include the ear region.

**Direct3D 12 and WebGPU.** Neither profile is qualified:

- Direct3D 12 builds exclude the reference kernels because they
  [fail DXIL validation](windows-direct3d12.md).
  [#3242](https://github.com/The-Ludus-Project/Ludus/issues/3242) owns admission. No
  physical Windows adapter is available either.
- Chrome 159 on the same Intel adapter accepts the trace kernel's WGSL but cannot
  create its pipeline. In three of three attempts the browser's GPU process ended
  after 10 to 18 minutes of compiling, having grown to about 5.3 GB in the two
  attempts that were sampled. The attempt with browser logging reported a trap (exit
  code 133). [#4324](https://github.com/The-Ludus-Project/Ludus/issues/4324) owns
  the repair.

[#4325](https://github.com/The-Ludus-Project/Ludus/issues/4325) tracks the skin
captures on both backends.

#### Separating skin reflectance and diffusion

[Study #2545](https://github.com/The-Ludus-Project/Ludus/issues/2545) asks whether
a broader highlight or a different diffuse colour could be mistaken for a longer
scattering distance. On the tested bust, changing distance widened the diffuse
response in all three channels while the highlight stayed fixed. The reciprocal
roughness edit changed only the highlight. Two curved patches recovered the
authored distances to within 3.54% in this controlled run. Small radiance errors
can make that estimate much less precise.

**Inputs and protocol.** The [Infinite head](scene-source-format.md#character-bust)
by Lee Perry-Smith (CC BY 3.0, via three.js) supplies geometry, metre scale and
normals. The scan lacks separately estimated reflectance and scattering maps.
The [SDK fixture](https://github.com/The-Ludus-Project/Ludus/tree/develop/tests/sdk_consumer/skin_study)
replaces both maps and lights in memory. Its synthetic inputs and procedural
patches are Ludus work under MIT. Unitless linear Rec. 709 base colour is
(0.7, 0.5, 0.4), perceptual roughness 0.23, dielectric F0 0.04 and RGB
distance (0.0016, 0.00125, 0.001) m. Each control changes one quantity.
A black-albedo pass retains the surface lobe and the same random addresses.
Subtracting it isolates diffuse transport at depth one. The separation follows
[Weyrich et al., SIGGRAPH 2006, pp. 1013–1024](https://www.merl.com/publications/TR2006-071).

The two marks are glTF vertex indices 4300 (forehead) and 8404 (cheek).
Each camera looks along the negative vertex normal from 200 mm away, with
a 20 mm square field at the mark. A white 0.001 cd spot sits 20 mm above
the mark on that same axis, range 1 m, inner and outer cone cosines 0.995
and 0.980. Light and camera stay fixed across material edits. All measurements
use raw LUHDR01 radiance at unit exposure, 40 × 40 pixel centres, 48 samples
each and seed 2545. No filtering or display transform enters the measurements.
The original Editor front/back replay above remains separate.

Diffuse spread is the radiance-weighted RMS projected radius about the mark
within the inscribed 10 mm disk. Highlight width is the diameter of a circle
with the same area as the pixels at or above half the surface peak. The spot
is white, so one surface channel suffices. Width has a 0.5 mm pixel pitch.
Each cell lists CPU oracle / Metal compute. Distances and widths below are mm.

| Mark and edit | RGB diffuse spread | Width | Surface peak, linear |
| --- | --- | ---: | ---: |
| Forehead, base | 4.187, 3.903, 3.625 / 4.187, 3.903, 3.625 | 2.646 / 2.646 | 3.695805 / 3.695806 |
| Forehead, distances × 1.5 | 4.623, 4.379, 4.132 / 4.623, 4.379, 4.132 | 2.646 / 2.646 | 3.695805 / 3.695806 |
| Forehead, roughness 0.46 | 4.187, 3.903, 3.625 / 4.187, 3.903, 3.625 | 4.478 / 4.478 | 0.236516 / 0.236516 |
| Cheek, base | 3.987, 3.710, 3.444 / 3.987, 3.710, 3.444 | 1.128 / 1.128 | 2.027724 / 2.027682 |
| Cheek, distances × 1.5 | 4.397, 4.151, 3.914 / 4.397, 4.151, 3.914 | 1.128 / 1.128 | 2.027724 / 2.027682 |
| Cheek, roughness 0.46 | 3.987, 3.710, 3.444 / 3.987, 3.710, 3.444 | 2.459 / 2.459 | 0.226092 / 0.226092 |

**Distance fit.** Following the illumination comparison in
[Zhu et al., IEEE CG&A 33(3), pp. 35–40, Fig. 2](https://www.cs.wm.edu/~ppeers/publications/Zhu2013EDP/Zhu_CGA2013.pdf),
use open hemispheres of radius 6 and 12 mm and a flat disk of radius 100 mm.
The field spans 0.4 mm at the pole. Both 128 × 64 spherical maps have mean
incident radiance 1. The constant map is 1 everywhere and the gradient is
`1 + dot(poleNormal, incomingDirection)`. The synthetic subtraction replaces
polarized acquisition. The inferred quantity is Ludus's profile distance in
metres, independent of the paper's dipole calibration.

For a pole and chord length r, the area element is 2πr dr and the local
normal's axial component is 1 − r²/(2R²). The independent evaluator integrates
the two exponential moments out to min(20d, √2 R), including the open rim.
It multiplies the mean axial component by the first angular moment of the
Fresnel-transmitted cosine lobe and adds one. Minimize squared residuals
of gradient / constant diffuse means across both radii per channel over
0.05–10 mm. Only the two sky captures on each curved patch enter this fit.

| Edit | Authored RGB | CPU fit | Metal fit |
| --- | --- | --- | --- |
| Base | 1.600, 1.250, 1.000 | 1.657, 1.281, 1.016 | 1.656, 1.280, 1.016 |
| Albedo × 0.5 | 1.600, 1.250, 1.000 | 1.657, 1.281, 1.016 | 1.656, 1.280, 1.016 |
| Distances × 1.5 | 2.400, 1.875, 1.500 | 2.452, 1.901, 1.511 | 2.452, 1.901, 1.511 |

Halving colour halved both diffuse signals. The flat ratios stayed at
(1.6664, 1.6660, 1.6661) for both distances, so the plane alone cannot
identify d. Blue at 12 mm radius gave 1.6359, close enough to the flat
limit that ±1% gradient gain moved the blue fit from 1.015 to 0.680–1.342 mm.
At 6 mm radius the corresponding range was 0.814–1.268 mm. Increasing both
assumed curvatures by 5% lowered all fitted distances by 4.76%. Across all
16 independent ±0.5% multiplicative perturbations of the four diffuse means,
the base CPU fit shifted by 11.7%, 12.0%, 12.9% RMS. This tests conditioning
with synthetic noise. One matched seed cannot establish estimator bias.

**Held-out prediction.** With the fit fixed, convolve the flat spot's cosine,
range falloff and cone response with the profile in radial rings, clipping each
ring to the measurement disk. The prediction assumes an axial view and neglects
the negligible range window over the spot. Neither localized light nor either
bust view contributes to fitting. Base CPU predictions were (4.268, 3.972, 3.680)
versus (4.230, 3.938, 3.652) measured on both paths. With longer distances
the prediction was (4.654, 4.412, 4.166) versus (4.633, 4.391, 4.144).
The largest discrepancy was below 1%. The model idealizes the finite camera
footprint, tessellated cap normals and sampled sky. The cheek's narrower
response under identical inputs also shows why a flat prediction cannot be
applied directly to arbitrary facial geometry.

**Replay and scope.** The [paired measurements and hashes](../assets/renderer/reference-skin-bust/input-study.json)
use installed SDK `792fc671a`, Apple M5 Metal, macOS 26.6 (25G72).
Across 40 pairs the maximum per-channel sum of absolute pixel differences
divided by summed CPU radiance was 0.0111% or less (limit 1%). The replay
allows 10% fit error and 5% held-out spread error for finite sampling, checks
unchanged quantities within 0.5% and requires the expected direction of each
edit. Use the installed SDK's matching compiler and shader tools.

```sh
study=tests/sdk_consumer/skin_study
cmake -S "$study" -B out/study -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_PREFIX_PATH="$LUDUS_SDK" -DLUDUS_WARNINGS_AS_ERRORS=ON
cmake --build out/study
python3 -O "$study/test_study.py"
python3 "$study/verify.py" --binary out/study/skin_study --output out
```

Pass `--replay <printed-run-directory>` in place of `--binary` to verify the
saved raw images. This tests the reference renderer available to SDK apps.
It leaves the World inspector's independent inputs and the raster path unchanged.
A measured asset or an automatic fitting tool would need calibrated lighting,
known local geometry and an uncertainty check before publishing any material edits.

#### Narrow-spot reflection study

[#2542](https://github.com/The-Ludus-Project/Ludus/issues/2542) uses the
front face of the same skin slab, 6 m square and 1 m thick, with the RGB
distances (40, 20, 10) mm and base colour (0.8, 0.6, 0.4). A black baffle
0.5 m in front of the slab clips a normally incident directional light to a
uniform 64-sided spot of 10 mm circumradius. The incident power per channel is
the directional irradiance times the polygon area. The nearest other slab
surface is 1 m away, beyond the widest diffusion kernel's 0.8 m support.
The independent transport estimate uses the same finite box and source
polygon.

The paired `[skin-narrow-spot]` capture uses depth 1 and 500 orthographic
centre rays at 1 mm radial spacing. It subtracts raw radiance from a black
metallic/roughness control with the same dielectric specular lobe, converts
normal-view diffuse radiance to hemispherical exitance using the diffuse
lobe's Schlick factor, and integrates with annular area weights. Visibility sampling of the small aperture contributes most of
the capture variance at large radii. Integrating the declared diffusion
kernel deterministically gives a more precise model error. The convolution
uses disks of radii 9.988 and 10 mm to bracket the polygon's illumination
pointwise and normalizes both by the same incident power. These bounds also
cover the single-spoke approximation in the paired capture. Refining the
radial quadrature from 1 to 0.25 mm changes any annulus by at most 0.026
percentage points of incident power.

The [offline photon walk](../../scripts/python/skin_narrow_spot_transport.py)
samples exponential free flights, true absorption and isotropic collisions
(`g = 0`). The effective interface passes rays without bending or internal
reflection. At the front it applies the same single Schlick transmission as
the diffusion fixture, with `F₀ = 0.04` and half-vector cosine
`sqrt((1 + μ_exit) / 2)`. It scores first-order and higher-order escapes
separately. Rays leaving the sides or back exit the box. The comparison is
for the authored synthetic slab and its effective boundary.

To assign bulk coefficients to the authored surface parameters, invert
Chandrasekhar's index-matched half-space albedo `A = 1 − sqrt(1 − α) H(α, 1)`
for the single-scattering albedo `α`, using [Kawabata's integral for
`H`](https://arxiv.org/abs/1611.10197) (§2). Use Christensen and Burley's
perpendicular-incidence scale `ℓ = d (1.85 − A + 7 |A − 0.8|³)` from
[Pixar memo 15-04](https://www.seanet.com/~myandper/abstract/memo1504.htm)
to set the extinction mean free path `ℓ`. The RGB absorption coefficients
are (0.14565, 1.27005, 5.71664) m⁻¹ and the scattering coefficients are
(23.66387, 37.01478, 46.97040) m⁻¹. This matches diffuse albedo before
interface transmission while keeping the radial measurements independent of
the calibration.

Thanks to Matt Pharr and Pat Hanrahan,
[*Monte Carlo Evaluation of Non-Linear Scattering Equations for Subsurface
Reflection*, SIGGRAPH 2000, §§3–4](https://www.graphics.stanford.edu/papers/scatteringeqns/),
for motivating the scattering-order comparison.

The fixture uses a 3 % relative tolerance for integrated energy and a 10 %
relative `L1` tolerance for the annulus profile in each radial interval.
For the profile, sum absolute annulus errors and divide by the walk's
integrated energy over 0–25 mm (near) or 25–500 mm (far). These thresholds
characterize this fixture. The paired implementation check is separate and
uses a floor of 0.005 percentage points of incident power plus six standard
errors of the matched-seed differences per annulus and for the whole
500 mm disk.

On Apple M5 Metal (macOS 26.6, `macos-clang-profile`), the capture ran at
512 samples per probe with six matched seeds (1373–1378). The maximum
absolute CPU/GPU difference across the annuli and disk was
`4.47e-8` of incident power. Each table entry gives RGB percentages of
incident power. The CPU and GPU captures are identical at the displayed
precision. The walk's total is the sum of its single and higher columns.

| Radius (mm) | CPU and GPU capture | Diffusion integral | Walk, single order | Walk, higher orders |
| --- | ---: | ---: | ---: | ---: |
| 0–10 | 7.626 / 10.479 / 11.988 | 7.431 / 10.227 / 11.701 | 5.543 / 7.068 / 7.630 | 2.178 / 3.759 / 4.264 |
| 10–25 | 12.141 / 14.530 / 13.224 | 11.895 / 14.216 / 12.885 | 5.143 / 5.072 / 4.394 | 6.132 / 8.995 / 8.333 |
| 25–50 | 13.723 / 12.911 / 8.124 | 13.853 / 13.052 / 8.220 | 2.633 / 1.662 / 0.961 | 9.948 / 11.256 / 7.367 |
| 50–100 | 19.232 / 13.233 / 5.005 | 17.011 / 11.863 / 4.596 | 1.146 / 0.406 / 0.136 | 14.704 / 11.486 / 4.340 |
| 100–200 | 17.411 / 7.379 / 1.088 | 15.669 / 6.765 / 1.008 | 0.205 / 0.027 / 0.004 | 15.127 / 6.417 / 0.901 |
| 200–350 | 11.417 / 1.918 / 0.012 | 7.911 / 1.424 / 0.003 | 0.008 / 0.000 / 0.000 | 8.438 / 1.366 / 0.032 |
| 350–500 | 0.000 / 0.000 / 0.000 | 2.232 / 0.072 / 0.000 | 0.000 / 0.000 / 0.000 | 3.044 / 0.144 / 0.000 |
| **0–500** | **81.550 / 60.449 / 39.442** | **76.003 / 57.619 / 38.413** | **14.679 / 14.235 / 13.126** | **59.571 / 43.422 / 25.237** |

The direct captures' near profile errors against the walk are 5.1 %, 3.3 %
and 2.4 % (RGB). The far errors are 22.8 %, 9.1 % and 6.8 %. Disk energy
errors are +9.8 %, +4.8 % and +2.8 %. The capture disk's one-standard-error
uncertainties are 5.93, 2.72 and 1.08 percentage points of incident power.
Both traversals missed the aperture in the outermost annulus at this
sample count. An exploratory capture at 2048 samples per probe measured
red energy of 1.05 ± 0.67 percentage points there. These capture
uncertainties motivate using the deterministic integral for the model
tolerance.

The model errors below use the midpoint of the deterministic bounds. The
largest inscribed-to-circumscribed difference over the 500 mm disk is
0.184 percentage points of incident power. The error thresholds apply
to the integrated disk and the two radial intervals.

| Channel | Near profile error | Far profile error | Signed disk energy error |
| --- | ---: | ---: | ---: |
| Red | 4.8 % | 7.5 % | +2.36 % |
| Green | 3.0 % | 1.9 % | −0.07 % |
| Blue | 1.4 % | 2.6 % | +0.13 % |

The model meets those thresholds on the selected fixture. Within the far
field, the red 350–500 mm annulus is 26.7 % below the walk. Over 99.99 % of
the walk's energy there comes from higher scattering orders. The red
0–25 mm interval receives 56 % of its energy from the first scattering
order and has a 4.8 % profile error. This supports comparing the narrow
spot against the dipole's separate scattering terms in
[#2543](https://github.com/The-Ludus-Project/Ludus/issues/2543).

**Transport sampling uncertainty.** Six independent batches of 262,144
photons per channel give maximum one-standard-error uncertainties of
0.0312, 0.0353 and 0.0334 percentage points of incident power across the
red, green and blue annuli. The full 500 mm disk's corresponding
uncertainties are 0.0201, 0.0409 and 0.0160 percentage points. A zero-count
bin has a one-sided 95 % upper bound of 0.00019 percentage points. The
first-order totals across the front face agree with the half-space
first-order escape integral within 1.6 standard errors.

To reproduce the measurements, run the renderer capture and the independent
transport script from the repository root.

```bash
ctest --preset macos-clang-profile -R 'Reference skin matches CPU and GPU reflected energy around a narrow light spot' --verbose
python3 scripts/python/skin_narrow_spot_transport.py
```

#### Jensen dipole comparison

[#2543](https://github.com/The-Ludus-Project/Ludus/issues/2543) evaluates
[Jensen, Marschner, Levoy and Hanrahan, *A Practical Model for Subsurface Light
Transport*, SIGGRAPH 2001, §§2.1–2.4](https://graphics.stanford.edu/papers/bssrdf/)
on the same normally illuminated 64-sided aperture, RGB bulk coefficients
and isotropic phase function as the photon walk. Both Jensen terms are
evaluated for a half-space. The walk uses the finite slab described above
and records losses to its other faces. The red walk sends 1.54 % of
photons through those faces, much smaller than the 14.25 percentage
point difference in red disk energy.

The [offline evaluator](../../scripts/python/skin_narrow_spot_dipole.py)
uses the fixture's index-matched directions and zero diffuse internal
reflection, which sets Jensen's boundary parameter to 1. It applies the
walk's single transmission weight `0.96 × exit_filter(μ)` to both terms.
Equation 6 integrates the entry and exit attenuation along the refracted
ray. Here the directions pass straight through the boundary. For exit cosine
`μ` and depth `z`, the lateral displacement is `z sqrt(1 − μ²) / μ`.
The hemispherical integral weights the outgoing radiance by `μ`. For the
multiple-scattering term, take the normal gradient of the dipole fluence
in §2.1 and integrate the outgoing Lambertian lobe with the same transmission
weight. The real and virtual source depths are `ℓ` and `7ℓ/3`. The code
averages both terms over uniform incident power on the polygon and
subtracts cumulative disk integrals to obtain the annuli. It uses the
amplitudes implied by the shared coefficients directly.

Each cell gives RGB percentages of incident power. The normalized-diffusion
columns reuse the paired CPU and Metal capture and the midpoint of the
deterministic kernel bounds above. The walk column gives the total across
all scattering orders. Doubling the polygon, azimuth and exit-angle
quadrature resolutions changed each Jensen term by at most 0.0094 percentage
points in any annulus.

| Radius (mm) | Jensen single | Jensen dipole | Jensen sum | Walk total | Diffusion capture | Diffusion integral |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 0–10 | 5.510 / 7.063 / 7.612 | 1.473 / 3.193 / 4.376 | 6.983 / 10.257 / 11.988 | 7.721 / 10.827 / 11.894 | 7.626 / 10.479 / 11.988 | 7.431 / 10.227 / 11.701 |
| 10–25 | 5.137 / 5.085 / 4.417 | 6.419 / 11.357 / 12.321 | 11.555 / 16.443 / 16.738 | 11.276 / 14.067 / 12.728 | 12.141 / 14.530 / 13.224 | 11.895 / 14.216 / 12.885 |
| 25–50 | 2.642 / 1.663 / 0.960 | 13.706 / 16.547 / 11.738 | 16.348 / 18.211 / 12.697 | 12.581 / 12.918 / 8.328 | 13.723 / 12.911 / 8.124 | 13.853 / 13.052 / 8.220 |
| 50–100 | 1.139 / 0.399 / 0.137 | 20.482 / 15.675 / 6.010 | 21.620 / 16.074 / 6.146 | 15.850 / 11.891 / 4.476 | 19.232 / 13.233 / 5.005 | 17.011 / 11.863 / 4.596 |
| 100–200 | 0.202 / 0.028 / 0.004 | 19.030 / 7.687 / 1.015 | 19.233 / 7.714 / 1.019 | 15.332 / 6.444 / 0.905 | 17.411 / 7.379 / 1.088 | 15.669 / 6.765 / 1.008 |
| 200–350 | 0.008 / 0.000 / 0.000 | 9.514 / 1.457 / 0.030 | 9.523 / 1.457 / 0.030 | 8.446 / 1.366 / 0.032 | 11.417 / 1.918 / 0.012 | 7.911 / 1.424 / 0.003 |
| 350–500 | 0.000 / 0.000 / 0.000 | 3.243 / 0.141 / 0.000 | 3.244 / 0.141 / 0.000 | 3.044 / 0.144 / 0.000 | 0.000 / 0.000 / 0.000 | 2.232 / 0.072 / 0.000 |
| Near, 0–25 | 10.647 / 12.149 / 12.029 | 7.891 / 14.550 / 16.696 | 18.538 / 26.699 / 28.726 | 18.997 / 24.894 / 24.622 | 19.767 / 25.009 / 25.212 | 19.326 / 24.443 / 24.586 |
| Far, 25–500 | 3.991 / 2.090 / 1.100 | 65.976 / 41.507 / 18.791 | 69.966 / 43.597 / 19.892 | 55.254 / 32.763 / 13.741 | 61.783 / 35.441 / 14.229 | 56.676 / 33.176 / 13.827 |
| Disk, 0–500 | 14.638 / 14.239 / 13.130 | 73.867 / 56.057 / 35.488 | 88.505 / 70.296 / 48.617 | 74.250 / 57.657 / 38.363 | 81.550 / 60.449 / 39.442 | 76.003 / 57.619 / 38.413 |

The Jensen single-scattering disk estimate is within 0.042 percentage
points of the walk's first-order estimate in each channel. In the first red
annulus, the dipole underestimates higher-order return by 0.71 percentage
points. Across 25–500 mm, its higher-order estimate exceeds the walk by
14.72 / 10.84 / 6.15 percentage points (RGB). The combined Jensen
model overshoots the walk's disk energy by 19.2 / 21.9 / 26.7 %.

At 350–500 mm the dipole accounts for almost the entire Jensen red result.
Its red sum is 6.6 % above the walk, while normalized diffusion is 26.7 %
below it. This tail discrepancy concerns higher orders of scattering. Over
the full disk, normalized diffusion is closer to the independent transport
estimate in all three channels. Both reference renderers continue to use
normalized diffusion, including for editor captures and SDK consumers.

Run the evaluator from the repository root. The commands in the preceding
section reproduce the walk and the paired captures.

```bash
python3 scripts/python/skin_narrow_spot_dipole.py
```

#### Oblique narrow-spot reflection study

The oblique study repeats the normal-incidence narrow spot alongside light travelling at +45° and −45° in
the world XZ plane. The baffle moves by −0.5 m and +0.5 m along X, respectively,
to keep the same 64-sided aperture footprint on the slab. The light intensity
is divided by the incident cosine, so the surface irradiance is 3 and the
incident power per RGB channel is 0.000940965 in scene-linear units for all
three directions. The material and bulk coefficients are those of the
synthetic narrow-spot skin slab above. [#2546](https://github.com/The-Ludus-Project/Ludus/issues/2546)

The `[skin-oblique-spot]` fixture uses the production CPU and GPU-compute
captures at depth one, with 16 evenly spaced azimuths and 100 radial midpoints
every 5 mm over a disk of radius 500 mm. Probes point along +Z from just behind
the baffle. Each traversal subtracts its own black-surface specular control at
the same incidence. The area weights are `2πr Δr / 16`. The raw metric is
integrated normal-view scene-linear scattered radiance divided by the common
incident power, in sr⁻¹. Multiply by that power to recover the raw integral
for the authored light. Centroid and signed half-plane imbalance use a copy of
the mean profile normalized by its total. Imbalance is the normalized weight
on +X minus the weight on −X. Positive centroid and imbalance indicate a shift
in the direction of the +45° beam.

The same six seeds drive both tracers and all three directions. The raw pixel
and AOV checks reuse the skin fixture's tolerances. For disk radiance, the
narrow-spot parity floor of 0.005 percentage points of incident power is
converted to normal-view units. The centroid and imbalance floors are 0.1 mm
and 0.02 percentage points. Each floor is added to six standard errors of the
matched difference. The same paired comparisons check that either oblique
profile retains the normal profile's shape and that the two tilted profiles
have equal raw disk radiance.

Thanks to Shiyu Liang, Yang Gao, Chonghao Hu, Aimin Hao and Hong Qin for
[*Efficient Photon Beam Diffusion for Directional Subsurface Scattering*,
TVCG 31(9), pp. 5348–5363](https://doi.org/10.1109/TVCG.2024.3447668). Their
in-medium beams motivate testing the entry direction. The independent
directional study retains that direction in a finite-slab photon walk. It
uses the calibrated, isotropically scattering bulk and the same effective
index-matched boundary as the normal-incidence comparison. At each collision,
a next-event score follows the normal back to the front, weighted by the
probability of no further collision, `exp(−z/ℓ)`, the isotropic phase density
`1/(4π)`, and the same single Schlick factor as the normal-view production
measurement. An analytic first-order integral checks the detector and the
incident cosine. All orders contribute to the disk measurements. Independent
batch halves check convergence. The displacement applies to this synthetic
material and effective boundary. A dielectric interface with refraction or
anisotropic scatter would require its own measurement.

The study uses a centroid tolerance of 1 mm, one tenth of the source radius.
It carries over the normal-spot study's 10 % normalized profile and 3 %
relative raw energy tolerances. The absolute half-plane imbalance is a lower
bound on the normalized profile's `L1` error against any symmetric model.
The deterministic radial kernel has zero centroid and imbalance for all
three directions. Its raw energy uses the same inscribed and circumscribed
source disks and 0.25 mm quadrature as the normal-spot study, scored in
normal-view units. This avoids using aperture-hit noise to decide whether a
model tolerance is exceeded.

On Apple M5 Metal (macOS 26.6), the paired capture used 32 samples per probe
for seeds 1373–1378. The CPU and GPU values agree at the displayed precision.
The largest matched difference was `3.2e-06` mm
for centroid, `1e-05` percentage points for imbalance and
`7.8e-09` sr⁻¹ for raw disk radiance. Error bars are one standard error
across the six seeds. Rare aperture hits at large radii contribute substantial
variance to the absolute measurements. Matched-angle differences retain the
covariance, and the deterministic kernel measures the underlying model limit.

| Incidence | Channel | CPU and GPU centroid (mm) | CPU and GPU imbalance (%) | CPU and GPU raw radiance (sr⁻¹) |
| --- | --- | ---: | ---: | ---: |
| Normal | R | -5.48 ± 24.31 | 3.07 ± 17.27 | 0.2610 ± 0.0429 |
| Normal | G | -2.96 ± 8.92 | 0.73 ± 9.33 | 0.2017 ± 0.0211 |
| Normal | B | 0.01 ± 1.93 | 0.25 ± 6.29 | 0.1352 ± 0.0070 |
| +45° | R | -5.48 ± 24.23 | 2.70 ± 17.22 | 0.2618 ± 0.0430 |
| +45° | G | -2.97 ± 8.88 | 0.27 ± 9.31 | 0.2026 ± 0.0213 |
| +45° | B | -0.02 ± 1.91 | -0.43 ± 6.39 | 0.1361 ± 0.0071 |
| −45° | R | 4.65 ± 23.98 | 9.19 ± 18.15 | 0.2514 ± 0.0429 |
| −45° | G | 0.90 ± 8.77 | 3.21 ± 10.31 | 0.2007 ± 0.0208 |
| −45° | B | 0.36 ± 2.00 | 0.35 ± 6.68 | 0.1367 ± 0.0068 |

The [Vulkan run on Intel UHD Graphics 620](https://github.com/The-Ludus-Project/Ludus/issues/3132#issuecomment-8127531723)
used the same six seeds and 32 samples per probe. All 27 matched comparisons
passed, and both tracers passed the normal and mirrored controls. Across RGB and all three
angles, the largest absolute CPU–GPU differences were 0.000124 mm in centroid,
0.000207 percentage points in imbalance and `2.58e-6` sr⁻¹ in raw disk radiance.

The independent directional walk used 12 batches of 262,144 photons for each
channel and incidence. The two six-batch halves differed by at most 0.106 mm
in centroid, 0.235 percentage points in imbalance, and 0.000232 sr⁻¹ in raw
disk radiance. Three pooled standard errors were at most 0.251 mm, 0.241
percentage points, and 0.000443 sr⁻¹, respectively. The analytic first-order
checks passed. The normal centroid stayed within 0.10 mm of zero and the
mirrored centroids summed to within 0.051 mm of zero.

| Incidence | Channel | Walk centroid (mm) | Walk imbalance (%) | Walk raw radiance (sr⁻¹) | Diffusion raw error |
| --- | --- | ---: | ---: | ---: | ---: |
| Normal | R | −0.02 ± 0.08 | 0.03 ± 0.05 | 0.23851 ± 0.00013 | +1.44 % |
| Normal | G | −0.10 ± 0.03 | −0.11 ± 0.05 | 0.17809 ± 0.00006 | +3.00 % |
| Normal | B | 0.01 ± 0.02 | 0.03 ± 0.05 | 0.11312 ± 0.00006 | +8.10 % |
| +45° | R | 28.24 ± 0.07 | 44.18 ± 0.05 | 0.23909 ± 0.00015 | +1.19 % |
| +45° | G | 17.21 ± 0.05 | 47.00 ± 0.05 | 0.18414 ± 0.00011 | −0.39 % |
| +45° | B | 11.12 ± 0.02 | 49.87 ± 0.05 | 0.12160 ± 0.00008 | +0.56 % |
| −45° | R | −28.18 ± 0.07 | −44.21 ± 0.06 | 0.23903 ± 0.00009 | +1.22 % |
| −45° | G | −17.25 ± 0.04 | −46.98 ± 0.05 | 0.18419 ± 0.00010 | −0.42 % |
| −45° | B | −11.09 ± 0.02 | −49.76 ± 0.08 | 0.12151 ± 0.00004 | +0.64 % |

The diffusion error uses the midpoint of the deterministic energy bounds.
At either oblique angle, the synthetic skin's model centroid error is
11.09–28.24 mm against a 1 mm tolerance. Its half-plane imbalance establishes
a 44.18–49.87 % lower bound on normalized profile error against the 10 %
tolerance. All oblique raw radiance errors are within 1.23 %, meeting the 3 %
energy tolerance. Under normal incidence, blue exceeds the raw tolerance by
about five percentage points. The normal-incidence green result lies near
the tolerance given the polygon bounds and sampling error.
The measured profile gap motivates the directional transport comparison in
[#3146](https://github.com/The-Ludus-Project/Ludus/issues/3146).

```bash
ctest --preset macos-clang-profile -R 'Reference skin measures narrow-spot directionality' --verbose
python3 scripts/python/skin_narrow_spot_transport.py --oblique
```

#### Can the first scatter explain the oblique shift?

For [#3146](https://github.com/The-Ludus-Project/Ludus/issues/3146), the
`--oblique` command above also tests a split suggested by Tianyi Zhang and
Eugene d’Eon, [*Real-Time Subsurface Scattering via Hybrid ReSTIR-Path-Tracing
and Diffusion*, SIGGRAPH 2025 Advances, slides 44–46 and 71–78](https://advances.realtimerendering.com/s2025/content/sss-siggraph-2025-advances-published.pdf#page=67).
They trace zero and one scattering event and remove single scattering from
the diffusion profile to avoid counting it twice. The zero-event beam exits
the rear of this index-matched slab and contributes nothing to front reflection.

Give the hybrid the walk's single-scattering profile and the exact disk
radiance from all higher orders, spread symmetrically about the spot.
This isolates the effect of losing direction after the first collision.
It bypasses the talk's semi-infinite, index-1.4 fit and reservoir sampling.
Refraction would change the incident path and exit weights. Anisotropy
would change the collision directions. Either needs a new control.

For each in-disk score `w` at order two or higher, accumulate `x w` and
`sign(x) w`. Divide each sum by the pooled **all-order** disk radiance.
These are the walk minus hybrid centroid and half-plane imbalance because
the symmetric term contributes zero to both numerators. The absolute
imbalance difference bounds the normalized profile L1 error from below.
A small bound cannot establish profile agreement. The shared raw radiance
gives zero error by construction against the 3% tolerance.

The same 12 batches of 262,144 photons per channel and angle give the
following RGB results. The largest standard errors on the paired differences
were 0.084 mm and 0.057 percentage points. Independent half runs differed
by at most 0.106 mm and 0.188 percentage points.

| Incidence | Walk minus hybrid centroid (mm) | Walk minus hybrid imbalance (%) | Shared disk radiance (sr⁻¹) |
| --- | --- | --- | --- |
| Normal | −0.02 / −0.10 / +0.01 | +0.02 / −0.10 / +0.02 | 0.23851 / 0.17809 / 0.11312 |
| +45° | +25.00 / +14.66 / +8.54 | +29.45 / +30.65 / +29.64 | 0.23909 / 0.18414 / 0.12160 |
| −45° | −24.95 / −14.71 / −8.50 | −29.44 / −30.65 / −29.53 | 0.23903 / 0.18419 / 0.12151 |

**Decision.** Reject a centered, symmetric multiple-scattering term for
this directional target. At +45° the first scatter accounts for only
3.24 mm of the red channel's 28.24 mm displacement. Both tilts miss the
1 mm centroid and 10% normalized profile limits in every channel. Even
lowering total radiance by the allowed 3% while holding the single scatter
fixed would increase that 3.24 mm by only 0.10 mm. A future candidate needs
to carry the illumination direction into higher orders. Keep the existing
paired skin model and its documented limits. This experiment measures
front reflection on the thick slab and says nothing about the cost or
quality of raster transmission on the bust.

#### Photon beam diffusion cross-check

[#2547](https://github.com/The-Ludus-Project/Ludus/issues/2547) compares
normalized diffusion, offline photon beam diffusion (PBD), and an independent
finite-box photon walk. It uses the same 64-sided, 10 mm spot, 6 m square face,
calibrated RGB coefficients, and 0° and ±45° directions described above.
All measurements divide by the common incident power of 0.000940965 per
channel. The 5 mm stress case changes only the slab thickness. Its optical
depths at normal incidence are 0.119, 0.191 and 0.263 (RGB), compared with
23.81, 38.28 and 52.69 for the 1 m slab.

Thanks to Ralf Habel, Per H. Christensen and Wojciech Jarosz,
[*Photon Beam Diffusion: A Hybrid Monte Carlo Method for Subsurface Scattering*, EGSR 2013](https://cs.dartmouth.edu/~wjarosz/publications/habel13pbd.html),
§§2.2 and 3.2–3.5. The [offline evaluator](../../scripts/python/skin_narrow_spot_beam.py)
integrates their extended source along the in-medium beam. It uses the fluence
and normal-flux terms of Grosjean diffusion, the near-source correction from
Eq. (12), and a mirrored image series between the two extrapolated planes.
The series includes negative image sources with the opposite sign and the
beam stops at the rear face. This planar model omits the lateral walls of
the 6 m square. Single scattering uses exactly one unreduced
source factor `σ_s exp(−σ_t t)` per the
[July 2013 errata](https://cs.dartmouth.edu/~wjarosz/publications/habel13pbd-errata.pdf).
It projects the actual outgoing flight to the front for hemispherical
measurements. The normal-view detector evaluates the single flight along
the normal and uses a diffuse exit lobe for the PBD multiple-scattering term.

Both offline methods retain the fixture's effective index-matched directions,
isotropic bulk scattering and single Schlick weight. The hemispherical
detector weights by the outgoing cosine through the projected solid angle,
and the normal-view detector uses the incident cosine in the half-vector
factor. The photon walk samples real flights and absorption, separates one
from two or more collisions, and discards rays escaping the other box faces.
Each surviving collision also scores `exp(−σ_t z)/(4π)` toward the front
normal, before the common Schlick weight. Normalized diffusion supplies one
aggregate profile with zero centroid and equal directional widths. Its
front-lit profile is thickness independent for this planar setup.

Annulus values and energy are raw hemispherical fractions of incident power.
The oblique centroid and widths use the 500 mm disk and the same normal-view
detector as the paired capture above. Width is one standard deviation of the
normalized spatial profile along X (centered on its centroid) or across Y
(centered on zero by reflection symmetry). The normal-view disk integral
retains its raw units of sr⁻¹.

The evaluator checks independent halves of 12 photon batches per channel and
angle. Each batch launches 262,144 photons for the 1 m slab and 1,048,576
for the 5 mm slab, where higher-order reflection is rarer. It also compares
six scrambled Sobol replicates at 131,072 and 262,144 points. The image
series doubles from four to eight pairs on each side for the 1 m slab and
from 24 to 48 for the 5 mm slab. Absolute convergence limits are 0.10 percentage
points per annulus, 0.15 percentage points per disk, 0.001 sr⁻¹ for the
normal-view disk and 0.5 mm for the centroid and widths. The checks cover
the split terms and their sum. The first-order annuli from PBD must agree
with the walk within six combined standard errors and an absolute floor of
0.001 percentage points. The first-order normal-view return is also checked
against the integrated entry and exit exponential. A normal centroid and
mirrored oblique measurements check the detector orientation.

The walk's largest half-run drifts were 0.069 percentage points in an
annulus, 0.071 percentage points over the disk, 0.000319 sr⁻¹ in normal-view
radiance and 0.472 mm in centroid or width. Its largest three-standard-error
bounds were 0.084 percentage points in an annulus, 0.113 percentage points
over the disk, 0.000419 sr⁻¹ and 0.355 mm. Doubling the beam integration
resolution and image count changed an annulus by at most 0.014 percentage
points and a centroid or width by at most 0.019 mm. All single-scattering
checks passed. For the red 5 mm slab, the slowest-decaying image series,
doubling from 24 to 48 image pairs at fixed beam samples changed the
multiple-scattering width by at most 0.019 mm.

**Normal incidence.** Each cell gives RGB percentages of incident power.
The walk columns separate one bulk collision from two or more. The last
column integrates the existing normalized-diffusion kernel over the
same source polygon and measurement disk.

| Radius (mm) | Walk single | Walk multiple | PBD single | PBD multiple | PBD total | Normalized diffusion |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 0–10 | 5.522 / 7.042 / 7.592 | 2.164 / 3.746 / 4.287 | 5.518 / 7.069 / 7.617 | 2.670 / 4.552 / 5.114 | 8.188 / 11.621 / 12.730 | 7.429 / 10.222 / 11.699 |
| 10–25 | 5.113 / 5.089 / 4.398 | 6.157 / 9.000 / 8.339 | 5.127 / 5.080 / 4.413 | 7.415 / 10.836 / 10.104 | 12.542 / 15.916 / 14.517 | 11.895 / 14.209 / 12.877 |
| 25–50 | 2.645 / 1.661 / 0.951 | 9.952 / 11.240 / 7.401 | 2.643 / 1.663 / 0.959 | 12.193 / 13.750 / 9.221 | 14.836 / 15.414 / 10.181 | 13.841 / 13.046 / 8.216 |
| 50–100 | 1.146 / 0.400 / 0.139 | 14.727 / 11.458 / 4.352 | 1.138 / 0.399 / 0.137 | 17.594 / 13.328 / 5.356 | 18.732 / 13.727 / 5.493 | 17.006 / 11.862 / 4.593 |
| 100–200 | 0.203 / 0.027 / 0.004 | 15.157 / 6.403 / 0.904 | 0.202 / 0.028 / 0.004 | 16.668 / 6.932 / 1.116 | 16.871 / 6.960 / 1.120 | 15.662 / 6.762 / 1.009 |
| 200–350 | 0.007 / 0.000 / 0.000 | 8.448 / 1.365 / 0.036 | 0.008 / 0.000 / 0.000 | 8.697 / 1.434 / 0.046 | 8.705 / 1.434 / 0.046 | 7.908 / 1.422 / 0.003 |
| 350–500 | 0.000 / 0.000 / 0.000 | 3.048 / 0.140 / 0.000 | 0.000 / 0.000 / 0.000 | 3.077 / 0.151 / 0.000 | 3.078 / 0.151 / 0.000 | 2.231 / 0.072 / 0.000 |
| **Disk** | 14.636 / 14.219 / 13.083 | 59.654 / 43.352 / 25.319 | 14.637 / 14.239 / 13.129 | 68.314 / 50.985 / 30.957 | 82.951 / 65.224 / 44.086 | 75.972 / 57.595 / 38.397 |

The 1 m walk returns 74.29 / 57.57 / 38.40 % over the disk. Normalized
diffusion's signed disk errors are +2.27 / +0.04 / −0.01 %. Its relative
annulus L1 errors are 4.65 / 2.76 / 1.30 % at 0–25 mm and
7.31 / 1.85 / 2.70 % at 25–500 mm. The PBD disk errors are
+11.66 / +13.29 / +14.80 %. Its L1 errors in the same intervals are
9.36 / 10.69 / 10.69 % and 12.45 / 15.27 / 22.15 %. First-order estimates
agree, so the excess energy lies in PBD's multiple-scattering term.

The 5 mm slab returns much less power. The table gives the thin-slab
profile in the same units. Normalized diffusion retains the values in
the 1 m table.

| Radius (mm) | Walk single | Walk multiple | PBD single | PBD multiple | PBD total |
| --- | ---: | ---: | ---: | ---: | ---: |
| 0–10 | 3.127 / 4.509 / 5.309 | 0.390 / 0.885 / 1.291 | 3.134 / 4.521 / 5.310 | 0.579 / 1.349 / 1.940 | 3.713 / 5.871 / 7.250 |
| 10–25 | 1.088 / 1.423 / 1.527 | 0.364 / 0.762 / 1.025 | 1.084 / 1.424 / 1.531 | 0.831 / 1.768 / 2.255 | 1.916 / 3.192 / 3.785 |
| 25–50 | 0.135 / 0.127 / 0.103 | 0.146 / 0.239 / 0.249 | 0.134 / 0.129 / 0.102 | 0.769 / 1.066 / 0.979 | 0.904 / 1.195 / 1.081 |
| 50–100 | 0.028 / 0.016 / 0.008 | 0.062 / 0.062 / 0.043 | 0.028 / 0.017 / 0.009 | 0.428 / 0.272 / 0.153 | 0.456 / 0.289 / 0.161 |
| 100–200 | 0.003 / 0.001 / 0.000 | 0.013 / 0.005 / 0.002 | 0.003 / 0.001 / 0.000 | 0.051 / 0.009 / 0.002 | 0.054 / 0.010 / 0.002 |
| 200–350 | 0.000 / 0.000 / 0.000 | 0.001 / 0.000 / 0.000 | 0.000 / 0.000 / 0.000 | 0.000 / 0.000 / 0.000 | 0.001 / 0.000 / 0.000 |
| 350–500 | 0.000 / 0.000 / 0.000 | 0.000 / 0.000 / 0.000 | 0.000 / 0.000 / 0.000 | 0.000 / 0.000 / 0.000 | 0.000 / 0.000 / 0.000 |
| **Disk** | 4.381 / 6.076 / 6.948 | 0.975 / 1.953 / 2.609 | 4.384 / 6.092 / 6.951 | 2.659 / 4.464 / 5.329 | 7.043 / 10.556 / 12.280 |

The thin-slab walk returns 5.36 / 8.03 / 9.56 % over the disk. PBD's
multiple-scattering return is 2.73 / 2.29 / 2.04 times the walk's. Its
first-order return still agrees with the walk. The mirrored diffusion
sources account for the rear plane in the analytic boundary condition.
At less than one extinction mean free path, few photons scatter repeatedly
before escape. The extrapolated boundary and diffuse exit lobe
overestimate both the energy and spread of that low-order return. This comparison measures front
reflection only. Thin-feature transmission and its energy budget are
tracked in [#2552](https://github.com/The-Ludus-Project/Ludus/issues/2552).

**Oblique incidence.** Rows give RGB values at +45°. At −45° the centroid
reverses and the widths agree. The maximum mirror residuals across the
two slab thicknesses, methods and orders are 0.030 mm in centroid and
0.203 mm in either width. At normal incidence, the profile centroid is
zero by symmetry.

| Slab | Method and scattering order | X centroid (mm) | Along X (mm) | Across Y (mm) | Disk radiance (sr⁻¹) |
| --- | --- | ---: | ---: | ---: | ---: |
| 1 m | walk 1 | 17.40 / 10.81 / 7.86 | 18.10 / 11.91 / 9.31 | 5.00 / 5.00 / 5.00 | 0.04446 / 0.04329 / 0.03988 |
| 1 m | walk 2+ | 30.71 / 19.09 / 12.74 | 113.33 / 59.52 / 31.02 | 110.33 / 57.20 / 28.86 | 0.19460 / 0.14092 / 0.08165 |
| 1 m | walk total | 28.24 / 17.15 / 11.14 | 102.68 / 52.50 / 26.08 | 99.56 / 50.08 / 23.82 | 0.23907 / 0.18421 / 0.12153 |
| 1 m | PBD 1 | 17.40 / 10.82 / 7.86 | 18.10 / 11.92 / 9.31 | 5.00 / 5.00 / 5.00 | 0.04448 / 0.04327 / 0.03990 |
| 1 m | PBD 2+ | 26.91 / 16.46 / 10.85 | 104.07 / 56.12 / 31.65 | 101.30 / 54.00 / 30.02 | 0.22416 / 0.17259 / 0.10859 |
| 1 m | PBD total | 25.33 / 15.33 / 10.05 | 95.42 / 50.52 / 27.52 | 92.56 / 48.33 / 25.80 | 0.26864 / 0.21586 / 0.14848 |
| 1 m | diffusion | 0.00 / 0.00 / 0.00 | 94.92 / 52.20 / 26.46 | 94.92 / 52.20 / 26.46 | 0.24185 / 0.18335 / 0.12223 |
| 5 mm | walk 1 | 2.38 / 2.31 / 2.24 | 5.20 / 5.20 / 5.19 | 5.00 / 5.00 / 5.00 | 0.01111 / 0.01601 / 0.01879 |
| 5 mm | walk 2+ | 2.38 / 2.41 / 2.33 | 19.25 / 13.95 / 11.41 | 19.27 / 13.86 / 11.32 | 0.00248 / 0.00517 / 0.00710 |
| 5 mm | walk total | 2.38 / 2.34 / 2.26 | 9.47 / 8.24 / 7.43 | 9.39 / 8.11 / 7.30 | 0.01359 / 0.02117 / 0.02589 |
| 5 mm | PBD 1 | 2.38 / 2.31 / 2.24 | 5.20 / 5.20 / 5.20 | 5.00 / 5.00 / 5.00 | 0.01111 / 0.01601 / 0.01877 |
| 5 mm | PBD 2+ | 2.63 / 2.58 / 2.52 | 27.28 / 18.49 / 15.13 | 27.24 / 18.44 / 15.06 | 0.01214 / 0.02012 / 0.02365 |
| 5 mm | PBD total | 2.51 / 2.46 / 2.39 | 20.04 / 14.23 / 11.81 | 19.99 / 14.15 / 11.73 | 0.02325 / 0.03613 / 0.04242 |

On the 1 m slab, normalized diffusion misses the walk's 11.14–28.24 mm
oblique displacement. PBD reduces the centroid error to 1.08–2.91 mm
across both tilts. The remaining error exceeds the 1 mm tolerance in
every channel. PBD overestimates +45° disk radiance by
12.37 / 17.18 / 22.18 %, against the 3 % tolerance. Normalized diffusion
is within 1.17 % at +45°. At 5 mm, the two split PBD terms still
produce a centroid within 0.14 mm of the walk once combined. The
multiple-scattering term makes the combined widths 59–112 % too large
and the +45° disk radiance 64–71 % too high.

The measured shift justifies a separate directional reference transport
extension under [#3146](https://github.com/The-Ludus-Project/Ludus/issues/3146).
The candidate needs to improve the oblique profile while retaining the
normal-incidence energy and profile bounds. These results leave normalized
diffusion as the selected production estimator for engine, editor reference
captures and SDK consumers. Any directional material would need the paired
CPU oracle and GPU-compute implementation and a matched raw comparison.
Backend evidence for the selected material comes from the existing
[Metal parity capture](#oblique-narrow-spot-reflection-study).

To reproduce the comparison from the repository root:

```bash
python3 -m venv out/skin-beam
out/skin-beam/bin/python -m pip install numpy==2.3.5 scipy==1.16.3
out/skin-beam/bin/python -W error scripts/python/skin_narrow_spot_beam.py
```

## Implementation phases and acceptance

Complete prepared-scene acceptance uses the existing installed-SDK reference
consumer and an independent serialized-bundle verifier. See the
[full prepared-scene renderer acceptance workflow](../examples/reference-scene.md#full-prepared-scene-renderer-acceptance)
for exact resource/triangle accounting, source-order versus optimized raster
pixels, detached-owner captures, optional native/CPU parity and provenance.
Passing that admitted RGB profile does not qualify arbitrary source materials,
scene-scale performance or the remaining L6 effects.

These phases complement RHI R0–R5; they do not rename or claim completion of them.

| Phase | Deliverable and prerequisites | Acceptance |
| --- | --- | --- |
| L0: portable scene packets (implemented) | R1 static flat/unlit meshes with fixed transforms, immutable snapshots, CPU visibility, ordered 2D overlays, error materials; remain within current limits and R1-compatible depth | Public-only SDK fixture on Vulkan/Metal/WebGPU/WebGL; invalid/stale inputs, capacity failure and pixels match an unsorted direct path |
| L1: views and depth (implemented) | GDI/RHI explicit attachments, clear/compare state and frame retention; orthographic/perspective, virtual screens, offscreen/split views | Reverse-Z ordering, clip/UV orientation, letterbox picking, DPI, zero extent, resize and neighboring view preservation |
| L2: mutable data and overlays (implemented) | Completion-scoped replacement uploads; dynamic instances, debug triangles, R8 text adapter | In-flight overwrite stress, line near-plane/degenerate cases, painter/scissor order, atlas pressure, CPU text fixtures and loss/restart |
| L3: material/content versions (implemented) | Cook/reflection/layout expansion, texture formats/mips and pipeline prewarm | Per-target layout fixtures; invalid reload preserves old image; mip/color semantics; bounded cache/upload overlap and deterministic fallback |
| L4: lighting baseline and RGB surface fidelity (implemented) | Lit material, opt-in packed normal/roughness/metallic map, bounded direct lists, environment, shadows, baked assets, linear intermediate/output | Reference BRDF/color tests; no double lighting, shadow invalidation/atlas borders, saturation/overflow and LDR/HDR capability variants |
| L5: measured scaling (portable implementation) | Opt-in CPU clustered forward, grouped culling and authored LOD; optional native parallel recording deferred | Dense-light and many-object fixtures; direct-path comparisons, overflow correctness, physical GPU median/tail/memory/latency evidence |
| L5.1: budgeted scene capacity (implemented) | Initialization-time registry and snapshot/view workspace reservations; full-order borrowed diagnostics; budgeted RT0 records and configurable static TLAS instance limits | Above-default capacity, partial groups, exact-budget rejection, detached/in-flight retention, stale handles and recovery |
| L6: optional advanced effects | Temporal/GPU-driven/virtual-residency plans and the RT0–RT4 ray plan | Capability probes and disabled-path support; image/temporal tests and workload-specific gains before default enablement |

Use empty, single triangle, Cornell box, transparent intersections, split-screen,
many small meshes, many lights, heavy overdraw, animated bounds, streamed textures,
multilingual overlays and repeated resize/reload/loss scenes. Separate software-GPU
CI from physical GPU performance evidence. Required implementation checks are
warning-clean pinned builds, meaningful unit/pixel/SDK tests, ASan/UBSan and pinned
format/tidy; documentation changes run documentation gates. Do not invent FPS
targets or buffer capacities without the supported workload and measured budget.

## Contemporary primary references

- Khronos, [Vulkan Pipeline Cache](https://docs.vulkan.org/guide/latest/pipeline_cache.html)
  and [Pipeline Management sample](https://docs.vulkan.org/samples/latest/samples/performance/pipeline_cache/README.html):
  pipeline creation can remain costly; validate persistent cache compatibility
  and prewarm legal variants. Cache miss behavior must remain visible.
- Khronos, [Render Pass](https://docs.vulkan.org/spec/latest/chapters/renderpass.html)
  and [Synchronization](https://docs.vulkan.org/spec/latest/chapters/synchronization.html):
  explicit attachment preservation and declared hazards inform pass contracts;
  actual operations remain constrained by Ludus's pinned API/toolchain.
- W3C, [WebGPU specification](https://www.w3.org/TR/webgpu/): validate enabled
  features, usage scopes, limits and formats. Timestamp queries and relevant
  indirect features are capability paths, not assumptions about every browser.
- Google Filament authors, [Physically Based Rendering in Filament](https://github.com/google/filament/blob/main/docs/Filament.md.html):
  consult its energy-conserving BRDF and light/exposure conventions when specifying
  L4. The choice of a bounded forward baseline and staged features is Ludus's
  design judgment, not a performance result from Filament.

Thanks to these authors and organizations. Future implementation must cite the
specific consulted algorithm/section beside the code, preserve notices and explain
departures; this architecture's bibliography does not replace code attribution.

## Authored material inputs and HDR environments

The authored material recipes (`renderer_authored` and
`renderer_clustered_authored`, with matching shadow recipes) add mesh tangent
frames, linear vertex RGBA, a second material UV channel, textured emission and
HDR image-based lighting. Select `LitMaterialDescription::AreAuthoredInputsEnabled`
explicitly; older recipes reject the requested extension. `MaterialUvSet` selects
UV0 or UV1 for the base, packed surface and emission maps. These maps share their
UV scale/offset, sampler and LOD; independently transformed inputs require an
explicit cook/rebake. Bake UVs remain separate. Vertex color multiplies base RGBA,
including alpha-test coverage, but does not multiply emission.

`MeshDescription::Tangents` contains XYZ and handedness W. Creation orthogonalizes
and normalizes finite authored XYZ against the supplied normal. W must be +1 or
-1; W=0 explicitly declares an unavailable vertex tangent. Mirrored object
transforms adjust handedness. Missing/unavailable tangents use the existing
UV-derived fallback; Ludus does not regenerate or claim MikkTSpace tangents.
The authored recipes derive the inverse-transpose normal direction from the
world matrix, using a positive common rescaling before cofactors. This frees
three attribute locations for tangent, color and UV1 while preserving the
16-attribute interface. The common copied vertex record is now 80 bytes; legacy
recipes keep their original attribute offsets and semantics. Account for this
larger record when sizing mesh buffers.

The portable RHI binding address space now has 16 slots, shared by its public
metadata/dynamic-offset arrays, runtime and offline shader tooling. Physical
stage/descriptor limits remain separate admission constraints. Authored forward
uses ten bindings; clustered uses eleven, including independent environment
texture/sampler and emission texture. Baked lighting, shadow atlases and clustered
light lists coexist with HDR lighting. Rebuild SDK consumers after this public
metadata layout change.

`EnvironmentMap` is a move-only owner initialized from borrowed, tightly packed
linear HDR `Vector4` pixels. +Y is the north pole, longitude zero is +X and
increasing longitude turns toward +Z. RGB is finite radiance in [0,1e12]; alpha
is ignored. Width/height are bounded at 4096 each. Initialization copies the
source, builds a luminance/solid-angle CDF, integrates nine diffuse SH coefficients
with binary64 accumulation, and creates a deterministic GGX-filtered RGBA16F
latitude/longitude mip chain. Diffuse projection uses all source radiance for
the constant band. It subtracts the minimum of each RGB channel before sampling
the directional bands at texel centers. This keeps a uniform sky independent of
surface orientation even at 1×1. Directional detail still depends on source
resolution. Default filtering uses width 128 and 128 samples;
quality and a positive CPU byte budget are caller inputs. Preparation is cold
setup work, never part of a draw. Unsupported HDR devices reject explicitly.

The raster texture stores radiance divided by a recorded scale when the source
exceeds binary16's range, and restores that scale during sampling. This is storage
normalization, not exposure or clipping of the original source. Diffuse uses
cosine-convolved SH; specular uses roughness-selected prefiltered mips and the
analytic DFG approximation documented by Filament. These are finite-resolution,
single-scattering approximations, without local-probe visibility or energy
compensation. Environment lighting replaces the constant environment terms;
a valid bake still supplies diffuse irradiance. Background/sky composition is a
separate caller task.

```cpp
EnvironmentMap environment;
EnvironmentDescription source;
source.Pixels = hdrPixels;
source.Width = hdrWidth;
source.Height = hdrHeight;
source.CpuByteBudget = environmentPreparationBudget;
// Initialize returns Ready/Pending with ownership; other statuses preserve empty.
const rhi::RasterStatus status = environment.Initialize(device, source);
// Poll GetStatus until Ready before creating a material/capture.
LitMaterialDescription material;
material.AreAuthoredInputsEnabled = true;
material.Environment = &environment;
material.EmissionMap = emissionTexture;
```

All map operations use the device owner thread. Initialize, Reset, moves and
destruction require a closed frame. Accepted materials retain the immutable map
and sampled resources after its public owner resets; keep the device alive until
all retained uses finish. The map's source/CDF CPU storage has its own explicit
budget, separate from renderer/reference job budgets.

Reference captures select `ReferenceCaptureDescription::EnvironmentTexture`
explicitly. They evaluate the original source radiance and its importance PDF,
including miss and next-event MIS terms; raster SH/prefiltered mips are never added
to transport. CPU sampling uses exact row solid angles and a binary64 CDF;
GPU packing stores the normalized CDF in binary32 and evaluates the corresponding
quantized density. Both use piecewise-constant source radiance for surface
transport and imported backgrounds. Primary misses use bilinear reconstruction
for the [resolved atmosphere](#clear-sky-atmosphere-design). Black maps have a
valid zero-radiance distribution. Tangents, vertex color, routed UVs and emission
maps are copied/fingerprinted with the integral. The reference lighting profile remains
version **4** (geometric emission sidedness); the packed GPU kernel ABI is version
**5** for opacity-range primitive identity. Recook matching preview, reference and
graph artifacts. Existing LUHDR container/sampler versions stay one.
Historical evidence retains its original profile identity.

CPU oracle and compute preview implement authored masked coverage. Native query
capture returns `Unsupported` for authored masked materials because the current
native opacity interface cannot evaluate routed UVs and vertex alpha. Other
native reflection inputs use the retained authored geometry. Dense-scene native
query numerical qualification remains a separate open item.

The implementation adapts Romain Guy and Mathias Agopian's *Physically Based
Rendering in Filament*, sections [5.3](https://google.github.io/filament/main/filament.html#lighting/imagebasedlights)
and [9.6](https://google.github.io/filament/main/filament.html#annex/sphericalharmonics),
including its documented Lazarov DFG approximation, and Matt Pharr, Wenzel Jakob
and Greg Humphreys's *Physically Based Rendering*, fourth edition,
[Infinite Area Lights](https://pbr-book.org/4ed/Light_Sources/Infinite_Area_Lights).
The adopted departures are latitude/longitude prefilter storage, exact row solid
angles, a flat CDF and the explicit finite RGB profile above. See
[full static resource acceptance](../examples/reference-scene.md#full-static-sponza-and-suntemple-acceptance)
for assets, commands and limitations.

### Qualify HDR reflections in the native Lit renderer

The installed-SDK consumer imports a one-plane glTF scene with a companion
Radiance image. It draws the cooked material and camera into an RGBA16F target
with the authored Lit recipe and no direct lights. Linear presentations at five
known exposures recover both the highlights and dark values through RGBA8
readback. The World check selects the same companion in the import preview,
confirms the import, saves the World and opens it again. It compares every
cooked RGB value and samples the Lit viewport before and after reopening.
The viewport comparison applies its display transform to the SDK values and
uses an absolute tolerance of 0.065 per display channel. The World's grid and
colored coordinate axes also appear in this frame. The receiver centre is at
(7, 4, 5) metres so these overlays clear the lighting probes.

Run the synthetic checks with the native renderer SDK consumer build, then run
the World check with the native Editor test executable. The standalone consumer
also configures from `tests/sdk_consumer/environment` against an installed SDK.

```bash
ctest --test-dir out/renderer-sdk/environment -R '^ludus_sdk_environment$' --output-on-failure
python3 tests/sdk_consumer/environment/qualify.py out/renderer-sdk/environment/ludus_sdk_environment \
  --case world --editor out/build/macos-clang-development/apps/editor/ludus_editor_tests
```

**Perspective reflection.** Each feature occupies a cone about its normalized
world direction in a 128 × 64 panorama. The background has RGB (0.125, 0.125,
0.125). Three synthetic exposures of 1/16, 1/4 and 1 second pass through a
quantized square-root response before RGBE encoding.

| Direction in world space | Cone radius | Linear RGB |
| --- | ---: | --- |
| (+1, 0, 0), across the longitude seam | 11° | (4, 1, 0.25) |
| (+1, 0, +0.55) | 10° | (0.25, 3, 0.5) |
| (+1, 0, −0.55) | 10° | (0.5, 0.25, 2) |
| (0, +1, 0), north pole | 17° | (2, 0.5, 3) |

The eye is one metre from the white metallic plane, with a 90° vertical field
of view. For each probe, intersect the eye ray with the plane and reflect the
incident direction about the world normal. Average a 3 × 3 interior region
around the projected point. Roughness 0.045, filtering and readback allow
0.30 absolute error per channel against 0.96 times the source (0.22 at the
pole). Both sides of the seam and the same world points reprojected after a
90° camera roll must agree within 0.035. This exercises the reflection
construction described by [Blinn and Newell](https://people.csail.mit.edu/ericchan/bib/pdf/p542-blinn.pdf)
and the perspective dependency described by [Heidrich and Seidel](https://vccimaging.org/Publications/Heidrich1998VEM/Heidrich1998VEM.pdf).

**Diffuse irradiance.** For unit direction (x, y, z), use RGB radiance
(1, 1, 1) + 0.45(x, y, z) + 0.7(xy, yz, zx). The clamped-cosine convolution
multiplies the constant, linear and quadratic bands by π, 2π/3 and π/4.
Integrating the cooked texel centres with exact cell solid angles must agree
within 0.015 after division by π. The raster comparison subtracts a black
dielectric from a white dielectric to cancel the shared specular term, applies
the 0.96 diffuse response and allows 0.048 per linear channel. It covers the six
axis normals and six signed diagonals at 32 × 16 and 128 × 64, with a unit
constant control. [Ramamoorthi and Hanrahan](https://www-graphics.stanford.edu/papers/envmap/envmap.pdf)

**Glossy reflection.** Hold the 128 × 64 source fixed and keep just the seam
patch. For mip levels 1 and 2 of 32- and 64-column maps, put the mirror
direction at a mip texel centre. For a white conductor the two Lazarov fit terms
sum to (1 − 0.55 × roughness), so division by this factor recovers the selected
mip from the linear pixel. Compare it with the independent binary64 integral
of incident radiance weighted by D(H) max(N·L, 0)/4 divided by the integral of
that weight, with V=N. The absolute tolerances are 0.18 at 32 filter samples,
0.085 at 256 samples and 0.012 for a constant source. On Metal the largest compact
patch mip errors were 0.138 and 0.050 at the two sample counts. Doubling the
reference grid from two to four subdivisions per source-texel dimension must
change the normalized convolution by at most 0.012.

At N·V of 1 and 0.30, also integrate the full single-scattering GGX BRDF with
height-correlated Smith visibility and unit Fresnel. Doubling the half-vector
quadrature resolution must change each channel by at most 0.035. The runner
reports the ideal split-sum estimate minus direct integration and the observed
raster minus direct integration separately. In particular, at 64 columns,
roughness 1/6 and N·V = 0.30, the red-channel split-sum bias on Metal was
about −0.60 for an integral of 3.53. This error is visible even with a well
converged prefilter. The raster-to-split-sum tolerance is 0.18. The
raster-to-direct tolerances are 0.32 and 0.65 for the grazing compact patch.
[Kautz et al.](https://jankautz.com/publications/unifiedRW00.pdf)

**Captured lighting.** To reproduce the measured-lighting case, obtain
`proj4_materials.zip` from the [Illinois Image-Based Lighting project](https://courses.grainger.illinois.edu/cs498dh3/fa2014/projects/ibl/ComputationalPhotography_ProjectIBL.html).
The preparation script verifies the archive digest. Install NumPy and Pillow
in the preparation environment. The generated panorama and photographic inputs
stay local.

```bash
python3 tests/sdk_consumer/environment/prepare_capture.py proj4_materials.zip out/ibl-capture
python3 tests/sdk_consumer/environment/qualify.py out/renderer-sdk/environment/ludus_sdk_environment \
  --case photograph --capture out/ibl-capture \
  --editor out/build/macos-clang-development/apps/editor/ludus_editor_tests
```

The measurements below record the original lower-edge RGBE decode. Regenerate
`capture.json` and the panorama together for the [midpoint decoder](../development/best-effort-scene-import.md).
The historic Metal readings do not qualify a new cook.

The static chrome-ball exposures are 1/24, 1/60, 1/120, 1/205 and 1/553 second.
Register the cropped spheres on a common disk, fit a smooth response per JPEG
channel, combine reliable exposures in log radiance and reproject the reflection
to latitude/longitude. A single scalar sets the largest channel to six. The
green-channel reference uses the shortest exposure for the clipped highlight,
1/120 for the overlap and the longest for the dark patch. Its scale is relative.
The 25% ratio tolerance includes the measured JPEG response and registration
error. The separate cook check compares the registered 2 × 2 box averages to
within 0.000001. [Debevec and Malik](https://www.pauldebevec.com/Research/HDR/)

| Green probe | Single-exposure ratio to overlap | RGBE source | Cooked | Metal mirror |
| --- | ---: | ---: | ---: | ---: |
| Bright, long exposure clipped | 26.062 | 0.937500 | 0.937500 | 0.815686 |
| Unsaturated overlap | 1.000 | 0.041016 | 0.041260 | 0.040196 |
| Dark, long exposure code 29 | 0.209 | 0.007507 | 0.007507 | 0.006863 |

The angular sampling grid deliberately exceeds the cook limit to exercise one
box reduction from 4352 × 512 to 2176 × 256. The source and cooked green peaks
were both 6.0. Across the first and last 1/16 of longitude, the solid-angle
weighted green integral changed from 0.07623653 to 0.07623609. The mirror
probes use the native World's 64-column, 16-sample filter and allow 17% of the
cooked green value plus 0.0002 for the material, filtering and readback.

### Authored input view and naming contract

`MeshDescription::Tangents`, `Colors` and `MaterialTexcoords1` use Foundation's
[`BorrowedView<const T>`](container-systems.md#borrowed-contiguous-views).
Each channel is empty (the documented fallback) or has exactly `VertexCount`
elements. `CreateMesh` rejects invalid or mismatched views before reading and
copies accepted data; the views do not extend caller storage lifetime. For an
array use `geometry.Colors = colors`; for dynamic storage use
`geometry.Colors = {colors.GetData(), colors.GetSize()}`.

Optional environment owner pointers are named `EnvironmentOrNull` for lit
materials and `EnvironmentTextureOrNull` for reference captures. Environment
source pixels are `PixelsOrNull`; successful initialization still requires a
nonnull pointer with the declared width/height extent. Move parameters are
named `other`, because they transfer ownership rather than output through an
lvalue reference. Shared/weak smart pointers are not currently a Foundation
facility; synchronous mesh borrowing does not require shared ownership.


### Authored static area lighting and worker diffuse transport

The [scene interchange contract](content-resources.md#authored-scene-lighting-luscn-v3)
retains analytic photometric lights, geometric emitter sidedness, per-placement
power and linear HDR source radiance. Version 1/2 decoder identities derive from
object/material order and retain two-sided emission. The renderer creates no
invented fill lights. Importers declare their fixed Rec.709 photometric proxy;
this does not establish PBRT spectral equivalence.

`BuildTriangleAreaLights` generates one centroid or three symmetric weighted
Lambertian samples. `BuildPlanarAreaLight` instead produces one area-weighted
centroid for a consistently oriented connected planar source, so triangulating a
disk or quad does not multiply its proxy lights. It validates nondegeneracy,
coplanarity and a centroid inside the supplied mesh. Connectivity is a producer
contract, not a topology proof. Curved sources or concave patches whose centroid
is outside fail explicitly. These are declared finite-source quadrature
approximations: near-field intensity, light shape and soft shadows are not exact.
Distances are metres; a weighted area sample stores RGB nits times square metres
and evaluates its emitting cosine over squared distance, with the existing
bounded range window. `AreaOneSided` clamps the cosine; `AreaTwoSided` uses its
absolute value. Material emission sidedness is also retained by raster and CPU/
compute reference transport, including mirrored placements.

The 80-region atlas admits thirteen six-face point/area proxies without reducing
the 128-entry clustered list. The authored clustered fragment uniform is 16272
bytes, within the 16 KiB portable profile. Use clustered recipes when more than
eight lights are present; forward selection still reports its dropped count.
Reflected parameter packing, light-selection reports and shadow-region staging
use reusable renderer-owned CPU scratch, allocated lazily on the device owner
thread and charged to `Limits::HostBytes`. They do not place the expanded layouts
on the browser's default 64 KiB call stack. Insufficient scratch budget returns
`CapacityExceeded` without publishing a material/atlas or changing its output
report. Switching between forward and clustered admissions resets report counters;
retained scratch is reused until renderer shutdown.
Each region owns a prepared view with conservative light-frustum culling and
compatible packet grouping; casters remain full-detail and independent of the
main camera. Configure at least 156 views plus ordinary
views for overlapping replacements of a 78-region atlas, and sufficient RHI
resource, binding and byte budgets (the reference acceptance uses 160 views and
256 resources per kind). `DrawShadowAtlas` runs before indexed draws in its frame
and preflights its aggregate packet count plus caller-reserved later draws against
the enabled per-frame draw budget. The direct pass loop does not consume GDI's
per-graph pass budget. Other backend failures can still partially encode a
candidate; discard it and keep the previous published image.

`StaticLightingBake` prepares CPU-only world-space geometry/BVH and immutable
surface terms. Serially, `Initialize` then `Step(maxPathSamples)` advance a bounded
number of complete paths on one thread. Scheduled, `Submit` runs preparation and
coarse disjoint triangle ranges on a caller-owned `JobSystem`; the owner's `Poll`
or `Finish` merges ranges in stable order and encodes the charts after the Wait
fence. Both modes produce bit-identical charts. `Cancel` stops scheduled ranges at
the next path sample; destroying an in-flight bake cancels and drains it. The jobs
carry the labels `StaticLightingPrepare` and `StaticLightingRange`, so a system
initialized with the profiler hooks shows them in captured traces. See the
[threading consumer contract](threading.md#first-engine-consumer-static-lighting-bake).
No renderer registry, native ray-query API, GPU upload, readback or Qt state is
touched there. Keep the input scene's texture storage immutable and alive until
the bake is destroyed. Composition must discard results with obsolete exact
revisions before publication.

Input flaws that cannot change the result are tolerated and reported, not fatal.
A zero-area (collapsed) triangle covers no surface: it is left out of the BVH,
emitter selection and probes, keeps its chart tile (zero irradiance) so layout
and bake coordinates are unchanged, and an emitter whose triangles all collapsed
emits nothing. `GetDiagnostics` and `GetSkippedTriangleCount` report the skipped
triangles as soon as preparation completes, while ranges still run, so a caller
can warn its user and offer `Cancel`; each Ready chart also carries its object's
count. Real triangles keep their indices and random streams, so their charts are
bit-identical to a scene without the collapsed triangles. Non-finite geometry,
including an area that overflows binary32, still fails preparation.

The virtual diffuse receiver uses cosine-hemisphere sampling plus the reference
integrator's same-measure next-event MIS, visibility, metallic/roughness transport
and compensated roulette, including its power-weighted emitter proposal. It
includes **all admitted emissive triangles** and
raw authored environment direct diffuse, plus subsequent indirect transport.
With the legacy bake profile, analytic direct diffuse stays in raster. A bake
with an explicit analytic light selection includes those lights' direct and
bounced diffuse, with the environment and emissive sources excluded. Its
charts add to the live environment term, and valid charts replace only the
selected lights' raster diffuse terms. Live specular still uses the shadow
atlas. The declared path-depth/range bounds
introduce truncation bias, sample count controls variance, and per-triangle
centroid reconstruction is spatially coarse. There is no denoiser or general
lightmap unwrap. The private probe shares the CPU reference's BVH, opacity,
surface/emission sampling, random primitives, MIS and continuation code.

Ready charts are per placement. The default packs linear RGBA8 irradiance and a
per-channel scale into constant four-texel triangle tiles. Charts carry stable SourceId,
exact scene/dependency revisions and mesh-to-world transform. GPU upload occurs
on the RHI owner after worker completion. Assign the SceneFormat helper UVs to
deindexed vertices (LUSCN v4 to v6 meshes are indexed and store no chart UVs, so
expand their corners first), keep source UVs separate, select no mipmaps, and enable
`BakedLighting::AreTriangleChartsEnabled` with the returned identity UV transform.
`HasStaticAreaDirect` suppresses the area proxy's diffuse term only when that
chart is valid. `DirectLightId=0` replaces no analytic direct term; area diffuse
is separately declared. A matching chart replaces the environment diffuse term
and retains the shadowed proxy specular term. A stale chart falls back to raster
area diffuse and increments the existing bake diagnostics.

Publish a ready shadowed direct-light candidate while worker indirect preparation
runs, with an explicit preparation status. Retain the previous drawable until
that first direct candidate is Ready. Publish the completed charts as a new
immutable material/snapshot version only when their provenance still matches the
selected World. Failed/pending replacements retain the current drawable. Camera
navigation never requires a progressive path-tracing preview or a finished bake.
Area specular uses the shadowed planar centroid proxy; it is approximate but must
include every admitted source rather than the brightest source alone.

Transport draws on Matt Pharr, Wenzel Jakob and Greg Humphreys, *Physically Based
Rendering*, 4th edition, sections [12.5 (area lights)](https://pbr-book.org/4ed/Light_Sources/Area_Lights)
and [13.4 (path tracing)](https://pbr-book.org/4ed/Light_Transport_I_Surface_Reflection/A_Better_Path_Tracer).
The implementation acknowledges these authors beside the shared transport code;
the deterministic raster quadrature and coarse triangle chart layout are explicit
Ludus departures.

For live World material edits, supply the optional per-object
`StaticLightingBakeDescription::Surfaces` overrides. They copy the current tint,
UV transform, metallic/roughness, resolved emission/sidedness and opaque/masked
coverage. Texture indices reference the immutable retained CPU scene array;
normal/surface maps and routed secondary material UVs are outside this interchange
bake profile and must be diagnosed by its adapter. Resolve authored power against
the current placement before supplying overridden emission. Overrides use the
raster material's white untextured base contract; an empty list retains the
legacy decoded scene's black untextured semantics. The override array is consumed
at Initialize, while the source texture bytes remain borrowed through destruction.
Use a bake revision key for physical geometry/material/light/environment changes;
camera movement and exposure do not change these view-independent irradiance charts.

### Mesh color textures for static irradiance

Cem Yuksel's [*Mesh Color Textures*](https://doi.org/10.1145/3105762.3105780)
(HPG 2017, §§3.1–3.4) stores shared surface samples at vertices and edges and
packs the faces into independently generated atlas levels. Thanks to Yuksel for
showing how the fourth texel of a diagonal bilinear footprint can make the
sampled edge depend only on its two endpoints. Set the fourth value to
`c1 + c2 - c0`, where `c1` and `c2` are the edge endpoints and `c0` is the
opposite corner inside the triangle. At level zero, Ludus already has room
for this fourth texel in its two-by-two tile interior. The current bake fills
that interior and its gutter with the same centroid irradiance.

A CPU experiment used `TryGetBakeChartUv` for two triangles that share an edge
mapped diagonally in one tile and axially in the other. Over 257 edge positions,
a linear irradiance ramp with corner values `(0.2, 0.6, 0.4)` and
`(0.6, 0.4, 0.8)` had a maximum jump of 0.2 with the centroid baseline. Encoding
the corner samples as RGBA8 and deriving the fourth texel in that same encoding
reduced the jump to below `1e-12` in the simulated bilinear filter. With corner
values `(1, 0, 0)` and `(0, 0, 0)`, the fourth texel must be −1. Clamping it to
zero introduced a jump of 0.25 at the midpoint. The signed numerical reference
kept the edge continuous. Across a real 0.25-to-0.75 irradiance discontinuity,
forcing the edge to a shared 0.5 would introduce 0.25 error on each side.

The opt-in level-zero prototype uses the existing two-by-two interiors, one
texel of replicated gutter and the existing chart UVs. It traces three receiver
probes per triangle at one-sided positions, 1/1024 of the way from each corner
to its centroid. Corners within the same placement, at equal positions and
with equal oriented geometric normals, use common random samples. Their
irradiance is shared only when the entire group agrees within 1% plus
`1e-5` irradiance units per channel. The finite probes and tolerance can miss
a weak or narrowly supported visibility change. They can also leave a seam
when one-sided estimates disagree on a continuous surface.

The atlas stores signed, filterable RGBA16Float. Each corner channel is
rounded on a 1/1024 grid relative to its chart scale. The fourth texel uses
the same integer grid, with a possible range of −1 to 2 before scaling.
Binary16 represents every code in that range exactly, so texture storage
introduces no additional error into the diagonal relation. Layout and
sampling stay at level zero. A 16-texel tile occupies 64 bytes for an RGBA8
centroid chart and 128 bytes for a corner chart. At the same paths per probe
the corner bake traces three times the paths for each uncollapsed triangle.

The renderer regressions tagged `[corner-chart]` use the production layout,
bake and encoder. At 64 paths per receiver probe, the point-light control had
a 0.2005 centroid jump and zero corner jump. The two-tile chart occupied
128 and 256 bytes respectively, with one Linux serial run taking 0.13 and
0.33 ms. Across five paired positions
near that edge, the summed absolute irradiance error against independent
analytic values fell from 1.925 to 0.365. A hard fold kept a jump near 0.845,
and a shadow edge kept its 2.0 jump. The synthetic high-contrast chart kept
its −1 extrapolated texel. Scheduled and incremental bakes produced identical
payloads and progress totals.

#### Offline receiver subdivision

A narrow shadow transition from a small Lambertian panel tests the interior of
a coarse receiver. The panel's uniform radiance can be interpreted as known
one-bounce radiance from a uniformly lit matte surface. Independently integrate
its finite area with a 128 × 128 quadrature at each of 161 reference positions.
A blocker halfway to the receiver supplies a known projected edge, and a clear
version serves as the smooth control. Chart probes use 32 × 32 quadrature.
Both reconstructions use the same packed 512-byte budget and per-channel
scale for the crossed four-triangle comparison. The offline centroid uses three repeated corner
codes to equalize representation and isolate sample placement.

| Reconstruction | Shadow mean absolute error, coarse / uniform / aligned | Maximum false light, uniform / aligned | Smooth mean absolute error, uniform / aligned |
| --- | ---: | ---: | ---: |
| Centroid | 0.00360 / 0.00313 / 0.00140 | 0.00790 / 0 | 0.00319 / 0.00332 |
| Corners | 0.00266 / 0.00260 / 0.00413 | 0.00013 / 0.00784 | 0.00440 / 0.00505 |

None of the four refined results reached half of the reference peak near the
0.35 m transition. Alignment improved the centroid result. The aligned corner
interpolation spread a partially lit sample into shadow. This is an offline
comparison of reconstruction using known panel radiance.

For the unoccluded peak control, the upper bound integrates the greatest
possible parallel-plane transfer over each candidate region. At 0.1 m source
height the sparse probes reached 0.00083 against a dense maximum of 0.15175
and an upper bound of 0.16. A geometry-guided split at the projected source
put the reconstructed peak at the correct profile position, within the
0.0125 m grid spacing. Its peak value improved from 0.00063 to 0.02475 and
the profile mean absolute error rose from 0.01210 to 0.01591. The same
trigger excluded the broad control at 0.8 m height. The bound assumes an
unoccluded finite panel parallel to the receiver.

#### Native viewport comparison

The Vulkan Wayland Lit replay in [#1363](https://github.com/The-Ludus-Project/Ludus/issues/1363)
loaded the offline panel profiles through the Editor's signed bake sidecar.
The fixed camera and the four-triangle, 512-byte layout were shared across
each comparison. Centroid profiles stored three equal corner codes, so all
four variants used the same texture format. Black and flat-irradiance
controls calibrated the scene-linear receiver readings from the presented frames.

| Reconstruction | Shadow mean absolute error, uniform / aligned | Maximum false light, uniform / aligned | Smooth mean absolute error, uniform / aligned |
| --- | ---: | ---: | ---: |
| Centroid | 0.00316 / 0.00144 | 0.00781 / 0 | 0.00322 / 0.00343 |
| Corners | 0.00270 / 0.00428 | 0.000124 / 0.00781 | 0.00457 / 0.00523 |

The viewport reproduced the offline error ordering. None of the shadow
variants reached half the reference peak at the transition. Across all
measured variants, the largest mean absolute difference between the
calibrated viewport readings and the corresponding decoded chart was
`9.36e-5` irradiance units. On the unoccluded receiver, the bound-guided
split raised the narrow peak from 0.00065 to 0.02443 against a reference of
0.15175. Its position moved from 0 to 0.3375 m, toward the 0.3625 m reference.
The mean profile error rose from 0.01257 to 0.01652. The broad control kept
its uniform split. These are recorded results from the fixed-camera
experiment with precomputed panel radiance. The Editor's normal always-on
worker uses selected analytic lights.

The separate native bake replay in [#2759](https://github.com/The-Ludus-Project/Ludus/pull/2759)
exercised the actual worker on the same two-plane World and camera for both
modes. The accepted extraction identity was
`644dab82dcaae6342bcd34a729da27e7b94e0c36922091eec9375cd031bff379`.
Both modes used lighting key
`5e06aacd025e605b079dab98c4a8dd28f2cd5adcd30d38764d1653f154d19a27`.
The reported floor placement was `12905356496135840163`, source triangles 0
and 1. The decoded edge midpoint red irradiance was 0.5986 and 3.8158 for
the centroid bake, and 0.2426 and 0.2510 for the corner bake.
The presented seam dropped from 0.5095 to 0.0126 in scene-linear red. Total
chart payload doubled from 256 to 512 bytes. In that run, median GPU frame
time was 5.91 and 5.95 ms and bake worker wall time was 1.64 and 1.37 ms.
The replay covered pending, rejected and accepted replacements. A fresh
Cocoa/Metal viewport on Apple M5 reused the exact saved charts in the
[save/reopen replay](https://github.com/The-Ludus-Project/Ludus/issues/1378#issuecomment-7415201395).
See the [GPU coverage ledger](../development/gpu-coverage-ledger.md#native-world-signed-chart-presentation)
for the backend evidence.

The experimental bounce-only profile uses the same signed level-zero tiles.
For selected analytic sources it omits their direct connection at the
virtual receiver. Subsequent material vertices still sample those lights.
The chart contributes additive irradiance and the material leaves the
baked-direct ID list empty. Raster therefore computes direct diffuse,
specular and visibility at the shaded point. Volume probe data uses the same
bounce integral as before. This removes the need to reconstruct direct peaks
and direct shadow edges from the chart probes. Three corner sites can still
miss variation in indirect lighting inside the triangle.

The corner representation stays experimental. The measurements support
level-zero seam reduction on compatible edges and show where interior
samples or better split placement remain necessary. Use the
[native Editor comparison](../development/editor-workspace.md#compare-centroid-and-corner-charts)
to exercise viewport publication. Broader native and app qualification,
chart-aware minification, and nonuniform atlas allocation have their own
workloads.

### Baked GI probe volume

The optional analytic-light bake also samples incoming bounced radiance at
a bounded uniform World grid. Six cosine projections form an ambient cube at
each probe. Short first-hit rays populate six 16 × 16 axial depth faces.
Depth along the face axis keeps comparisons consistent across neighbouring
rays for axis-aligned planes. Each RGBA8 visibility texel holds four neighbouring
UNORM8 depths in one bilinear footprint. This lets the shader compare each
depth with the receiver before filtering, using one texture load. The footprint
clamps at the dominant face's edge.

This adapts the visibility-aware interpolation of [Majercik, Guertin,
Nowrouzezahrai and McGuire, *Dynamic Diffuse Global Illumination with Ray-Traced
Irradiance Fields*, §5](https://jcgt.org/published/0008/02/01/) for an offline
bake. The lookup subtracts 1/128 of a cell from the receiver depth to cover
UNORM8 rounding over the two-cell range. Coverage up to 75% contributes zero.
Coverage above 75% ramps to one and scales the probe's trilinear weight.
This suppresses partial visibility that could otherwise dominate the
normalized blend near an occluder.

The authored Lit shader samples up to eight neighbours, rejects invalid probes, and
renormalizes the visibility-weighted trilinear blend. A material
binds either the probe atlas or a surface chart. The volume contributes only
bounce from the selected analytic lights, so receivers keep live direct
lighting and environment. Marked moving receivers are excluded from the
bake geometry. The fixed directional resolution can miss fine occluders.
This atlas is a raster lighting approximation. Reference captures continue
to evaluate their original transport against the full scene.

#### Probe visibility near walls and openings

The previous 8 × 8 layout compared the receiver against the nearest axial
depth sample. The ray through that texel's centre could cross a
different part of a wall from the ray to the receiver. It could see around a
thin or diagonal obstruction, or hit a wall where the receiver's ray would
pass through a doorway. Renormalizing the surviving weights can magnify a
single wrongly admitted probe. Receiver meshes marked for probe GI are
excluded from the bake, so this test covers World occlusion. An asset's
self-occlusion would require its own representation.

A synthetic visibility check first isolated this approximation with a unit
probe cell and eight valid probes, using the earlier 4 × 4 faces. The four
probes at x = 0 had unit red irradiance on all faces and the four at x = 1
were black. An exact segment/plane intersection provided the visibility
oracle. Both paths used the same trilinear weights and renormalization. The
approximation used the face size, depth quantization and bias of that layout.

| Divider in cell coordinates | Receiver (x, y, z) | Exact red | 4 × 4 depth map red |
| --- | --- | ---: | ---: |
| Closed wall at x = 0.5 | (0.60, 0.50, 0.50) | 0 | 0 |
| Closed wall at x = 0.5 | (0.55, 0.44, 0.50) | 0 | 0.265 |
| Closed wall at x + 0.4(y − 0.5) = 0.5 | (0.66, 0.23, 0.50) | 0 | 0.691 |
| Wall at x = 0.5 with an opening at 0.4 < y < 0.6 | (0.60, 0.50, 0.50) | 0.400 | 0 |

These values isolate the visibility test with fixed probe irradiance. The
native qualification below measures the same dividers with baked inputs.

Thanks to Michał Iwanicki and Peter-Pike Sloan, whose
[Precomputed Lighting in Call of Duty: Infinite Warfare, SIGGRAPH 2017](https://advances.realtimerendering.com/s2017/index.html),
slides 55–60, motivates checking visibility before interpolation. Their
light grid stores first-hit depth for each incident tetrahedron. Ludus
uses a regular grid and per-probe cube faces. Their asset-space
self-visibility in slides 14–25 is a separate approximation.

#### Native Lit probe visibility qualification

The hidden native editor test *Native Lit probe GI visibility qualification
around thin and diagonal walls and a doorway*
(`apps/editor/tests/render_native_tests.mm`, `[.render-native][probe-gi]`)
renders the studied cell through the production World bake and native Lit
viewport. It runs in the macOS batch jobs and locally with the Cocoa platform. The first
measurements below describe the earlier nearest-depth layouts.

- **Fixture.** A 3 × 2 × 2 grid with 1 m spacing and origin
  (−1, 0.5, −0.5) m puts the studied cell between lit probes at x = 0 and
  dark probes at x = 1. Black, absorbing walls 6 m wide and 3 m high
  separate the rooms over a grey floor with albedo 0.7. A red point light of
  15 W/sr at (−0.5, 1.2, −0.4) m is the selected always-on light. Each path
  holds ten marked 6 cm receivers 0.1 m apart. They face +Z, away from the
  light, so probe GI is their only illumination.
- **Dividers.** The axis-aligned wall at x = 0.5 is the control along the
  cell's centre line and the near-field case along x = 0.55. The diagonal wall
  is x + 0.4(y − 1) = 0.5. The doorway wall is open for 0.9 < y < 1.1. In
  the embedded case the floor and a ceiling sit 3 mm outside the two probe
  layers, so every probe touches geometry and is invalid.
- **Measurement.** Each receiver is read from a 3 × 3 block of presented
  pixels. sRGB decoding and `InvertPbrNeutral` at exposure 1 give
  scene-linear radiance. Dividing by the albedo and Schlick transmission
  (1 − F) for the view angle, then multiplying by π, recovers probe
  irradiance. A CPU copy of the shader's lookup reads the same atlas and
  evaluates it at the pixels' receiver-plane positions. A second copy
  replaces the depth test with an exact probe-to-receiver segment test.
- **Reference.** The bake's own probe transport evaluates the receiver
  positions: the selected light only, at least one bounce, receivers
  excluded and a maximum depth of 4. The +Z ambient-cube faces of a 0.1 m
  reference grid at the receivers average 16 seeds of 256 sphere samples.
  Each seed is RGBA8-quantized.
- **Tolerances.** Native and CPU lookups agree within 0.02 + 3 %. A closed-off
  receiver leaks if it exceeds the reference by more than 0.01, about 2.5 %
  of the lit half's reference irradiance (0.37–0.40). Bounce just past the
  opening must keep at least half of the reference.

Native irradiance in the fixture's units, with 4 × 4 faces before this
qualification and 8 × 8 faces after it:

| Path and position | Reference | 4 × 4 | 8 × 8 | Exact visibility |
| --- | ---: | ---: | ---: | ---: |
| Axis control, lit, x = 0.05–0.45 | 0.37–0.40 | 0.608 | 0.608 | 0.611 |
| Axis control, dark, x = 0.55–0.95 | 0 | 0 | 0 | 0 |
| Near field x = 0.55, worst y | 0 | 0.207 (y = 1.15) | 0.157 (y = 1.25) | 0 |
| Near field, leaking receivers of ten | 0 | 4 | 4 | 0 |
| Diagonal, dark, x = 0.65 | 0 | 0.508 | 0 | 0 |
| Diagonal, dark, x = 0.75 | 0 | 0.041 | 0 | 0 |
| Doorway, lit, x = 0.35 | 0.358 | 0.608 | 0.401 | 0.611 |
| Doorway, past the opening, x = 0.55 | 0.157 | 0.009 | 0.279 | 0.279 |
| Doorway, dark, x = 0.65 | 0.024 | 0.009 | 0.219 | 0.009 |
| Embedded layers, lit, x = 0.05–0.45 | 1.96–3.43 | 0 | 0 | 0 |

Native values matched the CPU lookup to within 0.003 except at one 4 × 4
texel boundary (0.041 against 0.022), so the table measures the
representation rather than the shader. Moving one receiver through the
doorway at x = 0.25, 0.45, 0.55 and 0.75 changes the World lighting key and
rebakes. Each step presented its new bounce in 355–413 ms, matching the
static receiver at that position. In the embedded case no neighbour
remains, and receivers fall back to live lighting with no probe term.

Cost on an Apple M5 (Metal 4) with the macOS Clang debug build:

| Measure | 4 × 4 | 8 × 8 |
| --- | ---: | ---: |
| Unpadded atlas bytes per probe | 408 | 1,560 |
| Atlas bytes, 12 probes | 5,120 | 19,456 |
| Atlas bytes, 12 × 12 × 12 probes | 705,536 | 2,696,192 |
| Visibility rays per probe | 96 | 384 |
| CPU bake, 40 probes, four workers | 18–44 ms | 36–63 ms |
| GPU frame, receiver covering the view | 2.30 ms | 1.94 ms |
| GPU frame, lookups outside the volume | 1.65 ms | 1.74 ms |

The GPU rows are 30-frame means at 1024 × 697 physical pixels, with 95th
percentiles up to 5.8 ms. The two layouts did not differ beyond run-to-run
variation.

The 8 × 8 baseline removed the diagonal leak and retained doorway bounce at
the exact-visibility value. A seam-aware lookup required nearby faces to agree
and removed two of the four near-field leaks in the CPU lookup. The largest
leak remained.

**Filtered visibility.** The CPU evaluator also tried the one-sided Chebyshev
test from Majercik et al. §5. It bilinearly filters depth and squared depth,
returns full visibility up to the mean, then uses variance divided by variance
plus squared distance past the mean. The equal-weight control uses depths
{1, 1, 3, 3} and {2−√2, 2, 2, 2+√2}. Both have mean 2 and second moment 5.
At distance 2.5 with zero bias, Chebyshev returns 0.8 for both. Comparing the
individual taps gives coverage 0.5 and 0.25 respectively. The two moments
discard the distinction between these depth distributions. The production
coverage cutoff suppresses both of these partially visible footprints.

The doorway sweep moves the rendered receiver across the opening edge at
x = 0.65 m from y = 0.91 to 1.09 m. At each measured pixel the fixture traces
independent segments to the valid probes. It separately records blocked
trilinear weight admitted by the filter and visible trilinear weight rejected,
before renormalization. The same calculation evaluates the moment test with
the four packed depths, tap weights and receiver bias of the filtered lookup.

| Doorway sweep, pre-normalization trilinear weight | Four-tap comparison | Chebyshev moments |
| --- | ---: | ---: |
| False admission, mean / peak | .0074 / .0266 | .1317 / .3487 |
| False rejection, mean / peak | .0021 / .0103 | 0 / 0 |

At y = 1.01 m, the filtered receiver still measured 0.0506 against 0.0088
with exact visibility. Normalizing the surviving weights can amplify even
a small false admission along the edge.

The Apple M5 Cocoa/Metal Development comparison used the same engine bake
and native Lit fixture for the 8 × 8 nearest-depth baseline and 16 × 16
filtered candidate.

| Receiver or path | Transport reference | 8 × 8 native | 16 × 16 native | 16 × 16 exact segments |
| --- | ---: | ---: | ---: | ---: |
| Near wall x = 0.55 m, worst of ten heights | 0 | .1574 | 0 | 0 |
| Dark side of the diagonal wall | 0 | 0 | 0 | 0 |
| Doorway, lit side x = 0.35 m | .3583 | .401 | .6084 | .6108 |
| Doorway, just past the opening x = 0.55 m | .1571 | .2791 | .2791 | .2793 |
| Doorway, dark side x = 0.65 m | .0236 | .2189 | .0090 | .0086 |

At x = 0.35 m, the filter admits the visible lit-side probes again and
matches the exact-segment lookup. The higher irradiance error at that
point measures coarse interpolation of the probe irradiance. The fixture
keeps the original checks and caps the 5 cm near-field leak at 0.04 and
the dark-side doorway sample at the transport reference plus 0.01.
The editor rejects 4 × 4 and 8 × 8 saved atlases by extent and rebakes
them from the World inputs.

| Cost | 8 × 8 nearest | 16 × 16 filtered |
| --- | ---: | ---: |
| Unpadded bytes per probe | 1,560 | 6,168 |
| Atlas bytes, 12 probes | 19,456 | 77,824 |
| Atlas bytes, 12 × 12 × 12 probes | 2,696,192 | 10,661,888 |
| Visibility rays per probe | 384 | 1,536 |
| CPU bake, axis wall control, 40 probes on four workers | 13.5 ms | 26.3 ms |
| CPU bake, range over the five fixtures | 11.1–45.7 ms | 11.2–50.1 ms |
| GPU frame with probe lookups, mean / p95 | 1.465 / 5.594 ms | 1.120 / 3.157 ms |
| GPU frame outside the volume, mean / p95 | 2.264 / 4.507 ms | 2.056 / 15.337 ms |

The CPU rows average 16 seeds for each 40-probe reference bake. Each GPU
row uses the last 30 presented frames at 1024 × 697 physical pixels.
The outside-volume p95 varied substantially between runs.


Usable limits:

- Keep probe layers more than 1.6 % of the spacing from floors, ceilings and
  walls. The bake invalidates a probe if any depth ray rounds below code 2
  in the two-cell distance range. Where every neighbour is invalid, receivers
  lose all baked bounce; the embedded case lost 1.96–3.43.
- Check narrow openings and wall edges in the Lit viewport. Directional
  undersampling and the coverage cutoff can reject partial visibility. Choose
  a volume placement and spacing that preserve bounce through the opening.
- The 1 m cell overestimated the lit half by 51–62% even with exact
  probe-segment visibility. A separate spacing trial keeps the transport
  reference fixed and changes the grid to 0.5 m with an X offset of −0.25 m.
  Across the five lit samples the largest absolute relative error fell
  from about 63% to 7% with exact segments in both lookups.

### Material debug views

`LitMaterialDescription::DebugView` (`MaterialDebugView`) replaces a lit
material's shaded output with one inspection quantity per pixel: world-space
normal as RGB (`n * 0.5 + 0.5`), linear depth, perceptual roughness, metallic,
UV0 as red/green, the number of lights whose shadowed contribution is nonzero
as a viridis ramp saturating at `MATERIAL_DEBUG_LIGHT_COUNT_SATURATION`, or a
wireframe colour (`MATERIAL_DEBUG_WIREFRAME_RED`/`GREEN`/`BLUE`) dimmed toward
`MATERIAL_DEBUG_WIREFRAME_EDGE_ON_PERCENT` as the surface turns edge-on.
Wireframe draws edges only when the program was prewarmed with
`PrewarmLitProgram(..., rhi::RasterFillMode::Lines)`, which applies line fill to
its colour and depth-prepass pipelines while its shadow pipeline keeps filling
triangles; a solid program fills triangles in the wireframe colour.
Opaque Wireframe uses solid fill. The editor expands indexed meshes and stores
two barycentric weights per corner in the unused bake coordinates. Screen-space
gradients mark a one-pixel band inside each edge. Black interiors write depth,
so only the nearest surface contributes at each pixel.
Only the debug recipes honour it: `renderer_lit_debug` and
`renderer_clustered_authored_debug`, with matching shadow recipes. They compile
the production sources with `LUDUS_DEBUG_VIEW`, keep the production binding and
parameter layout, and read the mode from the reserved `Options.w`; the
production recipes are unchanged and ignore it (it stays zero). Creation rejects
values above `MaterialDebugView::OpaqueWireframe`.

`ViewDescription::DebugDepthRange` supplies the linear-depth `{near, far}` in
world units: radial distance from the camera for perspective views and distance
along `CameraForward` for orthographic ones. It must be finite with
`0 <= near < far <= 1e7`, or `{0, 0}` when no view uses depth; anything else
fails `PrepareView` with `InvalidDescription`. The range rides in the unused
per-instance `Color.zw` of lit items.

Debug colours are display values. Each debug shader inverts the viewport output
pass (PBR Neutral, then sRGB encoding at exposure 1; `InvertPbrNeutral` is the CPU twin) so the
encoded pixel equals the intended colour. Inversion is capped just below 1, so pure white encodes
at about 99.5%. Compression desaturates toward white, so a saturated colour with a peak above about
0.95 (for example a pure blue) cannot keep its dark channels and shifts slightly toward white.
Render debug views into an HDR (`PreferHdr`) target: an RGBA8 target clips the inverted
values at one, which limits white to 0.87 display-linear. Overdraw is not a debug view.
Translucent painter layers draw in a separate overlay pass with their own
transform, and the world pass has no additive, depth-off state to accumulate
fragment counts.

### Authored graph workgroup experiment

The measurements below were collected before native ray-stage invocation was added,
using commit `44ade68e` and the generated-code hashes recorded below. They describe
the compute invocation on that revision; native ray-stage dispatch does not use the
scene-compute workgroup override. Runtime packages now use version 21 so versions
19 (custom traversal) and 20 (native ray stages) retain their existing layouts.

Scene-compute bundles can opt into 8×8 groups using
`"state": {"group_size": [8, 8, 1]}` on a scene compute node. All explicit
sizes across the bundle's configurations must agree; automatic members inherit
that choice. No override means 64×1. The editor exposes the same shapes through
**Pipeline State → Overrides → Group size**, including the canvas form.
Runtime package version 21 carries reflected dimensions for every ray compute
stage; older packages retain 64×1. Device limits and edge bounds checks apply.

The `ludus_graph_workgroup_tests` target cooks the actual ComputeRayTracing and
VeachGuibasMis templates twice, using 64×1 and 8×8, without editing the source
templates. It compares generated-header/runtime dimensions and shader text,
then executes the runtime packages. The two-pass compute graph has three physical
operations: primary compute, shade compute and output raster. The four-pass MIS
graph has seven: primary compute, then MIS, light-only and BSDF-only compute/raster
pairs. The unused primary color is not rasterized. Physical operation position
identifies these intervals; the backend's retained scope name/index is also saved.
Scope names may cover the shared ordered sequence rather than identify each callback.

Reproduce with a native ray-query/timestamp-capable build and an idle viewport:

```sh
cmake --build out/build/<preset> --target ludus_graph_workgroup_tests
out/build/<preset>/modules/graphics/renderer/ludus_graph_workgroup_tests '[graph-workgroups]'
LUDUS_GRAPH_WORKGROUP_ODD_EXTENT=1 \
  out/build/<preset>/modules/graphics/renderer/ludus_graph_workgroup_tests '[graph-workgroups]'
python3 scripts/python/benchmark_graph_workgroups.py \
  --executable out/build/<preset>/modules/graphics/renderer/ludus_graph_workgroup_tests \
  --output out/graph-workgroups/confirmation --runs 5
```

Each independent process runs both graphs over opaque, geometric-cutout and
bilinearly textured planar fixtures under a constant environment. Cutouts omit
alternating geometry columns; these are **not alpha-masked materials**. The graph
material interface does not expose alpha coverage. The CPU oracle and all shaded
GPU outputs estimate the same first-hit direct-lighting integral, with no
indirect bounce, temporal reuse or denoising. Normal regressions compare 64×64
raw linear means within `0.002 + 0.02 * CPU mean` per channel and normalized RGB
RMSE ≤0.12, using 128 samples and matched camera/seed. Every pixel/pass must record
exactly 128 samples. Variant RGB differences must be ≤1e-5 after dividing by the
sample count, and every exported RGBA8 image must match exactly. The odd-extent
mode repeats those checks at 67×67, including partial groups.

Timing uses 512×512, 128 total samples, 16 warmups and 112 measured AB/BA frame
pairs, with both frame and pass probes armed on both variants. Readback and image
comparison happen after the paired sequence. Each block also runs a 64×1/64×1
A/A process. Blocks alternate experimental/control process order and reverse the
first frame pair. Confidence intervals bootstrap independent process medians;
AB/BA splits, all physical pass durations, timestamp precision and scope metadata
remain in the JSON/raw output. The tool rejects unavailable timings, incomplete
sample coverage, nonfinite RGB, missing exports and variant changes.

Generated code was checked before timing on Apple M5 / Metal, macOS 26.6,
Clang 23.1.3 `RelWithDebInfo` (`-O2`). ComputeRayTracing emitted identical
209,456-byte MSL for both shapes (SHA-256
`0905586217d0b369125770e0b2324c4def5c01b00d1c866055dcb40ffa3c7bb8`);
MIS emitted identical 510,545-byte MSL (SHA-256
`fdf3f5fda75e93d539df7692f4542ab37f3babd8da132664c9051bad876e12a1`).
Reflection changed only the dispatch shape. Offline Metal register/spill reports
were unavailable, so the evidence does not establish an occupancy explanation.
The three-block screen found a large benefit for geometric cutouts and little
change for opaque/textured fixtures; this supports an opt-in, not a new general
default. Performance qualification is specific to this adapter and these fixtures.

Five fresh confirmation blocks used executable SHA-256
`b51f3f555fa3ffe470250b7e551c3c21718deddec1a1fe01056a7f024a9c5c1a`,
from base `5d718cf6` plus this change (the base includes the merged editor test-link
fix and preserves the screened ray kernels). The paired full-frame results were:

| Graph / fixture | GPU time reduction [95% process interval] | A/A reduction |
| --- | ---: | ---: |
| compute-opaque | 0.68% [-0.19, 0.87] | 0.09% |
| compute-cutout | 27.98% [27.43, 28.35] | -0.17% |
| compute-textured | 0.73% [-0.69, 0.77] | 0.40% |
| mis-opaque | 0.24% [-0.85, 0.43] | 0.09% |
| mis-cutout | 31.18% [31.10, 31.48] | -0.05% |
| mis-textured | 0.23% [0.12, 0.28] | 0.02% |

Every confirmation raw buffer was bit-identical between variants, and all
exported RGBA8 images matched exactly, in both A/B and A/A. Only the cutout
workload establishes a material improvement. The opaque/textured changes are
small relative to controls/order effects; no general default changes.

For cutout geometry, the separately recorded physical GPU intervals were:

| Graph / physical operation | 64×1 (ms) | 8×8 (ms) | Paired reduction |
| --- | ---: | ---: | ---: |
| compute / frame | 1.4541 | 1.0494 | 27.98% |
| compute / primary | 0.4558 | 0.4100 | 10.49% |
| compute / shade | 0.9379 | 0.5777 | 37.76% |
| compute / shade_raster | 1.4350 | 1.0311 | 28.22% |
| mis / frame | 3.6816 | 2.5358 | 31.18% |
| mis / primary | 0.4549 | 0.4089 | 10.16% |
| mis / mis | 1.3609 | 0.8779 | 35.58% |
| mis / mis_raster | 2.0125 | 1.4676 | 27.08% |
| mis / light | 0.9430 | 0.6106 | 35.33% |
| mis / light_raster | 2.7861 | 1.9829 | 30.41% |
| mis / bsdf | 0.8780 | 0.5905 | 32.77% |
| mis / bsdf_raster | 3.6063 | 2.4598 | 31.89% |

Time columns are medians of independent process medians; percentage reductions
use matched per-frame ratios before taking process medians. They need not equal
the ratio of the displayed marginal medians. Metal raster probes span the earliest
vertex/fragment start through the latest end. They can overlap compute and include
dependency waits: the raster envelopes above are not isolated fragment costs,
and neither their durations nor their reductions are additive. Full-frame timing
independently establishes the improvement.

Native viewport acceptance uses the selected temporary starter World, an explicitly
authored point light, the cooked runtime and the free editor camera. Run the
`[viewport-native-input]` case in `ludus_editor_tests` on an awake, exposed Cocoa
desktop with `LUDUS_NATIVE_GRAPH_RUNTIME` set to the absolute cooked variant path;
`LUDUS_NATIVE_GRAPH_CAPTURE` optionally saves its final framebuffer. The fixture
checks native orbit/pan/fly/frame gestures, resize, a reloaded World transform edit,
GPU-frame retention and publication revision. Framebuffer capture follows interaction
so it does not perturb the graph texture leases during navigation.

The original MIS native acceptance attempt published the GPU generation but stalled
while waiting for Qt to paint it. The fixture polled `QTest::qWaitFor`, which manually
pumps events rather than entering Cocoa's normal `NSApp` run path. The native fixture
now uses a bounded `QEventLoop::exec()` wait, allowing display-link/main-queue delivery
while retaining the original deadlines and normal GPU texture leases. See The Qt
Company's [Qt 6.12 Cocoa event dispatcher](https://github.com/qt/qtbase/blob/v6.12.0/src/plugins/platforms/cocoa/qcocoaeventdispatcher.mm)
(`QCocoaEventDispatcher::processEvents`) for that distinction. Production presentation
and transport scheduling are unchanged. The ready-state overlay now recognizes GPU-only
snapshots, so an empty CPU readback image no longer leaves “Preparing renderer…” over
a completed native view. The fixture supplies cooked candidates directly,
so it disables the built-in document's debounced live build; a late default preview
must not overwrite the MIS runtime being tested.

The editor build cooks the canonical MIS template at 64×1 and 8×8 for the dedicated
native case:

```bash
cmake --build out/build/<preset> --target ludus_editor_tests
QT_QPA_PLATFORM=cocoa out/build/<preset>/apps/editor/ludus_editor_tests '[viewport-native-mis]'
```

This case checks native orbit, trackpad/middle-button pan, look/fly and framing;
each navigation wait requires a newer rendered camera revision as well as another
presented image. Resize changes both the embedded surface and graph extent. The
World edit moves `starter.cube` through the project's normal extraction boundary.
A valid runtime with deliberately broken Metal shader source exercises asynchronous
replacement failure while the prior GPU view remains drawable and navigable. A
subsequent valid replacement must retain that view until its new generation presents.
A runtime load can queue staging behind an export copy, so the test observes the new
candidate serial after the safe boundary rather than assuming the immediate activation
report already describes it. Every graph presentation wait checks the serial actually
sampled by Qt against the first snapshot published for the required revision/generation;
painting another sample of the old view cannot satisfy it.
Framebuffer capture remains optional and follows interaction, so it cannot drive the
paint waits itself. These checks qualify presentation separately from the historical
transport timings and CPU/GPU parity above.

#### Qualify workgroup shapes on AMD Vulkan

On Vega, scalar operations work on wave-uniform values and the execute mask
selects the lanes that perform vector work. Register and local data share
allocations are rounded in hardware units. A 64×1 and an 8×8 workgroup each contain
64 invocations, but can group different pixels into the same wave. Use emitted
instructions to investigate divergent paths, register allocation, spills and
memory waits. Use the target's ISA reference and record the compiled wave size
when available. RDNA 2, for example, supports both wave32 and wave64.
Thanks to AMD for the [Vega Shader Instruction Set Architecture reference guide, §§2, 3.3, 3.6 and 4.3–4.4 (January 2020)](https://docs.amd.com/api/khub/documents/7wRUzLpZ~JcaXrupC32ZVA/content#page=7).
See also the [RDNA 2 ISA, §2.1](https://www.amd.com/content/dam/amd/en/documents/radeon-tech-docs/instruction-set-architectures/rdna2-shader-instruction-set-architecture.pdf#page=7).

1. Use a physical AMD adapter whose Vulkan driver exposes Ludus's native ray
   queries and frame/pass timestamps. Record the GPU model, graphics IP, Vulkan
   driver/version, revision, optimized build and shader tool versions. Use the
   existing workgroup fixture and its even/odd pixel checks, paired timings and
   64×1/64×1 control above. A capability skip leaves the target unqualified.
2. Collect native compute disassembly and available resource statistics in a
   separate run of the same build and fixture. On a Mesa RADV build that supports
   these flags, run `ludus_graph_workgroup_tests '[graph-workgroups]'` with
   `RADV_DEBUG=cs,asm,shaderstats MESA_SHADER_CACHE_DISABLE=true` and retain the
   output. Associate each result with its compiled stage, workgroup shape and
   SPIR-V hash. Report unavailable statistics explicitly. Radeon GPU Analyzer
   can examine the same SPIR-V with matching pipeline state as an offline
   comparison. Label it with the RGA version and target.
   [Mesa RADV environment variables](https://docs.mesa3d.org/envvars.html#radv-driver-environment-variables) ·
   [AMD RGA Vulkan manual](https://gpuopen.com/manuals/rga_manual/help_manual/).
3. Time both shapes with shader dumping and capture flags disabled. Evaluate
   native pass and frame durations against the A/A control and retain the raw
   linear and displayed-image checks. Static register counts and wait
   instructions help explain generated code. Claims about runtime occupancy,
   active lanes or stall time need corresponding measurements. Consider a shader
   or policy change only after a repeatable workload benefit with matching output.

The editor's group-size override is authored in the graph and follows the normal
build and preview path. Check the selected renderer in the World viewport because
it offers a raster fallback on devices without the required ray capabilities.
When checking an editor or app result, match the graph configuration and stage
artifacts to the benchmark. Verify and launch an independently extracted Linux
Release app built with the SDK. Confirm that the target graph executes and that
unsupported hardware follows the app's explicit capability error or its documented
fallback. The Release package uses the ordinary cooked artifact and the target
driver. Keep shader dumps with the profiling record.
[Editor group-size control](../development/render-graph-ray-passes.md#author-scene-compute-passes) ·
[Native release packaging](../development/game-packaging-publishing.md#build-and-inspect-the-package).
