# Generating an editable environment

This proposed contract supports the [landscape creation flow](open-world.md).
It connects the [procedural compiler](procedural-content-generation.md),
[terrain pipeline](terrain-generation.md#ordered-pipeline),
[foliage cooker](foliage.md#terrain-cook) and
[weather cooker](../modules/gameplay/weather.md). An artist can accept a
first pass, paint one correction and change the underlying terrain without
having to rebuild the scene by hand.

## Inputs and ownership

| Input | Owner | What the generator may assume |
| --- | --- | --- |
| Ground and water | Terrain | A canonical surface, final drainage domain, sample transform and revision. Use the surface query for contact even if the visible mesh is coarse. |
| Regional patterns | Authoring recipe | Stable rule IDs, versioned seed domains, ordered constraints and optional long-term climate inputs. |
| Art | [Pack and project bindings](open-world.md#portable-packs-and-presets) | Resolved material, mesh and species IDs, units, footprints, variants and compatibility. |
| Corrections | World document | Sculpt operations, painted masks, pins, removals, protected regions and explicit replacements. Only an author action can remove them. |
| Live changes | Game session | Tick-based weather, accumulated wetness, bent vegetation and player changes stay outside the generated base. |

Every sampled field specifies space, extent, grid origin, spacing, units,
interpolation, support radius or regional domain, source digest and missing
value policy. Distinguish absolute elevation from local relief. A flat cell
has no downhill direction. A rule needing aspect must specify a flat-ground
branch. Missing required data identifies the field, rule and source to bind.
An optional channel may use its declared neutral value.

Use [source drainage](../modules/content/terrain.md#drainage-over-decoded-pages)
when deriving lakes and wetness. Quantized pages can change which outlet wins.
Compute slopes and curvature with physical spacing. Pin the orientation
convention and test a known ramp in each horizontal direction. Exposure
computed for a reference season is a recipe input. A moving cloud shadow
is a presentation or simulation input.

### Shared field contract (EG0, implemented)

`Ludus::ProceduralEnvironment` (`ludus/content/procedural/environment/environment_fields.h`)
implements the EG0 spatial sampling contract (`ENVIRONMENT_FIELDS_CONTRACT_VERSION = 1`)
on top of [`Ludus::ContentTerrain`](../modules/content/terrain.md#derived-fields-terrain_fieldsh)
and [`Ludus::WeatherFormat`](../modules/gameplay/weather.md):

- **Channel descriptors (`EnvironmentFieldDescriptor`).** Every terrain and
  optional climate channel declares its contract version, physical units,
  coordinate space (`+X` East, `+Y` Up, `-Z` North), lattice and World metre
  extent, source revision and SHA-256 digest, sample spacing, interpolation
  (`PiecewisePlanarSurface`, `Bilinear`, `CircularBilinearWithFlatGuard`,
  `NearestCategorical` or `ClimateRegionSmoothstep`), neighborhood support
  (`Point`, `LocalStencil` halo, `WholeDrainageDomain` or `RegionalBounds`) and
  missing-input policy (`Required` or `OptionalNeutral` with neutral value).
- **Joint terrain attributes.** Slope, drainage and wetness reuse
  `ContentTerrain` directly. Aspect (clockwise from North `-Z` in `[0, 2*pi)`,
  with `IsDefined == false` on flat ground), convex-positive mean/profile/tangential
  curvature (m⁻¹), disk local relief (m) and static reference-season exposure
  (`[0, 1]`) are shared with `#3067` in `terrain_fields.h`.
- **Static climate normals and cache keys.** `TryBuildEnvironmentClimateNormalsFromBlob`
  extracts tick-independent cycle averages from a validated `LUWTH` climate blob
  without reading simulation ticks, event ordinals or live gameplay overrides.
  Wind normals average the scheduled ground wind; gusts and wind sources are not
  included.
  `EnvironmentFieldSet::GetStaticCacheKey()` hashes only static descriptors,
  parameters, terrain channel digests and static climate normals.
- **Tile seams and incremental invalidation.** `TryBuildEnvironmentTileFieldSet`
  evaluates local derivative channels over haloed source windows and slices
  whole-domain drainage/wetness so adjacent tiles agree bit-for-bit along shared
  seams. `TryUpdateEnvironmentFieldSet` recomputes only dirty local halos and
  whole-domain drainage, matches a clean build bit-for-bit, and returns an
  `EnvironmentInvalidationReport` distinguishing `LocalEdit`, `WatershedChange`,
  `ParameterChanged`, `SourceChanged` and `BindingChanged`.
- **Missing required sources.** `ValidateEnvironmentFieldRequirements` and
  `TrySampleScalarForRule` report every missing required channel with its
  canonical field name, recipe rule name and expected source name.

### Biome definitions (EG1, implemented)

`Ludus::ProceduralBiome` (`ludus/content/procedural/biome/biome_definition.h` and
`biome_source.h`) implements the data-only biome asset of [Biome rules](#biome-rules).
It holds no placement: the foliage cooker keeps placement, and
[EG2](#biome-classification-eg2-implemented) classifies terrain with these definitions.

- **Definition (`*.biome.json`, schema 2).** A stable ID (`biome.dry_upland`:
  lower-case letters, digits, `_`, `.` and `-`), a revision, an optional display
  name and `base` definition, a nonnegative weight, a default transition width in
  metres, suitability curves, transitions, palette slots and seasonal variants.
  A definition inherits its base's sets and overrides them by key; bases must not
  form a cycle.
- **Unit-aware suitability curves.** Each curve names an EG0 channel by its
  canonical field name (`terrain.slope`) and the units its point values use. A
  unit must measure the channel's dimension: slope accepts `rise_over_run` or
  `slope_degrees`, aspect `radians_clockwise_from_north` or
  `degrees_clockwise_from_north`, unit fractions `unit_fraction` or `percent`.
  Evaluation converts the canonical sample into the curve's units, interpolates
  linearly between `[value, suitability]` points, holds the end values and takes
  the higher side of a step (two points at one value). Categorical channels
  (flow direction) have no curve.
- **Transitions and slots.** A transition names a neighbouring definition and its
  blend width. A slot names a role and its asset kind (`material`, `species`,
  `rock_variant` or `seasonal_appearance`) with a density limit per square metre
  for species and rocks. A seasonal variant names a season and a
  `seasonal_appearance` slot. Slot roles are data: the engine names no project
  species, materials or places.
- **Project palette (`*.biomepalette.json`).** A project binds `(biome, slot)` to
  weighted resources of its own `assets/catalog.json`, so one library drives
  different art in different projects. Materials and seasonal appearances accept
  catalog `material` resources; species accept `species` or `mesh`; rock variants
  accept `mesh`. A palette covering a biome binds every slot of its resolved
  definition.
- **Validation and repairs.** `ValidateBiomeLibrary` and `ValidateBiomePalette`
  report invalid identifiers, duplicates, missing references, base cycles (with
  the chain), invalid curves (too few, unordered or out-of-range points),
  incompatible units, out-of-range numbers, unbound slots and missing or
  incompatible assets. Each finding names its definition, slot and property path
  (`suitability[terrain.slope].points[2]`) and offers a repair: sort the points,
  clamp a value, convert to the field's canonical unit, rename, set a reference
  to the nearest existing ID, clear a base, remove an entry, bind a slot or
  replace an asset with the first compatible catalog resource. Repairs that
  change authored data set `IsConfirmationRequired`. Findings are sorted, so
  their order is independent of authoring order.
- **Schema migration.** Readers upgrade schema 1, the compact range form
  (`{"minimum", "maximum", "feather"}` per channel in its canonical unit), into
  the equivalent schema 2 curves; hard edges become steps. Unknown members and
  unsupported schemas fail with the offending JSON property.
- **Canonical sources and digests.** The writer emits sets in canonical order
  (curves by channel, transitions by neighbour, slots by ID, seasons in calendar
  order, bindings by biome and slot, assets by resource). Definition, library and
  palette digests are SHA-256 over the canonical fields, so they do not depend on
  the order in which an author wrote sets, definitions or bindings.

[Environment packs](open-world.md#environment-packs-la4-implemented) distribute
definitions, recipes and palettes with the assets they bind.

In the Editor choose **Tools → Biome Definitions…**. The dialog lists the
project's definitions and palettes; **Add library folder…** adds shared
definitions. **Check** validates the library and each palette against the
project's catalog. Select a finding and choose **Apply repair**: a repair that
changes authored data asks first, with **Cancel** as the default, and Undo in the
source editor reverts it. **Save** writes the canonical form, upgrading an older
schema, and refuses to overwrite a file that changed on disk.

Headless tools use the same code through `ludus-cook`. Paths are relative to ROOT:

```bash
ludus-cook biome check ROOT dry_upland.biome.json temperate_lowland.biome.json --palette project_a/environment.biomepalette.json --catalog project_a/assets/catalog.json
ludus-cook biome format ROOT legacy_meadow.biome.json        # canonical form, schema upgrade; --check only reports
ludus-cook biome digest ROOT dry_upland.biome.json temperate_lowland.biome.json
```

`check` prints each finding's file, property, message and repair and exits 1 when
any is found. The fixtures in `modules/content/procedural/biome/tests/data` bind
two contrasting definitions to two projects with different catalogs.

### Biome classification (EG2, implemented)

`ludus/content/procedural/biome/biome_classification.h` evaluates EG1 definitions
over the EG0 fields. It produces weights for later stages and paints nothing:
[EG3](https://github.com/The-Ludus-Project/Ludus/issues/3461) turns them into
material and foliage masks, and the interactive viewport preview belongs to
[EG8](https://github.com/The-Ludus-Project/Ludus/issues/3466).

- **Recipe (`*.biomerecipe.json`, schema 1).** Lists the enabled definitions
  (`biomes`; omit it to enable the whole library), an optional `fallback` biome,
  the suitability of aspect curves on flat ground (`flat_aspect_suitability`,
  required when an enabled biome reads `terrain.aspect`) and manual
  `constraints`. Findings name the property and the next step.
- **Score.** At each terrain sample a biome scores its authored weight times
  the suitability of every curve. Climate channels are read at the sample's
  World position from the long-term normals.
- **Constraints.** A rectangle in World metres locks one biome or excludes one.
  Locks override the scores and exclusions. Among overlapping locks the highest
  `priority` applies, then the lowest ID.
- **Weights.** Scores are normalized to 32768 units. Each biome takes its whole
  units and the remaining units go to the largest fractions, then the lowest ID,
  so weights always sum exactly. A sample keeps its eight largest shares and
  flags any it drops.
- **Region, ties and gaps.** The region of a sample is its largest share before
  blending. Equal shares go to the lowest ID and are flagged. Where nothing
  scores, the fallback covers the sample. Without one the sample is uncovered,
  has no weights and is counted, with the first location reported.
- **Blended boundaries.** A sample within half the transition width of another
  region mixes in the shares of that region's nearest sample, with a smoothstep
  falloff. A listed `transitions` width overrides both defaults; when both or
  neither side lists one, the larger applies. A lock or exclusion keeps its
  boundary: the blend lies entirely outside it and spans the full width.
- **Tiles.** A tile needs its fields over `TryGetSupportRegion`, the tile grown
  by the transition reach. Distances use global sample addresses, so tiles match
  a whole-domain cook in any order. A transition may reach 256 samples. A wider
  one fails and names the largest width for that spacing.
- **Updates.** `TryUpdate` compares the sampled inputs of two field sets,
  classifies the changed samples plus the transition reach again and reports the
  changed channels, inputs and results. The outcome equals a clean cook.
  `ComputeInputKey` covers the rules, the lattice and the channels that enabled
  curves read. Runtime weather is not an input, so ticks and overrides leave the
  key and the weights unchanged.
- **Inspection.** `TryInspect` returns the inputs, curve factors, scores,
  constraints, shares before and after blending and the winning region at the
  sample nearest to a position.

```bash
ludus-cook biome classify ROOT highlands.biomerecipe.json dry_upland.biome.json temperate_lowland.biome.json --terrain terrain --climate mild.luwth
ludus-cook biome classify ROOT highlands.biomerecipe.json dry_upland.biome.json temperate_lowland.biome.json --terrain terrain --climate cold.luwth --baseline-climate mild.luwth
ludus-cook biome inspect ROOT highlands.biomerecipe.json dry_upland.biome.json temperate_lowland.biome.json --terrain terrain --climate mild.luwth --at 200 0
```

`--terrain` names a directory below ROOT with a cooked revision (`manifest.lutrn`
and `pages.bin`) and `--climate` a cooked `LUWTH` climate. `classify` prints the
rule, input and weight digests, the coverage of each biome and any uncovered
ground, which is not an error. `--baseline-terrain` or `--baseline-climate`
classifies that input first, updates it and adds the affected region. `biome
format` also accepts recipes. The command classifies the whole terrain in memory
at about 40 bytes per sample, besides its fields.

### Edit a biome recipe as a graph

In the native Editor, choose **Tools → Environment Recipe Graph…** and
select a project `*.biomerecipe.json`. The graph reads the project's
`*.biome.json` definitions, including those used only as bases. To try it
with the classification example above, copy the highlands recipe and the
dry upland and temperate lowland definitions into the project. Give each
definition a unique ID.

![Valley recipe with elevation and slope feeding the forest rule and an exposed ridge weight](../assets/terrain/environment-graph.png)

The dashed link shows that the ridge inherits the forest's curves. Both
rules contribute to the valley, and the exposed ridge weight is set to two.

1. In a biome node choose **Connect field**. The new curve rises from zero
   to one over the first unit starting at zero (one for sample counts).
   Click the units beside the field to edit its values and suitability
   factors. Enter the field values in ascending order.
2. Open a connected field's menu to switch to a compatible channel or
   **Remove curve**. For example, switch elevation to local relief. To use
   slope instead, add a slope curve with its own units. For aspect, set
   **Flat aspect suitability** on the recipe first.
3. Choose **Reuse base** to inherit another definition's curves, transitions,
   slots and seasons. Local entries override matching inherited entries.
   Choose **Remove base** to disconnect it. A cycle or incompatible field
   leaves the previous connections intact. Correct the selection on the
   same node.
4. Choose **Expose** beside a weight to edit it by biome ID on the recipe
   node. Both controls edit the same definition. The recipe node also lists
   the enabled rules and lets you select a fallback for uncovered ground.
5. Use **Undo** and **Redo** for edits and moves. **Save** writes changed
   definitions and recipe settings back to the project. Changes to a shared
   definition affect every recipe that uses it. Reopen after external edits.

Drag a header to rearrange the graph. Positions and which weights are
exposed live in `<recipe>.biomerecipe.json.graph.json`. They never enter the
classifier, its cache key or the headless command. Run `biome classify` with
the saved recipe, the same library and the same terrain and climate inputs.
Classification itself draws no random numbers. Keep the seed of any upstream
terrain generator fixed when comparing results.

### Highland dressing (EG3)

Use this fictional preset on a terrain with a steep face and a flatter apron.
In the Terrain panel, enable **Paint surface materials**, choose **Start with
example rules** and replace the rules with this JSON.

```json
{
  "seed": 1,
  "highland": {"clear": [[12, 0, 13, 16], [0, 0, 4, 4]]},
  "rules": [
    {"name": "Woodland", "material": 1, "weight": 1, "physicalId": 17},
    {"name": "Talus", "material": 2, "weight": 1},
    {"name": "Cliff", "material": 3, "weight": 1}
  ]
}
```

Use **Add layer** once each for **Broadleaf tree**, **Shrub**, **Outcrop rock**
and **Scree** in the foliage controls. Set **Coverage without strokes** to 1
on each layer and choose **Apply Source Changes**. Each species uses its
existing density, slope limits and placement lattice. Trees and shrubs share
the woodland mask. Rock and scree have separate masks. Painted coverage and
clearings still apply within those masks.

Adjust `clear` to suit the terrain origin. It accepts up to 64 rectangles
`[minX, minZ, maxX, maxZ]` in terrain-local metres. Use `[]` for open ground.
The example protects a path and a hut. Each rectangle expands by one sample
spacing to cover the corners of intersected cells, even for a narrow path.
Allow extra room for overhanging branches. Water and bank exclusions apply
independently. Exclusions affect roots only.

The preset needs one rule each for grass, dirt and rock in any order. Ordinary
rules still determine physical surface IDs. Highland replaces the three visual
weights before paint. Remove `highland` to use the rules' own visual weights.
If paint introduces a fifth material, the palette error identifies the patch
and contributing rules. Undo the offending paint or reduce its extent. For an
incomplete mask, rebuild the named layer's ground from the rules. For an
unknown species, restore a supported layer. Failed cooks keep the previous
accepted output.

The installed `ludus/content/procedural/biome/biome_dressing.h` exposes
`TryBuildHighlandDressing` for elevation alone and `TryComposeBiomeDressing`
for a complete EG2 classification with a designated rock biome. Supply one
exclusion byte per sample, marking every corner of protected cells. Classify
the whole terrain before splitting it into tiles. Rock suitability rises
linearly from 0 to 1 between gradients of 0.35 and 0.85. Each of the four
uphill neighbours supplies its rock fraction scaled by the uphill gradient
divided by 0.25, clamped to unity. The strongest supply takes that share of
the remaining ground as scree. Woodland takes the rest. Feed the three
planes to the terrain palette builder and the 16-bit masks to
[`Ludus::FoliageCook`](foliage.md#terrain-cook).

#### Two-patch measurement

![Plan of cooked placements across the seam and a side view of their root heights](../assets/terrain/highland-dressing.svg)

The Editor test uses 33 × 17 samples at 1 m spacing. Elevation stays at zero
through Z = 6 m, reaches 0.5 m at 7 m and climbs to 9.5 m at 16 m. Across
the seam at X = 16 m the woodland, dirt and rock bytes are (51, 204, 0)
at Z = 6 m and (0, 51, 204) at Z = 7 m. The views plot the cooked data.
The 136 roots comprise 9 trees, 40 shrubs, 38 rocks and 49 scree stones.

On a four-vCPU Linux x86-64 host with Clang 23 and Qt 6.8, 30 fresh cooks
after one warm-up took a median 1.20 ms for materials including classification,
2.36 ms for placement and serialization, and 3.70 ms end to end. The isolated
Editor test process peaked at 11,948 KiB RSS. The three float planes and
three masks contain 10,098 bytes and the LUFOL manifest occupies 4,792 bytes.
These figures describe this fixture with the engine built at `-O2` and
Editor sources at `-O1`. The Editor test restores opposite halves in either
order. The installed consumer reverses tile and page jobs. Both compare
material results and complete placement bytes within their own recipes.

### Rivers and shores (EG4, implemented)

[`Ludus::ContentTerrain`](../modules/content/terrain.md#rivers-lakes-and-shores)
solves authored outlets, lake levels and protected crossings over the complete
drainage domain. It recomputes the drainage after each carve, for at most 16
passes, and returns river paths, shorelines, water levels and bank exclusions.
A constraint that cannot hold is named and nothing is published.

The World editor stores the constraints in the terrain recipe and solves them
after sculpt strokes; see
[rivers and lakes](../development/editor-workspace.md#author-rivers-and-lakes).
The solved ground and the water surface use the terrain's existing mesh, cooked
pages and water material, so the installed player needs no new format.

The foliage cook excludes wet ground and the protected banks. Water has no waves, flow or buoyancy.
A domain larger than one editor terrain needs the complete height field in
memory, so rivers across separately loaded World cells remain future work.

### Seasonal climates (EG5, implemented)

`Ludus::ProceduralClimate` turns a climate profile and EG0 terrain fields into
ordinary [weather](../modules/gameplay/weather.md) records: presets, one-year
schedules and feathered regions. The weather cooker and runtime need no change.
Authors use it from the
[Environment tool](../modules/gameplay/weather.md#generate-a-seasonal-climate).

- **Profile (`*.climateprofile.json`, schema 1).** Up to eight seasons, each with
  up to eight weather states. A state has a `share` of its season, a temperature
  in °C, wind speeds in m/s, precipitation in mm/h, and humidity, cloud and fog
  values. `windFrom` is the compass bearing in degrees that the wind blows from;
  presets store the direction the air moves toward, with −Z north. `normalsSource`
  and `terrainResponseSource` name where local data came from. Leave them empty
  when there is none, and the result lists the values as assumptions.
- **Terrain response.** A zone's temperature is the seasonal value plus
  `temperaturePerKilometre` times its mean height above `referenceHeight`, plus
  `temperaturePerExposure` times its mean exposure relative to flat ground.
  Height also scales wind speed and precipitation. The −6.5 °C per kilometre of the shipped
  profiles is the ISO 2533:1975 standard-atmosphere rate, not a local measurement.
- **Regions.** `TryDeriveClimateZones` compares the temperature response of
  terrain cells on a grid of at most 16 × 16. It takes the rectangle with the
  largest summed departure from the terrain mean, then repeats up to the region
  limit. Every cell of a region departs by at least the contrast. The inward
  feather is a quarter of the shorter side. Ground outside the regions uses the
  default schedule. Rectangles only approximate a valley or ridge.
- **Seasons.** Every season lasts the same authored number of ticks, and its
  states divide it by share. A transition ends each state, so a season boundary
  has exactly the first state of the new season. The start season changes only
  the order of the year; presets, regions and long-term normals stay equal.
- **Provenance.** Each generated preset keeps its seasonal, height and exposure
  terms, and each zone its mean height and exposure. `GeneratedClimate` lists the
  assumptions in effect, including equal seasons, uniform moisture and one
  fixed sun direction.
- **Limits.** Generation checks the weather format before it writes anything. A
  failure names the preset, channel, required and allowed values, and a repair,
  such as the largest region limit that fits.
- **Identities.** Generated IDs start at 1000000 and depend on the zone,
  season and state. EG0 fields, EG2 weights and scatter identities do not read
  the start season or the Play tick, so seasons never move static placements.

The module links neither the weather runtime nor the Editor, and it is an SDK
component. `ludus_climate_play` generates a winter and a summer start on one
ridge and walks across a region boundary while the season changes. It compares
an uninterrupted run with paused, single-stepped, restored and restarted
sessions tick by tick. `ludus_sdk_climate_player` repeats this against the
installed SDK. There is no `ludus-cook` command for climates, and moisture does
not respond to terrain.

### Wildlife habitat and corridors (WB08, implemented)

A habitat recipe describes what each species needs. `Ludus::ProceduralBiome`
turns it into suitable ground, refuges, feeding sites, population limits and
seasonal corridors for one terrain. The plan is data to review. It places no
animals: [WB09](https://github.com/The-Ludus-Project/Ludus/issues/3490) will spawn
and move them.

In the Editor:

1. Open a World with a terrain, then choose **Tools → Wildlife Habitat…**.
2. Choose **New…** to create a `*.habitat.json` recipe with one example species,
   or select a recipe of the project. Edit it under **Recipe source**.
3. Choose the **Terrain**. Choose a biome recipe under **Biomes** only when a
   species lists biome preferences. Its definitions must be in the project folder.
4. Choose **Plan**. On the map, green ground connects to a refuge, hatched orange
   ground is suitable but cut off, red ground is a no-spawn region and grey ground
   is unsuitable. Squares are refuges, circles are feeding sites, and a thick outline
   marks an authored site.
5. Read **Results** for the reason behind each area, site and corridor. Click the
   map with **Inspect** to see every factor at a position and the one that limits it.
6. Select a site and choose **Keep site** or **Remove site**. Choose **Barrier** or
   **No-spawn** and drag on the map to add one. With the keyboard, move the map
   cursor with the arrow keys and press Enter to inspect, or to start and end a shape.

Each of these actions edits the recipe as one undoable step and plans again.
**Save** writes the canonical form. After repainting the terrain, choose **Plan**
again. A plan that fails names the repair and leaves the last map visible.

- **Recipe (`*.habitat.json`, schema 1).** Each species has suitability curves,
  optional biome preferences, refuge and feeding rules, movement limits, corridors
  and a maximum population. Curves use the EG1 form over any EG0 field, plus
  `water.distance` in metres and `cover.fraction`. Authored sites, no-spawn
  regions, barriers and removed proposals are separate lists, so planning never
  changes them.
- **Score.** The score of a planning node is its smallest factor, so the limiting
  factor is always known. A site rule adds its own factors to those of the species.
  An absent site reports the best ground, its score and what the rule needs.
- **Optional inputs.** Terrain alone is enough. Without water or cover, their
  factors are listed as ignored. `drainage_water` derives streams and lakes from the
  terrain's drainage. Callers can derive cover from the
  [Highland masks](#highland-dressing-eg3) and bind it explicitly. A
  terrain without a habitat recipe needs none of these inputs.
- **Eligibility and reachability.** Eligible ground scores high enough and lies
  outside no-spawn regions. It is reachable when it connects to a refuge over slopes,
  water and barriers the species can cross. A barrier changes reachability only.
  Disconnected areas are listed with the barrier that separates them, if one does.
- **Sites.** The terrain is divided into cells about one spacing wide. Each cell
  offers its highest-scoring node, and the seed breaks ties. Candidates are taken in
  score order, up to the rule's `maximum_sites`, and skipped when they lie closer than
  `spacing_metres` to a site already placed. Authored sites are placed first, whatever
  their score. **Results** counts both kinds of rejection beside the limit that caused
  them. A proposal's key comes from the seed, species, rule and cell, so a repaint
  elsewhere keeps it. An authored site keeps its position and key whatever the ground
  or seed, and is reported when its ground no longer suits the rule.
- **Capacity and limits.** A site draws suitable ground within its radius, weighted
  by score, and multiplies it by the authored density. Each connected area supports
  the smaller of its refuge and feeding capacity in its worst season; areas without a
  refuge support none. The species' limit is the sum, at most its authored maximum.
- **Corridors.** A corridor runs from each site of one rule to the cheapest site of
  another. It is `open`, `alternate` when a barrier crosses the direct route and
  another way exists, or `unresolved` with the reason: a missing site, a barrier, the
  ground or the length limit.
- **Repeatability.** `TrySurvey` scores a tile, and `TryPlan` joins the tiles in any
  order into a plan with the same digest as a whole-domain cook. `sample_stride` sets
  the distance between planning nodes; a plan holds at most 262144.
- **Limits of the plan.** Routes use the planning nodes and the terrain slope between
  them. A diagonal step climbs a slope less steeply than a direct one. Scene objects,
  character size and collision are not considered, so a corridor is a candidate, not
  a verified path. Example densities are starting values, not field data.

Headless tools use the same code. Paths are relative to ROOT:

```bash
ludus-cook habitat check ROOT valley.habitat.json
ludus-cook habitat plan ROOT valley.habitat.json --terrain terrain --biome-recipe highlands.biomerecipe.json dry_upland.biome.json temperate_lowland.biome.json
ludus-cook habitat inspect ROOT valley.habitat.json --terrain terrain --biome-recipe highlands.biomerecipe.json dry_upland.biome.json temperate_lowland.biome.json --species deer --at 200 0
```

`--climate` adds a cooked `LUWTH` climate for curves over climate channels.
`check` prints findings with their repairs. `biome format` also accepts habitat
recipes. The fixture `modules/content/procedural/biome/tests/data/valley.habitat.json`
holds two contrasting species.

Override-preserving regeneration of the other stages
(EG6 and EG8) and geographic evidence (EG10) remain proposed below.
[Winter precipitation and snow cover](../modules/gameplay/weather.md#winter-precipitation-and-snow-cover)
(EG9) consume the resolved climate at runtime without rewriting generated terrain or foliage.

## Geographic evidence

A creator can start from elevation alone, add evidence to an Earth project
or paint equivalent fields in a fictional World. The terrain source owns
height and contact. The optional [imagery importer](https://github.com/The-Ludus-Project/Ludus/issues/3580)
produces guidance for the offline cook. It never replaces heights or sends a
photograph to the player as ground colour.

1. Register each satellite image, orthophoto, land-cover map or geology map
   against the [geographic setup](open-world.md#creation-and-content).
   Record the source digest, acquisition season, resolution, coordinate
   system, axis order, pixel centres, transform, band or class definitions,
   processing version, attribution and permissions for each derived output.
   Check known landmarks across the crop. Show residuals in metres and reject
   a mismatch beyond the recipe tolerance with the offending controls and a
   way to correct the transform.
2. Sample a shared grid including the filter footprint across tile borders.
   Average continuous signals over valid area when reducing resolution. For
   classes, accumulate area per class and retain unknown coverage separately.
   Never interpolate class numbers. Honour quality masks for clouds, cast
   shadows, saturation, gaps and seasonal snow obscuring permanent cover.
   Track the valid fraction separately from confidence in the classification.
3. Store versioned, sparse fields of class probabilities and confidence with
   their native support. Finer output spacing adds no observed detail.
   Preview coverage, date and uncertainty. Missing optional evidence has zero
   influence. A required layer with an invalid transform or unclear export
   rights identifies the layer and offers to rebind it or explicitly omit it
   and regenerate. Check derived products and credits before packaging.
   Keep raw imagery, credentials and local paths out of runtime assets.

Test a rotated crop with a masked strip across a tile boundary and a known
class split inside one sample. Reimporting a changed strip invalidates its
old and new footprints plus filter and rule support. Compare a clean cook
with the incremental result, including the surrounding unchanged pages.

## Biome rules

A biome asset names a stable ID and schema version, parameter ranges and
units, suitability curves, blend widths, compatible neighbouring regions,
palette references, density limits and optional seasonal variants
([implemented as EG1](#biome-definitions-eg1-implemented)). Classification
follows the profile below ([implemented as EG2](#biome-classification-eg2-implemented)). Keep
palette bindings separate so the same rules can drive different art. Validate
all references and reject dependency cycles before generation.

For a first deterministic profile, evaluate each enabled definition at the
same sample. Multiply its nonnegative authored weight by bounded suitability
factors. Apply region constraints, then normalize the surviving scores in
stable ID order using declared quantization and a stable remainder rule.
For a single-choice channel break ties by stable ID. An explicit clearing
can forbid all placements even where ground material is required. Use the
declared fallback for an unmatched ground sample or report the uncovered
location. A manually locked region takes precedence over classification.

| Example input | Generated proposal | Independent correction |
| --- | --- | --- |
| Steep exposure above a valley | Exposed rock, sparse roots and a separate cliff mesh where needed | Preserve a climbing route |
| Talus below an exposed face | Scree material, then large rocks and gravel at successively smaller scales | Lock a landmark and clear a path |
| Moist low ground near a river | Bank material, reduced tree density and understory beyond the water edge | Widen one crossing |

Biome weights are intermediate inputs. Resolve them into ordinary
[material palettes](terrain.md#surface-materials-and-attached-systems)
and foliage masks. Respect the four-material patch limit across seams.
On overflow name the patch and contributing rules and offer a palette
change. Artist colour edits leave collision and traction unchanged unless
the author explicitly edits the physical field. The
[shared paint trial](https://github.com/The-Ludus-Project/Ludus/issues/2339)
can compare brush workflows independently of automatic classification.

The [world-building workflow](world-building.md#map-and-landforms) turns
a stand profile into these placement inputs. It keeps the age of an
authored forest separate from elapsed simulation time.

### Using evidence in biome rules

[Geographic inference](https://github.com/The-Ludus-Project/Ludus/issues/3583)
maps source classes to the selected pack's biome and surface IDs. For example,
two equally high, moist slopes can favour different amounts of woodland
and meadow. A dark pixel alone establishes neither a forest nor a rock type.

Use a versioned classifier or a supplied class raster. Freeze the classifier,
class table, inputs and resulting probabilities for replay. For each eligible
biome let `s` be its terrain and climate score and `a` its agreement with
the observed class mixture. Compute agreement as the sum of each known
class probability times its authored compatibility with that biome. Normalize
probabilities over known classes and bound compatibility between zero and
one. Treat an empty observation as missing. Use a recipe strength
times valid fraction times confidence for `c`, clamped to the same range.
Multiply `s` by `(1 - c) + c * a` before the common normalization. If
all evidence conflicts with eligible candidates, explain the conflict and
use the original scores. Zero confidence takes the original path exactly.

Use the same rule for surface choices within the resulting biome mix.
Avoid counting an observation twice by assigning each evidence channel to
one decision per rule chain. Apply hard constraints throughout and keep
artist paint above generated weights. Picking the ground shows the original
scores, observations, confidence, adjusted weights and overriding strokes.
Test against held-out labelled areas with class confusion counts, coverage
and a terrain-only control. Include a seasonal mismatch and an unknown class.

## Cliffs and strata

[Connected formations](https://github.com/The-Ludus-Project/Ludus/issues/3582)
start with the final terrain, geological unit boundaries or an authored
default, and a pack of ledges, faces and outcrops. Each variant declares
its scale range, bedding direction, contact points, compatible neighbours,
embed depth, bounds, collision policy and distant representation. Label
inferred units and designer choices separately from surveyed geology.

Find connected steep faces from slope, changes of slope and relief over
declared distances in metres. Trace crests and feet across patch boundaries
before dividing the work into cells. Store the connected region and its
revision when a local edit can split or merge it. The artist can mark a
fault, change a rock family or protect a climbing route.

For a planar bed, the unit owns an anchor, a unit normal to the strata and
a positive bed spacing. The dot product of the offset from the anchor with
that normal, divided by spacing, gives a continuous layer coordinate.
Evaluate it in the same persistent frame on both sides of a tile edge.
Fit compatible modules to the exposed face while matching bedding phase at
their contacts. Vary fractures and scale within the allowed fit. Only an
explicit unit boundary or fault may reset phase.

Reject fits outside the contact, angle, phase or clearance tolerances in
the recipe. Show the failed constraint and let the artist adjust the
anchor or variant. Keep the underlying ground intact. An overhang needs
a separate mesh. A solid ledge needs a matching collision proxy and
navigation clearance in the same accepted revision. Decorative pieces
must stay outside playable clearance. A render LOD change cannot move a
walkable surface.

## Talus and ground detail

[Rockfall dressing](https://github.com/The-Ludus-Project/Ludus/issues/3584)
extends the [first scatter pass](https://github.com/The-Ludus-Project/Ludus/issues/3461).
Use accepted ledges as sources. Follow downhill directions on the canonical
surface, spreading into a fan with bounded width, drop and travel distance.
Stop at barriers, unsuitable slopes or the runout limit. Declare how paths,
water and other protected areas clip the fan. An equally steep slope without
a source receives no rockfall contribution.

Combine overlapping sources in stable ID order under a density cap. A recipe
maps distance, fall height, local slope and shelter to size and density
curves. Resolve the footprint before applying ground paint. Place supported
boulders first, fill eligible gaps with stones and use the remaining fine
fraction for scree material. Let accepted footprints constrain roots and
snow masks. Avoid representing the same debris twice when distant clusters
replace instances. Keep contact, occupancy and physical soil independent of
camera distance.

Key proposals by source, stable sampling cell, size band and candidate slot.
Assign one owner at seams and query neighbours over the full interaction
radius. A changed source dirties both its old and new fans and affected
neighbours. Preserve pinned transforms, replacements and suppressions across
regeneration. If a supporting ledge disappears, flag the orphan and offer
an explicit reattachment or removal with undo. Keep the accepted revision
until the artist resolves the conflict. Test a pinned boulder, erased patch,
stream and hut across a four-way seam with shuffled jobs and a clean rebuild.

## Order of evaluation

1. Resolve the preset and project bindings. Validate the target profile and
   reserve preparation, output and retirement budgets. Freeze the World
   revision, seed, source digests and requested region.
2. Apply height operations and protected grades in terrain order. Derive
   water paths, shorelines and bank restrictions. If carving changes heights,
   recompute the full affected drainage domain and validate outlets against
   protected stamps. Bound the solve and report an uphill or disconnected
   reach instead of repeatedly modifying the terrain.
3. Sample the final terrain fields. Classify biomes using the selected
   climate profile, regional normals and any accepted geographic evidence.
   Derive editable climate schedules from the same inputs. Runtime weather
   never feeds back into classification. Keep explicit regional schedules
   above generated defaults.
4. Reserve authored footprints and locked placements. Fit cliff modules
   and compute debris footprints where enabled. Apply ground rules and
   paint. Place large obstacles, trees, understory and small dressing in
   order, with separate root and canopy constraints.
   Reuse [candidate identities](foliage.md#authored-inputs-and-deterministic-placement)
   across workers and cell loading orders.
5. Validate references, surface continuity, contact, clearance, required
   routes and profile limits. Prepare immutable outputs for the selected
   World revision. Only publish a complete compatible set. The installed
   player reads cooked products through existing format owners. It does
   not execute editor graphs or depend on source imports.

### What a regeneration changes

Moving a hut changes the union of the old and new footprints plus the
support of affected rules. Restore eligible plants under the old footprint.
Keep a painted clearing empty and an individually suppressed tree absent.
Reproject surviving roots to the new surface. Changing just the bark
texture refreshes bindings without changing placement IDs. A grade across
a drainage divide may invalidate an entire watershed even for a short stroke.

Each stage records input digests, operation and rule versions, support,
bounds and output identities. Compare dirty outputs with a clean serial cook.
Show the artist any expansion beyond the selected region and its estimated
cost. Reuse unaffected outputs by revision. A changed lattice can orphan
a lock. Offer remapping or list the exact affected corrections and require an
explicit undoable removal with **Cancel** as default. Runtime save mutations
need their own compatibility check on load.

## Preview and graph editing

Use one typed recipe for the creation dialog, viewport tools, optional graph
and headless build. A graph connection carries a declared product, units and
space. Editing a parameter changes that product's dependencies. Moving a
node on the canvas changes only layout. A reusable subgraph exposes named
parameters and outputs. Validate cycles, units and missing bindings on each
edit. Offer the same operations on the canvas with Properties hidden,
including connection replacement, removal and parameter edits.

Tag every draft with its request generation and base revision. While a
candidate is pending, failed, cancelled or stale, keep the last accepted
World and drawable view. Show failures and their repair where the edit
originated. A ready comparison may preview a candidate without committing
it. **Apply** checks the current revision again, updates the World in one
history entry and retires old resources after readers finish. **Cancel**
leaves the accepted document and its undo history alone.

At a picked sample expose field values, scores and assigned materials.
At a rejected placement expose the exclusion owner or winning candidate.
Report changed and retained pages, overrides in conflict and any unavailable
preview products. Inspect the same pose before and after a change. Verify
undo, redo, save, reopen and a clean headless cook against the same accepted
manifest, including a failed replacement during navigation.
