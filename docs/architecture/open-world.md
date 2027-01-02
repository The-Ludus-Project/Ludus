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

A **pack** ([LA4, implemented](#environment-packs-la4-implemented)) supplies versioned dependencies. A **preset** ([LA6](#share-an-environment-preset)) selects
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

### Environment packs (LA4, implemented)

`Ludus::EnvironmentPack` (`ludus/content/environment_pack/`) resolves versioned
packs without the network and installs the content a project binds. Installed
files are ordinary project content: a clone, a game build and the player need
neither the pack library nor this module.

#### Use packs in a project

1. Choose **Tools → Environment Packs…** with the project open. The dialog
   opens the library that ships with the project's engine. **Add library
   folder…** opens another folder that holds `environment.packs.json`.
2. Pick the **Target profile** and check the packs to use. A checked pack
   requires its newest available version or a later compatible one. Selecting a
   pack in the list shows its profiles, dependencies, credits and licences.
3. Choose **Check**. It resolves the selection, verifies every bound asset and
   compares the result with the project without writing. Each finding names the
   pack, the exact binding and the repair.
4. Choose **Install**. The selection (`ludus.environment.json`), the reachable
   assets (`assets/`, and `content/` for audio) and the generated
   `environment-packs/` folder change together, or not at all.
5. Commit `ludus.environment.json`, `environment-packs/`, `assets/` and
   `content/`.

Check and Install read every bound file before the dialog responds again.

To replace one asset, import your own mesh or material, then bind it in a
[project palette](environment-generation.md#biome-definitions-eg1-implemented)
and name that palette in `ludus.environment.json`:

```json
{
  "schema": 1,
  "profile": "native-desktop-1080p60",
  "packs": [{"id": "ludus.meadow", "version": "1.0.0"}],
  "palette": "art/overrides.biomepalette.json"
}
```

Choose **Install** again to apply it. A project binding replaces the pack's
binding of the same biome slot. The pack and other projects are not changed. In the same way `materials` entries
(`{mesh, material}`) replace the material of a bound mesh, and `climates` and
`audio` entries replace a pack climate or cue with the same ID.

Do not edit files in `environment-packs/`. The next installation reports an
edited file as a conflict and leaves it as it is.

The same operations run without the Editor from a Ludus source build:

```bash
ludus-cook pack check --library DIR
ludus-cook pack resolve PROJECT --library DIR
ludus-cook pack install PROJECT --library DIR
```

`check` resolves every pack of a library in each profile it declares, which a
pack author runs before sharing. `resolve` reports what an installation would
change. All three exit with status 1 when a finding blocks them.

#### Write a pack

A library folder holds `environment.packs.json`, which lists the pack folders,
so resolution never depends on directory order:

```json
{"schema": 1, "packs": ["ludus.ground", "ludus.meadow"]}
```

A pack folder is a content store plus a manifest, `environment.pack.json`. Its
meshes and materials live in `assets/`, written by the normal scene import. Its
sounds and music live in `content/`. Every path is relative to the pack folder.
The scene import also stores the source folder's absolute path in the imported
scene's artifact. No binding uses that artifact and projects never receive it.
Before sharing the pack folder, remove the `scene/` entry from its
`assets/catalog.json` and delete the file that the entry's `path` names.

| Member | Meaning |
| --- | --- |
| `schema`, `id`, `version`, `name` | Schema 1, a stable identifier, `major.minor.patch` and a display name. |
| `profiles` | [World budget profiles](world-budgets.md) the pack supports; at least one. |
| `dependencies` | `{id, version}` of packs whose assets this pack may bind. |
| `definitions`, `recipes`, `palette` | [Biome](environment-generation.md#biome-definitions-eg1-implemented) source files. |
| `lods` | A mesh and its coarser meshes with increasing `distance_metres`. |
| `materials` | `{mesh, material}`. A cooked mesh names no material, so list one for each mesh and LOD level that has a surface. |
| `climates` | `{id, path}` of cooked `.luwth` [climates](../modules/gameplay/weather.md). Optional. |
| `audio` | `{id, resource}` of sounds or music in the pack's content catalog. Optional. |
| `kits`, `assemblies` | [Construction kit](#construction-kits-wb14-implemented) and assembly files. Optional. |
| `credits` | Source, licence, redistribution terms and attribution. |

Each credit states `id`, `title`, `attribution`, `source`, `license` and
`redistribution`. The terms are `permitted`, `with_notice` (which needs a
`notice` text file) or `restricted`. `covers` lists the resource IDs and
`climate/<id>` names a credit applies to. Exactly one credit omits `covers`; it
applies to the pack's own data and to every asset no other credit lists.

The engine ships `ludus.ground` and `ludus.meadow` as minimal examples and the
[`ludus.village`](../development/village-construction-kit.md) construction kit in
`share/Ludus/environment_packs`. CMake projects find that folder in
`Ludus_ENVIRONMENT_PACKS_DIR`. The complete starting environments are
[LA5](https://github.com/The-Ludus-Project/Ludus/issues/3469).

#### Resolution contract

- **Versions.** A requirement accepts the same major version at or above the
  stated one. While the major version is 0, the minor version must match too.
  Resolution selects the oldest version that satisfies every requirement, so a
  newer pack in the library does not change an existing project. A conflict
  names both requirements.
- **Closure.** Only resources that a palette binding, the LOD chain or material
  of a bound mesh, or a cue reaches are installed. Each artifact's record, size,
  digest and dependency keys are verified first. A pack may bind its own assets
  and those of packs it declares.
- **Identity.** Installed assets keep their resource IDs. Two packs, or a pack
  and the project, may share an ID only with identical content.
- **Lock.** `environment-packs/environment.lock.json` records the profile, the
  exact pack versions and digests, every binding with its source, resource
  digests, credits and file digests. LOD levels and mesh materials are bindings
  too, named `lods[<mesh>]` and `materials[<mesh>]`. The lock holds no absolute
  path or time, so equal inputs give equal bytes in every project and from a
  relocated SDK.
- **Installation.** A project conflict, an edited generated file or a missing
  reference is reported before anything is written. The project's own resources
  are never replaced. An update replaces only what the previous lock recorded.
  Removing a pack removes its generated files and audio, but keeps its meshes
  and materials in `assets/`, because a World may still use them.
- **Credits.** `environment-packs/credits/` holds `CREDITS.txt` and the notices
  of the bound assets. [Packaging](game-packaging-publishing.md#environment-pack-credits)
  copies them into the game and refuses a restricted asset.

Packs are data. Terrain, foliage and World generation read the installed
definitions, recipes and palette through their own cookers; installing a pack
does not regenerate a World. The lock records LOD distances and mesh materials
for those cookers. They do not change the renderer by themselves.

### Construction kits (WB14, implemented)

A construction kit describes modular pieces that join at sockets. A pack lists
its kit files (`*.kit.json`) and sample assemblies (`*.kitassembly.json`) in
`kits` and `assemblies`; a project adds its own in the same members of
`ludus.environment.json`. The pack resolver merges them, so versions, closure,
credits, project overrides and the lock work as for every other binding. The
[village kit](../development/village-construction-kit.md) is the shipped example
and shows how to use, replace and extend one.

#### Kit files

| Member | Meaning |
| --- | --- |
| `connectors` | `{id, width_metres, clear_height_metres}`. Two sockets join only when they use the same connector. |
| `surfaces` | `{id, material}`. Parts name a surface, so one entry recolours every piece that uses it. |
| `pieces` | The modules. |

| Piece member | Meaning |
| --- | --- |
| `id`, `name`, `role`, `styles` | Identity, display name, use and search tags. |
| `bounds` | `minimum` and `maximum` corners of all parts, in metres. |
| `grade_percent` | `minimum` and `maximum` grade; level when absent. |
| `sockets` | `{id, connector, position, facing_degrees}`: the centre of an opening at floor height and its direction out of the piece. |
| `access` | A standing point that a character can reach from every walkable socket. A piece without one is not walkable. |
| `parts` | `{mesh, surface, collision}`, with `solid` or `none`. |
| `condition`, `variant_of` | `worn` or `abandoned`, and the intact piece this one stands in for. |

Piece space is right-handed with +Y up, and the walking surface is at Y = 0. A
facing or yaw of 0° looks along +Z and increases towards +X. A positive grade
rises towards −Z. A variant has exactly the sockets of its original and at
least its grade range, so either one fits the same place.

#### Assemblies

An assembly lists `placements` in order. The first piece has a `position` and
`yaw_degrees`. Each later one either has these or joins an earlier placement:

```json
{
  "schema": 1,
  "id": "lane",
  "name": "Lane",
  "condition": "worn",
  "placements": [
    {"id": "low", "piece": "street.straight", "position": [0, 0, 0], "grade_percent": 10},
    {"id": "high", "piece": "street.junction", "socket": "start", "to": {"placement": "low", "socket": "end"}}
  ],
  "route": ["low", "high"]
}
```

`condition` selects the variant of every piece that has one. A placement can
state its own. `joints` names further pairs of sockets that must meet, such as
the far end of a bridge or the last fence of a loop, within 1 cm and 0.5°.
`route` lists the placements a character walks through; consecutive ones must be
joined and walkable.

#### Merge and validation

- Two packs may define the same connector only with equal dimensions. Other IDs
  must be unique among the packs. A project may replace a surface, a piece or an assembly of the same ID. A
  replacement piece keeps the sockets of the one it replaces.
- Every assembly is placed during resolution. A connector, grade, joint or route
  that does not fit is reported with both sockets, their dimensions and a
  repair, before anything is written. The repair names an adapter piece when the
  kit has one.
- The lock records `surfaces[<id>]` and `pieces[<id>]` bindings with their
  source. The merged kit is `environment-packs/environment.kit.json`, and the
  assemblies are in `environment-packs/assemblies/`. A project without a kit has
  neither file, and its lock is unchanged.

The Editor (**Add World Preset → Kit Assembly**) and
`ludus-cook kit world PROJECT ASSEMBLY OUTPUT [--sun] [--player] [--walk PLAN]`
write a placed assembly as World entities. Each part becomes a Renderable, with a
Static Collider when it is solid. Play and World Release need no kit support.
`ludus/content/environment_pack/construction_kit.h` is the C++ interface.

Placement does not test pieces for overlap or fit them to terrain. Laying out
routes and settlements belongs to
[WB05](https://github.com/The-Ludus-Project/Ludus/issues/3486) and
[WB06](https://github.com/The-Ludus-Project/Ludus/issues/3487). LOD levels of
kit meshes are recorded in the lock and are not yet selected by the renderer.

### Share an environment preset

1. In **Tools → Environment Packs…**, select a pack with a classification
   recipe, such as `ludus.meadow`. Open **Presets…**. Choose a recipe if
   there is more than one.
2. Edit the [classification recipe](environment-generation.md#biome-classification-eg2-implemented)
   and enter an unsigned 64-bit **Seed**. The recipe ID must still name a
   recipe in a selected pack. **Palette overrides** accepts a biome palette
   JSON document. You can change one slot and inherit the rest.
3. Choose **Check preset**. Review the resolved versions, resources and
   credits, then **Save preset…** to a `*.environmentpreset.json` file.
   Share the matching libraries separately. A preset embeds the recipe and
   palette overrides, including those read from a local palette file.
   Project-only meshes, materials and audio must exist under the same
   resource IDs at the destination. Copy local climates at their relative
   paths. A preset contains no catalog objects or machine paths.
4. Open the other project, add its libraries, open **Presets…** and choose
   **Import preset…**. The preset supplies the profile, pack selection,
   recipe and seed. Destination palette slots, mesh materials, climates and
   audio cues win when both projects override the same key. A failed
   import leaves your current draft and unsaved edits intact.
5. **Apply to selection** changes the pending selection. **Undo preset**
   restores the preceding selection while the pack dialog remains open.
   **Install** saves the selection, assets, generated files and credits
   together. To undo after installing, choose **Undo preset** and install
   again. The previous libraries must still be available.

To change releases, add the new library and choose **Preview upgrade**.
Review the previous and proposed versions and the differences between the
old bindings and new defaults. A changed pack default follows the release.
For an override that names a removed mesh, material or cue resource, copy
the old and replacement resource IDs into the two fields and choose
**Remap overrides**. This changes matching IDs in the draft. When remapping
a local palette, the draft embeds it and leaves the source file untouched.
Correct incompatible slots in the palette and check again. **Cancel**
discards the draft, including remaps, without installing anything.

A preset uses the project source schema. The `packs` array retains the
declared requirements. Each entry in `pins` records the exact ID, version
and SHA-256 digest of one release in the resolved closure, including indirect
dependencies. Resolution rejects a missing or changed release. Editing
the pack checklist keeps pins for every pack still required, adds pins for
new dependencies and removes those that become unreachable.
`recipe_source` and optional `palette_source` hold UTF-8 JSON as strings.
Installation writes the customized recipe under `environment-packs/recipes/`
and records its ID and `seed` in the lock. Biome classification uses the
recipe directly and draws no random numbers. Use the recorded seed for
procedural generation that needs it. Installing a preset leaves existing
World edits and generated World products alone.

## Generation and overrides

The [environment generation contract](environment-generation.md) joins the
existing cooks. These examples show where to change a result.

| Creator action | Owner and delivery |
| --- | --- |
| Start with regional variation instead of painting each layer | Shared fields [EG0](https://github.com/The-Ludus-Project/Ludus/issues/3458), biome assets [EG1](https://github.com/The-Ludus-Project/Ludus/issues/3459) and automatic classification [EG2](https://github.com/The-Ludus-Project/Ludus/issues/3460) |
| Populate slopes and valleys | Material, foliage and rock composition [EG3](https://github.com/The-Ludus-Project/Ludus/issues/3461), water and bank constraints [EG4](https://github.com/The-Ludus-Project/Ludus/issues/3462) |
| Choose a season and inspect the weather | [Generated seasonal climates](../modules/gameplay/weather.md#generate-a-seasonal-climate) ([EG5](https://github.com/The-Ludus-Project/Ludus/issues/3463)) and [winter precipitation and snow cover](../modules/gameplay/weather.md#winter-precipitation-and-snow-cover) ([EG9](https://github.com/The-Ludus-Project/Ludus/issues/3467)) |
| Change the terrain under a hand-edited clearing | Coordinated regeneration [EG6](https://github.com/The-Ludus-Project/Ludus/issues/3464) and an inspectable preview [EG8](https://github.com/The-Ludus-Project/Ludus/issues/3466) |
| Reuse a custom rule or refine a single area | [Recipe graph](environment-generation.md#edit-a-biome-recipe-as-a-graph) [EG7](https://github.com/The-Ludus-Project/Ludus/issues/3465) and integrated viewport editing [LA2](https://github.com/The-Ludus-Project/Ludus/issues/3473) |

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
[cell cooking](world-partition.md#cook-a-world-into-cells) [OW2](https://github.com/The-Ludus-Project/Ludus/issues/3454), [coordinated loading](world-partition.md#coordinate-a-traversal) [OW3](https://github.com/The-Ludus-Project/Ludus/issues/3455), distant static clusters [OW4](https://github.com/The-Ludus-Project/Ludus/issues/3456) and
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
