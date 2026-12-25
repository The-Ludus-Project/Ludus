# Partitioning and streaming an outdoor World

**Integration contract.** The [cell cook](#cook-a-world-into-cells) and its
[manifest](#cooked-cell-manifest) are implemented. Loading, distant clusters
and viewport inspection are proposed. A resident scene and a partitioned World
share source identities, cooked terrain, physical queries and save semantics.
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
| Atmosphere, directional light, GI Probe Volume, terrain, analytic plane or half-plane, First Person Player, entity without a position | World-wide. They describe the whole World or have no bounded location. Terrain streams through its own pages. |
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

## Distant clusters and inspection

Share bounds, selection and coordinates with the
[World Map](world-building.md#map-and-landforms). Keep the editor's overview
cache separate from activation. Zooming out to see the whole region must
not request every physical page or activate every agent.

Cook conservative bounds, source membership, error estimates and replacement
dependencies for static clusters. Keep dynamic actors and interactive state
outside combined geometry. Choose the representation per view using projected
error and hysteresis. Replace a parent only when the complete required child
set is ready for that view. Coarsen under the same coverage rule. Picking
resolves to source IDs or requests local detail. Collision never follows a
visual transition. Invalidate the affected ancestor chain on an edit and check
against a clean cook. A [textured proxy trial](https://github.com/The-Ludus-Project/Ludus/issues/1682)
may inform the representation independently.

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
