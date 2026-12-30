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
   The Terrain panel can [lay out a settlement](../development/editor-workspace.md#lay-out-a-settlement)
   at a route anchor. It reserves a straight street and two districts and
   checks the walk from each front yard into a modular two-room house.
   The proposal stops before grading and placement in the playable World.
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
[WB09](#fixed-tick-wildlife-wb09-implemented) schedules activity, tracks identities and handles blocked movement.
A second camera cannot spawn a second population. Restore membership and
progress after suspension and save/load. Projects decide what an encounter
means to a player.

**Sound.** Ambience zones [WB10](https://github.com/The-Ludus-Project/Ludus/issues/3491) turn biome weights, distance to
water and shelter boxes into editable regions with a cue. See
[Spatial ambience zones](#spatial-ambience-zones-wb10-implemented). An existing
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

### Fixed-tick wildlife (WB09, implemented)

Link `Ludus::GameplayWildlife` and include
`<ludus/gameplay/wildlife/population.h>`. One simulation thread owns a
`gameplay::wildlife::Population` for a region. A habitat recipe on disk
does not opt a project into simulation. The game chooses which plans to
run and how to display the animals.

1. Keep the [habitat plan](environment-generation.md#wildlife-habitat-and-corridors-wb08-implemented)
   alive. Supply a `PopulationPolicy` per entry of `plan.GetSpecies()` in ID
   order. Set the desired counts in spring, summer, autumn and winter order,
   the number of movement updates per edge and whether this species is nocturnal.
2. For a [generated climate](environment-generation.md#seasonal-climates-eg5-implemented)
   copy its `StartSeason` and `SeasonTicks` into `RegionalCalendar`. Map each
   climate season in profile order to a `BiomeSeason`. A profile called Dry
   and Wet needs an explicit mapping just as a four-season profile does.
   Set the day length and daylight duration in fixed ticks from dawn at
   tick zero. Weather overrides and rendered sun angles leave this calendar alone.
3. Call `TryStart(plan, calendar, policies, completedTick)`. Start at the
   mounted weather tick. For first-person Play, bind the population to
   `PlayerSimulation::WildlifeOrNull`, a sweep to `CanTraverseOrNull`, its
   borrowed context to `WildlifeContextOrNull` and the query limit to
   `WildlifeBudget` before `Start`. The [fixed simulation phase](frame-update.md)
   advances wildlife once after weather and before presentation. A standalone
   game calls `TryAdvance` for each consecutive completed tick instead.
4. The sweep checks placement with a zero translation and each subsequent
   segment with the animal's body. The game resolves ground height from
   World X/Z metres. Reject an obstruction or missing collision data to
   keep the last position. The next eligible update retries. Sample
   `GetMembers()` from as many views as needed between ticks.

A refuge key and ordinal identify an animal. The roster reserves the peak
requested count in plan order, clipped by reachable refuge capacity,
connected group limits and the species maximum. Reduce the desired counts
if more than 64 identities remain. A lower seasonal count suspends the
higher ordinals. A zero query budget still applies these caps. Admission
and movement share a round-robin cursor. Deferred animals hold their
position without accumulating movement debt. `GetTrace()` reports active
animals, queries and deferrals. `GetReservedBytes()` excludes the borrowed
plan and game-owned collision data.

An active animal follows the first resolved corridor from its refuge for
the current season in plan order. Each step uses a native waypoint action.
An alternate follows the planner's detour. An unresolved corridor, even
one retaining a route for inspection, cannot move an animal. Travellers
reserve destination capacity and retrace the same path home when the
season changes. This model covers excursions from a refuge. It does not
chain migrations or simulate reproduction.

Use `TrySetRetired` when unloading and returning. A returning animal must
pass placement again. `TryClaimEncounter` succeeds once per identity in a
session. Save game effects together with the bytes from `TrySave`. On load,
start the same plan and policies, restore the collision world and call
`TryRestore` before resuming at the saved tick. The checkpoint preserves
membership, progress, deferral order and claims. A changed plan or calendar
requires a fresh start. Restart explicitly with `TryStart`.

The `ludus_wildlife_play` test follows deer and foxes through day, night,
a blocked crossing and winter. The native SDK consumer
`ludus_sdk_wildlife_player` runs the same inputs directly against the
installed component. Their per-tick checkpoint digests exclude timing.

### Spatial ambience zones (WB10, implemented)

An ambience zone says where one looping cue is heard, how loud, and when. The
Editor generates zones from a terrain, a prepared World carries them, and the
player mixes them for one listener. The World's own loop, set with
[World Ambience](playable-world-workflow.md#add-looping-ambience-to-native-play),
plays everywhere beside them.

#### Author zones

1. Open **Environment > Ambience Zones…** in a World with terrain. Choose the
   terrain and a biome recipe (`.biomerecipe.json`), and whether its rivers and
   lakes are heard. **Generate** makes one zone for each biome that covers
   ground and one for the water.
2. Select each zone and choose a cue: a looping stereo music ID from
   [Audio content](../examples/audio-content.md#composer-workflow). A zone without
   a cue is listed as a problem and Play leaves it out. Select a problem to reach
   the zone that needs the repair.
3. Select a building before opening the dialog and press **Add Shelter**. The
   shelter is a silent box that quiets the outside. Give it a cue for a room tone.
4. Walk the route forward and back. Press **OK**, save the World and start Play.

| Field | Effect |
| --- | --- |
| Priority | A higher zone covers lower ones. Equal zones share the listener by coverage. |
| Heard from outside | Share of lower priorities that still passes through this zone. |
| Fade | Shortest time for a complete change, from 20 ms to 60 s. |
| Silent | Covers lower priorities without a cue. |
| Only at some hours | Local solar hours, with a fade centred on each boundary. |
| Follows the weather | Rain and snow in mm/h of water, or wind in m/s. Swap the two values to fade out instead. |

Changing a field of a generated zone marks that field as yours, and later
generations keep it. **Use Generated Values** gives the zone back. A generated
zone that you remove stays removed until you choose **Bring back zones I
removed**. Generate never changes a zone you added. Every edit from the dialog
is one undo step.

Generation reads the water of the terrain itself. For any other water, add a box
zone. The terrain needs a rotation of 0° and positive scale. Biomes that depend
on climate use the World's climate at the start of Play. A World holds at most
32 zones and 16 cues.

#### Walk and listen

The route has one point per line and is walked at a fixed speed without audio,
so equal inputs give equal results. The dialog shows:

- the gain of each cue along the route;
- the selected listener's position, and for each zone there its coverage, time and
  weather levels, share and cue gain;
- each change of the loudest cue, with its distance and length. The length spans
  the tenth to ninety percent of the change;
- the most voices held, the cue that waited for a voice, and the largest
  difference between walking forward and back.

**Listen** plays the zones at the listener through the player's own adapter. It is
available on Linux and macOS.

#### How zones mix

Shares are powers and a cue's gain is the square root of its share, so a crossfade
between two unrelated loops keeps its loudness. Zones of one priority never add up
to more than one full zone, and a higher zone covers those below it. Only **Heard
from outside** adds lower zones on top, by the share you set. Zones that bind the
same cue share one voice.

The audio system streams four voices. The World loop uses one and zones share
three. A louder waiting cue takes the voice of a playing one only when it is
1.25 times louder, and the change is recorded. A cue that falls silent keeps its
voice for five seconds, so turning back continues the loop. Pause fades the zones
out and holds their voices. A World restart starts them again from tick zero.

A cue that cannot be played stays silent and is logged once with its zone. Preparing
a World refuses a missing or incompatible cue and names the zone and the cue. A
zone may not play the cue of the World loop, which would sound twice.

The listener is the player's head. The Editor camera, a debug camera and view
effects do not move it.

#### Compare Play with an exported app

[`--verify-walk`](playable-world-workflow.md#walk-a-route-without-a-participant)
saves `result/ambience.json` beside `walk.json` in a World with zones. Walk the
same plan in Editor Play's prepared World and in the app, then compare:

```sh
python3 scripts/python/compare_ambience.py play/ambience.json app/ambience.json
```

The first line reports decisions: cue identities, events, accepted gains and voice
counts. Separate lines report what each audio device did: starvation, ended loops,
clipping and errors. A discontinuity you hear without a decision difference comes
from the device or the recording.

#### Status and limits

`Ludus::ContentAmbience` owns the zone document, `Ludus::ProceduralAmbience`
generation, and `Ludus::GameplayAmbience` the mix and the route. The first-person
player's frame loop supplies the listener and the elapsed simulation ticks. Zones
are stored in the World's `ambienceZones` member and in version 14 snapshots.

Tests cover the generated valley, both walking directions, overlap, silence, missing
cues, pause, restart, voice pressure and equal decisions from a prepared World and
its packaged copy, all with the offline audio mixer. The windowed player builds on
macOS only, so walking the windowed app and an exported app with a real device is
recorded on [WB10](https://github.com/The-Ludus-Project/Ludus/issues/3491) until it
has run. The Editor does not draw zones in the viewport.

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

The portable [village kit](../development/village-construction-kit.md)
([WB14, implemented](open-world.md#construction-kits-wb14-implemented)) supplies compatible streets, crossings, building
modules, farm elements, landmarks, worn variants and credits alongside
the [natural packs](open-world.md#portable-packs-and-presets). Keep style
and place names in project data. Connector dimensions, grade, collision and
redistribution are validated on a clean installation.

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
