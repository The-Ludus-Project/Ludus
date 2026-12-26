# Voxel worlds

**Proposed architecture** · [Design issue and delivery plan](https://github.com/The-Ludus-Project/Ludus/issues/3784)

Ludus can trace a cooked grid on the CPU and GPU through the
[voxel query provider](../development/render-graph-authoring.md#trace-voxel-grids),
[import a voxel file as triangle meshes](../modules/content/voxel.md#draw-a-voxel-file-in-a-world)
for the viewport, Play and packaged games, and
[edit cells of a placed voxel grid in the World](../development/editor-workspace.md#place-a-voxel-grid)
with undo, redo and incremental chunk rebuilds. Voxel collision remains future
work. The design covers three uses.

- **Rendering research.** A voxel grid is another surface that an unchanged path
  tracer can query beside meshes, analytic shapes and distance fields.
- **Voxel-based illumination.** Indirect lighting that needs many rays per pixel
  benefits from exact, cheap ray traversal through a regular grid.
- **Voxel games.** Players and designers place and remove blocks, and every
  edit reaches drawing, lighting, collision and the packaged game.

The plan covers blocky voxels: each cell is empty or holds one material.
Smooth, density-based digging terrain remains the
[terrain design's separate option](terrain.md#scope-and-alternatives), and the
[voxel cloud prototype](world-environment.md#voxel-cloud-prototype) remains a
participating medium, not a surface.

## Selected decisions

| Decision | Why it fits | When to revisit |
| --- | --- | --- |
| One authored voxel source with two derived products | A chunk mesh reuses raster drawing, triangle ray tracing and collision on every backend. Native traversal gives exact, fast rays for research and lighting. Both derive from the same cells, so their surfaces must agree. | A consumer needs only one product |
| Blocky cells holding a 16-bit material index | Exact axis-aligned faces need no step budget or surface tolerance; a palette keeps cells small and maps to ordinary Ludus materials | A consumer needs per-cell color beyond a palette ([#2397](https://github.com/The-Ludus-Project/Ludus/issues/2397)) |
| A shallow three-level hierarchy of 4³ cells | Few dependent memory reads per ray and simple edits, compared with deep octrees and DAGs | Measured resident bytes exceed the target budget and a sharing layout wins on the same replay ([#2078](https://github.com/The-Ludus-Project/Ludus/issues/2078)) |
| Directional empty-space bounds as an optional cache | Large skips through empty space; traversal stays correct when a bound is missing or reset | V3 decides whether the measured gain justifies the bytes and rebuild work |
| CPU canonical cells; GPU structures are derived | Editing, collision and tools work without a device; results survive device loss | A separately specified GPU-authoritative edit path |
| Deterministic CPU cook first | Identical cooked bytes on every platform, testable without a GPU | Cook time on a named World misses its budget; then add a GPU build that reproduces the CPU bytes |

## Data model

A voxel asset is a bounded grid in its own object space, with an edge length
in metres. Cell (x, y, z) covers the box from (x, y, z) to (x + 1, y + 1,
z + 1) in cell units, with Ludus's right-handed, +Y-up axes. A World places
the asset with an ordinary transform. Rotation and nonuniform scale are
allowed because traversal runs in the grid's own space.

Cells group into **blocks** of 4×4×4 and blocks into **chunks** of 4×4×4, so a
chunk covers 16³ cells. Each chunk and block is empty, uniformly filled with
one material, or mixed. A mixed chunk refers to its 64 blocks; a mixed block
refers to 64 cells. Blocks with identical cells are stored once. An empty
cell at any level may carry directional bounds (see
[Traverse the grid](#traverse-the-grid)).

The material palette maps each 16-bit index to an ordinary Ludus material
(base color, roughness, metallic, emission) and is shared by both products.
Index 0 is reserved for empty cells.

`Ludus::VoxelFormat` is a header-only format target, owned by neither the
cooker nor the runtime, as AGENTS.md requires for shared data formats. It
holds the versioned record layouts, limits and constants, with records
serialized field by field in little-endian order. `Ludus::ContentVoxel`
parses the source, imports MagicaVoxel `.vox` files, cooks deterministic
bytes and answers CPU queries. V1 implements both; the
[voxel module guide](../modules/content/voxel.md) documents the source schema,
`.vox` mapping, LUVOX records and ray conventions. Content loading follows the
[content resource contract](content-resources.md), including its
[limit ownership](content-resources.md#limit-ownership).

## Traverse the grid

The CPU oracle steps through cells one at a time, after Amanatides and Woo.
It is short, has no acceleration data, and gives the closest occupied cell,
its entry distance and the entered face for every ray.

The fast path descends from chunk to block to cell. An occupied mixed cell
continues one level down; a filled cell is a hit; an empty cell is skipped.
When an empty cell carries directional bounds, the ray leaves the whole
empty box those bounds describe in one step, which can cross many cells on
several axes at once.

Bounds are a cache. A cell without bounds is still empty, so traversal with
bounds missing, reset or partly rebuilt returns the same first hit as the
oracle. Bounds are only built after the cells they describe are published.

The voxel product implements the proposed
[mixed geometry query contract](shared-scene-shader-contract.md#mixed-geometry-queries-proposed-v2)
as one provider in the [composition design](rendering-algorithms.md). A hit
record stores the cell and entered face; reconstruction yields the exact
position, the face normal and the palette material. Closest-hit and opaque
visibility queries come first. Emissive cells are visible to BSDF-sampled
rays; sampling them as area lights is a separate, declared capability (V7).
Until then the provider reports that it offers no light proposal, so a
tracer that requires one fails admission instead of silently missing light.

Thanks to **A. Ulschmid, M. Ott, J. Macho, M. Wimmer and S. Ohrhallinger**
(TU Wien), *NAADF: Globally Illuminated Voxel Worlds Accelerated with Nested
Axis-Aligned Distance Fields*, Computer Graphics Forum, 2026, e70413,
[doi:10.1111/cgf.70413](https://doi.org/10.1111/cgf.70413). Ludus adopts its
4³ chunk/block/cell hierarchy, identical-block sharing, six-direction bounds
on empty cells, and background bound rebuilds after edits (§§3.1–3.5), as
the candidate to measure. Ludus departs from it in three ways: it cooks
on the CPU with a deterministic block order instead of GPU hashing with
atomics; it keeps the bounds a measured option (V3) rather than a fixed part
of the format; and it does not adopt the paper's biased resampling, which
relies on the absence of light sampling (§4.2). The authors' MIT-licensed
implementation is at [cg-tuwien/NAADF](https://github.com/cg-tuwien/NAADF).
Thanks to **John Amanatides and Andrew Woo**, *A Fast Voxel Traversal
Algorithm for Ray Tracing*, Eurographics 1987, pp. 3–10, for the cell-by-cell
traversal used by the oracle.

## Draw and collide

The chunk mesh product emits the exposed faces of each chunk as an ordinary
static mesh with the palette's materials. The default World graph draws it,
existing triangle ray tracing sees it, and the physics module can use it as a
static triangle-mesh collider. This product is the first route for games and
for every backend, including WebGPU and mobile.

V4 implements this product as a scene import. Meshes are built chunk by chunk,
then joined into one object per palette entry, so a World holds a few objects
instead of one per chunk and material. V5 needs separate chunks to replace only
the edited ones.

Both products come from the same cells, so a ray must hit the same face with
the same material in each. Compare chunk-mesh triangle hits with native
traversal for the same rays; faces at integer cell coordinates make this
check exact up to a declared distance tolerance.

An edit changes the CPU cells, then remeshes and rebuilds only the touched
chunks. Every frame keeps the last published, drawable revision until its
replacement is ready, as the
[viewport acceptance rule](../../AGENTS.md#review-feedback-and-viewport-acceptance)
requires. A native voxel collision shape is added only if per-chunk triangle
colliders miss a measured edit budget (V6).

## Illumination

Reference path tracing over voxels uses the existing tracers through the
provider and needs both CPU and GPU implementations, as for every
[reference feature](renderer-systems.md#cpu-and-gpu-reference-implementation-requirement).
Real-time indirect lighting starts from the existing ReSTIR GI template on
the voxel provider. Two NAADF ideas are candidates once that baseline is
measured: a temporal history that keeps the last 32 frames per pixel,
which its authors can afford only because voxel positions and normals pack
into 64 bits (§4.1, Table 4), and generating new samples only where that
history is short (§4.2, Table 5). Voxel cone tracing for raster scenes stays
with [#1636](https://github.com/The-Ludus-Project/Ludus/issues/1636).

## Edit in the World

The Editor imports a `.vox` or voxel source into the project, places it in a
World and shows it in the viewport, Play and the packaged game. Editing adds
brushes that add, remove and paint cells, with undo, on the CPU cells. An
edit publishes a new revision; the viewport keeps showing the previous one
until the touched chunks are ready, and rejected edits report their cause
where the user acted. Inspection shows the cell, block and chunk under the
cursor, its material and, when present, its bounds.

## Delivery

Each phase shares the milestone's priority; **Blocked by** on
[Ludus Kanban](https://github.com/orgs/The-Ludus-Project/projects/1) orders
them.

| Phase | Outcome | Blocked by |
| --- | --- | --- |
| V1 [#3785](https://github.com/The-Ludus-Project/Ludus/issues/3785) | Voxel format, deterministic cook, `.vox` import and CPU oracle queries ([module guide](../modules/content/voxel.md)) | — |
| V2 [#3786](https://github.com/The-Ludus-Project/Ludus/issues/3786) | Voxel query provider on CPU and GPU in the mixed scene, with exact parity | V1, [#3684](https://github.com/The-Ludus-Project/Ludus/issues/3684) |
| V3 [#3787](https://github.com/The-Ludus-Project/Ludus/issues/3787) | Measure directional empty-space bounds against bare and Chebyshev traversal | V2 |
| V4 [#3788](https://github.com/The-Ludus-Project/Ludus/issues/3788) | Chunk mesh product drawn in the World viewport, Play and a packaged game ([module guide](../modules/content/voxel.md#draw-a-voxel-file-in-a-world)) | V1 |
| V5 [#3789](https://github.com/The-Ludus-Project/Ludus/issues/3789) | Edit cells in the World with undo and incremental chunk updates | V4 |
| V6 [#3790](https://github.com/The-Ludus-Project/Ludus/issues/3790) | Collide with edited voxels in Play | V5 |
| V7 [#3791](https://github.com/The-Ludus-Project/Ludus/issues/3791) | Real-time indirect lighting over a voxel World, measured against the ReSTIR GI baseline | V2, V4 |

Moving voxel entities overlaid on the grid (NAADF §3.6), streaming large
voxel worlds and compressed sharing layouts wait for a named consumer; [#2078](https://github.com/The-Ludus-Project/Ludus/issues/2078),
[#2489](https://github.com/The-Ludus-Project/Ludus/issues/2489) and [#2528](https://github.com/The-Ludus-Project/Ludus/issues/2528) hold their trials.

Record GPU results per backend and capability in the
[GPU coverage ledger](../development/gpu-coverage-ledger.md). Run each user-facing
phase from the Editor first, then from an installed SDK consumer.
