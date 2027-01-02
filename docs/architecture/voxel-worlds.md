# Voxel worlds

**Proposed architecture** · [Design issue and delivery plan](https://github.com/The-Ludus-Project/Ludus/issues/3784)

Ludus can trace a cooked grid on the CPU and GPU through the
[voxel query provider](../development/render-graph-scene-shaders.md#trace-voxel-grids),
[import a voxel file as triangle meshes](../modules/content/voxel.md#draw-a-voxel-file-in-a-world)
for the viewport, Play and packaged games, and
[edit cells of a placed voxel grid in the World](../development/editor-workspace.md#place-a-voxel-grid)
with undo, redo and incremental chunk rebuilds. With a **Static Collider**, bodies
and the player [collide with the cells in Play](#collide-in-play), and the player
walks on the grid while you
[edit it in Explore as Player](../modules/content/voxel.md#collide-with-a-voxel-grid).
The design covers three uses.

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

### V3 empty-space bound trial

Before running the V3 measurement ([#3787](https://github.com/The-Ludus-Project/Ludus/issues/3787)),
Ludus declares the fixtures, traversal variants and acceptance thresholds below.
The trial compares three traversals over the same three-level 4³ chunk/block/cell
hierarchy (`VoxelAsset`):

- **Bare:** no distance data (the existing V2 `TraceVoxelGrid` path).
- **Chebyshev:** one symmetric empty-node radius `d ∈ [0, 255]` per empty node,
  packed into the empty 32-bit node word (bits `[2, 10)`).
- **Directional:** six axis-aligned empty-node distances `(−X, +X, −Y, +Y, −Z, +Z)`,
  each 5 bits (`0..31`), packed into the 30 free bits `[2, 32)` of an empty 32-bit
  node word (as in NAADF §3.3).

Cell-level nodes inside shared mixed blocks clamp their empty boxes strictly inside
their own 4³ block so block sharing stays valid; chunk-level and block-level nodes
are unique per grid coordinate and may cross chunk seams. Zero bound bits mean
"no bound" (skip only that node), so missing, reset and partly rebuilt caches are
always valid.

| Fixture | Dimensions (cells) | Chunks | Cell size | Layout |
| --- | --- | --- | --- | --- |
| Sparse courtyard | 256 × 128 × 256 (8,388,608) | 16 × 8 × 16 (2,048) | 0.25 m | Ground slab, perimeter walls with open bays, 4 × 4 colonnade, two elevated bridges, corner tower with hollow interior; long empty spans across many chunks |
| Dense lattice (control) | 128 × 64 × 128 (1,048,576) | 8 × 4 × 8 (256) | 0.25 m | Staggered 3D porous lattice with 1–3 cell cavities and varied materials; most chunks and blocks are mixed with short empty spans |

Each fixture runs two separate `512 × 512` (262,144-ray) workloads on GPU, with
8 warmup and 32 timed dispatches via `rhi::ArmGpuPassTimings` / `rhi::GetGpuPassTimings`:
**primary** rays from an elevated pinhole camera, and **secondary** rays launched
from primary hit points along deterministic hemisphere directions with the hit cell
excluded. Node/cell visit counts come from a separate counting dispatch so atomic
writes do not perturb GPU timings.

Thresholds to **keep** directional bounds:

| Criterion | Keep threshold |
| --- | --- |
| Correctness | Exact match on cell, face and material vs `RaycastVoxelCells`; distance error ≤ 1e-10 m on CPU and ≤ 1e-5 m on GPU with bounds full, missing, reset and partly rebuilt |
| Sparse GPU speedup | GPU p95 ≥ **1.50×** faster than Bare **and** ≥ **1.25×** faster than Chebyshev on both primary and secondary rays |
| Dense control regression | GPU p95 ≤ **1.15×** Bare on both primary and secondary rays |
| GPU resident bytes | ≤ **+25%** over Bare node-buffer bytes (inline 30-bit empty-node packing adds **0%**; side-table byte totals are also reported) |
| CPU bound build time | ≤ **250 ms** on Sparse and ≤ **250 ms** on Dense (median of 5 single-threaded runs) |

If all five criteria pass on the qualified physical adapter(s), directional bounds
are kept; otherwise they are dropped in favor of the simpler winning variant.

#### V3 results (Apple M5 Metal)

Measured on **Apple M5** (macOS 26.6, `compute-storage` + `timestamp-queries`),
`512 × 512` rays per workload (8 warmups + 32 timed dispatches), single-threaded CPU
bound builds (median of 5 runs):

| Fixture | Mode | Rays | Active | Mean steps (p95) | Mean descents | GPU p50 (ms) | GPU p95 (ms) | p95 speedup vs Bare / Cheb |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Sparse courtyard | Bare | Primary | 262,144 | 31.42 (55) | 48.76 | 5.764 | 6.180 | 1.00× / — |
| Sparse courtyard | Chebyshev | Primary | 262,144 | 23.91 (39) | 35.54 | 3.800 | 4.532 | 1.36× / 1.00× |
| Sparse courtyard | **Directional** | Primary | 262,144 | **7.24 (14)** | **12.47** | **1.439** | **2.857** | **2.16× / 1.59×** |
| Sparse courtyard | Bare | Secondary | 182,936 | 24.69 (47) | 48.57 | 6.382 | 7.150 | 1.00× / — |
| Sparse courtyard | Chebyshev | Secondary | 182,936 | 18.59 (35) | 37.42 | 7.153 | 7.919 | 0.90× / 1.00× |
| Sparse courtyard | **Directional** | Secondary | 182,936 | **5.71 (11)** | **12.72** | **1.677** | **3.472** | **2.06× / 2.28×** |
| Dense lattice | Bare | Primary | 261,862 | 5.21 (14) | 15.62 | 1.815 | 2.317 | 1.00× / — |
| Dense lattice | Chebyshev | Primary | 261,862 | 5.12 (14) | 15.37 | 1.719 | 2.239 | 1.04× / 1.00× |
| Dense lattice | **Directional** | Primary | 261,862 | **3.06 (7)** | **9.18** | **1.542** | **2.223** | **1.04× / 1.01×** |
| Dense lattice | Bare | Secondary | 232,551 | 4.74 (13) | 14.23 | 2.567 | 3.587 | 1.00× / — |
| Dense lattice | Chebyshev | Secondary | 232,551 | 4.66 (12) | 13.97 | 4.236 | 5.359 | 0.67× / 1.00× |
| Dense lattice | **Directional** | Secondary | 232,551 | **2.77 (6)** | **8.31** | **2.632** | **3.485** | **1.03× / 1.54×** |

| Fixture | Mode | Cooked LUVOX (B) | Nodes | Inline GPU bytes | Hypothetical side-table bytes | CPU build median (ms) | Empty chunks / blocks / cells (nonzero bounds) |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Sparse courtyard | Bare | 335,820 | 45,376 | 181,504 | 0 | — | — |
| Sparse courtyard | Chebyshev | 335,820 | 45,376 | 181,504 (+0%) | 45,376 (+25%) | 10.29 | 1,442 / 29,879 / 2,213 (17,252) |
| Sparse courtyard | **Directional** | 335,820 | 45,376 | **181,504 (+0%)** | 181,504 (+100%) | **41.69** | 1,442 / 29,879 / 2,213 (33,532) |
| Dense lattice | Bare | 441,932 | 171,008 | 684,032 | 0 | — | — |
| Dense lattice | Chebyshev | 441,932 | 171,008 | 684,032 (+0%) | 171,008 (+25%) | 2.29 | 0 / 0 / 123,336 (896) |
| Dense lattice | **Directional** | 441,932 | 171,008 | **684,032 (+0%)** | 684,032 (+100%) | **25.36** | 0 / 0 / 123,336 (123,288) |

All five pre-declared thresholds pass on Apple M5 Metal:

- **Correctness:** 11,933 CPU assertions (`ludus_renderer_tests "[voxel-query]"`)
  and 177,166 GPU assertions (`ludus_voxel_bounds_gpu_tests "[voxel-bounds][gpu]~[.benchmark]"`)
  passed with full, missing, reset and partly rebuilt caches, including interior
  starts, grazing faces, axis-aligned rays and chunk-seam crossings ending one cell later.
- **Sparse GPU speedup:** Directional is **2.16×** faster than Bare and **1.59×**
  faster than Chebyshev on primary p95 (**4.01×** / **2.64×** p50), and **2.06×**
  faster than Bare and **2.28×** faster than Chebyshev on secondary p95 (**3.80×** /
  **4.26×** p50), closely matching Ulschmid et al. Table 1 (2.1–4.4× vs Bare,
  1.6–2.3× vs Chebyshev). Chebyshev actually regressed below Bare on incoherent
  secondary rays (0.90× Sparse, 0.67× Dense) because its symmetric radius cut too
  few steps to offset tag-decoding and branching overhead.
- **Dense control regression:** Directional p95 is **0.96×** Bare (primary) and
  **0.97×** Bare (secondary) — slightly faster than Bare even with 1–3 cell cavities.
- **GPU resident bytes:** **+0%** with inline 30-bit empty-node packing in `VoxelAsset`.
- **CPU build time:** **41.69 ms** Sparse and **25.36 ms** Dense (both well under 250 ms).

**Decision: Keep directional empty-space bounds as an inline 30-bit runtime cache**
in `VoxelAsset::Load`, `voxel_query.cpp` and `scene_query.lusl` (zero extra GPU bytes
and zero bound-cache regression on dense grids). Canonical `LUVOX` v1 on disk stays
unchanged: bounds remain derived after publication so cooking stays deterministic and
minimal. Physical Vulkan, D3D12 and WebGPU runs remain tracked in the
[GPU coverage ledger](../development/gpu-coverage-ledger.md) under
[#3706](https://github.com/The-Ludus-Project/Ludus/issues/3706).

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
instead of one per chunk and material. A placed grid is drawn the same way. In
**Explore as Player**, a grid with a **Static Collider** collides with these drawn
meshes, which share one `StaticColliderInstance::VoxelGrid` value because together
they close the grid's surface. Play collides with the cells instead, as
[Collide in Play](#collide-in-play) describes.

Both products come from the same cells, so a ray must hit the same face with
the same material in each. Compare chunk-mesh triangle hits with native
traversal for the same rays; faces at integer cell coordinates make this
check exact up to a declared distance tolerance.

An edit remeshes the touched chunks and seam neighbours. While exploring, the
walking controller cooks a replacement set from all the resulting static sections,
including unchanged ones. It tests the current body and recovery spawn before
publishing. A box overlap catches intersecting faces. A ray from the centre
that first crosses an outward face from behind catches a body enclosed by
solid cells, even across material boundaries. Mirrored transforms
reverse the winding during cooking. The controller keeps its pose and velocity
on success and rechecks support. A rejected addition leaves the active walk
and drawable scene together. Each frame keeps the last drawable revision until its
replacement is ready, as the
[viewport acceptance rule](../../AGENTS.md#review-feedback-and-viewport-acceptance)
requires. A native voxel collision shape is added only if per-chunk triangle
colliders miss a [measured edit budget](#edit-budget).

## Collide in Play

A Voxel Grid with a **Static Collider** collides in Play. The Play snapshot then
carries its cells beside the drawn meshes, and one owner per grid,
`gameplay::voxel::VoxelSimulation` in `Ludus::GameplayPhysics`, holds the cells,
their chunk meshes, the static colliders and the bodies that stand on them.
[Collide with edited cells](../modules/content/voxel.md#collide-with-edited-cells)
shows the API.

**One surface.** Each chunk with a face is one static triangle mesh, cooked from
the same chunk mesh that is drawn. A chunk also lists its neighbours' triangles
at the seam, so [edge classification](physics-collision.md#internal-edges) treats
the seam like the inside of a mesh and a body slides across it. The player's
walking controller takes the same surfaces, one collider group per chunk.

**One revision.** An edit has two stages. The first applies the cells, rebuilds the
touched chunks, cooks their colliders beside the current ones and copies their draw
faces. The second
publishes the cells, the body colliders, the player's colliders and the draw
meshes together, between two ticks, and raises the revision by one. A failure in
the first stage changes nothing. The rebuild runs on the simulation thread, so no
tick and no frame can see new cells with old collision.

**Filling occupied cells is refused.** An edit that would add cells where a body
or the player stands returns `Occupied` and changes nothing. Pushing a body out
instead has no safe answer when it is enclosed on every side, and it moves
a body that nobody pushed. A game that wants to build under the player moves the
player first. Removing cells is always allowed, and what stood on them falls.

**Rays.** `VoxelSimulation::Raycast` returns the cell and face behind a collider
hit. The tests compare it with the cell oracle `RaycastVoxelCells` for a fixed set
of rays, before and after edits.

**Clock.** The player's `PlayerSimulation` steps every grid at 60 Hz in its World
tick, after the fluid surfaces. Edits run after the player's controls are read and
before the player moves.

Current limits:

- A body meets the grid it was added to and that grid's other bodies. It does not
  meet other Static Colliders, other grids or the player.
- Bodies use [continuous collision](physics-rigid.md#continuous-collision) and
  do not sleep.
- Each grid keeps a small record per chunk, filled or not. An edit checks only the
  cells it reads. The whole grid is checked when it is cooked and when Play opens it.
- A World with a colliding grid uses realtime lighting, because cooked lighting
  cannot follow an edit. The Editor says so when it prepares Play.
- Play has no digging control yet. A [walk plan](playable-world-workflow.md#walk-a-route-without-a-participant)
  or game code makes the edits.

### Edit budget

The budget, declared before the first measurement: in a Release package of Voxel
Courtyard, the 95th percentile of the time from an edit to the new collision is at
most 16.67 ms, one 60 Hz tick, for edits that touch up to eight chunks.

**Per-chunk triangle colliders meet it, so there is no native voxel shape.** On the
larger grid, collision and draw geometry together also fit one tick.
Measured on 2026-12-30 on an otherwise idle Apple M5 with macOS 26.6, in the packaged
app. One run makes 96 edits: a corner of open air shared by eight chunks, the ground, a
tree crown and a wall. The ranges cover six runs of each app, alternating between
`731995de1` (before) and `7292a3b08` (after).

| 95th percentile, ms | Courtyard, before | Courtyard, after | Tiled 2 × 2, before | Tiled 2 × 2, after |
| --- | --- | --- | --- | --- |
| Rebuild the chunk meshes and colliders | 3.6 to 4.1 | 2.5 to 3.1 | 6.9 to 7.0 | 3.4 to 3.8 |
| Edit to collision | 4.3 to 4.8 | **3.3 to 3.9** | 7.6 to 7.7 | **4.4 to 4.9** |
| Then update the draw geometry | 3.4 to 4.0 | 0.1 | 14.0 to 15.0 | 0.1 |
| Whole edit | 7.7 to 8.2 | **3.3 to 3.9** | 21.1 to 22.3 | **4.4 to 4.9** |

Voxel Courtyard has 128 × 48 × 128 cells and the tiled grid 256 × 48 × 256. The slowest
of the 576 edits on the larger grid took 8.6 ms.

Before this change, every edit checked each cell of the grid and gathered every chunk
again for each edited draw mesh. Now an edit checks the cells it reads and replaces the
faces of the chunks it rebuilt. After "Edit to collision" ends, only the publication of
those faces is left, because they are staged before the colliders are published.

**The renderer follows the edited faces too.** The table ends when the scene has its new
draw geometry. For the next frame, the renderer used to compare each mesh byte for byte,
compute the bounds of all vertices and upload each changed mesh whole. Now the grid gives
each draw mesh an identity and reports the runs of vertices and indices that changed. The
renderer writes only those runs into a [spare copy of the mesh](../development/render-graph-authoring.md#change-part-of-a-mesh).

The time of `Renderer.Update` for each edit, in ms:

| Grid and edits | Median, before | Median, after | 95th percentile, before | 95th percentile, after |
| --- | --- | --- | --- | --- |
| Courtyard, repeating | 8.1 to 9.3 | 2.4 to 3.5 | 9.1 to 12.6 | **3.1 to 4.8** |
| Courtyard, never repeating | 7.4 to 8.1 | 2.4 to 2.5 | 9.3 to 11.6 | **3.2 to 3.4** |
| Tiled 2 × 2, repeating | 27.4 to 32.9 | 4.3 to 5.7 | 37.9 to 49.3 | **7.3 to 11.0** |
| Tiled 2 × 2, never repeating | 28.7 to 32.7 | 4.4 to 6.1 | 40.4 to 49.8 | **7.0 to 8.4** |

Measured on 2026-12-30 on the same Apple M5, in Release builds of the player at `4410a0f7f`
(before) and `6e2174f8c` (after). The builds alternated for three runs of 96 edits each,
and every run started and ended with at least 65 % of the processor idle. The repeating
edits are those of the first table and return to earlier states. The others never do.

The processor runs slower when it has less to do. On the larger grid, the whole edit of
the first table takes 7.1 to 10.8 ms at the 95th percentile after this change, and 4.0 to
5.3 ms before it, for the repeating edits. The rebuild runs the same code: when the main
thread was kept busy after each update, its 95th percentile returned from 5.4 to 5.5 ms to
3.0 to 3.1 ms. The whole edit and the renderer together still fall from 39 to 53 ms to 13
to 22 ms, so an edit there can still miss one 60 Hz tick.

**An edit keeps the parts of the scene that it did not change.** After that change, the
mesh update itself was about 0.5 ms of each edit. Most of the rest prepared the scene
again and did not depend on the size of the meshes. On the larger grid, the largest parts
were creating the materials (2.5 ms), releasing the old ones (1.8 ms), creating the
antialiasing resources with a new G-buffer (1.1 ms) and allocating a 6 MB draw table (0.7
to 0.8 ms). Now a new scene
[keeps the materials and the G-buffer](../development/render-graph-authoring.md#what-a-changed-scene-keeps)
of the scene it replaces, and its draw table holds only its draws.

The time of `Renderer.Update` for each edit, in ms:

| Grid and edits | Median, before | Median, after | 95th percentile, before | 95th percentile, after |
| --- | --- | --- | --- | --- |
| Courtyard, repeating | 4.1 to 5.4 | 1.2 to 1.9 | 7.0 to 8.7 | **2.1 to 3.5** |
| Courtyard, never repeating | 3.3 to 4.7 | 1.2 to 2.2 | 4.6 to 6.6 | **2.1 to 3.7** |
| Tiled 2 × 2, repeating | 5.8 to 6.9 | 2.4 to 3.6 | 9.4 to 10.2 | **4.5 to 6.5** |
| Tiled 2 × 2, never repeating | 5.7 to 8.0 | 2.7 to 3.7 | 12.5 to 14.1 | **5.1 to 6.9** |

The whole edit and the renderer together, in ms. Edits over a tick are those that took more
than 16.67 ms, out of 288:

| Grid and edits | 95th percentile, before | 95th percentile, after | Over a tick, before | Over a tick, after |
| --- | --- | --- | --- | --- |
| Courtyard, repeating | 11.7 to 14.6 | **6.0 to 8.2** | 2 | 0 |
| Courtyard, never repeating | 6.0 to 8.3 | **3.3 to 5.7** | 0 | 0 |
| Tiled 2 × 2, repeating | 15.8 to 18.2 | **11.7 to 17.1** | 17 | 8 |
| Tiled 2 × 2, never repeating | 16.4 to 17.9 | **8.1 to 10.9** | 17 | 0 |

Measured on 2026-12-30 and 2026-12-31 on the same Apple M5 in the same way, in Release
builds of the player at `a8433b2df` (before) and `30dbfac2e` (after). Compare the two
columns of one table only: the processor's speed differs between the sessions. Repeating
edits on the larger grid can still miss a tick. The rebuild before the renderer takes most
of that time, and the slowest of those edits took 34.8 ms.

[Check a Release package](../modules/content/voxel.md#check-a-release-package) repeats
the table's measurement.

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

### V7 measurement contract

The opt-in study uses a single 16³ grid of metre cells, a diffuse floor and
back wall, a pillar, and two emissive blue cells. One directional light
supplies red and green only. This separates the squared error due to small
BSDF-only emitters (blue) from sunlight (red plus green). Add CPU and GPU
emitter proposals if blue accounts for more than half the baseline squared
error. The estimator measures one diffuse bounce at pixel centres in a
black environment. Primary emission and direct sun appear in the displayed
image and are excluded from the linear indirect measurements.

Run the Production configuration of ReSTIR GI without progressive averaging
at 160 × 96. Hold the initial camera for 40 frames, move it right in four
half-metre steps (hold the last view for 40 frames), reverse the horizontal
sun direction for 40 frames, then add a wall for 40 frames. The budget for
this small replay is 8.33 ms p95 GPU frame time and 8 MiB of persistent
history, including both reservoir banks. Record every physical pass and
report diagnostic storage separately. Exclude pipeline preparation and
readback. This measures the replay resolution only.

Compare unfiltered ReSTIR GI, then a 32-frame mean, then the same mean
with new samples only below eight retained estimates. Reject a different
cell, face or millimetre depth. Start fresh on camera, lighting or edit
changes. Skipped frames occupy no valid sample slot. This conservative
adaptation of NAADF §§4.1–4.2 omits reprojection and compression.

Use a disjoint sequence of at least 8192 cosine-weighted paths per pixel
per distinct state, without reuse. Require the RMS difference of the two
half estimates to be at most 5% of reference RMS. Independently check every
sixteenth pixel in each dimension, starting at (8, 8). On primary hits,
integrate the same bounce through the CPU voxel provider in double precision
with 128 equal-area rings and 128 sectors on the tangent disk. Require GPU
error at these probes to be at most 5% of CPU RMS in each state.

Compare linear RGB
RMSE over all frames and pixels and the RMS of consecutive differences
of the error (flicker). Report signed mean error divided by mean reference
radiance and the same ratio in shadow. Require both RMSE and flicker to
decrease against the previous variant, absolute bias below 5% in both
regions and both budgets on each surface. Adopt guided generation only
if the history itself qualifies.

#### Reproduce the comparison

Use a clean native Development build with tests, the Editor and render
preview enabled. Add `-DLUDUS_VOXEL_GI_STUDY=ON` at configure time and build
`ludus_editor_tests`. On macOS, from the source root, with the initialized
host tools on PATH and NumPy installed in the analysis environment, run

```bash
build=out/build/macos-clang-development
study=apps/editor/tests/voxel_gi
export LUDUS_VOXEL_GI="$PWD/out/voxel-gi"
PYTHONPATH=scripts/python python3 "$study/stage.py" --output "$LUDUS_VOXEL_GI" \
  --helper "$build/apps/first_person_player/ludus-graphs/ludus_player_renderer/player_raster/helper" \
  --compiler out/shader-tools/slang/bin/slangc --luslc "$build/tools/luslc/luslc" \
  --spirv-cross out/shader-tools/spirv-cross/bin/spirv-cross
QT_QPA_PLATFORM=offscreen "$build/apps/editor/ludus_editor_tests" '[.voxel-gi]'
python3 "$study/test_study.py"
python3 "$study/analyze.py" "$LUDUS_VOXEL_GI"
```

The [study sources](../../apps/editor/tests/voxel_gi/) specialize the
Production graph in the output directory. The face encoding is valid only for
the study's single untransformed grid. The viewport presents each revision
through `RenderGraphPreview`. The Play replay supplies that same extraction
to `PlayerRenderer` at its scene input, bypassing the normal triangle-only
snapshot. It exercises graph selection, scene update and presentation on
the Play renderer. It does not qualify a standalone packaged game.

Each variant writes per-frame nanoseconds and allocation sizes in JSON,
linear RGB and diagnostic flags in a binary file, and viewport PNGs for
inspection. The flag records miss, generated or reused, plus a shadow bit.
A failed query invalidates the run. The diagnostic plane takes another 16
bytes per pixel. For Vulkan use `--profile spirv --validator PATH` with the
Linux build paths. Compare runs on the same physical adapter.

### V7 results on Metal

Keep the ReSTIR GI baseline. The 32-frame mean reduced RMSE by 35% and
flicker by 56%, but required 9.375 MiB of history against the 8 MiB limit.
Guided generation used the same memory and increased both errors relative
to the mean. Emissive cells accounted for 12.02% of baseline squared error
on each surface, below the 50% trigger for adding emitter proposals. Neither
candidate changes the shipping templates.

Measured on a physical Apple M5, macOS 26.6 (25G72), Development build
`18fc263cd`, 2026-12-26. Each row covers one 163-frame replay at 160 × 96.
The machine also had other workloads running. Read these timings as
observations at this extent. GPU timings are median / p95 in milliseconds.
Metal pass intervals can overlap. Use the measured frame interval for the
budget instead of summing the columns.

| Surface | Variant | Frame | GPU preview transport | GPU preview image | Play composite |
| --- | --- | ---: | ---: | ---: | ---: |
| World | Baseline | 3.348 / 7.823 | 3.216 / 4.359 | 2.729 / 4.332 | — |
| World | 32 frames | 3.226 / 6.196 | 2.551 / 5.245 | 2.429 / 4.230 | — |
| World | Guided | 1.420 / 4.349 | 0.807 / 3.436 | 0.794 / 3.316 | — |
| Play | Baseline | 3.323 / 6.237 | 3.009 / 4.708 | 2.470 / 4.555 | 2.302 / 4.425 |
| Play | 32 frames | 2.858 / 6.166 | 2.385 / 4.277 | 2.321 / 4.403 | 2.266 / 4.749 |
| Play | Guided | 1.431 / 4.984 | 0.845 / 3.634 | 0.809 / 3.672 | 0.777 / 3.406 |

World and Play returned byte-identical linear indirect RGB and flags for
each variant. The table applies to both. Generated is the fraction of primary
hits that requested a new sample. The shadow region includes hits with no
red direct contribution. The diagnostic plane used 245,760 bytes in each run.

| Variant | History bytes | Generated | RMSE | Flicker | Bias | Shadow bias |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Baseline | 1,966,080 | 100% | 0.123683 | 0.096463 | −0.18% | −3.55% |
| 32 frames | 9,830,400 | 100% | 0.079951 | 0.042223 | −0.52% | −2.27% |
| Guided | 9,830,400 | 41.10% | 0.088627 | 0.043865 | −0.51% | −1.40% |

Across the seven states, the largest relative RMS differences were 3.78%
between the two 4096-path reference halves and 2.83% between the full
reference and the CPU probes. All states met both 5% limits. These results
cover the single-grid, one-bounce specialization and the two renderer
entry points above. Other backends remain [open in #4241](https://github.com/The-Ludus-Project/Ludus/issues/4241).

The viewport images below show frame 40 at the final camera position,
before the sun change. Look at the noise on the floor and pillar. These
display images include direct light. The comparison uses the linear buffer.

| Baseline | 32 frames | Guided |
| --- | --- | --- |
| ![Baseline voxel GI](../assets/voxel/gi-baseline.png) | ![32-frame voxel GI](../assets/voxel/gi-history.png) | ![Guided voxel GI](../assets/voxel/gi-guided.png) |

## Edit in the World

The Editor imports a `.vox` or voxel source into the project, places it in a
World and shows it in the viewport, Play and the packaged game. Editing adds
brushes that add, remove and paint cells, with undo, on the CPU cells. An
edit publishes a new revision; the viewport keeps showing the previous one
until the touched chunks are ready, and rejected edits report their cause
where the user acted. Inspection shows the cell, block and chunk under the
cursor, its material and, when present, its bounds.

### Recovery contract

The [voxel editing workflow](../development/editor-workspace.md#place-a-voxel-grid)
includes saving and reopening an edited grid. The following failure cases
come from reviewing the Editor code.

**Keep edits with their World ([#4258](https://github.com/The-Ludus-Project/Ludus/issues/4258)).** `WorldVoxelPanel::Close` clears the session,
and reimport can write the current asset before reopening it. Conversely,
opening another World in the same project can replace the document while
the old session still holds its asset path. Saving the new World could then
write edits the user discarded.

Bind each session to a World document generation, entity and asset revision.
When the grid has unsaved edits, offer Save, Discard and Cancel before
closing, switching grids, reimporting or replacing the World. Default to
Cancel. Validate a replacement before discarding the old session.
On cancellation or failure, preserve its edits, undo history and last
drawable view. Detach the old session on an accepted switch and ignore
late results from it.

Exercise Close, Cancel, a failed import and Undo in the panel. Discard edits in
World A, open B and save B, then verify A's asset bytes are unchanged.

**Recover the World and its grid together ([#4259](https://github.com/The-Ludus-Project/Ludus/issues/4259)).**
Renaming two files cannot commit both, in either order. When the open World
has unsaved cells, Save therefore goes through
`SaveWorldAndGrid` (`apps/editor/src/internal/world_grid_save.h`), which owns
the files and knows nothing about the panel:

1. Hold the World's lock and the grid's lock. Two Worlds that share a grid take
   turns.
2. Compare the World and the grid on disk with the revisions the Editor opened
   or last saved. The session keeps the SHA-256 digest of its grid.
3. Write `<World>.ludus-save` beside the World. The record holds the previous
   World, the new World, the new grid and the previous grid's digest, with a
   digest over all of it.
4. Replace the World, then the grid. Each replacement is atomic.
5. Remove the record. Then clear the unsaved state and `.ludus-recovery`.

Writing the record is the **durable commit point**: from then on both new files
exist on disk. The record is a redo log, plus the previous World so that an
interrupted save can also be undone. It adapts the write-ahead rule of
[ARIES](https://doi.org/10.1145/128765.128770) (Mohan et al., 1992) to one save
with whole-file images.

| What happens | Files afterwards | What the Editor does |
| --- | --- | --- |
| Any write fails | Previous World and grid; a World that Save was creating is absent | Names the failed file, keeps the edits and undo history open and leaves the recovery baseline alone. Retry is an ordinary save. |
| A write fails and the previous files cannot be put back | Possibly mixed; the record remains | Says so. The next Save or Discard settles its own record first, so its own write is never reported as an external change. |
| The Editor stops before the record is written | Previous pair | Opens it. `.ludus-recovery` still offers the World edits. |
| The Editor stops after the record is written | Previous or mixed pair, with the record | Offers **Finish Save**, **Restore Previous** and **Cancel**. Cancel is the default and writes nothing. Finishing can be repeated after another failure. |
| The Editor stops after both files are written | New pair, with the record | Removes the record and opens the World. |
| The World or grid changed after the save stopped | Unchanged | Offers **Keep Both Versions**, which writes the unfinished pair to new `-unfinished` files that name each other. |
| The record is damaged | Unchanged | Refuses to open and names the record to inspect and move away. |

Another writer's grid is never overwritten. If the grid changed or was removed
since it was opened, Save offers **Save Private Copy**: it writes the cells to
the next free name, such as `blocks-copy.luvox`, and points this entity to it
as one undoable edit. The original path keeps the other version for every World
and entity that uses it. The copy is written before the World names it, so an
interruption leaves at most an unused file. Closing the panel with Save and
importing over the grid make the same comparison and refuse in the panel.

The panel says which saved Worlds and other entities share the grid, because
saving a shared grid changes all of them. **Private Copy** separates one entity
at any time.

![Voxel panel after a failed grid write, naming the World that shares the grid, with the dialogs for an unfinished save and a changed grid](../assets/voxel/grid-save-recovery.png)

A browser folder can hold new bytes in the session although their write to disk
was refused. After a failed write the Editor reads the files again instead of
assuming the old bytes, and puts the previous ones back through the same queue.
Saves without grid edits keep their existing single-file path and its
session-copy retry.

Limits: the locks and comparisons coordinate Editors, not arbitrary programs
that write between the comparison and the rename. Each file is synchronized
before its rename, but the folder is not, so ordering across a power loss
depends on the filesystem. A stopped process is covered. If a new World stopped
before its first write, choose **New World** with the same name to reach its
record.

`world_grid_save_tests.cpp` fails every write for new and existing Worlds, with
and without the bytes landing, reopens a copy of the project taken before every
operation, and edits one grid from two Worlds.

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
| V6 [#3790](https://github.com/The-Ludus-Project/Ludus/issues/3790) | Collide with edited voxels in Play ([design and measurements](#collide-in-play)) | V5 |
| V7 [#3791](https://github.com/The-Ludus-Project/Ludus/issues/3791) | Real-time indirect lighting over a voxel World, measured against the ReSTIR GI baseline | V2, V4 |

Moving voxel entities overlaid on the grid (NAADF §3.6), streaming large
voxel worlds and compressed sharing layouts wait for a named consumer; [#2078](https://github.com/The-Ludus-Project/Ludus/issues/2078),
[#2489](https://github.com/The-Ludus-Project/Ludus/issues/2489) and [#2528](https://github.com/The-Ludus-Project/Ludus/issues/2528) hold their trials.

Record GPU results per backend and capability in the
[GPU coverage ledger](../development/gpu-coverage-ledger.md). Run each user-facing
phase from the Editor first, then from an installed SDK consumer.
