# Static terrain rendering

`Ludus::GraphicsTerrain` (`modules/graphics/terrain`, headers under
`ludus/graphics/terrain/`) is terrain slice T2 of the
[terrain delivery gates](../../architecture/terrain.md#performance-and-delivery-gates).
It turns a cooked revision from
[versioned page cooking](../content/terrain.md#versioned-page-cooking) into
indexed draws on the portable raster profile of the [RHI](rhi.md): 16-bit
indexed triangle lists, a depth-tested pipeline and ordinary sampled material
textures. It depends on `Ludus::ContentTerrain`, `Ludus::GraphicsRhi`,
FoundationContainers and FoundationMath, builds for native and browser targets,
and is installed in the SDK.

T2 draws an all-resident revision with one fixed footprint. The opt-in T3
path selects visible patches, changes the index stride and stitches 2:1
edges. It also accepts finest-cell openings. Layered and painted materials
belong to T4 and streamed pages to T5. The adapter uses public RHI entry points.

The [native SDK foliage player](../../architecture/foliage.md#native-sdk-player)
in `ludus_sdk_terrain_static_consumer` advances a 60 Hz replay clock with
`TickDriver::Step`. It publishes joint terrain and foliage coverage during
[Commit](../../architecture/frame-update.md#simulation-phase-contract) and
submits the accepted view in presentation.

## Stream a finest-detail region

Link `Ludus::GameplayTerrain` and include
`<ludus/gameplay/terrain/terrain_stream.h>`. Keep one `TerrainStream` per
World terrain on the owner thread. Call `TryInitialize` with a slot count and
a maximum page edge in cells. Each slot holds at most one decoded page with
halo and one PhysicsCollision triangle mesh (two triangles per cell). Allow
room for the active set, replacement and any older pinned pages together.
The caller separately budgets the manifest, one read buffer, single-page
mesh cook scratch and GPU storage.

1. Call `TryBegin` with a validated source's manifest bytes and two lists of
   page indices. The visual list covers every visible patch. The physical list
   covers actors, swept motion and the destination of any teleport. A shared
   page needs one read. A failed admission preserves the current region.
2. While `GetNext` returns `Pending`, schedule its exact offset and byte count
   against the matching immutable pack. Pass the ticket and complete bytes to
   `TrySupply` outside simulation. Limit reads per turn at the caller.
   Cancel on missing data or retry within an application deadline. A newer
   accepted request invalidates old tickets. A hit on the same manifest skips
   I/O and decoding. Replacement evicts the least recently used eligible slot.
3. After `GetNext` succeeds, pass `GetPreparedVisual()` as
   `TerrainRevisionInput::StreamedPages`, leave `PagePackBytes` empty and set
   `MaximumGpuBytes` for the candidate. Supply patch palettes and weights in
   selected page order, row-major within each page. Pass the same manifest to
   `TryLoadRevision`. Finish or discard this renderer candidate before changing
   the demand. Keep drawing the last published view while `Poll` is pending.
4. On the owner thread between simulation steps, publish with `Poll` and
   immediately `TryCommit` the matching generation before rendering or querying
   again. Headless worlds can commit directly. Acquire `TerrainCoverage` with
   `TryPin` for all required physical indices before moving. A missing page
   rejects the whole lease. Query the pinned canonical tile or use
   `GetMeshOrNull` for physics rays and sweeps relative to that tile's XZ
   origin in metres. Collision vertices use binary32. Release the lease only
   after readers finish and before destroying the stream.
5. On device loss, cancel preparation and destroy the renderer. Recreate its
   resources on the replacement device and load `GetActiveVisual()` using the
   committed manifest. Existing CPU pins remain valid. The RHI retains submitted
   resources until GPU completion. The GPU test replaces a submitted page,
   checks its submission token, injects session loss during a pending
   replacement and compares readback after recovery.

This path streams fixed-resolution LUTRN pages. The caller selects the region.
It uploads a complete selected cut on replacement. Adaptive parent selection,
holes and stitching remain on the all-resident T3 path. World inspection still
rebuilds the bounded preview mesh. The installed terrain camera consumer uses
the same stream in its load and publish stages on both legs of the motion
route. Preparation is event driven and consumes no simulation delta.

## Measure an edited return

Run `ludus_gameplay_terrain_tests "[.terrain-stream-timing]"` to capture 40
trials. Each `terrain_ns` row gives the trial, phase, encode or recook, range
I/O, decode, collision cook, install and whole visit in nanoseconds, then bytes
read, pages retired and pages evicted. The visit includes manifest admission
and excludes the separate cook and fixture file write. Cold means the edited
pages were evicted from the four slots. The OS file cache is uncontrolled.
Warm repeats the same demand. The native installed SDK consumer and the
Editor's seam-crossing stroke test run the same file-backed return checks.
Use Catch2 `-s` on the stroke test for the release-to-inspection publication
and cook timings. The SDK camera route logs in-memory ranges and GPU readiness
separately.

A focused Clang 23 arm64 macOS 26.6 run at `-O2` used 4 × 4 signed 32-bit
pages of 32 cells, a two-page seam edit and two disjoint outbound pairs.
The table reports nearest-rank p95 in microseconds on a heavily loaded host.
Each cold pair read 9,944 bytes. Replacement retired two pages. Each subsequent
move retired two and displaced two. The warm visit read zero bytes.

| Phase | Encode or recook | File reads | Decode | Collision | Install | Visit |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Initial | 10261.29 | 4287.58 | 17.29 | 119660.04 | 0.92 | 120322.29 |
| Replacement | 2595.04 | 8444.04 | 16.67 | 30105.75 | 1.12 | 129261.25 |
| Outbound | — | 11216.38 | 27.79 | 37196.29 | 0.96 | 37238.71 |
| Destination | — | 23.58 | 81.25 | 21155.33 | 1.54 | 21185.96 |
| Cold return | — | 6398.17 | 47.29 | 24410.21 | 2.58 | 27082.12 |
| Warm return | — | 0 | 0 | 0 | 0.46 | 9.92 |

On Apple M5 with Metal 4 the focused native GPU case passed 80 assertions,
including token completion and identical readback after an injected loss.
The terrain camera consumer ran 17 frames per pass and crossed the seam twice
at each distance with zero gaps and missing pixels. Near and 50 km cold
loads read 1,588 bytes each and reached publication in 4.70 and 0.85 ms.
The two warm hits per pass required zero reads and reached publication in
1.69 and 0.67 ms. These focused runs built the changed sources and Metal RHI
against installed dependencies. They measure application-cache residency
with an in-memory pack.

The fixture uses flat ground and an asymmetric edited edge. Collision cooking
and scheduling dominate these tails. Separate percentiles cannot be added.
This sample does not establish a production budget or justify a height codec
change.

## Prepare patches

`terrain_patch_mesh.h` is the CPU half and needs no device.

1. Read the manifest with `TryReadTerrainManifest`. Choose a
   `TerrainPatchMeshLayout` and validate it with `TryGetTerrainPatchGrid`.
   `CellsPerPatch` must divide the revision's cells per page and stay at most
   128, so every patch fits 16-bit indices. `MaterialPhaseSamples` is a
   multiple of the patch size, and its length in metres is at most 8192.
2. Build the one index pattern every patch shares with
   `TryBuildTerrainPatchIndices`. It uses the canonical (0,0) to (1,1) cell
   diagonal and upward winding of `TryExportTerrainTileMesh`, so the CPU
   queries, physics and the drawn triangles agree.
3. Decode each page from its own byte range with `TryReadTerrainPage` and call
   `TryPrepareTerrainPatchVertices` for each of its patches. Pass a
   `TerrainRenderAnchor` and, when you use palettes, the patch's block of
   `TryBuildTerrainPatchPalettes` sample weights.

Each `TerrainVertex` holds a position relative to the anchor, a smooth normal,
a material coordinate and four palette weights, 48 bytes in all. Heights decode
through the page codec, so a vertex on a page or patch border has the same
position and normal in every patch that shares it. Normals use central height
differences, read across page borders from the one-sample page halo and
one-sided at the edge of the terrain, as the Editor's terrain mesh computes
them.

### Render anchor and precision

Positions are subtracted from the anchor before they are narrowed to binary32:
the lattice offset in signed 64-bit samples, then the metres in binary64. A
vertex may be at most 32768 m from the anchor on any axis, where binary32 keeps
steps of at most about 4 mm. Build the view transform from world-space camera
positions with `TryBuildTerrainAnchorToClip` (or from anchor-relative positions
with `TryGetTerrainAnchorPosition`) so large world coordinates never reach the
GPU.

Measured motion precision ([#3444](https://github.com/The-Ludus-Project/Ludus/issues/3444))
settles the T2 tile-to-view representation:

1. **Ordinary tile-local draws (`TerrainView::GridAnchorAnchor = {0, 0, 0}`)**
   meet the pre-declared `0.05 px` screen-space step tolerance when
   `TerrainRenderAnchor` stays close to the camera (within a few tens of metres):
   both ordinary binary32 and checked binary64 views measure `0.0069 px` max
   raster step error, `0` held intervals, and `0` shared-edge gaps at near zero
   and at `X = 50 km`.
2. **Mesh-space grid-anchor subtraction before GPU rotation
   (`TerrainView::GridAnchorAnchor`) with CPU binary64 compensation
   (`TryChooseTerrainGridAnchor` + `TryBuildTerrainAnchorToClip`)** is required
   when the camera moves far from a retained `TerrainRenderAnchor` inside the
   admitted `32768 m` bound. At `848 m` offset (`49152 m` anchor), ordinary
   binary32 reaches `0.0625 px` (> `0.05 px`); at `30000 m` offset (`20000 m`
   anchor), ordinary binary32 shakes by `1.646 px` with `10` held intervals, and
   narrowing the view matrix in binary64 alone still leaves `1.506 px` of
   continuous error from GPU rotation cancellation. Subtracting a quantized
   `GridAnchorAnchor` (e.g. `32 m` grid) in the vertex shader before
   `AnchorToClip` and compensating the same offset in binary64 on the CPU
   restores `0.0069 px` precision and `0` held intervals across the full
   `±32768 m` admitted range without rebuilding or re-uploading vertex buffers
   across anchor boundaries. `TerrainStaticRenderer::Poll` applies the matching
   `-GridAnchorAnchor` translation before T3 detail selection. Leaving
   `GridAnchorAnchor` at zero preserves ordinary tile-local draws bit-identically.
3. **Small meshes** follow the same frame rule: ordinary binary32
   `WorldToClip * Matrix(Transform)` shakes by `> 2 px` at `X = 50 km`.
   Subtracting the render anchor from the instance translation in binary64 (for
   instanced meshes) or subtracting a mesh-space grid anchor before rotation
   (for baked-vertex meshes) restores `0.000 px` raster step error against exact
   binary64 projection of the stored geometry.

Material coordinates come from global sample addresses, wrapped every
`MaterialPhaseSamples` samples at patch origins, so moving the anchor never
moves the textures. Tile addresses, normals, shared-edge vertex bit-identity,
and CPU `TrySampleTerrainTile` / `TryRaycastTerrainTile` collision queries stay
fixed as the render origin moves. Choose a phase whose length in metres is a
whole multiple of every material's repeat length, or a seam appears where the
phase wraps.

The anchor and grid-anchor subtraction follow Benjamin Supnik's large-mesh and
instancing analysis, first checked by a CPU arithmetic control in the
[#1199 precision comment](https://github.com/The-Ludus-Project/Ludus/issues/1199#issuecomment-7326101379)
and measured end-to-end below.

### T2 motion-precision evidence

`modules/graphics/terrain/tests/terrain_motion_precision.{h,cpp}` defines one
shared fixture and binary64 projection oracle used across the CPU control,
`TerrainStaticRenderer` GPU suite, saved World viewport test, and installed-SDK
native/browser consumer:

- **Scene**: two cooked `16 × 16`-cell tiles (`1 m` spacing, `1/64 m` height
  quantum) sharing one indexed edge along `X = 0` (near origin) and `X = 50000 m`
  (far origin), plus a small tilted landmark quad placed by an instance
  translation and a baked-vertex control at `X = 50000 m`.
- **Target view and camera pass**: `320 × 192` (`f = 640 px`, reverse-Z
  perspective, `near = 0.25 m`, `far = 2000 m`), oblique pitch `-0.38 rad`, yaw
  `0.17 rad + 0.00015 rad/step`, lateral step `0.25 mm` outbound `+X` and return
  `-X`, crossing one anchor boundary in each direction (`2` crossings).
- **Pre-declared tolerances (set before running)**:
  - CPU continuous vertex projection step error `<= 0.05 px`, `0` held intervals.
  - GPU rasterized landmark edge-centroid position and step error vs exact
    binary64 pixel-center rasterization of the same stored triangles `<= 0.05 px`,
    and step error vs continuous binary64 edge `<= 0.10 px`.
  - Shared-edge gap pixels `== 0`, interior missing pixels `== 0`, and full
    checked scanline coverage (`144/144` shared-edge rows, `64/64` marker rows).
- **Cooking and baking detail loss (recorded separately from motion)**:
  - Terrain height cooking (`1/64 m` quantum): `0.007798 m` max loss
    (`<= 1/128 m`).
  - Small marker instanced mesh (local vertices + binary64 instance translation):
    `2.8e-9 m` max vertex loss.
  - Small marker baked into binary32 vertices at `X = 50 km`: `1.78125 mm` max
    static vertex loss (the `1 mm` sub-ULP detail is lost statically at bake
    time because binary32 ULP at `50000 m` is `3.90625 mm`).
- **Anchor-move invariants** (`TryVerifyMotionAnchorInvariants`): verified fixed
  tile/sample addresses, fixed `MaterialMetres` UV phase, fixed normals,
  bit-identical `17` shared-edge vertices, and identical `5` CPU height/raycast
  collision samples across anchor moves.

Measured results on physical **Apple M5 (Metal 25G72, macOS 26.6)** (`65` frames
per `TerrainStaticRenderer` pass, `25` frames per saved World viewport pass,
`17` frames per installed-SDK pass; all passes cross `2` anchor boundaries):

| Route | Pass / representation | Landmark X trajectory (px) | Held | Max pos vs f64 raster (px) | Max step vs f64 raster (px) | Max step vs f64 cont (px) | Gaps | Rows |
| --- | --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| CPU control | Near zero, ordinary | — | 0 | — | — | 0.0001 | — | — |
| CPU control | 50 km, tile-local ordinary | — | 0 | — | — | 0.0016 | — | — |
| CPU control | 50 km, tile-local f64 view | — | 0 | — | — | 0.0008 | — | — |
| CPU control | 50 km, 30 km offset ordinary | — | >0 | — | — | 1.6500 | — | — |
| CPU control | 50 km, 30 km offset f64 view only | — | >0 | — | — | 1.5059 | — | — |
| CPU control | 50 km, 30 km offset + grid anchor f64 | — | 0 | — | — | 0.0008 | — | — |
| CPU control | 50 km, instanced marker unanchored vs f64-sub | — | 0 (sub) | — | — | 3.3294 → 0.00001 | — | — |
| CPU control | 50 km, baked marker unanchored vs grid-anchor | — | 0 (grid) | — | — | 3.3246 → 0.0009 | — | — |
| `TerrainStaticRenderer` (Metal) | Near zero, tile-local ordinary | 60.597 → 55.160 → 60.597 | 0 | 0.0069 | 0.0069 | 0.0313 | 0 | 144 |
| `TerrainStaticRenderer` (Metal) | 50 km, tile-local ordinary (±16 m) | 60.597 → 55.160 → 60.597 | 0 | 0.0069 | 0.0069 | 0.0313 | 0 | 144 |
| `TerrainStaticRenderer` (Metal) | 50 km, tile-local f64 view (±16 m) | 60.597 → 55.160 → 60.597 | 0 | 0.0069 | 0.0069 | 0.0313 | 0 | 144 |
| `TerrainStaticRenderer` (Metal) | 50 km, 848 m offset ordinary (`49152 m` anchor) | 60.597 → 55.160 → 60.597 | 0 | 0.0417 | 0.0625 | 0.0592 | 0 | 144 |
| `TerrainStaticRenderer` (Metal) | 50 km, 30 km offset ordinary (`20000 m` anchor) | 60.590 → 54.563 → 60.590 | 10 | 1.1250 | 1.6458 | 1.6493 | 0 | 144 |
| `TerrainStaticRenderer` (Metal) | 50 km, 30 km offset + `GridAnchorAnchor` f64 | 60.597 → 55.160 → 60.597 | 0 | 0.0069 | 0.0069 | 0.0313 | 0 | 144 |
| Saved World viewport (Metal) | Near zero: shared edge / instanced marker | — | 0 / 0 | 0.0069 / 0.0000 | 0.0069 / 0.0000 | 0.0313 / 0.0242 | 0 | 144 / 64 |
| Saved World viewport (Metal) | 50 km anchored: shared edge / instanced marker | — | 0 / 0 | 0.0069 / 0.0000 | 0.0069 / 0.0000 | 0.0313 / 0.0242 | 0 | 144 / 64 |
| Saved World viewport (Metal) | 50 km grid-anchor: shared edge / baked marker | — | 0 / 0 | 0.0069 / 0.0000 | 0.0069 / 0.0000 | 0.0313 / 0.0242 | 0 | 144 / 64 |
| Saved World viewport (Metal) | 50 km unanchored: instanced marker control | — | 0 | 2.3750 | 2.1563 | 2.1477 | — | 64 |
| Installed SDK app (Metal) | Case 3 near zero, tile-local ordinary | — | 0 | 0.007 | 0.007 | 0.017 | 0 | 144 |
| Installed SDK app (Metal) | Case 4 50 km, 30 km offset + `GridAnchorAnchor` | — | 0 | 0.007 | 0.007 | 0.017 | 0 | 144 |

The browser profile runs Cases 3 and 4 through `tests/sdk_consumer/terrain_static.cpp`
and `terrain-static-browser-test.mjs` in the `raster` browser suite (forced
WebGPU, forced WebGL 2, and Auto without WebGPU on SwiftShader in batch CI).
`renderer_terrain_static.lusl` lowers cleanly to MSL, WGSL, and GLSL ES 3.00.

## Draw a static revision

`terrain_static_renderer.h` owns the GPU resources. Compile the renderer's
`renderer_terrain_static` LUSL recipe for your target and pass its artifacts:

```cmake
target_link_libraries(game PRIVATE Ludus::GraphicsTerrain)
ludus_compile_renderer_shaders(TARGET game SHADERS renderer_terrain_static)
```

```cpp
#include "renderer_terrain_static.h"

#include <ludus/graphics/terrain/terrain_static_renderer.h>

namespace terrain = ludus::graphics::terrain;

terrain::TerrainStaticRenderer renderer;
const terrain::TerrainStaticRendererDescription description{
    .VertexShader = ludus::shaders::renderer_terrain_static::Vertex(),
    .FragmentShader = ludus::shaders::renderer_terrain_static::Fragment(),
    .Target = rhi::RasterTarget::Surface,
    .DepthCompare = rhi::RasterDepthCompare::Greater,
};
if (renderer.TryCreate(device, description) != terrain::TerrainRenderStatus::Success)
{
    // Unsupported names a missing profile capability; the renderer stays empty.
}
const terrain::TerrainRevisionInput input{
    .ManifestBytes = cooked.GetManifestBytes(),
    .PagePackBytes = cooked.GetPagePackBytes(),
    .Anchor = anchor,
    .Mesh = {.CellsPerPatch = 32, .MaterialPhaseSamples = 1024},
    .Materials = materials,
    .Palettes = palettes,
    .SampleWeights = sampleWeights,
};
const terrain::TerrainRenderStatus loaded = renderer.TryLoadRevision(device, input);
// Each frame, between frames: stage the camera, then publish what is ready.
const terrain::TerrainRenderStatus viewed = renderer.TrySetView(device, view);
const terrain::TerrainRenderStatus polled = renderer.Poll(device);
// Inside an open raster pass with a depth attachment:
const terrain::TerrainRenderStatus recorded = renderer.Record(device);
// Before the device is destroyed:
renderer.Destroy(device);
```

`TryCreate` checks the device for the portable raster profile, four vertex
attributes and sampled, filterable `Rgba8Unorm` textures. It returns
`Unsupported` without creating anything when one is missing. `TryLoadRevision`
decodes and prepares every page and creates one vertex buffer per page and one
shared index buffer. `TrySetView` creates the view constants. Both stage a
candidate; a rejected input keeps the drawn revision and view.

`Poll` publishes candidates. Browser backends create pipelines, buffers, texture
views and binding sets asynchronously, and the RHI refuses an object whose
dependencies are still pending. So `Poll` creates each dependent object once its
inputs are Ready. It replaces the drawn revision or view only when the
candidate's buffers and binding sets are all Ready. Until then `Record` keeps
drawing the last published state, and `Poll` returns `NotReady`. A later
`TryLoadRevision` or `TrySetView` replaces a candidate that is still pending.
Native backends usually publish in the first `Poll`. `Poll` returns `Success`
once a revision and a view are drawable and nothing is pending.

Set `TerrainRevisionInput::MaximumGpuBytes` to the vertex and index bytes the
World's [landscape budget](../../architecture/world-budgets.md) allots to one
candidate. A larger candidate returns `CapacityExceeded` before any page is
prepared or uploaded, and the published revision stays drawable. With detail
selection, the index patterns are checked once they are built. Zero, the
default, admits any size the device accepts.

`Record` draws the patches in [groups](#group-draws-by-page-and-palette).
`GetStatistics` reports the pages, patches, draws, palettes, triangles and
buffer bytes of the published revision.

Call every method on the device's owner thread between frames, except `Record`,
which runs inside the raster pass. Use reverse-Z projections from
`foundation/math/projection.hpp` with `Greater` and a zero depth clear, or a
conventional projection with `Less`.

### Group draws by page and palette

Patches of one page and one palette read the same vertex buffer and bindings.
They differ only in their index range and first vertex. `Record` therefore
draws each such group together, and picks the method from the device profile:

| Device profile | Draws per view | Data written per view |
| --- | --- | --- |
| Indirect draws with offsets (`IndirectCapabilities::HasDrawOffsets`): Metal, Vulkan, Direct3D 12, WebGPU | One per group, split at `MaxCommandsPerDraw` patches (64) | 20 bytes per selected patch |
| Anything else: WebGL 2 | One per group, plus one for each patch above 256 indices | 4 bytes per merged index |

On the first path the CPU writes one `IndexedIndirectArguments` record per
patch, and the RHI issues a group's records as consecutive native commands. The
validation, binding and retention work of a draw happens once per group.

The second path is the bounded fallback. It copies the index lists of a group
into one page-relative 32-bit list. A patch above 256 indices keeps its own
draw, because another draw costs less than copying that many indices. The
submission cost then follows the groups and the drawn triangles, not the number
of patches. `RefinePixels` and `MaximumRefinements` bound those triangles.
See the [measured cost](#verify-stitched-terrain-and-submission-cost) of both.

A fixed-detail revision writes this data once, in `TryLoadRevision`. With detail
selection, `Poll` writes it for each new view into a new buffer and publishes it
together with the view. `GetStatistics().Draws` and `DrawBytes` report the
result. `DrawBytes` is not part of `MaximumGpuBytes`.

### Select detail per view

For an all-resident revision, set `TerrainRevisionInput::ShouldSelectDetail`
to true and use an **even** patch size. The default 32-cell patch supports
strides 1, 2, 4, 8, 16 and 32. A 20-cell patch supports 1, 2 and 4. Each
stride divides the edge exactly. No vertex buffer changes during selection.
The default fixed-detail path still accepts odd patch sizes.

In the SDK terrain consumer's frame preparation, before recording the raster
pass, set `TerrainView::Lod.HeightPixels` to the physical viewport height and
supply the same anchor-to-clip matrix used for drawing. Update the view after
camera or viewport changes. For an infinite reverse-Z projection set
`Lod.Mode` to `FrustumMode::InfiniteReverseZPerspective`. Selection depends
on the current projection and previous published cut and needs no time delta.
`Poll` selects when the view and revision are ready. An invalid projection
or impossible mandatory budget rejects the candidate and keeps the previous
view and index ranges drawable.

The renderer measures each decoded patch at load. It compares candidate
triangles with the finest canonical triangles in sample coordinates, including
interior edge intersections, and includes the owning page's vertical
quantization error and a rounding allowance. It keeps the largest error over
all legal edge masks and finer levels. These bounds are rebuilt from the
decoded pages after reload. They do not change the page format.

The resident hierarchy skips whole offscreen subtrees. For each visible
patch, the vertical error estimate in pixels uses the projection's vertical
scale and nearest clip W. This estimate is a heuristic near grazing angles.
`RefinePixels` defaults to 2 and `MergePixels` to 1. Set
`MaximumErrorMetres` to enforce a hard vertical bound over visible patches
and `MaximumRefinements` to limit the sum of stride halvings from coarsest
detail. If an optional level exceeds the budget, selection retries with
coarser detail while keeping required refinements. If required refinements
alone exceed the budget, `Poll` returns `CapacityExceeded`. Increase the
budget or revise the physical tolerance. Check `GetStatistics().Lod` for
the achieved error estimates, refinement count, budget flag, visited nodes
and separate neighbour work.

The finer patch omits alternate edge vertices when its neighbour is one
level coarser. A shared index buffer contains all 16 patterns for each
stitchable stride. For an opening, pass `TerrainRevisionInput::Holes` as
one byte per finest cell in patch-major order, then row-major within the
patch. A 1 removes both triangles, a 0 keeps them. Opening patches and their
visible edge neighbours remain at finest detail. This input only affects
the raster surface. Callers must keep any collision representation in sync.

The current path does not stream pages, morph between levels or change the World editor's heightmap
importer. To inspect the CPU result independently, call
`TryMeasureTerrainLodPatch` on each prepared T2 vertex block, then
`TerrainLodHierarchy::TryBuild` and `TrySelect`. Each draw's `FirstIndex`
uses 16-bit elements. Use `IndexCount` to exclude alignment padding.

### Materials and palettes

Each `TerrainMaterialTexture` names a stable material ID, a sampled 2D albedo
view on the renderer's device and its repeat length in metres. Keep the views alive
until a later revision replaces this one: `Poll` rebuilds the binding sets from
them each time it publishes a view. A view that is still pending only delays
publication.

Without palettes, every patch draws the first material. With palettes, pass one
`TerrainPatchPalette` per revision patch in row-major order and the sample
weights from the same `TryBuildTerrainPatchPalettes` call. Build them over the
revision's whole field with `CellsPerPatch` equal to the mesh's. Each distinct
palette gets one binding set that binds its four materials. Unused channels
bind a white fallback with zero weight. The fragment shader blends the four
albedo samples by the interpolated weights and lights them with an ambient term
and one directional sun. `TryLoadRevision` returns `PaletteMismatch` if a
palette names a material without a texture, a sample's weights do not sum
to one, or any weight outside that patch's active channels is nonzero.
For example, a one-material patch accepts `(255, 0, 0, 0)` and rejects
`(254, 1, 0, 0)`. Rebuild the palettes and weights together and supply a
texture for each active ID. The previous drawable revision stays available.

T4 layers and paint, and rule-derived material weights, feed the same
palettes and weights.

### Trial cliff projection on scene meshes

For steep mesh faces with stretched UVs, the authored raster profile can
project a repeating colour and packed surface map along three world axes.
This [trial](https://github.com/The-Ludus-Project/Ludus/issues/1775) uses
`LitMaterialDescription` or the raster graph's `SceneShaderMaterial`.
The static patch palettes above still blend albedo only.

1. Use an opaque metallic-roughness material with repeat addressing on
   both axes and a linear packed surface map. Leave the emission map empty.
2. Set `CliffRepeatMetres` to the physical width of one texture tile.
   Zero keeps the ordinary UV path. Positive values replace both the UV
   set and its transform for colour and surface sampling. In World, select
   an imported mesh and enter **Cliff repeat (m)** under **Material**.
   Apply and save. Each slot stores its own `cliff_repeat_metres` value.
   Use the same width on all pages. Enter zero to restore UVs.
3. Give adjacent pages the same World frame. When subtracting a displacement
   from render coordinates, add it to `CliffOriginWorld`. Reduce the accumulated
   displacement modulo the repeat in high precision before uploading it.

The shader weights projections by the fourth powers of the unperturbed
shading normal components. It blends colour, roughness and metallic with
those weights and combines the three Whiteout normals in World space.
This costs six texture samples in place of two. It leaves geometry,
collision and mesh LOD unchanged. A reference scene requesting these
materials returns `Unsupported`. Set the repeat to zero to use mesh UVs
on both paths. The setting travels with the saved World and the cooked
[LUSCN v20 material](../../architecture/content-resources.md#typed-source-materials-luscn-v7).

#### Repeat the Metal comparison

Use an Apple silicon Mac with the pinned native and shader tools, the
Development Editor tests and player, and a Release SDK built with
`LUDUS_SLANG_COMPILER` set to the pinned `slangc` executable. The SDK
needs that compiler at build time to include SDR presentation. The standalone
consumer builds the player scene and raster renderer against the installed
SDK. It also cooks the Lagazuoi heightfield and exports T2 vertices, normals
and indices as four 30-cell pages and as one 60-cell page.

From a prepared checkout, with the pinned CMake and Ninja on PATH, run

```bash
sdk="$PWD/out/install/macos-clang-release"
dev=out/build/macos-clang-development
cmake -S tests/sdk_consumer/cliff_world -B out/cliff-build -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$PWD/out/cliff-package" \
  -DCMAKE_PREFIX_PATH="$sdk;$PWD/out/conan/macos-clang-release" \
  -DCMAKE_CXX_COMPILER="$PWD/out/host-tools/bin/clang++" \
  -DCMAKE_OSX_SYSROOT="$PWD/out/host-tools/macos-sdk" -DCMAKE_OSX_DEPLOYMENT_TARGET=14.0 \
  -DCMAKE_CXX_FLAGS="-stdlib=libc++ -nostdinc++ -isystem $PWD/out/host-tools/libcxx-include" \
  -DLUDUS_SLANG_COMPILER="$PWD/out/shader-tools/slang/bin/slangc" \
  -DLUDUS_SPIRV_CROSS="$PWD/out/shader-tools/spirv-cross/bin/spirv-cross"
cmake --build out/cliff-build --target install
python3 tests/sdk_consumer/cliff_world/verify.py \
  "$dev/apps/editor/ludus_editor_tests" \
  "$dev/apps/editor/ludus_editor.app/Contents/MacOS/ludus_first_person_player" \
  out/cliff-package out/cliff-run
```

Choose a new output directory for each run. Keep the windows visible on
one display. The Editor test saves and reopens each World, then prepares
the Play snapshot. The player replays its first view with `--raster-trial`
and writes the graph's sRGB output and GPU timings. The Release app reads
a packaged copy of the snapshot. Compare the red left edge and blue top
edge of the 8 m grid on the south face. The maps are 256 × 256 in both
modes. Look for less vertical stretch, consistent directional relief and
no new seams or abrupt changes as the view recedes. The automated checks
allow one code per channel across page layouts and between builds.

After ten warmup frames the driver records 100 frame durations and the
individual raster operations, including presentation. It reports p95 for
the entire GPU frame and for the per-frame sum of raster intervals. The
60 Hz trial allows 16.67 ms per frame and at most 1 ms additional raster
time. A budget miss keeps the projection experimental. Compare the saved
images even when timing passes.

#### Lagazuoi results

**Keep Whiteout opt-in.** On an Apple M5 running macOS 26.6 (25G72)
with Metal at 1280 × 960, the projected material reduced stretch on the
7,200-triangle cliff. The grid cell containing (700, 480) measured 110 × 870
pixels with XZ UVs and 110 × 110 with Whiteout. The directional bumps
remained visible against the zero-strength control. The grazing views
at 24, 48, 96 and 192 m of camera Z offset showed progressively finer
detail without an obvious mip discontinuity. Repetition remained visible.
There was no visible loss of relief to trigger the RNM comparison.

Both modes matched their packaged Release captures exactly in all three
runs. The maximum difference between four pages and one was one code.
The [earlier Metal checks](https://github.com/The-Ludus-Project/Ludus/pull/3589)
cover all six signed axes, the three-way blend, zero strength and a
fractional origin rebase. This World trial keeps the origin fixed within
each pair. Whiteout uses six material lookups per fragment versus two for UVs.

Release GPU p95 times in milliseconds follow. The raster intervals can
overlap on Metal, so their sum can exceed elapsed frame time.

| Run | UV frame | Whiteout frame | UV raster sum | Whiteout raster sum | Added raster |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1 | 4.372 | 4.625 | 5.157 | 5.402 | 0.245 |
| 2 | 4.127 | 5.168 | 4.562 | 5.916 | 1.354 |
| 3 | 4.320 | 4.960 | 4.950 | 5.780 | 0.830 |

Every frame p95 met the 60 Hz target. Run 2 exceeded the additional
raster allowance. Retain UVs by default and remeasure on the intended
scene and device before enabling this on large surfaces.

### Measure layered terrain

The World raster path blends [layered materials](../../architecture/terrain.md#layered-materials-in-world)
in the standard lit material, separately from the static adapter above.
Start with the pixel tests. On macOS and Linux, build
`ludus_renderer_render_tests` and run it with `"[terrain-layers]"`. On
Windows, build `ludus_render_graph_dxil_tests`, which owns the cooked DXIL
graphs and the same cases. Run `ctest --test-dir <build> -V -R
'^ludus_renderer_terrain_layer_pixels$'` on each backend. Check that every
case ran. On Windows set only `LUDUS_TEST_REQUIRE_WARP=1` for the software
run or only `LUDUS_TEST_REQUIRE_HARDWARE=1` for a physical adapter. Keep
the device, driver, OS, commit and test log for each run.

On Linux with a Vulkan desktop session, build the Editor tests and native
player trial, then choose a fresh output directory:

```bash
build=out/build/linux-clang-development
cmake --build "$build" --target ludus_editor_tests ludus_terrain_player_trial
python3 tests/sdk_consumer/cliff_world/layers_trial.py "$build" out/layers-trial --platform wayland
```

The trial saves and reopens five Worlds with one steep band, a painted snow
stroke across a patch edge and fixed lighting: baked, all planar, all cliff,
the default mix, and the default mix on four times the area. It saves Lit,
Albedo, Normal, Roughness and Depth views from the live viewport, one frame
through the default project graph, and the player's frame and GPU timings at
1280 × 720. The widest World also saves near, middle, far and grazing views of
the stroke. `residency.json` holds the layer texture and peak device bytes. `results.json` holds the p95 of 100 frames per run after
ten warmup frames. The Worlds run interleaved, so a clock change affects each.

To compare the packaged player, build it against an installed SDK and add
`--packaged-player`. Each packaged frame must match the native player within one
code:

```bash
cmake -S tests/sdk_consumer/cliff_world -B out/layers-player -G Ninja \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_CXX_COMPILER="$PWD/out/host-tools/bin/clang++" \
  -DCMAKE_PREFIX_PATH="$PWD/out/install/linux-clang-development"
cmake --build out/layers-player
```

#### Run on Apple M5

Build the Development Editor with tests, render preview and the shader
worker enabled. Build and install `Cliff.app` against the Release SDK with
the [Metal comparison commands](#repeat-the-metal-comparison). Keep the
windows visible on a Retina display at 2× scale and run

```bash
dev=out/build/macos-clang-development
cmake --build "$dev" --target ludus_editor_tests ludus_first_person_player
python3 tests/sdk_consumer/cliff_world/layers_trial.py "$dev" out/layers-metal \
  --platform cocoa --packaged-player out/cliff-package/Cliff.app
```

The Cocoa trial measures the live lit project graph, Editor Play at the
saved spawn and a copy of the same snapshot inside the Release app. It
checks for **1280 × 960 physical pixels** in each path. The viewport
pairs GPU frame and pass timestamps by submission. The separate built-in
inspection views cap their longest render edge at 1024 pixels and supply
visual checks only.

Compare the [declared limits](../../architecture/terrain.md#declared-limits)
within each run and path. `results.json` records frame p95, the p95 of
per-frame raster sums, the difference from baked, and the relative change
from the default mix to four times the area. Keep misses in the record.
Check `viewport-*/residency.json` for texture and peak resource bytes.
After timing a layered World each player submits a replacement without its
surface atlas. It must reject the replacement, retain the drawable revision
and render the same pixels. Inspect the snow stroke across the patch edge
in the saved frames.

#### Layered terrain results

**Keep layered terrain opt-in.** It draws correctly on an Intel UHD Graphics 620
with Vulkan, WebGPU and WebGL 2. On Vulkan every World met the 33.33 ms frame
limit. Cliff layers and the default mix add more raster time than the 5 ms declared
before timing. The maintainer accepted that cost as the
[limit for integrated GPUs](../../architecture/terrain.md#declared-limits).
The Vulkan runs used a Wayland desktop session on Ubuntu 26.04.1
with little other work running.

The [Apple M5 on macOS 26.6](https://github.com/The-Ludus-Project/Ludus/issues/4145#issuecomment-8181824976) (25G72, Metal, `08c67008a`) and
[WARP 1.0.23 on Windows Server 2022](https://github.com/The-Ludus-Project/Ludus/actions/runs/52482940805/job/162361815611)
(10.0.20348.6019, Direct3D 12, `efd990e4f`) each passed 2,391 assertions
in nine terrain cases without skips. These cover the CPU oracle, forward
and deferred lighting and incomplete replacements.
[Physical Direct3D 12](https://github.com/The-Ludus-Project/Ludus/issues/4486)
remains untested.

#### Intel UHD 620 on Vulkan

Images:

- Planar rock stretches down the steep band. The cliff projection removes the
  stretching and leaves the gentle ground unchanged.
- The painted stroke keeps its shape and colour across the patch edge from near
  to far and at a grazing angle.
- The packaged player matched the native player exactly in all five Worlds.
- With a high-contrast tile and a broad tint band across a patch edge, the mean
  linear base colour stayed within 0.02 of the expected value while the ground
  shrank from 8 m to 8 km across the view, face on and stretched 12 times. The
  tint and tile baseline therefore stays, and the average-centred and
  feature-weighted blends were not needed.

GPU p95 at 1280 × 720 follows, in milliseconds, for three interleaved runs of one
trial. Added raster compares each World with the baked World of the same run:

| World | Frame | Raster sum | Added raster | Limit |
| --- | --- | --- | --- | --- |
| Baked | 15.8 / 16.8 / 15.5 | 14.1 / 14.9 / 14.2 | – | 33.33 frame |
| Planar | 21.8 / 21.8 / 21.0 | 19.2 / 19.2 / 18.8 | 5.1 / 4.3 / 4.6 | 5 added |
| Cliff | 23.7 / 23.0 / 23.1 | 20.8 / 20.9 / 20.6 | 6.7 / 6.0 / 6.4 | 5 added |
| Default mix | 22.0 / 22.0 / 21.6 | 20.0 / 19.6 / 19.4 | 5.9 / 4.8 / 5.3 | 5 added |

The frame limit **holds** in every run. The added-raster limit is **missed** by cliff
in every run and by the default mix in two of three. Planar exceeds it in one run,
and its median holds. The maintainer accepted these costs for integrated GPUs on
2026-12-26 ([issue 4146](https://github.com/The-Ludus-Project/Ludus/issues/4146)).

Two changes since the first trials, whose frames took 38–53 ms, account for the
difference. Neither changes a pixel in the baked, planar, cliff and default mix Worlds:

- The shipping lighting resolve no longer compiles the diagnostic
  [lighting views](../../development/render-graph-authoring.md#lighting-views). This
  helps every deferred World, not only terrain: the resolve fell from about 32–35 ms
  to about 10–11 ms.
- A layer reads its stored mean only while it fades, and the shader stops once it has
  visited all the weight. The material pass fell by about 1.1–1.6 ms.

The remaining cost is per pixel in the material pass: the ground is one layer of
large triangles, so there is no hidden shading to remove. Further candidates were
measured in the same Worlds and not adopted:

| Candidate | Result |
| --- | --- |
| One shared read site for all three projection planes | No gain |
| Drop planes below a 10% share instead of 1% | Under 1 ms on cliff, still over the limit |
| Read the nearest mip instead of blending two | 0.5–0.9 ms on cliff, still over the limit |
| The last two together | Added raster 4.5 / 4.2 / 5.2 ms on cliff and 4.0 / 3.6 / 4.7 ms on the default mix |

The combined candidate meets the limit at the median, but it lowers quality. In a
still cliff frame 0.9% of pixels changed by more than 8 of 255 codes, at most 26.
Nearest-mip reads can also show bands where the level changes, which was not judged
in motion. The maintainer kept the image quality and accepted the present cost.

The other limits hold:

| Quantity | Measured | Limit |
| --- | --- | --- |
| Raster passes | 3 in every World | 0 added |
| Raster p95 at four times the area, same view | +6.8% / +9.0% / +9.1% | +10% |
| Layer textures with mips, 24 × 24 m | 8.4 MiB | 10 MiB |
| Layer textures with mips, 48 × 48 m | 8.5 MiB | 10 MiB |
| Peak device bytes over the baked World | 8.3 MiB, 8.7 MiB at four times the area | 10 MiB |

A replacement uploads all layer textures again, so its upload equals their size.
The Normal view shows surfaces that face an axis washed out, because its colours
pass through the display tone curve.

#### Apple M5 on Metal

**The frame limit held. Added raster time and area scaling missed their limits.**
The highest frame p95 was 7.69 ms against 16.67 ms.
Across planar, cliff and default layers, the difference from baked ranged
from -0.80 to +10.61 ms. Of 27 comparisons, 26 exceeded the 1 ms limit.
Eight of nine fourfold area comparisons met the 10% limit. Release run
two rose 55.8% while Play fell 28.5%. Player timings varied on the
shared desktop, so these results cannot isolate the cost of area alone.
[Track the Metal cost](https://github.com/The-Ludus-Project/Ludus/issues/4494)
before changing the opt-in default.

These [three runs](https://github.com/The-Ludus-Project/Ludus/issues/4145#issuecomment-8181824976)
used the eight-core GPU on an Apple M5 under macOS 26.6 (Metal driver
25G72, `e903bd920`). Each cell lists the runs in order at 1280 × 960.
Times are GPU p95 in milliseconds. Metal raster intervals can overlap,
so their sum can exceed elapsed frame time. The last column compares
48 × 48 m with 24 × 24 m at the same camera within each path.

| Path | World | Frame | Raster sum | Added raster | Fourfold area |
| --- | --- | --- | --- | --- | --- |
| Viewport | Baked | 4.97 / 4.81 / 4.92 | 13.19 / 12.60 / 13.33 | — | — |
| Viewport | Planar | 6.80 / 6.93 / 5.77 | 20.43 / 20.32 / 17.41 | 7.24 / 7.73 / 4.07 | — |
| Viewport | Cliff | 6.13 / 7.69 / 6.38 | 19.39 / 23.21 / 19.85 | 6.20 / 10.61 / 6.52 | — |
| Viewport | Default | 5.98 / 6.56 / 6.06 | 18.47 / 19.34 / 18.68 | 5.28 / 6.74 / 5.35 | — |
| Viewport | Default, 4× | 5.88 / 6.21 / 6.02 | 18.15 / 19.07 / 18.35 | 4.96 / 6.48 / 5.01 | -1.8% / -1.4% / -1.8% |
| Play | Baked | 3.77 / 3.24 / 3.84 | 10.98 / 8.95 / 11.06 | — | — |
| Play | Planar | 5.48 / 3.91 / 5.81 | 17.33 / 11.69 / 18.06 | 6.35 / 2.75 / 7.00 | — |
| Play | Cliff | 5.89 / 3.51 / 5.94 | 19.07 / 10.52 / 19.17 | 8.08 / 1.57 / 8.11 | — |
| Play | Default | 5.62 / 4.19 / 5.64 | 17.87 / 12.59 / 17.97 | 6.89 / 3.64 / 6.91 | — |
| Play | Default, 4× | 5.90 / 3.01 / 5.93 | 18.64 / 9.00 / 18.64 | 7.65 / 0.05 / 7.58 | 4.3% / -28.5% / 3.7% |
| Release | Baked | 3.81 / 3.74 / 4.09 | 11.02 / 10.93 / 11.49 | — | — |
| Release | Planar | 5.67 / 4.06 / 5.51 | 17.62 / 12.56 / 17.36 | 6.60 / 1.63 / 5.87 | — |
| Release | Cliff | 5.93 / 5.15 / 5.95 | 19.16 / 15.69 / 19.17 | 8.14 / 4.76 / 7.68 | — |
| Release | Default | 5.83 / 3.45 / 5.93 | 18.20 / 10.13 / 18.48 | 7.18 / -0.80 / 6.99 | — |
| Release | Default, 4× | 5.76 / 5.33 / 5.75 | 18.41 / 15.78 / 18.41 | 7.39 / 4.85 / 6.92 | 1.2% / 55.8% / -0.4% |

All five Worlds used four raster passes and no compute passes in each
path. Layer textures with mips occupied 8,784,000 bytes at 24 × 24 m
and 8,925,696 bytes at 48 × 48 m. Uploading the full set on replacement
also fits the 10 MiB limit.

Play and installed Release matched pixel for pixel in all 15 comparisons.
Both players rejected a missing surface atlas in all four layered Worlds
on each run. All 24 redraws kept the drawable revision and matched the
frame from before the failed replacement.

![Snow painted across two terrain patches below a rock face](../../assets/terrain/layered-metal-seam.png)

The middle-distance inspection view shows the saved 48 × 48 m World
with the default mix and seed 7. The snow stroke crosses the patch edge
at Z = 0 without a break.

#### Layered terrain in a browser

`tests/sdk_consumer/terrain_layers.cpp` builds against the installed SDK and
draws the native GPU suite's scenes: known mixes, mirrored UVs, all signed cliff
axes, every mip, ten distances and an origin rebase. It compares base colour,
normals and roughness with the same CPU oracle, 93 images in all.

`terrain-layers-browser-test.mjs` runs the page. The `raster` suite uses
SwiftShader and covers WebGPU only: SwiftShader's WebGL 2 driver loses its
context while compiling the clustered debug recipe, also without layered
terrain. For a physical adapter, build
`tests/sdk_consumer/terrain_layers` with the web SDK, then run:

```bash
LUDUS_BROWSER_DEFAULT_ADAPTER=1 node tests/sdk_consumer/terrain-layers-browser-test.mjs out/build/terrain-layers-web out/terrain-layers-browser
```

`LUDUS_QA_BROWSER` selects an installed Chromium browser, and
`LUDUS_BROWSER_ARGS` adds flags. Linux with Intel Gen9 needs
`--enable-unsafe-webgpu --enable-features=Vulkan --use-angle=vulkan`.

On the Intel UHD Graphics 620 every image stayed within 2 of 255 display codes,
on WebGPU, on WebGL 2, and on Auto with WebGPU hidden. The allowed difference is
3 codes, or 6 for normals. The browser players support fixed samples. The
[GPU timing trial](https://github.com/The-Ludus-Project/Ludus/issues/4487)
needs a player that loads the saved terrain Worlds.

## Limits and status

| Limit | Value |
| --- | --- |
| Cells per patch edge | 1 through 128, dividing the page |
| Distance from the render anchor | 32768 m per axis |
| Material phase length | 8192 m |
| Distinct palettes per revision | 256 |
| Materials per revision | 64 |
| Vertex record | 48 bytes, `TERRAIN_PATCH_MESH_LAYOUT_VERSION` 1 |

`modules/graphics/terrain/tests` covers the index pattern against
`TryExportTerrainTileMesh`, seams across pages and patches, halo normals,
negative page addresses, anchor moves, material phase, palette weights and
unchanged outputs on failure. It uses the 600 m Lagazuoi crop of the TINITALY
DEM, cooked at 1/64 m. The GPU suite draws the same crop from an oblique
reverse-Z camera and compares every pixel whose 3×3 neighbourhood agrees with a
CPU ray cast of the decoded pages. It also checks a two-material blend against
its analytic ramp.

The scenes and their oracles live in `tests/terrain_static_scenes.h` and
`tests/terrain_motion_precision.h`. The scene builders are independent of the device. The
native suite, the saved World viewport test, and the installed-SDK native and
browser consumer compare the same frames against the same oracles.

The GPU suite, saved World viewport motion test, and independently launched
installed-SDK consumer have passed on Metal (Apple M5). Batch validation also
runs the native GPU suite on Linux lavapipe (Vulkan) and on Windows WARP
(Direct3D 12), and the browser consumer on SwiftShader (WebGPU and WebGL 2).
The Windows run is part of the
[source runtime qualification](../../architecture/windows-direct3d12.md#physical-runtime-evidence),
so the same command covers a physical adapter. There the suite fails if any
case skips for a missing capability. Results go in the
[GPU coverage ledger](../../development/gpu-coverage-ledger.md) and
[T2 motion-precision evidence](#t2-motion-precision-evidence).

### Browser acceptance

`tests/sdk_consumer/terrain_static.cpp` builds against the installed SDK. It
draws the Lagazuoi crop, the palette ramp, the stitched sweep and grouped
replay below, and the near-zero and 50 km T2 motion-precision passes through one
renderer. Each revision replaces the previous one through `Poll`. It runs one
preparation stage per animation frame. In a browser build its page is part of
the raster consumer artifact. `terrain-static-browser-test.mjs` in the `raster`
suite of `tests/sdk_consumer/browser-suites.json` runs it in Chromium with
forced WebGPU, forced WebGL 2, and Auto with WebGPU hidden. Every compared
pixel must match the oracles, and both motion-precision passes must meet the
pre-declared `0.05 px` raster step tolerance with zero gaps and zero held
intervals across two anchor-boundary crossings. The batch runs Chromium on
SwiftShader, a software adapter, so physical WebGPU and WebGL 2 adapters need
their own ledger rows. Natively the same consumer is the
`ludus_sdk_terrain_static_consumer` CTest of the raster consumer project.

## References

- Benjamin Supnik, *Fixing Camera Shake on Single Precision GPUs*, sections
  “Fixing Large Meshes” and “Fixing Hardware Instancing”, 2018.
  <https://hacksoflife.blogspot.com/2018/01/fixing-camera-shake-on-single-precision.html>.
  Subtract a render anchor in double precision before narrowing vertex
  positions.
- Tinitaly/01: Tarquini, S., Isola, I., Favalli, M., Battistini, A., Dotta, G.
  (2023). *TINITALY, a digital elevation model of Italy with a 10 meters cell
  size (Version 1.1)*. Istituto Nazionale di Geofisica e Vulcanologia (INGV).
  <https://doi.org/10.13127/tinitaly/1.1>, CC BY 4.0. Source of the Lagazuoi
  test crop.

## Regular terrain grids in scene meshes

The Editor enables terrain LOD for ordinary raster views. Games opt in with
`ViewDescription::EnableLod`, the physical `LodWidth` and `LodHeight`, and
the camera's world position and projection. An authored `LodGeometry` takes
precedence. Reference and shadow views retain the original triangles.

Export one mesh per square tile with normals, equal positive X and Z spacing,
and row-major positions. Use at least 20 cells per side and a multiple of
four. With row stride `n` and first corner `i`, use the same diagonal throughout.

| Grid | First triangle | Second triangle |
| --- | --- | --- |
| World preview | `i, i+n, i+1` | `i+1, i+n, i+n+1` |
| Cooked terrain | `i, i+n+1, i+1` | `i, i+n, i+n+1` |

The renderer validates the mesh at upload. Missing cells, an irregular grid
or insufficient index space leave the original draw intact. Adjacent meshes
must supply matching perimeter positions and normals. Each reduced range
keeps every perimeter sample, then steps inward in four-cell blocks through
strides 1, 2 and optionally 4. The finer block stitches to its neighbour.
`TryAppendTerrainGridCut` builds one such index range and measures its actual
triangles against the uploaded surface, including half-cell intersections.

For a perspective view, the nearest distance to the tile bounds must exceed
one quarter of the viewport height times the world grid spacing for stride 2
and one half for stride 4. Orthographic views skip this distance test. Both
projections require the transformed error to fit two physical pixels on
each axis and `MaximumTerrainErrorMetres` (default 0.05 m). A box reaching
the eye plane stays at full detail. Feed back `SelectedLods` by source ID
through `SceneItem::PreviousLod` for pixel hysteresis. With the default
`LodHysteresis`, entry requires at most 1.8 pixels and retention allows 2.

Read `ViewReport::TerrainErrorMetres` and `TerrainErrorPixels` for the
largest selected bounds. Set the metre limit to zero for full resolution.
This allowance covers visual displacement from uploaded triangles. Reserve
any source quantization or collision error separately. Camera motion selects
existing ranges without changing collision data.

### Verify stitched terrain and submission cost

Run `ludus_graphics_terrain_tests`, `ludus_renderer_tests` and
`ludus_graphics_terrain_gpu_tests`. The CPU tests check paired triangle
edges, both diagonals, the 16 masks, decoded overlay bounds, viewport and
field-of-view changes, and offscreen traversal. A quantized 4 m spike and
a broad tent of equal height exercise two grazing distances. A two-refinement
budget forces stride 4 on both patches. A hard 4 cm limit then rejects that
budget and leaves the published cut intact.

The native World renderer compares reduced and finest images at three eye
heights (4, 8 and 16 m at 80 m horizontal distance), before and after one
interior edit beside a shared ridge. The static adapter and installed SDK
draw the same scene at strides 1, 1, 2 and 4 with a one-cell hole and four
distinct material channels. They also crop to the last two patches. The
test candidate copies the published patch index ranges into one 16-bit
list, preserving order and relocating indices into a single copy of the
same vertices. Each pixel must identify its expected patch or the opening.
The grouped and ordinary images must agree byte for byte. Native tests repeat
the comparison against a reverse-Z depth clear of 0.6.

To print the timings, run the GPU executable with `"Resident terrain*" -s`.
The following single sweep used Clang 23, Development, Vulkan on Mesa 25.0.7
lavapipe, Debian 13, at 160 × 120. The table shows medians across the six
full views including first use, then one sparse view. Per-view preparation
includes view setup and publication. The grouped figures add page decode,
repacking, upload and buffer readiness. Recording measures CPU time inside
the draw calls. GPU timestamps cover the whole frame before readback.

| Cut | Submission | Packets | Preparation (µs) | Recording (µs) | Extra index bytes | GPU (ms) |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Full | Ordinary | 4 | 150 | 17.4 | 0 | 1.52 |
| Full | Grouped | 1 | 547 | 8.4 | 11,000 | 1.31 |
| Sparse | Ordinary | 2 | 99 | 11.6 | 0 | 1.01 |
| Sparse | Grouped | 1 | 310 | 8.2 | 600 | 0.84 |

Both grouped cases also allocate 84,672 vertex bytes. This replay repacks the
vertices for every view, and that preparation exceeded the recording savings.
It stays a test candidate. The renderer instead
[groups draws](#group-draws-by-page-and-palette) over the page buffers it
already holds, so a new view writes only commands or indices.

The hidden `[.world-budget-submission]` case measures that choice on the
[resident workload](../../architecture/world-budgets.md#resident-baseline). It
draws every fourth pose of the route three times, once per submission path, and
rotates their order so that other load on the host reaches all of them alike.
`scripts/world-budget-baseline` runs it after the warm runs. Results on the
calibration host (Apple M5, Metal, Release, 1920 × 1080, 2,881 poses per path)
on 29 December 2026 at a load average of 11:

| Path | Draws, at most | Bytes per view, at most | Selection p50 (ms) | Record p50 (ms) | Terrain CPU p50 (ms) | Terrain CPU p99 (ms) | Thread CPU p99 (ms) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Grouped commands | 14 | 15,000 | 0.110 | 0.100 | 0.210 | 0.566 | 0.443 |
| Merged indices (fallback) | 46 | 72,336 | 0.197 | 0.065 | 0.263 | 0.620 | 0.484 |
| One draw per patch (previous) | 750 | 0 | 0.104 | 0.631 | 0.737 | 1.871 | 1.598 |

Selection includes building the commands or the merged list. The previous path
reads the cut of the grouped renderer, so its selection time includes that work
too. Thread CPU p99 excludes the time in which other processes held the
processor. In a series at a load average of 30 to 40, the wall-clock p99 of
every path rose above 2 ms, while the thread CPU p99 of the grouped draws
stayed at 0.47 ms. The fallback row is the WebGL 2 code path forced on Metal. It states
the renderer's own cost, not the cost of a browser's WebGL 2 calls.

The 256-index limit of the fallback comes from the same route at four times
finer detail. There, merging cost about 5 ns per index and a separate draw about
1.5 µs, which break even near 300 indices.
