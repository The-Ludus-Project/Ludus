# Partitioning and streaming an outdoor World

**Integration contract.** The [cell cook](#cook-a-world-into-cells), its
[manifest](#cooked-cell-manifest) and [static cluster handoff](#distant-clusters-and-inspection)
are implemented. [Coordinated loading](#coordinate-a-traversal) is available
to project hosts. Viewport inspection is proposed.
A resident scene and a partitioned World share source identities, cooked terrain, physical queries and save semantics.
The [landscape workflow](open-world.md#streaming-and-scale) selects a
qualified loading policy. Keep small scenes resident when their full
dependency set fits. The [two-cell gameplay fixture](https://github.com/The-Ludus-Project/Ludus/issues/1214)
exercises activation and retirement. The larger traversal still needs
[qualification](open-world.md#qualification).

## Cook ownership once

Start from an accepted World revision. Produce a versioned manifest of
spatial bounds, source IDs, required and optional dependencies, hashes,
estimated costs and references to the owners' cooked products. Resolve
global objects once. An object spanning several cells has one stable
owner and spatial references in every intersected cell. A changed owner
must preserve its source ID, saved mutations and external references.
Reject missing required references before replacing an existing manifest.

Use signed coordinates and half-open bounds. For a regular grid with
100 m cells starting at zero, a pivot at −0.1 m belongs to cell −1 and a
pivot at 0 m to cell 0. A bridge touching both appears in both spatial
queries but activates once. Use a checked world-to-cell transform and
floor for negative positions. Preserve source precision through the
[render anchor](../modules/graphics/terrain.md#render-anchor-and-precision)
conversion. Changing an anchor or a partition must not reseed placements.

A planar index can span many kilometres. Only the proposed
[multi-chart extension](planetary-terrain.md#streaming-and-the-sky)
needs oriented boundary links and ownership across surface charts.
Keep them out of the default planar manifest.

[Keep the index replaceable](#replace-the-partition). Terrain pages, foliage pages, gameplay cells,
draw clusters and file chunks can have different extents. Intersect their
bounds and deduplicate dependency IDs. Record oversized inseparable groups
and the members that require splitting or explicit global residency. Use
the [residency comparison](https://github.com/The-Ludus-Project/Ludus/issues/1929)
to choose demand footprints before committing a layout to a storage format.

## Cook a World into cells

The cook divides a saved built-in World into cells without manual zones.

1. Open the World and choose **World ▾ → Cook World Cells…**.
2. Read the result: the number of cells, the objects in them, the objects that
   stay loaded, and which cells changed since the previous cook. The manifest is
   saved to `.ludus/world-cells/` in the project, which Git ignores.
3. If entities that need each other lie too far apart, the dialog names them and
   lists the entities it can keep loaded everywhere. **Keep … Loaded and Cook**
   adds the **Always Loaded** component to them as one edit and cooks again.
   Undo removes the components. You can instead move the entities closer
   together or clear the reference between them.

To pin a landmark yourself, select one or more entities and choose
**+ Add Component → Always Loaded**. Play already loads the whole World, so the
component has no effect there.

The same cook runs without a window. From the directory that contains the Editor
executable:

```sh
./ludus_editor --cook-world-cells /path/to/project worlds/coast.world.json /path/to/coast.luwcm /path/to/coast.json
```

The optional last argument writes a readable JSON report of the manifest. The
command returns 0 when it publishes the manifest, 1 when the cook fails and 2 for
wrong arguments. The dialog cooks the applied edits of the open World; the command
reads the saved file. Neither changes the World.

### Which objects stay loaded

| Object | Residency |
| --- | --- |
| Atmosphere, directional light, GI Probe Volume, terrain, analytic plane, half-plane or planar mask, First Person Player, entity without a position | World-wide. They describe the whole World or have no bounded location. Terrain streams through its own pages. |
| Environment and lights of an imported scene | World-wide, as one object per import. |
| Entity with **Always Loaded** | Pinned |
| Entity that an always-loaded object requires | Always loaded, recorded as required by it |
| Every other entity | Owned by one cell |

### Which cell owns an object

A cell is half-open, so a pivot at x = 0 belongs to cell 0 and a pivot at −0.1 m to
cell −1. An object is held by every cell that its closed bounds touch. Bounds come
from the composed scene:

- a mesh, aperture, analytic sphere or absorbing medium uses its world box;
- a point or spot light uses a box of its range around the light;
- a luminaire uses a box of its half extent;
- a mesh that an interaction rotates, and its scene children, use a box that holds
  every angle;
- a hidden mesh, or an entity that draws nothing, uses its position.

Entities joined by a required reference form a group and load together. The group's
anchor is the member that requires no other member, with the lowest ID when several
qualify. The anchor's pivot, clamped to its bounds, selects the owner cell of the whole
group. A light fixture therefore owns its lights, and moving a lamp inside its
fixture does not move the group.

| Reference | Kind |
| --- | --- |
| Scene parent, light fixture, the light of a switch or behavior, other entity fields | Required: the target is active whenever the object is |
| Engine mesh or texture, behavior asset, sequence clip | External: kept by name, resolved by its owner |
| Weak link of another producer | Symbolic: the target is in the World and may be inactive |

A cell lists every object its members require, so its entries are a complete
activation set. A required object that is always loaded does not join a group.

Assets are dependencies with an immutable content key. The mesh of a Static Collider
or Fluid Surface is required, because physics reads it. Other meshes, materials and
textures are optional and never delay activation.

### When the cook refuses a World

- **Broken reference or invalid bounds.** The message names the entity, the field
  and the repair.
- **Oversized group.** A group may touch at most 16 cells, counted over the rectangle
  around its members. Its distinct assets may total at most the read limit of the
  [traversal budget](world-budgets.md). The report names the members and a set of
  pins that makes every group fit. The cook finds it by pinning group anchors in turn,
  so a smaller set may exist.
- **Changed assets.** An import replaced the asset catalog during the cook. Cook
  again.

Every failure keeps the previous manifest.

## Cooked cell manifest

`Ludus::WorldCellFormat` (`modules/content/world_cell_format`) defines the LUWCM file.
`Ludus::WorldCells` (`modules/content/world_cells`) encodes, validates, reads and
compares it. Both are installed with the SDK. The cook, `Ludus::WorldCellCook`, stays in
the engine tree.

A manifest holds the World ID, the partition that addressed the cells, and ordered
tables of strings, cells, objects, cell entries, references and dependencies. All
fields are little-endian. Each cell stores its signed address, half-open bounds,
activation set, dependency uses and byte totals. The header comment in `luwcm.h`
lists every rule. The reader checks all of them, and the content digest, before a
view becomes usable. The encoder runs the same check on its output.

Two identities support incremental work:

- A **cell identity** covers the cell's bounds, its objects, their references and
  their dependencies by ID and key. It never uses table positions. An edit
  changes the identities of the cells that held or hold the edited group and no others.
- The **always-loaded identity** covers the objects outside the cells.

An object's authored state includes the World material and coating it uses, so editing
one changes every cell that shows it. The header's source digest covers every cook
input, including World settings that belong to no cell.

The cook is a pure function of the World, its assets and the settings. It orders
objects by persistent ID and never reads the previous manifest. A repeated cook, a
cook of reordered entities and a clean cook therefore give identical bytes.
`CompareWorldCellManifests` lists added, removed and changed cells.

Streaming ([OW3](https://github.com/The-Ludus-Project/Ludus/issues/3455)) selects cells by
their stored bounds and takes the union of their entries. An object held by several
active cells activates once.

## Replace the partition

`WorldCellPartition` maps positions to addressed rectangles. It is the only part of
the cook that knows the grid. `RegularGridPartition` uses 128 m cells with an edge
at the World origin: two 64 m foliage pages, or a quarter of a 512 m terrain page.
Ownership, groups, activation sets, the manifest and its readers work with any
strategy whose cells are half-open, cover its range and do not overlap.

To compare demand footprints for
[#1929](https://github.com/The-Ludus-Project/Ludus/issues/1929), derive a strategy, give it
an identity of at least `FIRST_CUSTOM_PARTITION`, and pass it to `CookWorldCells`.
The tests also cook with a partition whose rows are shifted against each other to
check this boundary. The cell size is a starting point, not a measured optimum.

## Decide what may activate

| Demand source | Required coverage | If late or over budget |
| --- | --- | --- |
| Player or teleport | Destination dependencies, collision, contact halo and gameplay state at one committed revision | Hold safe entry and expose the blocking dependency. Preserve the current location until activation succeeds. |
| Main and secondary views | Visible coarse coverage and required bindings, with refinement by projected error | Keep valid coarser coverage and defer optional refinements. |
| Moving actor | Swept physical region and migration handoff | Hold at a safe boundary until the destination can accept ownership. |
| Editor work area | Pinned source products plus the influence of edits crossing its edge | Show expanded demand and let the artist reduce the selection or release pins. |

Take the union of required requests across sources before admitting optional
work. Budget time to read, decode, prepare and publish when choosing look-ahead
distance. A prediction can improve latency but cannot guarantee safety.
Never evict a physical pin to admit a visual refinement. Bound request
counts, in-flight bytes, uploads and activation work per frame. Preserve
enough capacity to retire the active revision during a replacement.

Use the [gameplay cell lifecycle](gameplay-foundations.md#world-loading-and-streaming).
Carry World identity, revision, cell and request generation through every
completion. Retire late results on a reversal or superseding edit. Prepare
resources asynchronously, preflight the full required set and publish
between simulation ticks. Update references, contact coverage and
placement pages coherently. A failure retains the previous accepted set
and reports the responsible source, missing bytes or incompatible version
and a retry or repair. Release retiring storage only after simulation,
job, render and GPU readers finish under the
[resource lifetime contract](resource-management.md#identity-and-lifetime).

## Coordinate a traversal

Use `WorldTraversal` from `Ludus::GameplayPlayableWorld` for one immutable
World revision. The application owns the LUWCM bytes, terrain manifest,
resource manager, catalog scope and kind and key bindings for the session.
Index bindings by manifest dependency and bind the catalog to the same
cooked versions. The traversal checks the declared key before acquiring a
lease. Optional refinements remain outside this required set.

1. Pass the player's swept or landing footprint and each independent view
   to `TryBegin` in half-open World XZ metres. Include the contact halo in the
   player footprint. The union selects terrain and cells. Only player cells and
   always-loaded objects activate gameplay. A view across the seam can see a
   pickup without creating a second entity. A rejected request leaves the
   current ticket valid. A successful reversal invalidates earlier completions.
2. Use `GetNext` and `TrySupply` for exact terrain pack ranges in stream order.
   Deliver one cooked LUFOL tile per selected terrain page in any order with
   `TrySupplyFoliage`. Keep the generation and page ordinal with each job.
   This path uses the terrain-aligned foliage layout. Contact, page address,
   domain and revision must match. The traversal never regenerates placements.
3. Service the resource manager and call `TryCommit` between simulation ticks.
   A project host can use `RunWorldMain` or `HostConfig::Commit` for this step.
   Keep the player at the last safe position on `Pending`. Keep presenting the
   accepted generation on failure. After `Allocation` or `Budget`, free storage,
   service the manager or release readers, then poll the same ticket again.
   If `Budget` repeats, cancel the ticket and begin with less demand. The live
   cut keeps its leases until it is replaced, so give the manager a lease per
   required resource for both the live and the pending cut. Drop a `Stale`
   ticket, because a newer one has replaced it.
   After `Resource`, `Terrain` or `Foliage`, cancel the ticket, repair its
   input and begin again. Publication requires the physical meshes, retained
   collision pins, placements and required leases together.
4. Acquire a `TraversalReader` for each consumer before dispatch. On the World
   thread release it after the job, frame or GPU submission completes.
   `Collect` frees the retiring generation after the last release. A second
   retirement that would exceed the single retiring slot returns `Budget`.
   Finish readers before destroying the traversal, then close the scope.
5. Call `TrySave` on an active entity to update its game-owned mutation word.
   The next publication reflects the change. Returning after unload restores
   that value under a new handle, keyed by immutable manifest object index.
   For persistence across sessions the game owns serialization by source ID.

Set page, object, dependency and cells-per-page limits before starting.
The shared byte cap includes reserved terrain ranges, declared required
dependencies and received foliage across pending, live and retiring generations.
Shared payloads count once per generation. Decoded meshes, manifest tables,
allocator overhead and GPU storage require separate capacity planning.
Selection scans the manifest, so the small replay does not establish a
large-World selection cost.

### Replay the signed seam

With a matching installed Linux Development SDK, set `LUDUS_SDK_PREFIX` to
its prefix. Use the project's pinned Clang, CMake and Ninja on the path.
From the repository root run the standalone consumer and the headless
Editor Play check. The latter uses the checkout's prepared host tools.

```sh
(
    cd tests/sdk_consumer/world_traversal
    cmake --preset linux-clang-development
    cmake --build --preset linux-clang-development
    ctest --preset linux-clang-development -V
)
python3 scripts/python/test_world_traversal_play.py
```

Both paths prepare the fixture once before sampling. The Editor check builds a
clean copy, publishes the module, runs the project host through the Play
supervisor and checks Stop. The SDK executable uses the same route with an
explicitly stepped tick driver. See the [measurement scope](world-budgets.md#coordinated-traversal-replay).

## Distant clusters and inspection

Share bounds, selection and coordinates with the
[World Map](world-building.md#map-and-landforms). Keep the editor's overview
cache separate from activation. Zooming out to see the whole region must
not request every physical page or activate every agent.

### Publish static scenery per camera

Use `Ludus::WorldCells` and `Ludus::GraphicsRenderer` for the opt-in raster path.
Include `ludus/content/world_cells/static_clusters.h` and
`ludus/graphics/renderer/static_cluster_view.hpp`. No change to LUWCM is needed.

1. Resolve each static, opaque, noninteractive object with
   `WorldCellManifestView::TryFindObject`. Pass its object index, a stable nonzero
   picking ID and the world-space deviation of its authored mesh LOD in metres
   to `StaticClusterTree::Cook`. Include both mesh extents in the object's World
   bounds when cooking cells. Omit actors, interactive props and global objects.
   Cell residency alone says nothing about mobility.
2. Keep the tree across edits. The cook sorts owners by interleaved signed cell
   coordinates, then by manifest object index. Each cell contributes one leaf,
   including a boundary-spanning member only at its owner. Each internal node
   splits at the highest differing address bit. The cook scans the new membership
   and reuses unchanged bounds and maximum errors by cell range. A move across
   a seam invalidates both paths. `outRebuilt` counts recomputed aggregates.
   Allocation or validation failure leaves the previous tree available.
3. Fill one `StaticClusterBinding` per member in `GetMembers()` order. Keep the
   same `SceneItem::SourceId`, transform and material at both levels. Set
   `Geometry` to the full mesh and `LodGeometry` to the coarse mesh. Mark
   availability independently. A group uses one coarse instance per source.
   Compatible instances batch into indexed draws during ordinary view preparation.
   Heterogeneous groups can still require several draws. The
   [textured proxy trial](https://github.com/The-Ludus-Project/Ludus/issues/1682)
   remains separate.
4. Keep a `StaticClusterView` and empty `Snapshot` per camera. Establish an initial
   ready view before streaming. Between frames call
   `selection.Publish(renderer, tree, bindings, view, errorPixels, snapshot, report)`.
   Pass ordinary actors and props as the optional final span of scene items.
   Use the same World frame, projection and physical viewport for selection and
   `PrepareView`. Enable LOD and set `LodWidth` and `LodHeight`. With a target
   of 2 pixels and `LodHysteresis` of 0.1, split above 2.2 pixels and merge at
   or below 1.8 pixels. The projection bounds per-axis displacement using all
   eight box corners, including perspective divide. Boxes crossing the eye
   plane refine. Reference and shadow cameras require full detail.
5. A selected node replaces its entire descendant run. Each leaf can refine to
   individual full meshes. Publication requires every selected dependency and
   a spare snapshot slot. On `NotReady` or `Failed`, inspect `BlockedSource` and
   `IsCoarseBlocked`, retry the load or repair the asset, and keep drawing the
   accepted snapshot. A rejected snapshot preserves history too. Release the
   last snapshot through the renderer when retiring the camera.

Use the source ID in `ViewReport` to look up the member and its persistent
object ID in the matching manifest. Neither switching meshes nor releasing
a visual snapshot changes a collision shape, gameplay owner or physical pin.
The loader owns request generations and the supplied mesh handles. It must
discard stale completions and keep the previous manifest available for picks
until its snapshot retires.

### Check coverage and cost

Run `ludus_world_cell_cook_tests` for incremental and clean comparisons.
With native offline shader tools on Linux or macOS, build
`ludus_static_cluster_tests` and run `ctest -R ludus_static_cluster_pixels -V`.
The two cameras approach and retreat across a grove of eight trees in four
cells. The test withholds and fails dependencies in each direction, verifies
the actual draw list and compares near and far frames with full meshes.
Set `LUDUS_CLUSTER_CAPTURE` to a writable file to save four consecutive
640 × 320 RGBA8 frames in near then far order, each control followed by
its clustered view. Frame cost is median wall time through submission
completion after warmup, excluding readback. Resource counts use logical
mesh bytes and separately report reserved hierarchy and view storage.
This fixture measures the handoff. It does not qualify the
[landscape traversal budgets](world-budgets.md).

#### Eight-tree Vulkan comparison

The physical Intel UHD Graphics 620 run used a 2 px target, 10% hysteresis
and 12.5 mm maximum authored deviation. All nine runs produced identical
readbacks. Compare full meshes on the left with cluster selection on the
right. The top pair is at 1 m, the bottom pair at 2.5 m. Inspect the tips of
the branches and the spacing of all eight trunks.

![Matched near and far views of eight fir trees, full meshes beside cluster selection](../assets/renderer/static-cluster-grove.png)

| Distance | Draws, full / clustered | Maximum projected bound | Changed pixels of 204,800 | Frame time, full / clustered |
| --- | --- | --- | --- | --- |
| 1 m | 8 / 8 | 0 px | 0 | 0.215 / 0.241 ms |
| 2.5 m | 8 / 1 | 1.4304 px | 165 | 0.284 / 0.235 ms |

Each frame time is the median of nine runs of 15 measured frames after
one warmup per camera and variant. It includes snapshot creation or replacement,
view preparation, drawing, test assertions and waiting for completion. Individual
runs varied enough that the timing difference does not establish a speedup.
At 2 m on approach the coarse group held. On retreat only the inner cells
merged, giving four full draws and one instanced draw. Both views retained
their accepted coverage through pending and failed replacements.

Both variants use the same cell cook (median 74.154 µs). The hierarchy
added 2.558 µs to build and reserved 1,400 bytes, plus 1,742 bytes per
camera for selection. The full meshes occupied 13,216 logical RHI bytes.
The shared mesh added 1,100 bytes for 14,316 bytes at overlap. Both levels
stayed resident for this comparison. The figures exclude driver allocations,
shared renderer pools and caller-owned binding arrays. See the
[GPU coverage ledger](../development/gpu-coverage-ledger.md#ledger) for device coverage.

### Inspect cells (proposed)

Selecting a cell in the editor shows demand source, desired and actual
state, revision, dependency chain, resident bytes, outstanding leases and
the last error. Temporary work pins belong to the editor session. Move the
camera away, edit a boundary, undo, save and reopen. Check the resulting
package with pins released and a different load order.

## Measure the whole route

The [landscape budgets](world-budgets.md) hold the limits and the procedure.
Assign separate limits by target, backend, quality profile and resolution.
Report the actual sample spacing, view count, speed and generated, visible
and physically accessible areas. Count shared allocations once per pool.
Track simultaneous active, staging and retiring peaks, including decoder
scratch, upload queues and overlap during replacement. Record bytes read per
metre, cancelled work, time to first control, safe-entry stalls, CPU and GPU
frame percentiles and the worst frame. A sum of independent pass medians
cannot establish a frame budget.

Run the same route cold and warm, straight and diagonal, across a negative
boundary, with a turn-away, a teleport and a delayed collision page. Test
memory pressure and failed replacement. Compare cell membership, placement
keys and collision with a fully resident control on a bounded subregion.
Reject missing ground, duplicate activation, mixed required revisions or
a lost save mutation even if timing targets pass.
