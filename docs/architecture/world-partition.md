# Partitioning and streaming an outdoor World

**Proposed integration contract.** A resident scene and a partitioned World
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

Keep the index replaceable. Terrain pages, foliage pages, gameplay cells,
draw clusters and file chunks can have different extents. Intersect their
bounds and deduplicate dependency IDs. Record oversized inseparable groups
and the members that require splitting or explicit global residency. Use
the [residency comparison](https://github.com/The-Ludus-Project/Ludus/issues/1929)
to choose demand footprints before committing a layout to a storage format.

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
