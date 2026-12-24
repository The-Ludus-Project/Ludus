# From an empty project to a playable landscape

**Proposed architecture and delivery plan.** [OW0](https://github.com/The-Ludus-Project/Ludus/issues/3452) owns this design.
The [World editor](../development/editor-workspace.md#s4-scene-authoring)
already previews seeded hills and ridges, imports small heightmaps and
supports sculpting. The [static terrain renderer](../modules/graphics/terrain.md)
draws fixed, resident patches. [Foliage cooking](foliage.md#terrain-cook) and
[regional weather](../modules/gameplay/weather.md) supply individual products.
The creation flow, coordinated regeneration and streamed scales below are
targets. A test of one subsystem qualifies only that subsystem.

For the complete [world-building workflow](world-building.md), follow a
valley from the first map sketch to connected settlements, authored history,
wildlife, ambience and a verified walk. Those layers are optional in both
resident and streamed projects.

## Creation and content

A creator starts with **Landscape** for a scene that fits in memory.
**Open World** adds streaming on a qualified profile. Both create editable
Worlds. The same operation can add terrain to an existing project without
replacing its controller, starting World or unrelated entities. An empty
project and independent terrain, foliage and sky tools remain available.

1. **Choose a starting point.** New Project uses the
   [playable starter](playable-world-workflow.md#start-a-first-person-project)
   to supply controls, collision and a starting World. The landscape template
   [LA0](https://github.com/The-Ludus-Project/Ludus/issues/3471) supplies a usable default without a graph, scripts, network access
   or imported art. The guided dialog [LA1](https://github.com/The-Ludus-Project/Ludus/issues/3472) is optional. Both paths call the
   same recipe and project setup operations.
2. **Describe the place.** Choose a pack, size in metres, relief, season
   and target. Show the seed and allow another draw or a return to the
   previous seed. Offer sample spacing, regional climate, lighting, time,
   water, vegetation and streaming ranges as refinements. Disabling a
   system removes its optional products and identifies dependent rules
   that still require it.
3. **Check the cost.** Show footprint, sample counts, estimated cook time,
   active and peak memory and the assumptions behind each estimate. Label
   unknown costs. If a profile cannot fit, show the limiting resource and
   preview a smaller extent or coarser spacing. Require an explicit choice
   before changing the source. Keep unsupported profiles visible with the
   reason. Never silently reduce physical resolution.
4. **Preview and accept.** Frame an empty scene. In an existing scene keep
   the camera and offer to frame the draft. Compare ground and horizon views
   at matching poses. Distinguish a sample region from a complete cook.
   Cancel discards the candidate. Accept publishes one undoable World edit.
   New Project stages the project until setup and validation succeed.
5. **Walk and refine.** Test spawn candidates against the canonical ground,
   slope, headroom, water and reserved footprints. Select a safe default
   deterministically and show it. If all fail, highlight the failing
   constraints and let the creator move the marker or clear the obstruction.
   Preserve authored spawns. Use the existing [Play flow](playable-world-workflow.md)
   and [Release packaging](game-packaging-publishing.md) for the same accepted
   World. A clean exported player needs neither editor tools nor source data.

**Geographic input** [LA3](https://github.com/The-Ludus-Project/Ludus/issues/3474) replaces the elevation source at step two.
[Regional DTM import](https://github.com/The-Ludus-Project/Ludus/issues/3068)
owns decoding and resolution. Show source bounds, missing samples, units,
horizontal coordinate reference system, vertical datum and offset, axis
orientation and the map-to-World transform. Round-trip surveyed control
points in metres. Keep missing data explicit until cropped, filled by an
accepted rule or represented by a hole. Preserve attribution and source
restrictions. Geographic data never chooses a game, region or species library
implicitly.

### Portable packs and presets

A **pack** [LA4](https://github.com/The-Ludus-Project/Ludus/issues/3468) supplies versioned dependencies. A **preset** [LA6](https://github.com/The-Ludus-Project/Ludus/issues/3470) selects
those dependencies and parameter values. A **World** owns its recipe,
overrides and accepted revision. Save stable resource IDs, required versions,
digests, relative bindings, compatible profiles and source credits. Resolve
the dependency closure offline. Bundle the reachable runtime assets and
required notices. Report a missing variant or a distribution restriction at
the binding before publication.

| Built-in pack [LA5](https://github.com/The-Ludus-Project/Ludus/issues/3469) | Starting composition | What a creator can replace |
| --- | --- | --- |
| Temperate | Woodland, meadow, river banks and clearings | Species, density and bank materials |
| Desert | Sparse shrubs, exposed strata, talus and long sight lines | Rock library, weather and ground colour |
| Alpine | Limestone, scree, treeline and winter ground | Elevation source, snowline and regional species |

A project can replace a palette without forking the generator. Pin a shared
preset to its resolved versions. Preview an upgrade, show removed IDs and
offer explicit remapping. Cancellation leaves the old project usable.
Validate a pack by moving it to a second clean installation, overriding one
binding and checking that the original project still resolves unchanged.

## Generation and overrides

The [environment generation contract](environment-generation.md) joins the
existing cooks. These examples show where to change a result.

| Creator action | Owner and delivery |
| --- | --- |
| Start with regional variation instead of painting each layer | Shared fields [EG0](https://github.com/The-Ludus-Project/Ludus/issues/3458), biome assets [EG1](https://github.com/The-Ludus-Project/Ludus/issues/3459) and automatic classification [EG2](https://github.com/The-Ludus-Project/Ludus/issues/3460) |
| Populate slopes and valleys | Material, foliage and rock composition [EG3](https://github.com/The-Ludus-Project/Ludus/issues/3461), water and bank constraints [EG4](https://github.com/The-Ludus-Project/Ludus/issues/3462) |
| Choose a season and inspect the weather | [Generated seasonal climates](../modules/gameplay/weather.md#generate-a-seasonal-climate) ([EG5](https://github.com/The-Ludus-Project/Ludus/issues/3463)) and winter surface response [EG9](https://github.com/The-Ludus-Project/Ludus/issues/3467) |
| Change the terrain under a hand-edited clearing | Coordinated regeneration [EG6](https://github.com/The-Ludus-Project/Ludus/issues/3464) and an inspectable preview [EG8](https://github.com/The-Ludus-Project/Ludus/issues/3466) |
| Reuse a custom rule or refine a single area | Recipe graph [EG7](https://github.com/The-Ludus-Project/Ludus/issues/3465) and integrated viewport editing [LA2](https://github.com/The-Ludus-Project/Ludus/issues/3473) |

In the viewport keep the current camera, selected area and undo history when
switching among sculpt, materials, foliage, water and environment controls.
Make the same operations available with Properties hidden. Picking a point
shows field samples, winning rules, exclusions and author corrections.
A weather preview can change lighting and surface response without replanting
the forest. Projects own route design, survival costs, characters and story.
They may consume habitat masks or ambient zones without embedding those
policies in the generator.

## Streaming and scale

Measure the combined workload [OW1](https://github.com/The-Ludus-Project/Ludus/issues/3453) before assigning a supported size.
The [landscape budgets](world-budgets.md) pin the reference workloads, the
budget table and the measurement procedure.
The [partition contract](world-partition.md) separates automatic
[cell cooking](world-partition.md#cook-a-world-into-cells) [OW2](https://github.com/The-Ludus-Project/Ludus/issues/3454), coordinated loading [OW3](https://github.com/The-Ludus-Project/Ludus/issues/3455), distant static clusters [OW4](https://github.com/The-Ludus-Project/Ludus/issues/3456) and
viewport inspection [OW5](https://github.com/The-Ludus-Project/Ludus/issues/3457). A resident project skips spatial scheduling.
World size alone cannot select the policy. Sample density, dependency size,
travel speed and required views all affect demand.

The [terrain delivery gates](terrain.md#performance-and-delivery-gates),
[foliage plan](foliage.md), [resource streaming](https://github.com/The-Ludus-Project/Ludus/issues/1278)
and [regional execution](https://github.com/The-Ludus-Project/Ludus/issues/1207)
retain their own acceptance. Track prerequisites in the
[Ludus Kanban](https://github.com/orgs/The-Ludus-Project/projects/1).
A creator can use the resident path before the streamed path qualifies.
The visual graph, winter effects and geographic imports are independent
extensions to the basic creation journey.

For a massive World, [measure the effect of planetary curvature](planetary-terrain.md#when-to-use-curvature)
only when a named route or view has an accuracy requirement. Keep the
planar path for ordinary scenes and the large streaming trials. A curved
region, a survey ellipsoid and whole-body coverage have independent
qualification decisions.

## Delivery order

Three tasks can start independently. Measure combined budgets, define
field sampling and define biome assets. The latter two enable automatic
classification. Pack resolution can proceed as soon as biome bindings are
defined. Keep the existing [terrain paint](https://github.com/The-Ludus-Project/Ludus/issues/1201),
[initial material rules](https://github.com/The-Ludus-Project/Ludus/issues/3067)
and [foliage authoring](https://github.com/The-Ludus-Project/Ludus/issues/1696)
as the producers for the first jointly populated landscape.

Prove creation and export on the resident scene first. In parallel, cook
cell ownership and build distant representations. Join those paths when
[terrain and collision streaming](https://github.com/The-Ludus-Project/Ludus/issues/1202)
and [foliage streaming](https://github.com/The-Ludus-Project/Ludus/issues/1701)
can supply the same committed region. A large static background cannot
substitute for that traversal.

[Landscape detail](https://github.com/The-Ludus-Project/Ludus/issues/3579)
extends this sequence along three paths. Each uses accepted terrain data
and preserves the artist's corrections.

| Path | Delivery and decision |
| --- | --- |
| Optional Earth guidance | Register [imagery and land cover](environment-generation.md#geographic-evidence) against the regional terrain and shared fields. [Inference](environment-generation.md#using-evidence-in-biome-rules) refines the first generated composition. Procedural Worlds run without either step. |
| Geological detail | After EG3, fit [connected cliffs](environment-generation.md#cliffs-and-strata), then use their ledges to [distribute debris](environment-generation.md#talus-and-ground-detail). Keep a coarse height source usable throughout. |
| World rendering | Combine painted layers and the projection trial in the [layered raster path](terrain.md#layered-materials-in-world). Test materials independently of placement. |

The [terrain detail trial](#terrain-detail-trial) combines the last two paths
with OV5. Evaluate imagery separately so an unavailable source never blocks
the unassisted trial.

## Qualification

Use fixed project revisions, pack digests, seeds, device and backend records,
camera poses, routes and cold and warm runs. Record proposed limits before
the trial. Publish failures as well as successful measurements. Treat each
backend and capability separately under the
[GPU coverage ledger](../development/gpu-coverage-ledger.md).

| Trial | Decision and evidence |
| --- | --- |
| Resident [OV0](https://github.com/The-Ludus-Project/Ludus/issues/3475) | From a clean installation make a 1 × 1 km temperate scene. Walk across seams, save, reopen and export offline. Compare ground, lighting and placement probes with streaming disabled. |
| Streamed [OV1](https://github.com/The-Ludus-Project/Ludus/issues/3476) | Generate a traversable 16 × 16 km World. Cross cells, reverse and teleport in Play and an installed SDK build. Measure time to first control separately from background completion. |
| Stress [OV2](https://github.com/The-Ludus-Project/Ludus/issues/3477) | Traverse 64 × 64 km of sparse desert. Compare precision, stalls and residency with a matched smaller region. Report the first limit and safe response. Larger extents remain exploratory. |
| First-time creator [OV3](https://github.com/The-Ludus-Project/Ludus/issues/3478) | Observe at least three uncoached creators from New Project through controlled movement in the 16 km case. Test a 15-minute target including waits. Record assistance, failures and per-person times. Measure export separately. |
| Artist [OV4](https://github.com/The-Ludus-Project/Ludus/issues/3479) | Compare manual and generated starts at matched quality. Alternate task order. Measure time, edits, repairs, lost overrides and seam defects after changing a path and sharing a preset. |
| Geographic [OV5](https://github.com/The-Ludus-Project/Ludus/issues/3480) | Use Lagazuoi and an unrelated licensed crop through the same installed tools. Compare map controls, ground and vista views, protected corridors and collision. Game adoption stays with [Dolomites terrain](https://github.com/The-Ludus-Project/Dolomites-Survival/issues/16) and [landscape](https://github.com/The-Ludus-Project/Dolomites-Survival/issues/32). |

A playable foreground surrounded by a static vista qualifies only its
walkable area. Record the generated, visible and traversable extents
separately. Publish the usable profile only after measuring the complete
route and verifying the exported game.

### Terrain detail trial

[OV6](https://github.com/The-Ludus-Project/Ludus/issues/3585) extends OV5 with
a proposed visual acceptance test. Use Lagazuoi and the unrelated OV5 crop.
For each, pin a surveyed height revision, route, season, pack, seed and
licensed reference views. Record what the survey resolves and label added
geology as interpretation. Assess geographic agreement separately from
the plausibility of individual rocks.

Capture the baked baseline, layered materials alone, then connected formations
and finally debris. Hold the survey, camera, sun, exposure, viewport resolution
and render profile fixed. Repeat the final pass with optional geographic
guidance enabled when available. Retain the imagery-free result and report
untested variants. Compare one artist correction before and after a terrain
edit, undo, save and reopen.

| Camera path and suggested subject distance | Inspect | Reject the run for |
| --- | --- | --- |
| Trail walk, 1–5 m | Ground contact, grain scale, protected paths and painted edges | Floating stones, repeated visible tile seams, lost corrections or blocked passage |
| Traverse the cliff foot, 20–100 m | Bedding, fracture orientation, scree below ledges and silhouette | Broken beds across a patch, stretched cliff detail or debris above its source |
| Ridge approach, 0.5–2 km | Outcrop handoff, shadow continuity and vegetation density | Double draws, missing clusters or visible jumps on approach or reversal |
| Panorama, 5 km and beyond where available | Skyline landmarks and regional colour transitions | Unapproved skyline drift, abrupt source boundaries or obvious repeated bands |

These ranges choose views, never LOD switches. Include a tile crossing and
a continuous approach and retreat through actual transitions. Record the
live World viewport, Play and a clean installed player. Save matched stills,
motion and albedo, normal, roughness and depth probes. Use the same authored
lighting and disable editor overlays for comparison. Check route clearance
against collision independently of the rendered mesh.

Before capture, publish per-fixture contact and phase tolerances, allowed
skyline error in pixels at marked landmarks, transition tolerances, hardware
and frame and memory budgets. For appearance, have an artist review shuffled
pairs against the reference for rock scale, repetition and geological fit.
Record pass or failure and annotate defects by pose and region. Require all
mandatory views to pass individually. Reject a failed clearance, lost edit
or budget overrun even if the panorama improves.

Report cold and warm CPU and GPU p95, peak resident and upload bytes, visible
instances and draws by stage and view. Separate preparation cost from steady
rendering. Follow the [GPU coverage ledger](../development/gpu-coverage-ledger.md)
per backend and capability. Link failures and gaps to follow-ups. Keep
[game adoption](https://github.com/The-Ludus-Project/Dolomites-Survival/issues/32)
separate from the engine trial.
