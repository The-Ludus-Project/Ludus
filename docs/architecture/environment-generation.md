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

## Biome rules

A biome asset names a stable ID and schema version, parameter ranges and
units, suitability curves, blend widths, compatible neighbouring regions,
palette references, density limits and optional seasonal variants. Keep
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

## Order of evaluation

1. Resolve the preset and project bindings. Validate the target profile and
   reserve preparation, output and retirement budgets. Freeze the World
   revision, seed, source digests and requested region.
2. Apply height operations and protected grades in terrain order. Derive
   water paths, shorelines and bank restrictions. If carving changes heights,
   recompute the full affected drainage domain and validate outlets against
   protected stamps. Bound the solve and report an uphill or disconnected
   reach instead of repeatedly modifying the terrain.
3. Sample the final terrain fields. Use the selected climate profile and
   regional normals to classify biomes. Derive initial editable climate
   schedules from the same inputs. Runtime weather never feeds back into
   classification. Keep explicit regional schedules above generated defaults.
4. Apply ground rules and paint. Reserve authored footprints and locked
   placements before competition. Place large obstacles, trees, understory
   and small dressing in order, with separate root and canopy constraints.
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
