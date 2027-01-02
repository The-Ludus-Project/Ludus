# Voxel grids: format, cook, import, meshes and CPU rays

`Ludus::ContentVoxel` (`modules/content/voxel`, headers under
`ludus/content/voxel/`) turns an authored voxel source or a MagicaVoxel `.vox`
file into a canonical cell grid, cooks that grid into deterministic LUVOX bytes,
builds triangle meshes of its exposed faces and casts CPU reference rays
against its cells. `Ludus::VoxelFormat`
(`modules/content/voxel_format`, headers under `ludus/content/voxel_format/`)
is the header-only cooked format that the cooker and every runtime consumer
share. Both modules depend only on Foundation, build for native and browser
targets and are installed in the SDK.

The [voxel worlds architecture](../../architecture/voxel-worlds.md#data-model)
defines the cooked grid in V1. Choose how to use it in a World.

- For cell-level ray queries, [place a cooked grid in the Editor](../../development/editor-workspace.md#place-a-voxel-grid).
  The [V2 query provider](../../development/render-graph-scene-shaders.md#trace-voxel-grids)
  reads the cooked bytes on the CPU and GPU.
- For the viewport, Play and packaged games, [import a voxel file as meshes](#draw-a-voxel-file-in-a-world)
  using the V4 scene importer.

See [Edit cells in the World](#edit-cells-in-the-world) for editing, undo, redo
and incremental chunk updates, [Collide with edited cells](#collide-with-edited-cells)
for collision in Play, and [Collide with a voxel grid](#collide-with-a-voxel-grid) for
**Explore as Player** and the walking controller.

## Cells, palette and limits

A `VoxelGrid` (`voxel_grid.h`) is a bounded box of cells. Cell (x, y, z) covers
the box from (x, y, z) to (x + 1, y + 1, z + 1) in cell units, with Ludus's
right-handed, +Y-up axes. `Cells` holds one 16-bit palette index per cell, X
fastest, then Y, then Z (`GetVoxelCellIndex`). Index 0 is empty; index *i*
selects `Palette[i - 1]`, a `VoxelMaterial` with 8-bit sRGB base color,
roughness and metallic, and emission in nits. `CellSizeMicrometres` is the
cell edge length in metres, stored in integer micrometres so that the cook
never rounds.

`ValidateVoxelGrid` checks every rule a cook relies on. The format limits
have one owner, `ludus/content/voxel_format/limits.h`:

| Limit | Value | Owner constant |
| --- | --- | --- |
| Cells per grid edge | 1 to 2048 | `MAX_GRID_EDGE_CELLS` |
| Cells per grid | 2²⁵ | `MAX_GRID_CELLS` |
| Palette entries | 65 535 | `MAX_PALETTE_ENTRIES` |
| Cell edge length | 1 µm to 1 km | `MIN_CELL_SIZE_MICROMETRES`, `MAX_CELL_SIZE_MICROMETRES` |
| Emission | 0 to 10 000 nits | `MAX_EMISSION_NITS` |

Each reader also bounds its encoded input: `MAX_VOXEL_SOURCE_BYTES` (4 MiB)
for a source, `MAX_MAGICA_VOXEL_BYTES` (64 MiB) for a `.vox` file and
`MAX_ASSET_BYTES` for cooked bytes, which follows from the grid and palette
limits.

Every reader and the cook return a `VoxelResult`: a `VoxelStatus`, the byte
offset of the failure when known, the field it concerns and the index of the
failing entry. On failure the output grid or byte array is left unchanged.

## Write a voxel source

A voxel source is a JSON document read by `TryParseVoxelSource`
(`voxel_source.h`). Unknown and duplicate keys are rejected.

```json
{
  "format": "ludus.voxel-source",
  "version": 1,
  "cellSizeMetres": 0.25,
  "size": [20, 18, 17],
  "palette": [
    {"baseColor": [120, 110, 96]},
    {"baseColor": [64, 128, 200], "roughness": 0.4, "metallic": 1},
    {"baseColor": [255, 214, 140], "emission": 50}
  ],
  "boxes": [
    {"minimum": [0, 0, 0], "maximum": [16, 16, 16], "material": 1}
  ],
  "cells": [[5, 16, 5, 2], [9, 17, 13, 3]]
}
```

- `cellSizeMetres` is the cell edge length; it rounds to the nearest micrometre.
- `size` is the grid's X, Y and Z cell count.
- `palette` lists materials for indices 1, 2, …. `baseColor` is required, in
  8-bit sRGB. `roughness` (default 1) and `metallic` (default 0) are in
  [0, 1] and are stored as 8-bit unorm values; `emission` (default 0) is in nits.
- `boxes` fills cells from `minimum` (inclusive) to `maximum` (exclusive) with
  a palette index. `cells` sets single cells as `[x, y, z, material]`.
  Both are optional. Cells not named stay empty.
- A cell may be assigned once. An overlapping box or cell fails with
  `DuplicateEntry` and the index of the entry, so the result never depends on
  entry order. At most `MAX_VOXEL_SOURCE_BOXES` boxes and
  `MAX_VOXEL_SOURCE_CELLS` single cells are accepted.

## Import a MagicaVoxel file

`TryImportMagicaVoxel` (`magica_voxel.h`) reads `.vox` versions 150 and 200
with one model. Supply the cell edge length, which `.vox` does not record.

- MagicaVoxel is Z-up. Voxel (x, y, z) of a model of size (X, Y, Z) becomes
  Ludus cell (x, z, Y − 1 − y) of a grid of size (X, Z, Y): a quarter turn
  about X, without mirroring.
- The palette keeps entries up to the highest index the model uses. RGBA entry
  *i* colors index *i* + 1, as in MagicaVoxel. Alpha and `MATL` materials are
  ignored; imported materials have roughness 1, metallic 0 and no emission.
- Scene-graph, layer, material and other chunks are skipped. A file with more
  than one model (`PACK` count above 1), a missing `SIZE`, `XYZI` or `RGBA`
  chunk, a voxel outside the model, a repeated voxel or a chunk that overruns
  its parent fails with an explicit status.

Thanks to ephtracy for the [MagicaVoxel file format](https://github.com/ephtracy/voxel-model/blob/master/MagicaVoxel-file-format-vox.txt).

## Cooked format

`TryCookVoxelGrid` (`voxel_cook.h`) writes LUVOX version 1, defined in
`ludus/content/voxel_format/luvox.h`. Cells group into 4³ blocks and blocks
into 4³ chunks, so a chunk covers 16³ cells; cells outside the grid count as
empty. All fields are little-endian and written field by field.

| Section | Contents |
| --- | --- |
| Header (40 bytes) | Magic `LUVOX01\0`, version, cell size in micrometres, grid size, palette count, mixed-chunk count and stored-block count |
| Palette (9 bytes each) | R, G, B, roughness, metallic, emission as binary32 bits |
| Chunk table (8 bytes each) | Kind, material and mixed-chunk index for every chunk, X fastest |
| Mixed chunks (64 × 8 bytes each) | Kind, material and stored-block index for each of its blocks |
| Blocks (128 bytes each) | 64 cell indices, X fastest |

A node is `Empty`, `Uniform` (one material, nonzero) or `Mixed`. Mixed chunks
are numbered in chunk order. A mixed block whose cells equal an earlier one is
stored once; stored blocks are numbered in order of first reference, so the
same grid always cooks to the same bytes. The cook uses only integer
operations and writes emission −0 as +0.

`TryDecodeVoxelAsset` accepts only this canonical form: it rejects a wrong
magic or version, sizes that disagree with the header, a uniform or mixed node
that should have been empty or uniform, an unreferenced or out-of-order block,
a cell outside the grid that is not empty, an index outside the palette and
nonfinite or negative-zero emission. `VoxelCookStatistics` reports chunk and
block counts by kind and the number of stored blocks.

Thanks to A. Ulschmid, M. Ott, J. Macho, M. Wimmer and S. Ohrhallinger for
"NAADF: Globally Illuminated Voxel Worlds Accelerated with Nested Axis-Aligned
Distance Fields" (Computer Graphics Forum 2026,
[doi:10.1111/cgf.70413](https://doi.org/10.1111/cgf.70413)), whose shallow 4³
hierarchy and uniform nodes the layout adopts. Canonical LUVOX v1 on disk stores
no distance bounds; V3 measured them and keeps six-direction 5-bit bounds as a
derived runtime cache inside empty 32-bit `VoxelAsset` node words (see
[V3 empty-space bound trial](../../architecture/voxel-worlds.md#v3-empty-space-bound-trial)).

## Cast rays against the cells

`RaycastVoxelCells` (`voxel_raycast.h`) is the CPU oracle: it walks cell by
cell from the ray's origin, with no acceleration data, and returns the
closest occupied cell. Faster traversals and GPU providers must match it.

- The ray is position = `Origin` + t × `Direction` in cell units, for t in
  [0, `MaxDistance`]. `Direction` need not be normalized; `Distance` is the
  ray parameter t of the entry point. Multiply a unit direction's t by the cell
  size to get metres.
- `EnteredFace` names the cell face the ray crossed, by outward normal. A ray
  that starts inside an occupied cell reports `None` and distance 0.
- When the ray crosses several cell boundaries at the same t (an edge or a
  corner), all of those axes step together: a cell that the ray only touches
  is not visited. The entered face is then the tied axis in X, Y, Z order.
- A ray lying in a face plane belongs to the cell on the positive side. A ray
  that starts on a face and moves away from it starts in the cell it moves into.
- A ray that only touches the grid's boundary misses. A hit at exactly
  `MaxDistance` counts.
- A nonfinite origin, a zero or nonfinite direction or a negative or NaN
  `MaxDistance` returns `InvalidArgument` and leaves the hit unchanged.

Thanks to John Amanatides and Andrew Woo for
"A Fast Voxel Traversal Algorithm for Ray Tracing" (Eurographics 1987,
pp. 3–10). The oracle recomputes each boundary distance from the cell index
instead of accumulating increments, so long rays do not drift.

## Build chunk meshes

`TryBuildVoxelChunkMesh` (`voxel_mesh.h`) turns one 16³-cell chunk into
triangles. `GetVoxelChunkCounts` gives the number of chunks on each axis.

- A face is emitted when its cell is filled and the cell across it is empty.
  Cells outside the grid count as empty, and the cell across may lie in the next
  chunk, so a chunk seam between filled cells has no faces. A face between two
  filled cells of different materials is hidden and is not emitted.
- Each face is two triangles, counter-clockwise seen from outside the cell.
  `Sections` groups the triangles by palette index, in ascending order.
- Faces are not merged. Every corner lies on the cell lattice, so there are no
  T-junctions, and a ray meets the same face in the mesh and in the cells.
  Coplanar faces with the same normal share corners.
- One texture repeat covers one cell face, continuously across coplanar faces.
- A chunk's mesh depends only on its own cells and those one step outside it.

`TryBuildVoxelMaterialMeshes` (`voxel_surface.h`) joins the chunk meshes into one
mesh per palette entry, and `ResolveVoxelSurface` converts an entry to linear base
color, roughness, metallic and emission. The Editor viewport and Play both draw
through them.

### Update draw meshes after an edit

`TryBuildVoxelMaterialMeshes` reads every chunk, so its cost grows with the grid.
`VoxelMaterialMeshCache` (`voxel_material_mesh_cache.h`) holds the same meshes and
replaces only the faces of the chunks that an edit rebuilt:

1. Call `TryBuild` once with the grid's `VoxelChunkMeshCache`.
2. For each edit, pass the `VoxelChunkMeshUpdate` to `TryStageUpdate`. It reserves
   the storage and changes no face. It returns false without memory.
3. Call `PublishUpdate`, which cannot fail, or `DiscardUpdate`.

Read `GetMeshes` again after each of these calls, because storage can move. After an
update, triangles and corners are in a different order from a fresh gather, and
corners of removed faces stay in the vertex arrays without a triangle until a later
face reuses them. Those corners lie inside the grid, so bounds taken from all
vertices are never too small. A material without faces keeps an entry with no indices.

`GetChanges` lists, for each mesh, the corners and indices that the last eight updates
wrote, with a revision that grows when that mesh changes. The player passes them to the
renderer as a mesh's
[changed runs](../../development/render-graph-authoring.md#change-part-of-a-mesh), so
the next frame's cost follows the edited chunks too.

The tests check the triangles against the cells face by face, and cast rays at
both the mesh and the CPU oracle: they must report the same face and palette
index.

## Draw a voxel file in a World

In a World, choose **Import scene…** and pick a `.vox` file or a voxel source
(`.luvox.json`). The World's graph, Play and packaged games then draw it as
ordinary static meshes, so every render graph that draws triangle meshes or
traces them sees the voxels. `ludus-cook import model.vox out/model` cooks the
same bundle without the Editor.

- The import adds one object per palette entry that has an exposed face, named
  `Palette <index>`, with that entry's base color, roughness, metallic and
  emission as its material.
- The grid's minimum corner lies at the import's origin. A voxel source gives its
  own cell size. A `.vox` file does not record one, so the importer uses 0.1 m
  and says so in the report (`VOXEL_SCALE_ASSUMED`); scale the imported objects to
  change it.
- The report's `voxels` object gives the grid size, cell size, number of chunks,
  chunks with faces and exposed faces.
- A file without a filled cell is refused, and so is a grid whose faces cannot
  fit in one scene bundle. The message says what to change.

The objects cover the whole grid rather than one chunk each, so a changed file
is imported again as a whole. Rebuilding single chunks comes with
[editing](https://github.com/The-Ludus-Project/Ludus/issues/3789). See
[Voxel files](../../development/best-effort-scene-import.md#voxel-files) for
the import profile.

## Edit cells in the World

`voxel_edit.h` (`Ludus::ContentVoxel`) adds deterministic cell editing, compact
reversible undo/redo patches, incremental chunk caching and cell inspection:

- `TryApplyVoxelEdit` validates the inclusive `VoxelCellBox`, palette index and
  operation (`Add`, `Remove`, `Paint`), mutates `VoxelGrid` atomically and emits
  a `VoxelEditPatch` holding only changed cells. Rejected edits leave the grid
  and patch unchanged, and `DescribeVoxelEditFailure` returns both cause and fix.
  It checks the cells of the box, not the whole grid, so call `ValidateVoxelGrid`
  once for cells that do not come from a cooked asset.
- `TryUndoVoxelEdit` and `TryRedoVoxelEdit` restore previous or new cell values
  from the compact patch.
- `GetTouchedVoxelChunks` returns the unique, sorted chunks owning the changed
  cells plus face-adjacent seam neighbors along chunk boundaries.
- `VoxelChunkMeshCache::TryApplyPatchAndUpdate` rebuilds only those chunks and
  swaps them in atomically, reporting `RebuiltChunkCount` and `RebuiltChunks`.
- `VoxelMeshRevisionState` gates publication so a stale or failed rebuild cannot
  replace a newer or previously published revision.
- `InspectVoxelCell` reports the cell, enclosing 4³ block, enclosing 16³ chunk,
  palette material and directional-bounds status (`HasDirectionalBounds == false`
  for LUVOX v1 while V3 remains open).

In the Editor, select a **Voxel Grid** entity and choose **Edit Voxels…** to
open the grid. **Undo** and **Redo** follow the same order in the panel and
the World. For example, after painting a cell, renaming the entity and adding
a cell, Undo removes the addition, restores the name, then undoes the paint.

Saving the World writes edited cells to the grid’s `.luvox` asset. When you
close a dirty grid or open another one, **Save** writes the current asset,
**Discard** drops the edits once the replacement is ready, and **Cancel**
keeps the grid and its history open. Closing the grid removes its cell edits
from History. Switching Worlds also asks about unsaved World changes.

![Close offers Save, Discard and Cancel with Cancel selected](../../assets/voxel/close-grid.png)

After **Cancel**, check the cell coordinates and material under **Inspect**.
Here the cell at (15, 2, 5) touches a chunk seam. The status still shows one
unsaved cell and two rebuilt chunks. **Undo** remains available.

![The unsaved seam edit retained after Cancel](../../assets/voxel/retained-grid.png)

**Import .vox…** replaces the open asset. If you have unsaved edits, **Save**
saves those edits and stops the import. Choose **Discard and replace** only
if you want the imported cells to overwrite the asset. **Cancel** is the default.

Clicking a voxel in the viewport reports the cell, block, chunk, entry face,
material and camera distance.

Measured December 25, 2026 on Apple M5 Metal (macOS arm64, Development build,
640 × 480 viewport) on **Voxel Courtyard** (128 × 48 × 128, 192 chunks, 140 698
vertices, 508 968 indices) over 20 alternating single-cell add/remove edits on
the `x = 15/16` chunk seam (`ludus_editor_tests "[.voxel-edit-trial]"`):

| Metric | Median | 95th percentile |
| --- | --- | --- |
| CPU edit + incremental rebuild + LUVOX re-cook | 45.4 ms | 63.9 ms |
| End-to-end edit-to-visible (GPU presented frame) | 99.6 ms | 249.7 ms |

Each seam edit rebuilt exactly 2 of 192 chunks; every chunk matched a clean
`TryBuildVoxelChunkMesh` cook after all 20 edits.

## Collide with edited cells

To let the player and dropped bodies collide with a placed grid in Play, select
the **Voxel Grid** entity and add a **Static Collider**. Without it, Play draws the
grid and everything passes through. An imported `.vox` scene is a set of ordinary
meshes: a Static Collider on one of its objects collides, but its cells cannot be
edited in Play.

Game code uses `VoxelSimulation` from the installed `Ludus::GameplayPhysics`
target:

```cpp
#include <ludus/gameplay/physics/voxel_simulation.h>

namespace voxel = ludus::gameplay::voxel;

voxel::VoxelSimulation world;
voxel::VoxelSimulationStatus status =
    world.TryInitialize(Move(grid), { .ObjectToWorld = placement, .TickSeconds = 1.0 / 60.0 });

physics::rigid::BodyHandle box;
status = world.TryAddBody({ .Shape = MakeBoxShape({0.2, 0.2, 0.2}), .PositionWorld = {4.0, 1.5, 1.0} }, box);
status = world.TryStep(); // Once per fixed tick.

const voxel::VoxelEditOutcome outcome = world.TryEdit(request);
if (outcome.Status != voxel::VoxelSimulationStatus::Success)
{
    // Nothing changed. Occupied means that a body stands where the edit would add cells.
    ShowMessage(voxel::DescribeVoxelSimulationFailure(outcome.Status));
}
```

If the game also has its own collision, such as a walking controller, publish both
together. `TryStageEdit` prepares an edit and `GetStagedSurfaces` gives the changed
chunk surfaces in World metres. Give them to `WalkingController::ReplaceGroups`,
then call `PublishEdit`, or `DiscardEdit` if the controller refused. To draw the same
revision, give `GetStagedMeshesOrNull` to a
[`VoxelMaterialMeshCache`](#update-draw-meshes-after-an-edit). Pass the
player's box to `TryStageEdit` so that an edit cannot fill the cells it stands in.
[`PlayerVoxels`](../../../apps/first_person_player/player_voxels.cpp) in the
first-person player is a complete example.

The [design](../../architecture/voxel-worlds.md#collide-in-play) gives the rules,
the limits and the measured edit times.

### Check a Release package

On a Mac with a desktop session, this packages the test course, Voxel Courtyard and a
2 × 2 tiling of it as signed World Release apps. It needs a Development build of the
Editor and its tests, and a Release SDK that contains the player:

```sh
cmake --preset macos-clang-release -DLUDUS_BUILD_SHADER_WORKER=ON -DLUDUS_COMPILED_LOG_LEVEL=2 \
  -DLUDUS_SLANG_COMPILER="$PWD/out/shader-tools/slang/bin/slangc"
cmake --build out/build/macos-clang-release --target install
build="$PWD/out/build/macos-clang-development/apps/editor"
python3 tests/sdk_consumer/voxel_world/verify_collision.py --sdk out/install/macos-clang-release \
  --editor "$build/ludus_editor.app/Contents/MacOS/ludus_editor" \
  --editor-tests "$build/ludus_editor_tests" --output out/voxel-collision
```

The script deletes the projects, then runs each app with an empty environment. On the
course, a box slides over a chunk seam and stops at a one-cell step, another box falls
when its floor is removed, an edit into the player's feet is refused, and the player
climbs the step and is stopped by the wall. On the courtyards, 96 edits give the times
in `results.json`; `wholeEditMilliseconds` covers collision and draw geometry together,
and `rendererMilliseconds` the renderer's scene update for the next frame.
`withoutRepeats` has the same times for 96 edits that never return to an earlier state.
Use a new output folder for each run.

![Voxel Courtyard in the packaged app after edits: a box on a new brick block, two boxes in a dug hole and one on the grass](../../assets/voxel/collide-edited.png)

*The packaged macOS app after two edits. Boxes rest on the added bricks, in the dug hole
and on the untouched ground.*

## Collide with a voxel grid

This section covers **Explore as Player** and SDK clients that give voxel meshes to
the walking controller. Saved Play and packaged games
[collide with the cells](#collide-with-edited-cells).

Attach **Static Collider** to a visible, enabled **Voxel Grid**. The player walks on
the drawn mesh of each palette material. The usual preview mesh, object and walking
triangle limits apply. Reduce occupied cells or distinct materials if the Editor
reports a limit.

In Explore as Player, a live edit stages drawing and collision together.
Removing support lets the player fall. Adding cells through the player or
the recovery spawn rejects the edit before it enters history. The previous
scene remains usable. Undo and redo stage restored cells against the same
body before moving the history cursor. While the viewport prepares a
replacement frame, movement pauses at the accepted pose. Earlier frames
cannot publish new collision. An empty grid supplies no support. Starting a new walk
still requires at least one colliding surface.

An SDK client can pass each section to `WalkingController` as a
`StaticColliderInstance`. Set `VoxelGrid` to the same nonzero value for
all sections of one closed grid and leave `Group` zero. Call
`ReplaceStaticGeometry` with the full static scene after the chunk cache
updates. It cooks all supplied sections, preserves the active walk on
failure and rejects moving groups. For asynchronous drawing, call
`StageStaticGeometry`, hold the pose fixed and call `PublishStaticGeometry`
only for the matching completed frame. See
[the collision design](../../architecture/voxel-worlds.md#draw-and-collide).

The installed SDK exercise in `tests/sdk_consumer/voxel_play.cpp` cooks and
reloads a 32 × 12 × 16 scene with 0.25 m cells and two materials. It walks
across the seam and up one step, slides against a wall, rejects a complete
enclosure and removes a 4 × 4 patch under the player. A separate dynamic
sphere in PhysicsRigid rests on the seam and falls through the same hole.
The test compares 32 downward rays before and after removal with
`RaycastVoxelCells` to 0.000001 m and brackets player visibility hits to
0.01 m.

The edit budget for this scene is one 120 Hz tick (8.33 ms at p95).
On Linux x86-64 (Xeon Platinum 8573C, four virtual CPUs, Clang 23 Release),
100 fresh runs of `ExerciseVoxelPlay` measured the following wall times.
Sort each output independently and take observations 50 and 95. Rebuild
starts with the updated mesh cache and ends at controller replacement.
Total starts before the removal and includes both seam remeshes. It excludes
Editor history, graphics upload, frame presentation and the separate rigid
body test.

| Workload | Rebuild median | Rebuild p95 | Total median | Total p95 |
| --- | ---: | ---: | ---: | ---: |
| Relocated Release consumer after compilation | 2.34 ms | 5.93 ms | 3.59 ms | 7.65 ms |
| Concurrent compilation, static analysis and API generation | 4.88 ms | 22.26 ms | 9.34 ms | 34.71 ms |

The concurrent run missed the budget. This path cooks every section again. Play
reuses the unchanged chunks and meets
[its own budget](../../architecture/voxel-worlds.md#edit-budget) on Voxel
Courtyard. As a follow-up, benchmark a native
PhysicsCollision grid shape with immutable occupancy blocks, dirty-block
replacement and box casts against exposed cell faces. Compare it with
reusing unchanged triangle sections on this fixture and Voxel Courtyard.
Require the same ray, seam, step, containment and removal checks. Repeat
both workloads to distinguish cooking cost from CPU scheduling delays
before choosing the runtime representation.

## Measure a voxel World

Voxel Courtyard is the named voxel World: a 128 × 48 × 128 walled court with
towers, an arcade, trees and a pond. A script writes the same `.vox` file on
every host. Run from the repository root with a desktop session, a prepared
Development Editor build and an [installed Release SDK](../../development/project-sdk-workflow.md);
use a new output folder for each run.

```sh
build="$PWD/out/build/linux-clang-development"
world="$PWD/out/voxel-courtyard"
cmake --build "$build" --target ludus_editor_tests ludus_terrain_player_trial ludus_cook
python3 tests/sdk_consumer/voxel_world/make_courtyard.py "$world/model.vox"
time "$build/modules/content/scene_cook/ludus-cook" import "$world/model.vox" "$world/cooked"
LUDUS_VOXEL_WORLD="$world" "$build/apps/editor/ludus_editor_tests" "[.voxel-world-trial]"
python3 tests/sdk_consumer/voxel_world/verify.py "$world" out/install/linux-clang-release \
  out/conan/linux-clang-release out/voxel-package \
  --play "$build/apps/first_person_player/ludus_terrain_player_trial" \
  --compiler "$PWD/out/host-tools/bin/clang++" \
  --define=-DLUDUS_SLANG_COMPILER="$PWD/out/shader-tools/slang/bin/slangc" \
  --define=-DLUDUS_SPIRV_VALIDATOR="$PWD/out/shader-tools/spirv-tools/usr/bin/spirv-val"
```

The Editor test imports the file into a new World with a floor, a sun and a
player, saves it, reopens it, writes the viewport image as `editor.png` and
prepares `world.luplay` as Play does. The verifier builds a player from the
installed SDK, packs it with that snapshot, unpacks the archive in another
folder and runs it with an empty environment. It then draws the same snapshot
through the Development Play renderer. The two frames may differ by at most
one 8-bit code. `results.json` holds the timings over 100 frames.

![Voxel Courtyard in the World viewport: a walled court with four towers, trees, an arcade and a pond](../../assets/voxel/voxel-courtyard.png)

Measured December 24, 2026 at commit `2ee1482e2` on an Intel Core i5-8265U with
UHD Graphics 620 (Mesa 26.2.4, Vulkan, Ubuntu 26.04.1). Other builds were running
on the machine, so read the times as upper estimates.

| Quantity | Voxel Courtyard |
| --- | --- |
| Source | 156 704 voxels, 627 912 bytes, SHA-256 `c5225c1a…` |
| Chunks | 192, of which 133 have faces |
| Exposed faces | 84 828 (169 656 triangles) in 8 materials |
| Mesh bytes | 8 789 376: 140 698 vertices of 48 bytes and 508 968 indices of 4 bytes |
| Scene bundle | 8 792 172 bytes, SHA-256 `e32e69b5…` from both the Development and the Release cooker |
| Cook time, whole `ludus-cook import` process | 0.26 s Release, 0.38 s Development (median of 7) |
| Release package | 7 174 194 bytes compressed, player and snapshot |

| GPU time at 640 × 480, 100 frames | Median | 95th percentile |
| --- | --- | --- |
| Release package | 13.2 ms | 13.7 ms |
| Play renderer, Development | 13.2 ms | 13.8 ms |

The packaged frame and the Play frame are identical in every pixel. Of the three
raster passes, the second takes about 9 ms and the first 3 ms. Faces are
not merged, so the vertex and index bytes grow with the exposed surface.

Checked on Vulkan only, on that GPU and on lavapipe. Metal, D3D12, WebGPU and the
interactive macOS player are open in
[#4127](https://github.com/The-Ludus-Project/Ludus/issues/4127); the
[GPU coverage ledger](../../development/gpu-coverage-ledger.md#ledger) lists
each pair.

## Use the modules from an installed SDK

```cmake
find_package(Ludus CONFIG REQUIRED COMPONENTS ContentVoxel VoxelFormat)
target_link_libraries(my_tool PRIVATE Ludus::ContentVoxel)
```

```cpp
#include <ludus/content/voxel/magica_voxel.h>
#include <ludus/content/voxel/voxel_cook.h>
#include <ludus/content/voxel/voxel_raycast.h>

ludus::content::voxel::VoxelGrid grid;
ludus::content::voxel::VoxelResult result =
    ludus::content::voxel::TryImportMagicaVoxel(fileBytes, CELL_SIZE_MICROMETRES, grid);
ludus::foundation::Array<ludus::foundation::uint8> cooked;
if (result.IsSuccess() == true)
{
    result = ludus::content::voxel::TryCookVoxelGrid(grid, cooked, nullptr);
}
```

## Determinism evidence

One golden scene (`tests/sdk_consumer/voxel_golden_corpus.cpp`) is authored
twice, as a voxel source and as a hand-converted `.vox` v200 file with
scene-graph and material chunks the importer skips. Both must cook to the same
bytes, and those bytes and a set of golden ray hits must hash to one recorded
digest in:

- `ludus_content_voxel_tests` on every native platform;
- the `ludus_web_voxel_corpus` browser probe (`tools/web-voxel-probe`), which
  runs the Wasm build under Node;
- the installed-SDK consumer (`tests/sdk_consumer`).

The unit tests also decode cooked bytes back to the source cells, cook 200
random grids twice to check that block sharing does not vary between runs,
compare 4000 random rays with a brute-force slab test and reject a table of
corrupted, truncated and oversized inputs with their expected status.
