# Building an inhabited World

**Proposed editor workflow and architecture.** An artist wants two villages
in a wooded valley, a river crossing and an abandoned mill. The walk to
the mill should remain possible in winter. Those intentions give the
generator something to preserve as the land changes. This page defines
the work after and alongside [landscape creation](open-world.md). The
new controls and the complete valley trial are planned under
[the outdoor World design](https://github.com/The-Ludus-Project/Ludus/issues/3452).

## From a brief to a walkable place

Use the sequence below for a first pass. An existing landscape can begin at
any applicable row. A wilderness can skip settlements. A small level can use
hand-authored regions and stay entirely resident.

| Step | What the artist decides | What to inspect before accepting |
| --- | --- | --- |
| 1. Start | Choose a blank World, seeded preset, heightmap, geographic source or a copy of a saved World. Choose extent and target. | Confirm scale, orientation, asset bindings, cost and a safe starting point. Give a copy its own World identity and remap local references. |
| 2. Shape | Sketch a range, protect a saddle and lower the valley floor. | Inspect the outline from the map and the skyline from the proposed trail. |
| 3. Route water | Mark the outlet, set the lake level and protect a future crossing. | Follow flow through the full catchment. Check banks and dry areas after carving. |
| 4. Set climate | Choose regional conditions, season and prevailing wind. | Inspect temperature, exposure and moisture at the valley floor and pass. Mark assumptions and gaps in source data. |
| 5. Assign biomes | Accept a first classification, then widen a meadow. | Inspect competing rules at transitions and retain an authored treeline. |
| 6. Dress the ground | Select geology and adjust cliff and scree coverage. | Compare ground and vista views. Check contact, material seams and physical surface IDs. |
| 7. Grow stands | Choose the forest mix, age distribution, openings and deadwood. | Inspect the canopy from above and understory from the trail. |
| 8. Connect places | Reserve settlement access points, propose routes and lay out parcels. | Walk the graded junctions, bridge approaches and entrances after construction. |
| 9. Add history | Mark the mill abandoned and protect its entrance. | Compare the occupied and weathered versions. Check the passage through debris. |
| 10. Add life | Place refuges, assign activity periods and audition ambience. | Inspect a fixed route at two times and in two seasons. |
| 11. Refine | Move a crossing, lock a landmark and regenerate the affected area. | Compare retained, restored and displaced objects. Resolve conflicts before applying. |
| 12. Verify | Run the access audit, play the route and export. | Replay on the target profile and compare the packaged scene with the accepted World. |

## Map and landforms

The World Map [WB01](https://github.com/The-Ludus-Project/Ludus/issues/3482) is a scaled plan view of the same document. Map,
3D and walking views share stable selections, named areas and revision
identity. Each keeps its camera. Entering a walk validates a temporary
inspection position without moving the game's spawn. On return restore
the previous extent and selection. A designer can select a bridge pier
on the map, move it in 3D and undo from either authoring view.

Display orientation, metres, scale and a legend with units. At low zoom,
use bounded summaries tagged with the source revision. Mark missing and
stale regions distinctly. Resolve picks and edits against canonical
sources before committing. A visible summary cannot certify a walkable
surface. Layer visibility changes the view. Exclusion changes generation.
Keep work pins and streaming counters in the
[cell inspector](world-partition.md#distant-clusters-and-inspection).

Landform guides [WB02](https://github.com/The-Ludus-Project/Ludus/issues/3483) are ordered paths or closed areas with stable IDs,
width, relief in metres, falloff, seed and protected intervals. Derive a
height contribution over a bounded footprint. Preserve the original DEM
or generated base and subsequent sculpt strokes. Moving a guide invalidates
both footprints and any affected drainage domain. The
[landform kernel](../modules/content/terrain.md#landform-guides) and the
[Terrain panel's guide tools](../development/editor-workspace.md#lay-out-landforms)
implement this for the bounded World terrain. The
[silhouette trial](https://github.com/The-Ludus-Project/Ludus/issues/1958)
owns the separate camera-aligned stroke.

Use the [environment evaluation order](environment-generation.md#order-of-evaluation)
for hydrology, climate defaults, biome classification and surfaces.
A forest stand [WB03](https://github.com/The-Ludus-Project/Ludus/issues/3484) maps species and age classes to available variants,
then reserves gaps and canopy space before placing understory and deadwood.
Report realized density and age mix after exclusions. Explain a shortfall
through unavailable variants or competition. Keep a sparse clearing
when a requested count cannot fit safely.

## Routes and settlements

Make routing and construction two decisions. The designer can start with
two manually placed village gates. A settlement can also expose an access
point before it has a single building.

1. **Plan the network** [WB04](https://github.com/The-Ludus-Project/Ludus/issues/3485). Choose road or trail profiles with width,
   grade, turn radius, permitted crossings and protected areas. Solve for
   connected edges between named anchors using the accepted terrain and
   water. Explain detours with distance, climb, cut and fill estimates and
   crossing cost. Give the artist spline controls and junction locks.
   Report when the search budget runs out separately from a known conflict.
   The Terrain panel does this with
   [planned roads and trails](../development/editor-workspace.md#plan-roads-and-trails)
   on one terrain, over the kernel described in
   [roads and trails](../modules/content/terrain.md#roads-and-trails). Every
   crossing stays an unverified proposal until step 3 builds it.
2. **Allocate land** [WB06](https://github.com/The-Ludus-Project/Ludus/issues/3487). Reserve public access, street frontage, farm
   plots, setbacks and landmarks before fitting lots. Bind an entrance
   and style to each occupied lot. Hand building envelopes and interiors to
   [modular planning](https://github.com/The-Ludus-Project/Ludus/issues/1204).
   A parcel touching a street may still have an inaccessible doorway.
3. **Build the route** [WB05](https://github.com/The-Ludus-Project/Ludus/issues/3486). Use accepted edge and junction IDs to own
   reversible grading, bank and planting exclusions, surface layers and
   crossing placements. Preserve the riverbed under a span. The
   [corridor](https://github.com/The-Ludus-Project/Ludus/issues/2503) and
   [bridge](https://github.com/The-Ludus-Project/Ludus/issues/2513) trials
   evaluate individual tools. Hand-fitted components remain valid.
4. **Check the result.** Recompute final drainage after grading. Validate
   slopes, water clearances, deck contact, approaches, entrance paths and
   protected sites against the resulting surface. A failed check identifies
   the relevant edge and constraint. Offer an alternate crossing or return
   to the draft. Never silently move a pinned settlement to make a route fit.

For a moved bridge, remove its old contributions and restore eligible
vegetation. Preserve an artist's clearing and the mill's protected doorway.
Rebuild the changed branch and any dependent outlets, then retest connections
to the unchanged network. The [regional execution work](https://github.com/The-Ludus-Project/Ludus/issues/1207)
retains responsibility for loading-order independence and boundary agreement.

## History and living systems

Keep three kinds of time distinct. An artist can compare the same February
morning before and after abandonment without advancing a saved game.

| Time | Authority | Example |
| --- | --- | --- |
| Authored history [WB07](https://github.com/The-Ludus-Project/Ludus/issues/3488) | Ordered events in the generation recipe | Thirty-five years of disuse select worn materials and propose debris and regrowth. |
| Environmental preview [WB11](https://github.com/The-Ludus-Project/Ludus/issues/3492) | Disposable preview state with a selected tick, season and weather | Compare a clear morning and storm from the mill door. |
| Running session | Fixed ticks and saved game state | An animal changes refuge while the player explores. |

**History.** Store stable event and target IDs, footprint, order, elapsed
years, severity, seed and variant bindings. Replay from the clean baseline
or a compatible checkpoint. An event can propose changes to several layers.
Show cosmetic, terrain and access changes separately. Preserve hard
constraints and require explicit review for destructive changes. Removing
an earlier flood replays later events once. A missing mill creates an
unresolved target. Never transfer its history to the nearest building.
The [regrowth study](https://github.com/The-Ludus-Project/Ludus/issues/2605)
tests an optional process. Authored age variants work without ecological
simulation.

**Wildlife.** A species profile scores habitat and proposes refuges, feeding
sites and seasonal corridors with caps and exclusions
([implemented as WB08](environment-generation.md#wildlife-habitat-and-corridors-wb08-implemented)). Physical
movement still needs collision checks. The [agent loop](gameplay-foundations.md#real-time-agent-simulation)
[WB09](https://github.com/The-Ludus-Project/Ludus/issues/3490) schedules activity, tracks identities and handles blocked movement.
A second camera cannot spawn a second population. Restore membership and
progress after suspension and save/load. Projects decide what an encounter
means to a player.

**Sound.** Regional bindings [WB10](https://github.com/The-Ludus-Project/Ludus/issues/3491) turn weights, shelter and distance to
water into editable zones. Resolve an explicit listener, priority, overlap
and fade policy. Inspect contributions while walking from the forest to
the mill. Use [World audio ownership](audio-authoring.md#world-and-session-integration)
for voice admission and lifetime. An existing
[session ambience cue](https://github.com/The-Ludus-Project/Ludus/issues/2836)
can continue independently across Worlds.

**Comparison.** Hold viewpoint, route and baseline revision constant. Save
the preview calendar, region, tick and overrides. Replay accumulated effects
such as snow from a compatible state, or label them unavailable. Reset restores
the previous presentation. Making the preview the starting state is a
separate undoable edit. A transient storm never recooks the forest. The
[Compare tab](../modules/gameplay/weather.md#compare-seasons-and-weather)
implements this for calendar, weather and clouds; wet surfaces, snow and
seasonal foliage are listed there as not simulated.

## Validation and release

Run an editor or headless audit [WB12](https://github.com/The-Ludus-Project/Ludus/issues/3493) on a named revision and declared
player profile. Bind required start and end points, slope, step, clearance
and tolerances. Include a safe control and deliberately broken cases.
Inspect terrain seams, floating roots, water intersections, blocked
approaches and conflicting footprints. Test paths with authoritative
collision. Report verified, failed and unverified coverage separately.
An unloaded cell or exhausted search budget cannot establish disconnection.

Each finding carries its check ID, source IDs, revision, location,
measurement, limit and suggested repair. Select it in the map or viewport,
edit its owner, then recheck the affected scope. Retain the previous
accepted World on failure. Compare the resulting report with a clean run.

On a streamed route [WB13](https://github.com/The-Ludus-Project/Ludus/issues/3494), join [measured costs](world-partition.md#measure-the-whole-route)
to the contributing sources. Preview one scoped change against the same
camera, speed and hardware. Compare frame tails, peak bytes, visible loss
and physical invariants. Report an ineffective change. Require explicit
confirmation with **Cancel** as default for any loss of authored detail.

### The inhabited valley trial

A portable kit [WB14](https://github.com/The-Ludus-Project/Ludus/issues/3495) supplies compatible streets, crossings, building
modules, farm elements, landmarks, worn variants and credits alongside
the [natural packs](open-world.md#portable-packs-and-presets). Keep style
and place names in project data. Validate connector dimensions, grade,
collision and redistribution on a clean installation.

For the end-to-end trial [WB15](https://github.com/The-Ludus-Project/Ludus/issues/3496), give a creator the valley brief above
and installed content. Observe where they need coaching or external tools.
Move the crossing after dressing the valley. Repair one seeded obstruction,
reopen and export. Compare stable placements, access, habitat and sound
along the same walk. Repeat with different art or geography and disable
optional systems in a control. Record stage times, repairs and failures.

Use a resident scene for this authoring trial. Keep the
[large traversal, first-control timing and art workflow comparisons](open-world.md#qualification)
as independent tests. A complete authoring journey does not establish
a supported streaming scale.
