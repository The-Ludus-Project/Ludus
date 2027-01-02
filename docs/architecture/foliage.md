# Terrain foliage architecture

A bounded World can cook placement once, draw the same records in the World
viewport and a packaged game, and [bind a harvestable tree](#harvest-one-tree-in-a-finite-world)
in SDK play.

## Environmental systems today

| Capability | Ludus scope |
| --- | --- |
| Atmosphere | The World ships an [Earth clear-sky Atmosphere](renderer-systems.md#clear-sky-atmosphere-design) with atmospheric scattering and aerial perspective on supported render graphs. The [editor workflow](../development/editor-workspace.md#add-a-clear-sky-atmosphere) covers Sun, Moon and night sky. Celestial drivers consume date, time and location. |
| Clouds | [#1319](https://github.com/The-Ludus-Project/Ludus/issues/1319) tracks a bounded cloud-layer and aerial-perspective prototype. |
| Climate, weather and wind | [ContentTerrain](../modules/content/terrain.md) supplies terrain-derived slope, drainage and wetness. The [CPU fluid field](fluid-field.md) supplies grid simulation and [Sandbox owns its wind modes](drift-game-integration.md). [GameplayWeather](../modules/gameplay/weather.md) provides regional weather samples and the [shared World wind](../modules/gameplay/weather.md#world-wind). [Plant response](https://github.com/The-Ludus-Project/Ludus/issues/1697) has separate acceptance. |
| Foliage | Ludus has [room-scoped deterministic scatter](procedural-content-generation.md#p0-room-scoped-scatter), terrain surface queries, indexed instancing, masked materials and authored mesh LOD. The [terrain cook](#terrain-cook) produces deterministic placements. The World editor and the installed player share the cooked placement set. |

The proposed [biome rules](environment-generation.md#biome-rules) produce
masks and species inputs for the same placement rules as hand-authored
layers. Foliage placement needs a terrain and species recipe. Calm is the
default presentation input. Future climate maps can supply long-term
suitability, for example through a versioned soil-moisture mask. Future weather
can supply time-varying wind through the World input. Changing weather or time
of day leaves placement and simulation identities intact. The existing
Atmosphere lights the scene and composes aerial perspective. Cloud composition
retains its own renderer contract.

## Ownership and data flow

| Owner | Contract |
| --- | --- |
| ContentTerrain | Supplies the canonical terrain-local surface, holes, fields and revision. Placement uses the canonical queries independently of the visual terrain cut. |
| ProceduralEnvironment and the content cooker | Resolve immutable species, terrain and mask inputs. Own addressed candidate sampling, eligibility, occupancy and placement order. Bake a bounded terrain through the existing query path. |
| Content format and Runtime Resources | Share versioned wire declarations in a content format target. Validate placement pages and retain exact dependencies through existing [resource leases](content-resources.md#loading-and-resource-leases). Meshes, materials and textures use existing resource paths. |
| World and gameplay | Bind source inputs and committed revisions, own save deltas and gameplay changes, and pass immutable page references and environmental samples through [World extraction](game-world.md#ownership-and-data-flow). |
| GraphicsRenderer and RHI | Own visibility, LOD, instance data, passes, uploads and completion-scoped GPU retirement. |
| Editor | Own the viewport tools and draft through the World document. Use the same cook and extraction as the SDK player. |

The cooker is headless. Page addresses are independent of terrain renderer
tiles. Begin with a finite World containing the entire admitted drawable set.
The [streamed profile](#stream-a-native-world-view) schedules aligned placement
tiles with terrain demand. The bounded slice can use the canonical surface already
available in the World editor.

## Authored inputs and deterministic placement

A species asset names reusable mesh and material variants, authored mesh LODs,
a root pivot, root offset in metres, up convention and conservative bounds per
LOD. Declare positive uniform scales and allowable normal alignment. Each
species has exclusion footprints in metres and may later declare a trunk
collider proxy and versioned wind weights. Begin with curated variants and
ordinary opaque and cutout materials.

Each layer names a persistent ID, seed, terrain-local lattice, ordered stratum,
weighted species palette and candidate density per square metre of the XZ
projection. Ranges and feather widths for height, slope and wetness, along
with dimensionless mask values in [0, 1], modulate eligibility. A missing
optional channel has a neutral multiplier. If a rule requires a missing field,
report the field and the recipe that names it.

1. Identify candidates by the persistent terrain domain and layer, signed
   global lattice coordinates and slot ordinal. The domain includes the
   lattice schema, origin and spacing. Use checked arithmetic, floor division
   and half-open XZ ownership. Keep the full tuple for equality and ordering.
   The [Philox address](randomness.md#milestone-1-procedural-placement) must be
   injective within declared limits. Validate wider terrain addresses before
   adapting the existing room-scoped packing. Separate position, eligibility,
   priority, variant and transform dimensions.
2. Jitter fixed slots within each cell. Admit a candidate when a uniform
   threshold falls below density × cell area ÷ slots × suitability. Reject
   density above the slot capacity before cooking. Sample the canonical
   terrain triangle and reject holes, out-of-bounds roots and exclusions.
   Interpolate from canonical quantized terrain samples with checked
   fixed-point arithmetic for the portable cook. Specify rounding and ties
   for field comparisons and serialized transforms. Record the root, yaw,
   optional normal alignment, and scale in canonical form. Render and
   collision derive their transforms from that same record.
3. Evaluate trees and obstacles before understory, with explicit exclusion
   classes so trunk clearance and canopy occupancy can differ. Reuse the
   [finite-neighborhood thinning rule](procedural-content-generation.md#vegetation-and-scatter).
   An eligible candidate loses to any conflicting eligible candidate of
   greater total priority, with the full tuple breaking ties. Compare
   symmetric, scaled radii even when the higher-priority neighbor loses
   elsewhere. The result has finite support and may underfill.
4. Derive the input halo from filter support, maximum pairwise exclusion
   reach, and transitive dependencies on higher strata. Cook halo candidates
   under the same rules as interior candidates. Name a missing required
   input and keep the candidate pending or fail preparation. Emit only owned
   roots, sorted by identity. Expand edit invalidation by the same dependency
   reach. Large hydrology changes can invalidate the full wetness revision.

Density edits preserve candidate keys. Terrain edits reproject survivors.
An authored suppression remains associated with its key while that candidate
is absent. Lattice changes start a new domain. Show which overrides will be
affected and require an explicit undoable **Replace lattice and remove affected
overrides** action. Material-only edits refresh render bindings and retain
placement identities.

### Terrain cook

`Ludus::FoliageCook` (`modules/content/foliage_cook`) implements the rules
above for one finite terrain snapshot. It depends on ContentTerrain,
FoliagePages and the Foundation modules, and it builds for native and browser
targets. The installed SDK includes the cook. See
[Highland dressing](environment-generation.md#highland-dressing-eg3) for a
two-tile example with woodland, exposed rock and scree.

The input borrows the following:

- A row-major rectangle of tiles from one terrain revision.
- Optional per-sample wetness and mask channels in 1/65,535 units, and
  optional per-cell holes.
- The domain: ID, origin sample and page size.
- Layers in ID order and species in key order.
- Suppression keys in identity order.

Horizontal values are lattice units, and the World converts authored metres
to them. `ValidateFoliageCookInput` checks every rule before a page is cooked.
A failure reports the status, the violated rule and the index of the tile,
layer, species or suppression to repair. If a rule requires a missing channel,
the result is `MissingField`. It names the layer and either the wetness
channel or the mask ID. A missing optional channel is neutral.

**Identity and randomness.** A candidate is (layer, cell X, cell Z, slot) in
the page set's domain, with full `int32` cells. Address layout 1 puts the cell
Z and cell X bits in the 64-bit Philox scope, and the layer and slot in the
32-bit event. Every key therefore has a distinct address, and the room
scatter's 16-bit packing is not reused. Each layer seed derives one key per
engine-owned domain:

| Domain | Dimension | Meaning |
| --- | --- | --- |
| `FOLP` | 0, 1 | X and Z offsets below the cell size |
| `FOLP` | 2 | Admission word |
| `FOLP` | 3 | Thinning priority |
| `FOLS` | 0 | Weighted palette entry |
| `FOLS` | 1 | Scale above the species minimum |
| `FOLV` | 0 | Variant |
| `FOLT` | 0 | Yaw, the high 16 bits |

Variant and yaw are drawn only for accepted candidates and never affect
acceptance. The scale does affect acceptance, because exclusion compares
scaled radii.

#### Fixed-point sampling

The cook reads the tiles' quantized codes and uses the same triangles as
`TrySampleTerrainTile`. In each cell, the triangle on the X ≥ Z side of the
diagonal owns the diagonal. Binary32 metadata are exact dyadic rationals, so
each conversion below rounds an exact value once:

| Quantity | Rule |
| --- | --- |
| Sample height | `(origin + quantum × code) × 2^26`, nearest, ties toward +∞; within ±2^29 root height units |
| Spacing | `spacing × 2^26`, nearest, ties toward +∞ |
| Root height | Lattice-weighted sum of three corner heights ÷ 2^24, nearest, ties toward +∞ |
| Channel value | Lattice-weighted sum of three corner values ÷ 256, nearest, ties toward +∞ |
| Slope | `floor(4096 × gradient length ÷ spacing)`, at most 64 × 4096 |
| Up direction | Each horizontal component of `(−g_x, spacing, −g_z) ÷ length` times 32,767, truncated toward zero |

Comparisons use exact 128-bit products, so no floating-point operation reaches
a cooked byte. A root outside the terrain cells or in a hole cell is rejected.

**Suitability and admission.** Height, slope and wetness ranges have a
multiplier of one inside and fall linearly to zero across their feathers. Each
mask multiplies by its value. Multipliers apply in the order height, slope,
wetness, then masks, each as `floor(σ × m ÷ 2^16)`. The per-slot threshold at
suitability one is `floor(density × cell² × spacing² ÷ slots)`, which is 2^32
times the admission probability. Validation rejects a layer whose threshold
exceeds 2^32, because its density is above the slot capacity. A candidate is
admitted when its admission word is below `floor(threshold × σ ÷ 2^16)`.

**Strata and thinning.** Lower stratum ordinals are decided first. Each
species has up to four exclusion-class radii; use one class for trunk
clearance and another for canopy occupancy. Two candidates conflict when they
share a class and their root distance is less than the sum of their scaled
radii, `ceil(radius × scale ÷ 4096)`, in that class. A candidate is occupied
when it conflicts with an accepted placement of an earlier stratum. In its own
stratum, it loses to any unoccupied conflicting candidate of greater
(priority, identity), including one that loses elsewhere. A suppressed
candidate is absent. Its key stays in the input while its candidate is
missing, and it applies again when the candidate returns.

**Halo, pages and dirty recook.** A page owns the roots in its half-open
square. Its cook evaluates the halo that its owned decisions depend on. That
halo is the page expanded by twice each stratum's maximum scaled radius for
thinning, plus the sum of the radii of every earlier stratum for occupancy.
Pages cooked alone, together, in any order or on several threads therefore
produce the same records. `TryMergeFoliageCookedPages` joins separate cooks
and replaces recooked pages. `TryWriteFoliageCookedPageSet` writes the pages
in address order with every layer and species.

`TryGetFoliageSampleEditRoots` maps a terrain or channel edit to the roots
whose cells read the edited samples. `TryGetFoliageCandidateRoots` does the
same for a suppression edit. `TryGetFoliageDirtyPages` expands those roots by
the same reach. Recooking the dirty pages over the previous cook equals a
clean cook. Layer, species, seed and domain edits invalidate every page.

**Cache key and limits.** The input digest is the SHA-256 of the versions,
domain, terrain metadata and codes, channels, recipe, species placement
properties and suppressions. A species' `RenderRevision` is excluded, so a
material-only edit keeps every byte. Placement revisions change only the key.
A page and its halo may evaluate up to 2^20 candidates
(`MAX_FOLIAGE_COOK_CANDIDATES`). The grid holds at most 4,096 tiles, and the
radii and terrain coordinates have checked limits. Cells and pages beyond
`int32` fail with `CoordinateOutOfRange`.

The tests in `modules/content/foliage_cook/tests` check the following:

- Identical bytes from full, shuffled, isolated and four-thread cooks across
  the negative seam.
- Heights and up directions against the binary64 surface query.
- Holes, slope, wetness, masks and exclusion between strata.
- Dormant suppressions, signed-limit cells, dirty recooks of terrain and
  suppression edits, and render-only edits.
- Placement gaps against maximal fills and a randomized tiling comparator,
  described below.

The golden cook in `foliage_cook_golden.h` is shared with the WebAssembly math
probe, so native and browser builds must produce the same pinned bytes.

#### Placement gaps

Thinning removes a candidate whenever a higher-priority conflict exists, even
if that conflict is itself removed. The cook therefore keeps the minimum
spacing but leaves admissible area between placements. The tests in
`foliage_gap_tests.cpp` measure the two properties separately and compare the
cook with maximal Poisson-disk fills:

- **Fixture.** The page-cook fixture is flat, with one layer, one species, a
  64-unit radius (minimum distance d = 128 lattice units, 0.25 m) and density
  at capacity. A band of hole cells forms a keep-out beside a valid strip one
  terrain cell (2d) wide. The pages are 2,048 units across. The seam zone lies
  within d of a boundary between two pages, and the junction zone within d of
  a corner where four pages meet.
- **Control.** Hierarchical dart throwing (Cline, White and Egbert, RT 2007)
  fills the same eligible roots until none is admissible, the coverage
  objective of Dunbar and Humphreys (SIGGRAPH 2006). A cell is discarded only
  when one disk or the keep-out covers all of it. The quadtree starts at
  64-unit cells and ends at single roots, which are decided exactly. The
  smallest explored cell is therefore one root and the termination tolerance
  is zero.
- **Probe.** An independent probe checks every eligible root with exact
  integer distances. It reports nearest-neighbour spacing and the roots that
  no placement excludes, separately for the interior, the seam, the junctions
  and the narrow strip. It confirms that the control leaves no admissible root.

The quick test checks spacing, eligibility, the control's maximality and the
cook's gaps with sparse probes. The hidden `[.benchmark][gap]` case probes
every root and reports the following. Times are from release builds on an
Apple M5 under load.

| Point set | Interior | Seam | Junction | Strip | Admissible area left (interior, seam, junction, strip) | Largest empty distance | Time |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Cook, cell 128, 1 slot | 928 | 248 | 21 | 45 | 15.8 %, 18.1 %, 15.1 %, 16.2 % | 1.97 d | 1.9–2.0 ms |
| Cook, cell 64, 1 slot | 830 | 231 | 18 | 41 | 20.7 %, 21.4 %, 17.4 %, 21.2 % | 2.51 d | 4.3–6.8 ms |
| Dart throwing control | 1,771 | 489 | 33 | 86 | 0 % in every zone | below d | 7.8–11.9 ms |

The cook keeps 47–52 % of the maximal fill's count. Its nearest-neighbour
distances spread across [d, 2d), while 97 % of the control's lie in
[d, 1.25 d). The seams, junctions and narrow strip stay within about three
percentage points of the interior, so page halos and keep-outs add no
measurable gaps of their own. The finer lattice offers four times the
candidates but places fewer, consistent with more candidates being removed by
conflicts that are themselves removed. The control threw 24,036 darts and
discarded 75,722 covered cells. It held at most 13,184 active cells and
520,448 bytes. At about 10 ms, the control does not limit the study, so the
conditional raster conflict-culling trial (PixelPie, HPG 2013) is not needed.
These gaps are a property of the declared placement rule. Shuffled and
isolated cooks of the fixture still produce identical pages, and the golden
bytes remain the product contract.

#### Randomized tiling comparator

Wang and Suda ([HPG 2017](https://doi.org/10.1145/3105762.3105778)) build a
large maximal pattern from randomized clippings of one small pattern and
repair conflicts and gaps at tile borders.
`foliage_tiling.h` evaluates a deterministic version on the same fixture. Its
clipping and repair rules are this comparator's own:

- **Seed.** Dart throwing over an unobstructed square of 2,048 units (16 d)
  gives 194 points; a 1,024-unit square gives 53.
- **Clipping.** Tiles of 1,024 units align with the pages, so every page seam
  and four-page junction is a tile border. Each tile copies a window of the
  seed at an offset, optionally under one of the eight symmetries of the
  square, drawn from Philox at the tile address. Tile addresses use floor
  division, so negative coordinates follow the same rule.
- **Repair.** A copied point is removed when it conflicts with a
  higher-priority copied point from another tile. A row sweep with exact
  integer chords then lists every eligible root that no kept point covers,
  and these gap roots are filled greedily in priority order. Priorities
  depend only on tile addresses, seed indices and roots. Visiting tiles and
  rows in reverse therefore produces the same points, which the quick test
  checks.
- **Repetition.** A point's configuration is the set of integer displacements
  to every neighbour closer than 2d. The benchmark counts configurations that
  occur exactly at another point, as a translated copy or under a symmetry of
  the square. Independent fills essentially never repeat a configuration of
  three or more displacements.
- **Isolation.** Each page is tiled alone in a window widened by a halo and
  compared with the full tiling.

The hidden `[.benchmark][tiling]` case reports the following from two release
runs. Every tiling leaves no admissible root in any zone, and every zone keeps
the minimum spacing.

| Point set | Points | Repeated configurations (translated, any symmetry) | Gap roots filled | Time | Peak bytes |
| --- | --- | --- | --- | --- | --- |
| Cook, cell 64 | 1,120 | 0 %, 0 % | — | 4.3–6.8 ms | — |
| Dart throwing control | 2,379 | 0 %, 0 % | — | 8–10 ms | 0.52 MB |
| Tiles 1,024 from seed 2,048, translations | 2,460 | 19.7 %, 19.7 % | 934,749 | 0.42–1.28 s | 27.7 MB |
| Tiles 1,024 from seed 2,048, symmetries | 2,459 | 10.1 %, 18.8 % | 722,203 | 0.28–0.63 s | 25.1 MB |
| Tiles 512 from seed 1,024, symmetries | 2,442 | 0 %, 1.0 % | 1,659,188 | 0.84–0.89 s | 52.1 MB |

| Halo around an isolated page | 0 | d | 2d | 4d, 8d and 16d |
| --- | --- | --- | --- | --- |
| Pages that differ from the full tiling, of 25 | 25 | 15–18 | 0–2 | 0 |
| Points that differ | 441–481 | 39–41 | 0–2 | 0 |

- **Coverage.** Every tiling fills the seams, junctions and narrow strip
  completely and places 2.6–3.4 % more points than the control.
- **Isolation.** A decision of the greedy fill can depend on a chain of
  earlier decisions, so isolated pages need a halo. Here pages agree from 4d,
  four times the cook's thinning halo of d. The sweep establishes this only
  for this fixture, not as a bound.
- **Repetition.** Symmetries halve the exact translated copies but leave the
  copies under a symmetry, so they disguise the repetition rather than remove
  it. The measure only finds neighbourhoods copied whole inside one clipping,
  so it understates repetition for 512-unit tiles.
- **Cost.** On the lattice, the repair visits every uncovered root: 0.7–1.7
  million gap roots, each with its own priority draw. The comparator is
  therefore 30 to more than 100 times slower than the whole-region control.
  This is the cost of the comparator's fill and does not represent the
  published method.

The published method (§§3.1–3.2) differs in three ways:

- A randomized KD-tree sets the tile rectangles. The paper requires edges of
  at least 6d and recommends 20d to 40d; the tiles above are 4d and 8d.
- Each clipping is enlarged, so the tiles cover the domain before repair and
  only eliminated points leave gaps.
- Gaps are filled at circumcentres of nearby points, without visiting every
  uncovered root.

An offline prototype added the last two rules to this fixture, with fixed
square tiles of 8d and 20d and six keys each. It is not part of the test suite.
Its probe tested every fourth root on each axis.

| Property | Prototype of the published repair |
| --- | --- |
| CPU time | 8–16 ms, against 11 ms for the control in the same harness |
| Admissible area left | 0.2–0.4 %, all within d of a terrain edge or hole |
| Isolated pages | Differ in every run at a halo of d, and in 2 of 12 runs at 4d |

The circumcentre test assumes a gap bounded only by disks, so it can miss a
gap that a keep-out or terrain edge cuts off.

Tiling does not justify a production change, and speed is not the reason:

- **Isolation.** Repair decisions can chain, so neither version has a proven
  halo. The cook's halo is a bound.
- **Identity.** A point inserted by repair has no (cell, slot) candidate, so
  the suppressions and density edits that rely on candidate keys cannot refer
  to it.
- **Rules.** One seed pattern has one spacing. The cook also resolves species
  radii, scales, exclusion classes, strata and authored density.
- **Repetition.** Clippings repeat the seed's configurations.

The cook remains the qualified placement rule. Revisit maximal filling when a
named recipe needs more placements at its minimum spacing than the cook can
give. Start with the dart throwing control: it is about as fast here, has no seed
repetition and is maximal beside keep-outs. Any candidate must first supply
stable keys and a bounded halo.

## Cooked pages and publication

Use a versioned little-endian format with a page directory, terrain and input
revisions, conservative bounds, a species table and ordered placement records.
Encode fields individually. Reject unknown versions, malformed extents,
duplicate keys and invalid species references before publication. Establish
separate limits for encoded bytes, decoded data, concurrent generations,
temporary cook memory and per-frame uploads. Derive the GPU instance stream
from the decoded records and evolve its layout independently of the disk format.

### LUFOL page sets

`Ludus::FoliageFormat` owns the version 1 wire contract and its admission
limits in `lufol.h` and `limits.h`. `Ludus::FoliagePages` encodes page sets
for the cooker and validates and reads them for runtime consumers. Both
targets depend only on Foundation modules. The [terrain cook](#terrain-cook)
produces these records. [Page set publication](#page-set-publication) keeps
the previous generation after a failed replacement.

A page set is one terrain domain's pages, tightly packed in little-endian
order:

| Part | Contents |
| --- | --- |
| Header (104 bytes) | Magic `LUFOL01`, format and generator versions, domain schema, page size, nonzero domain ID, terrain sample origin, terrain revision, table counts and a 32-byte input digest |
| Layers (8 bytes each) | Layer ID, slots per cell and cell size, ID ascending |
| Species (20 bytes each) | Nonzero persistent key, placement-affecting revision and variant count, key ascending |
| Pages (56 bytes each) | Page address, contiguous placement run and conservative bounds, in (Z, X) order |
| Placements (32 bytes each) | Layer, slot, cell, in-cell root offset, root height, yaw, scale, up direction, species and variant |

Domain schema 1 measures horizontal positions in lattice units of 1/256
terrain sample spacing from the domain origin. A root is
`cell * CellSize + offset`, and each offset is below its layer's cell size,
so every root lies in its own cell. Each layer's cell size divides the page
size. A page owns the half-open square `[page * PageSize, (page + 1) *
PageSize)` on each axis, so a cell and its roots belong to exactly one page.
Placements in a page are strictly increasing by (layer, cell Z, cell X, slot),
which rejects duplicate keys. Root heights are 1/1024 m fixed point, yaw is
1/65,536 turn and scale is 1/4096 fixed point and nonzero. The up direction
stores X and Z in 1/32,767 units; zero is vertical. Page bounds must contain
every root, and an empty page stores zero bounds.

Version 1 is canonical: equal cook results produce equal bytes, and any page
set the reader accepts re-encodes to the same bytes. The species table holds
keys and placement revisions, not meshes or materials. A material-only edit
therefore leaves the page bytes unchanged. The input digest is the cache key
for seeds, rules, species revisions and masks across the halo. The reader
binds a page set to the expected domain ID and terrain revision and reports
`RevisionMismatch` for any other.

The encoder validates the whole description before it writes any byte, so a
rejected description leaves the output unchanged. The reader checks the byte
limit before reading any field. It then checks every header field, count,
reference, ordering and ownership rule, and it binds a zero-copy view only on
success. A failed read leaves the caller's previous view unchanged. Each
failure reports a status, the violated rule, the record index and, for reads,
the byte offset to repair. `FoliagePageLimits` lets a profile lower the
encoded-byte ceiling and the layer, species, page, placement and per-page
placement counts. It cannot raise them above the format limits. Concurrent
generations, temporary cook memory and per-frame uploads keep their own
owners.

The golden fixture in `modules/content/foliage_pages/tests` pins the encoded
bytes. The WebAssembly math probe encodes and reads the same fixture, so
native and browser builds must produce identical bytes.

### Page set publication

`FoliagePageSetPublication` (`foliage_page_publication.h` in
`Ludus::FoliagePages`) owns the accepted page set of one terrain domain. It
replaces that page set only with a validated candidate:

1. `TryStage` reads the caller's bytes against the expected domain and terrain
   revision and the publication's `FoliagePageLimits`. On success the
   candidate takes the bytes and becomes **Ready**. It records the accepted
   revision it was staged against. On failure it becomes **Failed** with the
   read diagnostic, and the caller keeps the bytes to inspect.
2. `TryPublish` accepts only a Ready candidate that this publication staged
   against the current accepted revision. It then exchanges storage with the
   candidate and advances the revision. Of several candidates staged from one
   revision, only the first one published is accepted. Later ones report
   `StaleCandidate`, so asynchronous cooks can finish in any order.
3. After a successful publication, the candidate becomes **Retired** and holds
   the previous page set. Views of the previous generation stay valid until
   the caller clears that candidate. This lets consumers finish with them.

Staging, failures and cleared candidates never change the accepted page set,
its bytes or its views. Staging and publication neither allocate nor copy
page bytes. The publication is single-owner. Readers may share the accepted
view while no method runs. The pages tests cover malformed, over-budget and
mismatched replacements, stale and foreign candidates, and retirement. The
cook tests publish a dirty-halo recook only after a damaged copy and a copy
bound to another terrain revision fail. The installed SDK consumer stages,
publishes and rejects a corrupt replacement. F1 owns drawable uploads and GPU
retirement for each accepted generation.

Key reuse by the generator and format versions, seed, domain, layer, page
address, rule and placement-affecting species revisions, and terrain and mask
inputs across the full halo. The manifest binds the page set to a coherent
terrain revision. Tag asynchronous work with World, source, and request
generations. Replace affected drawable terrain and foliage together when the
candidate is Ready. Failed, cancelled and stale results leave the last
drawable version available. The renderer/RHI retires submitted assets after
completion. Device recovery rebuilds GPU state from the committed CPU product.

### Stream a native World view

Use `ludus::gameplay::foliage::FoliageStream` from
`<ludus/gameplay/playable_world/foliage_stream.h>` in
`Ludus::GameplayPlayableWorld`. This profile draws a conventional-depth
World view with full-detail terrain triangles and instanced species parts.
It uses the [terrain stream](../modules/graphics/terrain.md#stream-a-finest-detail-region)
for range reads, eviction, physical demand and collision pins. The caller
chooses the region and supplies the bytes. The finite player and Editor
keep their existing whole-set path.

1. Encode each placement tile as a one-page LUFOL set. Use the same signed
   page grid as the terrain, one edge of `CellsPerPage * 256` lattice units,
   lattice origin at sample (0, 0) and World origin at zero elevation.
   Keep the domain, species table and layer definitions stable. Bind every
   tile to the manifest revision, including unchanged terrain pages whose
   content revision is older. Encode a page with zero placements for an
   authored empty tile.
2. Initialize one stream per World session with a `FoliageStreamConfiguration`
   naming the domain, terrain slots, maximum page edge in cells and payload
   budgets. Connect a ready flat renderer
   and device. Size renderer mesh slots for the species assets and every
   simultaneous terrain cut. Each terrain page needs one mesh. Give
   `TryBegin` the visual indices in priority order and an independent
   physical list covering the simulation. Keep the returned generation
   with every request. Reissue demand to teleport or reprioritize.
3. Service `GetNext` and `TrySupply` from the terrain pack. Deliver LUFOL
   bytes through `TrySupplyFoliage` with a `FoliageTileRequest` containing
   the generation and **visual ordinal**. Deliver the tiles in either order
   relative to terrain. Missing required tiles keep the replacement pending.
   Pass an empty byte view to waive a tile in the optional suffix explicitly.
   Inspect `GetCandidate` and `GetActive` for requested, resident and omitted
   counts. Retry rejected reads or cancel the ticket.
4. At the structural commit of a World tick, resolve a saved
   [interactive tree](#harvest-one-tree-in-a-finite-world) against
   `GetPreparedTileOrNull` before extraction. Pass its committed frame,
   camera and all species parts to `TryPublish`. The stream checks every
   root against the decoded triangles within one root unit (1/1024 m).
   Keep presentation inputs fixed while polling, and supply the current
   tree version on every poll. A changed version invalidates prepared work.
   Only Ready installs terrain, physical coverage and the new World view.
   Camera eviction never releases a simulation-owned trunk.
5. Set the frame target and call `Submit` on the owner thread. The previous
   view remains available during preparation and after rejection. Poll
   `Retire` between frames. A queued frame retains its exact prepared view
   until its last ordered RHI submission completes. On device loss call
   `Disconnect` before destroying the renderer, recreate the device and
   species resources, reconnect and publish the active generation again.
   Recovery uses the accepted CPU products without reading either pack.

Set `ActiveBytes` and `CandidateBytes` for encoded tile bytes, extracted
stand arrays, rigid terrain buffers and instance rows. `UploadBytes` caps
the terrain and instance buffer payload before creation, assuming every
root and terrain page is visible. Coverage reports the actual upload.
`RetiredBytes` bounds one submitted previous cut. If it cannot fit, poll
retirement before retrying publication. To reduce placement pressure, narrow
the visual region or explicitly omit optional tiles. Terrain slots, renderer
pools, shared species assets, scratch space, allocator overhead and driver
memory have separate costs. Each accepted request rebuilds its visual cut.
There is no distant canopy representation in this profile.

#### Native SDK player

The native `ludus_sdk_terrain_static_consumer` runs `TryPlayBorder` in
`tests/sdk_consumer/foliage_player.cpp`. Its replay clock advances one
1/60-second simulation tick per explicit `TickDriver::Step`. Each step
receives one tile. During [Commit](frame-update.md#simulation-phase-contract),
`FoliagePlayer::Commit` applies any tree action, takes the resulting frame
and polls joint publication once. A pending view leaves gameplay running.
Presentation submits the accepted view after the step, skipping the first
tick when no view exists. The four ticks draw revisions 1, 1 and 2.
The monotonic clock only bounds the final wait for GPU retirement.

The native GPU suite runs this same loop and uses its callback to replay
tree harvest, eviction and restoration. Run the installed player with
`ctest -R ludus_sdk_terrain_static_consumer` in the raster consumer build.

#### Streamed seam evidence

Run `ludus_graphics_terrain_gpu_tests "[f5]"` on a native portable raster
device. The signed seam rises by one metre. Each green marker sits a quarter
sample from the seam and rises 0.75 m with the blue terrain. The first image
also covers the pending replacement. Both completion orders produced the
same RGBA bytes in every corresponding frame and the same placement keys.
The four presented terrain and foliage revision pairs were (1, 1), (1, 1),
(3, 3), (3, 3). A late result for 2 could not replace 3.

| Original and pending | Replacement |
| --- | --- |
| ![Two roots on the flat seam](../assets/foliage/stream-before.png) | ![Both roots rise with the ridge](../assets/foliage/stream-after.png) |

On 29 December 2026, an Intel UHD Graphics 620 (Mesa 26.2.4, Vulkan,
Ubuntu 26.04, Clang 23 Development with `-O2`) ran 200 alternating
teleports. Each cut used two 2 × 2-cell tiles with one root each, a
160 × 120 target and 16 KiB per budget. Payload was 3,040 bytes per
visible cut, including 2,400 uploaded bytes. Run the case with
`"Stream teleports*" -s` to print the nearest-rank samples in nanoseconds.

| Operation | p95 | p99 |
| --- | ---: | ---: |
| Prepare and publish after range delivery | 0.276 ms | 0.316 ms |
| Drain the previous submission, including polling and yielding | 3.030 ms | 5.652 ms |

The run measures the small replacement transaction. It excludes I/O and
terrain decoding. A game can poll retirement once per frame. The test drains
it after each switch to measure the full delay. The suite also injects
device loss, compares the restored readback, tests each byte ceiling and
replays a harvested tree after eviction. See the [GPU coverage ledger](../development/gpu-coverage-ledger.md#ledger)
for platform limits. The distant coverage comparison remains conditional on
the [OV1 traversal](https://github.com/The-Ludus-Project/Ludus/issues/3476).

## Raster visibility and wind

Cull conservative page bounds on the CPU, then test intersecting pages by
species group or instance. Bounds include the union of authored LODs and
the maximum deformation after scaling. Select projected mesh LOD at actual
viewport extent with per-view hysteresis keyed by stable placement. Admit
finer geometry at near-plane intersections. Qualify hard mesh switches
before considering coverage dithering or impostors. For budgeted cosmetic
density reduction, use nested subsets by stable rank. Gameplay trunks retain
their declared presentation range.

Derive the cosmetic rank from the cooked placements of one page and layer.
Order them farthest-first, starting from a placement addressed by the page, so
that every prefix spreads over the page. Measure distance with wrap-around at
the page edges and divide it by the local placement spacing. Without the
wrap-around, early ranks collect on page borders. Without the division, thinning
skews a painted density gradient. The rank needs no neighbouring page and does
not change `LUFOL` bytes. An
[offline probe](#density-rank-probe) supports this candidate; F1 qualifies it
against a random rank on cooked pages before adopting it.

Batch compatible geometry, material, LOD and pass into direct indexed
instanced draws. Use compact page runs and bounded view scratch rather than
expanding each plant into a World entity or a LUSCN object. Compute
camera-relative render transforms while retaining canonical placement. Shadow
visibility uses the light view and independent caster bounds, so an off-camera
tree can cast into the scene. Measure alpha-mask overdraw independently of CPU
submission. Start with opaque bark and two-sided masked leaves and grass.
Use common coverage, sidedness and deformed geometry in depth, color, shadow
and picking. Test front/back normals. Use the existing
[World feature diagnostics](../development/render-graph-scene-shaders.md#world-features)
for unsupported graph profiles.

Distant coverage loss can supply evidence for
[#1489](https://github.com/The-Ludus-Project/Ludus/issues/1489) and
[#1490](https://github.com/The-Ludus-Project/Ludus/issues/1490). Thin-leaf
transmission needs a separate material qualification
([#1954](https://github.com/The-Ludus-Project/Ludus/issues/1954)). A later RT1
foliage profile ([#3027](https://github.com/The-Ludus-Project/Ludus/issues/3027))
must admit the same frozen placements, geometry, deformation time and coverage
on the CPU and GPU and satisfy the
[reference parity contract](renderer-systems.md#cpu-and-gpu-reference-implementation-requirement).
Expanding dense `LUFOL` pages into world-space `ReferenceTriangle` records would
exceed the [6 GiB ray-scene ceiling](renderer-systems.md#render-graph-ray-scene-capacity),
so both the CPU oracle and `ReferenceTraversal::GpuCompute` must share local
species-variant BLASes across per-placement transforms in a two-level hierarchy.

Consume the [World environment wind snapshot](world-environment.md#clocks-positions-and-wind)
at the accepted presentation time. Foliage owns deformation and conservative
bounds. World owns the wind provider and any simulation-tick query.

Evaluate wind at the root with a world-anchored gust phase plus a stable
per-instance phase. Combine root-weighted main bend and bounded near-LOD
flutter. Preserve the root and any rigid volume represented by a collider.
Transform the shading frame consistently with the deformed geometry and
reuse the accepted time across passes. Anchor phase independently of
camera-relative projection and bound clock precision for long sessions.
Invalidate optional previous-pose history on a clock or revision change.
Calm reproduces rest pose, including on an explicitly reported lower profile.

### Submit a cooked stand

Read the page set against the accepted terrain binding with
`ReadFoliagePageSet`. For each species key and variant, call `ExtractFoliage`
with the sample spacing, World origin at lattice height zero and the remaining
page and byte budgets. Charge the returned `FoliageResidency` once per shared
stand. The owner copies transforms, ranks, keys and page runs. Its source may
then expire. An empty variant needs no draw. A failed extraction preserves
both the previous owner and its accounting.

Use one `RenderGraphItem` per static mesh part. Set `FoliageOrNull` to the
address of the stand owner and keep the item transform at identity. Share
the same owner between bark and leaves. Set `FoliageLodMesh` and a positive
`FoliageLodPixels` together for a single-material coarse part. Both levels
use the near part's material. Advance the geometry revision on replacement.
The default material graph accepts rigid opaque and masked parts. Keep
the default solid draw family and set `SceneShaderMaterial::IsAlphaMasked`
and `AlphaCutoff` on a leaf material. The separate static masked technique
requires its own per-draw uniforms and is outside this profile. Ray and
visibility-buffer graphs reject the stand. Dynamic diffuse probes also
return `Unsupported` because their geometry builder cannot yet expand the
placement transforms. Turn off dynamic probes before submitting the stand. Query
`GetWorldFeatureSupport(programs, WorldFeature::Foliage)` before submitting.
A lower-level player sets `SceneItem::FoliageOrNull` and uses `CreateSnapshot`
and `PrepareView` on the portable raster profile.

Set `EnableLod`, `LodWidth` and `LodHeight` from the physical viewport.
For standalone views, pass the last accepted view of the same snapshot
in `PreviousFoliageView`. For camera-only graph updates, keep a stable
nonzero content revision until a non-camera input changes. The graph
then carries the previous view automatically. A zero revision requests
a fresh snapshot and loses the LOD history. Keep the accepted view
until its replacement is ready. Density affects only stands
extracted with `IsCosmetic`. `FoliageDensity` caps the fraction retained.
A positive `FoliageDensityPixels` also caps it by projected diameter divided
by that threshold. Light views retain the full authored casters. The
addressed random rank uses the domain, layer, signed cell and slot.

`Limits::FoliageInstances` counts submitted rows, including each mesh part.
`FoliageUploadBytes` limits their upload per view and per deferred shadow
atlas. Draw packet capacity remains separate. An exhausted limit returns
`CapacityExceeded` before upload. Reduce the eligible stand, lower cosmetic
density, or increase the relevant limit and the backing storage budget.
The caller owns publication of matching terrain and stand revisions.

For a standalone pick, use the same view and mesh selection with
`ShouldEncodePicking` on a black linear RGBA8 target. Use `renderer_flat`
or `renderer_material` with the same mask, UVs and cutoff. Supply
`ViewReport::FoliageKeysOrNull` and `DetailCapacity` for all visible
instances. Zero is background. For any other RGB value, subtract one from
`R + 256 G + 65536 B` to index the returned keys. A key persists across
views even when the pixel index changes.

### Direct raster measurements

The hidden `[foliage-stress]` case in `ludus_renderer_render_tests` encodes
250,000 roots in 64 pages of 32 m, centred on the origin. It draws a
single-triangle mesh across the stand and clips the left edge. The mixed
case alternates two species and selects an authored smaller triangle on
the second. The control submits intersecting pages whole. The test compares
all RGBA bytes and requires visible green pixels. Run `[foliage]` separately
for default graph color, depth and picking, and run the section
`a cooked caster outside the camera still shadows the receiver` in the
mesh area light test for the independent light view.

Measured on Linux x86-64 with Mesa 25.0.7 software Vulkan, Clang 23
Development, 1920 × 1080, one warm-up followed by 20 frames. Times are
milliseconds, p50 / p95. CPU covers prepare and submit. Device timestamps
cover the acquired frame including clear and exclude readback. These are
absolute costs for the flat stand. The incremental physical GPU budgets
below still require a matching terrain-only control and physical hardware.

| Species | View | Cull | Draws | Instances | CPU ms | Device ms | Green pixels |
| --- | --- | --- | ---: | ---: | ---: | ---: | ---: |
| One | Stand | Individual | 1 | 250,000 | 32.01 / 36.64 | 114.64 / 135.35 | 157,125 |
| One | Stand | Page | 1 | 250,000 | 31.20 / 40.81 | 119.76 / 154.79 | 157,125 |
| One | Edge | Individual | 1 | 16,500 | 4.72 / 5.64 | 7.01 / 9.20 | 10,475 |
| One | Edge | Page | 1 | 29,000 | 4.10 / 6.11 | 10.67 / 15.87 | 10,475 |
| Mixed | Stand | Individual | 2 | 250,000 | 43.97 / 65.87 | 123.93 / 179.08 | 100,375 |
| Mixed | Stand | Page | 2 | 250,000 | 54.04 / 74.57 | 123.66 / 204.58 | 100,375 |
| Mixed | Edge | Individual | 2 | 16,500 | 7.28 / 12.45 | 9.11 / 13.50 | 6,737 |
| Mixed | Edge | Page | 2 | 29,000 | 5.50 / 9.66 | 14.68 / 20.03 | 6,737 |

Individual culling at the edge saves 12,500 instances and 2,400,000
upload bytes at constant draw count. It costs more median CPU time in
both edge views. Keep the individual test on intersecting pages and skip
it on contained pages. Each visible row costs 192 bytes, or 48,000,000
bytes across the stand. The mesh allocation stays at 252 bytes for one
mesh and 504 for two through snapshot creation. Peak logical RHI resource
bytes were 48,000,252 and 48,000,504. Renderer host storage reached
51,851,536 bytes excluding the extracted arrays. The green pixel counts
measure final coverage only. This test does not measure masked overdraw.

The installed SDK's `renderer.html?foliage&backend=webgpu` and
`backend=webgl2` cases in `renderer-browser-test.mjs` compare three visible
placements and a gap against four individual draws, including one beyond
the clip volume. Pinned Chromium 140.0.7339.186 with SwiftShader matched
both images over the two backends and completed 120 frames per case.
Set `LUDUS_TEST_FOLIAGE=1` on the native SDK renderer consumer for the
same scene and add `LUDUS_TEST_FOLIAGE_REFERENCE=1` for individual draws.
Add `LUDUS_TEST_FOLIAGE_COARSE=1` or the browser's `coarse` query flag
to enter the same 20 px threshold from below. Both paths check placement
keys and the retained silhouette at 19.2 px. The editor preview fixture
shares this stand, these meshes and thresholds. The portable browser
checks cover flat instancing. They do not exercise deferred shadows,
material cutouts or the native timing queries.

### Ground-level cost and coverage

The third `[foliage-stress]` route fills a 256 m square on a 0.5 m
lattice. Two intersecting paths, a 16 m terrain hole and a rectangular
exclusion leave exactly 250,000 placements. This synthetic input exercises
the page writer, reader and World extraction. It bypasses procedural
seeding. The smaller grass test below also exercises the cook.

From 1.6 m up, move from z = 12 to 7 m along the path in 0.5 m steps
and back, facing (0, 0, −32). Run the identical poses with terrain alone.
Each frame draws terrain, then opaque red triangles, then green masked
blades with a two-texel mask and an 8 px LOD threshold. Keep color and
depth between passes. Each pass has a nonblank color probe. Measure one
warm-up and 20 poses at 1920 × 1080. The camera retains the last ready
view while preparing the next one.

| Work | CPU ms p50 / p95 | Device ms p50 / p95 |
| --- | ---: | ---: |
| Terrain | 0.14 / 0.20 | 27.87 / 51.55 |
| With both species | 93.28 / 152.49 | 188.78 / 237.25 |
| Increment per paired pose | 93.14 / 152.35 | 160.71 / 227.03 |
| Opaque pass, one triangle per instance | — | 76.22 / 116.45 |
| Masked pass, two near triangles or one far | — | 82.61 / 105.10 |

These software Vulkan measurements shared four virtual CPUs with a build.
Per-pose increments clamp negative differences to zero. Both p95 values
exceed the reference targets. The adapter runs rasterization on the CPU,
so these measurements cannot isolate a physical GPU bottleneck. Three
foliage draws per frame suffice. There is no evidence here for a merged
mid-distance mesh or a change to indirect submission.

Peaks by draw were 34,865 bark instances, 4,058 near and 30,813 far
blades. Peaks need not coincide. Peak foliage upload was 13,389,312 bytes
with zero deferred instances. Renderer host storage reached 8,215,220
bytes plus the two stands (64 bytes per placement and one run per
nonempty species-page). The device counter's session high-water mark
was 48,000,504 bytes, including earlier views. Across 20 masked passes
the driver reported 4,627,228 fragment invocations and the same number
of passing samples for 3,655,703 final green pixels, a ratio of 1.27.
The equal counters do not resolve rejected texture samples. Use the
reported fragment work per final pixel as an overlap indicator.

In a second run, a four-page burst changed yaw around the central seam.
F1 retained the old snapshot and rebuilt both species, keeping every
root and rank fixed. The full rebuild and validation took 279 ms on
the loaded host, including encoding, decoding, negative budget tests
and identity checks. This is an end-to-end test duration. See the [streamed seam](#streamed-seam-evidence) for tile replacement costs.

### Grass transitions and rank decision

Run `[foliage-sweep]` in the native renderer pixel executable. Cook a
16 m square with 4 m pages, a signed seam, a hole and an increasing
density mask. Move 1 m towards the origin and back in 0.1 m steps from
z = 11 m. Repeat the start pose. Use a 320 × 180 viewport, a 12 px
density threshold, a 7 px mesh threshold and the same alpha mask.
The eye heights are 1.6 m and 0.25 m. The fixed control keeps every
eligible blade at the near LOD. Thin the same roots, then enable LOD.
The unchanged pose must give zero change. The test checks clearing
membership, unique IDs, inclusion in the control and unchanged cooked
bytes. The renderer unit suite also checks nested ID sets and root
contact within 1 mm on a refined cut where the coarse error is 0.5 m.

Each error triple gives the maximum absolute difference in green pixel
count from the full mask in the left, middle and right thirds of the
lower half. Jump is the worst change in local coverage in percentage
points. Reproject the terrain beneath each pixel into the previous
view, excluding holes and terrain outside either frame. Count each ID
entering or leaving across the sweep. CPU covers prepare and submit.
Device time covers the masked pass. Times use the same software Vulkan
setup in milliseconds over 20 moving frames.

| View | Rank | Mesh | Error in pixels | Jump | ID changes | CPU p50 / p95 | Pass p50 / p95 |
| --- | --- | --- | ---: | ---: | ---: | ---: | ---: |
| Ground | Full | Fixed | 0 / 0 / 0 | 0.94 | 104 | 0.54 / 3.74 | 2.32 / 3.41 |
| Ground | Random | Fixed | 100 / 139 / 158 | 0.91 | 154 | 2.81 / 3.98 | 1.55 / 2.62 |
| Ground | Random | LOD | 104 / 148 / 170 | 0.89 | 154 | 2.52 / 23.11 | 1.52 / 2.18 |
| Ground | Spread | Fixed | 83 / 139 / 128 | 1.10 | 166 | 2.65 / 4.98 | 1.67 / 2.85 |
| Ground | Spread | LOD | 88 / 146 / 156 | 1.10 | 166 | 3.03 / 6.55 | 1.77 / 3.56 |
| Ground | No wrap | Fixed | 91 / 103 / 155 | 0.98 | 166 | 2.67 / 4.14 | 1.49 / 2.15 |
| Ground | No wrap | LOD | 92 / 115 / 178 | 0.95 | 166 | 2.69 / 3.83 | 1.39 / 2.51 |
| Grazing | Full | Fixed | 0 / 0 / 0 | 3.59 | 96 | 1.28 / 3.92 | 2.36 / 3.78 |
| Grazing | Random | Fixed | 20 / 35 / 8 | 3.56 | 150 | 2.04 / 6.00 | 1.62 / 2.87 |
| Grazing | Random | LOD | 20 / 37 / 7 | 3.63 | 150 | 2.42 / 5.18 | 1.57 / 2.78 |
| Grazing | Spread | Fixed | 22 / 38 / 8 | 3.40 | 160 | 2.98 / 5.13 | 1.82 / 2.98 |
| Grazing | Spread | LOD | 22 / 36 / 8 | 3.48 | 160 | 3.02 / 12.83 | 1.84 / 4.54 |
| Grazing | No wrap | Fixed | 31 / 36 / 14 | 3.56 | 168 | 2.75 / 5.01 | 1.43 / 2.51 |
| Grazing | No wrap | LOD | 31 / 35 / 14 | 3.63 | 168 | 2.71 / 15.09 | 1.32 / 3.76 |

The fixture allows an extra 0.5 percentage point above the full-density
jump. This regression limit isolates change added by thinning and LOD from
motion in dense grass. The random route adds at most 0.04 point. Keep
hard transitions for these blades. This test does not establish a crown
coverage budget for a tree. There is no named failing tree or matched
triangle budget here to trigger a leaf merge or atlas comparison.

The rank comparison orders each page by addressed random sample or
farthest-first weighted by the mask. Convert each order to rank midpoints
so all methods retain the same count per page at a fixed fraction. Verify
the ranks again in isolation in reverse page order. Production thresholds
use the random samples directly. Variance is mean squared count error
from the target share over 64 squares of 2 m. Gap is the maximum distance
from a dropped root to a kept root in its page. Border is retention within
0.25 m of page edges divided by the target. Gradient is the right minus
left half-page retention in percentage points.

| Kept | Rank | Variance | Gap m | Border | Gradient |
| --- | --- | ---: | ---: | ---: | ---: |
| 1/2 | Random | 3.07 | 1.39 | 1.02 | −0.18 |
| 1/2 | Spread | 2.15 | 1.65 | 0.99 | +1.67 |
| 1/2 | No wrap | 1.48 | 0.74 | 1.30 | −4.62 |
| 1/4 | Random | 2.44 | 2.12 | 1.06 | −3.05 |
| 1/4 | Spread | 0.90 | 2.08 | 1.04 | +4.72 |
| 1/4 | No wrap | 1.39 | 1.50 | 1.72 | −0.83 |
| 1/8 | Random | 1.51 | 2.71 | 1.17 | −5.06 |
| 1/8 | Spread | 0.86 | 2.87 | 1.20 | +2.34 |
| 1/8 | No wrap | 0.62 | 2.54 | 2.21 | +0.86 |

Wrapping limits the control's border bias. Spread improves count variance,
but increases the ground-level jump and does not consistently reduce
grazing error. Ordering 4,096 roots took 0.59 ms for random, 46.34 ms
for wrapped spread and 54.79 ms without wrapping. The comparison used
65,536 scratch and 16,384 output bytes. Keep addressed random sampling.
It needs neither a sort nor an additional per-page buffer in production.

### Density rank probe

A standalone CPU probe thinned synthetic placements that follow the cook's
jitter and priority rule on a flat, equal-radius region of 64 × 64 minimum
distances (d) with 16 d pages. It is not the shipped cook, and it measured
neither rendered coverage nor motion. With uniform density and a candidate cell
of d ÷ 2, the variance-to-mean ratio of counts in windows of about 16 kept
placements was as follows (mean of four seeds, lower is more even). The last
column is the kept density within d ÷ 2 of a page border at 1/8, relative to the
page average. A random rank expects 1, so departures of about 0.3 are noise.

| Rank | Keep 1/2 | Keep 1/4 | Keep 1/8 | Border density |
| --- | --- | --- | --- | --- |
| Random | 0.75 | 1.05 | 1.23 | 1.27 |
| Recursive tile order by candidate cell (Ahmed et al.) | 0.65 | 0.62 | 0.76 | 1.03 |
| Page farthest-first, no wrap-around | 0.23 | 0.21 | 0.39 | 2.52 |
| Page farthest-first, wrap-around | 0.22 | 0.21 | 0.21 | 0.93 |

A second run (six seeds) painted a density ramp from 3 % to 100 % of capacity.
It measured the variance of kept counts around the authored share, relative to
the expected count, and the largest difference in retention between the denser
and sparser halves of a page column, averaged over seeds. Local spacing is the
distance to the twelfth-nearest placement in the page.

| Rank | Count error at 1/2, 1/4, 1/8 | Retention difference at 1/2, 1/4, 1/8 |
| --- | --- | --- |
| Random | 0.47, 0.69, 0.84 | 15 %, 33 %, 44 % |
| Wrap-around | 0.28, 0.35, 0.44 | 21 %, 28 %, 28 % |
| Wrap-around, divided by local spacing | 0.24, 0.33, 0.44 | 10 %, 17 %, 21 % |

The brute-force order took 11 ms of CPU time for a page of 1,000 placements and
189 ms for 4,000 on a loaded Apple M5, so a 250,000-placement target needs a
grid search or cook-time preparation.

## World authoring and packaged play

### Paint foliage in World

Select a terrain and choose **Paint Foliage…** in the viewport toolbar, its context
menu or the World entity menu. The Terrain dock shows only the foliage rows, and
every row works with Properties hidden.

1. Choose a plant under **New layer** and use **Add layer**. The four built-in
   plants are Broadleaf Tree, Conifer, Shrub and Grass. A layer starts empty.
2. Choose **Paint**, set **Radius** and **Amount** and drag on the terrain. The plants
   appear while you drag. Release keeps the stroke as one undo step, and Escape
   brings back the previous view.
3. Read the report. It gives the area under the brush and the plants standing
   there. Crosses mark ground under the brush that grows nothing. The report names
   the reason (too steep, erased, or water, a bank or a crossing) and what to change.
4. Choose **Erase** to clear ground for the selected layer. Cleared ground stays free
   under later strokes until you paint it with **Replant erased ground** on.
5. Choose **Inspect** and click a plant to read its layer, cell and slot. **Remove
   plant** takes away only that plant. **Restore removed plants** brings back every
   plant removed from the layer.

A brush changes only the layer selected in **Layers**. The label above the viewport
names the tool and that layer, and the dock's status names it during a drag.
Selecting another layer during a drag drops the stroke. **Density**, **Coverage without
strokes**, **Steepest ground** and **Seed** are drafts, shown in the viewport until
**Apply Layer Settings** keeps them as one undo step or **Cancel** drops them. Switching
layers keeps each layer's draft. Adding or removing a layer, removing a plant and
painting commit at once, so finish or cancel a settings draft first.

![The Paint Foliage dock on macOS with a broadleaf and a grass layer. The label above the viewport names the tool and layer. The last erase stroke's outline surrounds the clearing it left in the grass. The panels and the Metal frame were captured separately at the same moment and joined](../assets/foliage/paint-dock.png)

![The same World after the view turned and changed size. The black shapes are shadows: this World has a sun and no sky light](../assets/foliage/paint-world.png)

**What is stored.** The terrain recipe (version 11) holds the layers, their strokes
in terrain-local metres, the removed plants and the lattice identity. The plants are
never stored: opening the World cooks the same keys, transforms and page bytes
again. An edit recooks only the pages within its reach. The
coverage, clearings and strokes of one layer never change another layer's mask.
Layers of the same kind compete for room: Broadleaf Tree with Conifer, Shrub with
Shrub and Grass with Grass. Editing one of them can add or remove plants of the
other where they meet. Layers of different kinds never move each other's plants,
although a stroke can recook a page that holds both.

**In a sequence.** Plants are cooked in World space, so they do not follow a terrain
that the [Sequencer](sequencer-cinematics.md) moves. The preview hides them while a
sequence hides their terrain or takes it away from its place in the World, and the
Sequencer status names the terrain. Keying the terrain at its authored transform
shows them again.

**Changing the ground.** Sculpting and new source heights keep every plant's key and
move it to the new surface, or exclude it where the ground became too steep or
wet. Changing Width, Depth or Samples per side can move the terrain samples that
the lattice counts from. The dock then refuses the draft, keeps the last view and
offers **Replace lattice…**. Its confirmation counts the removed-plant entries
that will be dropped and defaults to **Cancel**. The strokes stay, but every plant gets
a new identity. The replacement is part of the same undo step as the terrain edit.
A smaller footprint that cuts strokes asks for the same kind of confirmation.

**Placement and drawing.** A stroke stores its shape. The mask interpolates between
terrain samples, so a plant can stand up to one sample outside the ring. Roots rest
on the terrain's drawn triangles.

| Limit | Value |
| --- | ---: |
| Layers per terrain | 8 |
| Strokes per layer | 64 |
| Removed plants per terrain | 1,024 |
| Plants per terrain | 60,000 |
| Plant parts drawn in one World | 250,000 |

Foliage needs square terrain cells, a level terrain and a uniform scale. The dock
names the value to change otherwise. Static light bakes, player collision and
Explore as Player ignore plants.

**Which graphs draw it.** The default raster graph draws painted foliage in the World
viewport and in cooked scenes. A graph that traces rays, reads a visibility buffer or
uses Dynamic GI draws the World without its plants, and the viewport says so. A
packaged player with such a graph stops with
`RenderGraphSceneRejection::Foliage` and names the repair instead of silently
dropping the plants.

### Check a cooked scene against its World

The scene export manifest records one `foliage` entry per terrain with its
placement count and `placementsSha256`, the SHA-256 of the page set after its
header. Equal digests mean the same keys, transforms, layers, species and pages.
`tests/sdk_consumer/cooked_foliage.cpp` mounts a cooked World with the installed SDK
and prints the same values. `tests/sdk_consumer/cooked_foliage/` holds that World's
scene and its manifest. A test of the Editor cooks the World again and compares
them, so a changed cook cannot leave an old fixture behind. Regenerate both files with
`cmake --build <build> --target ludus_generate_cooked_foliage`.

![The cooked World mounted by the installed SDK: Vulkan on the left, WebGPU on the right, both with 686 plants. The flat colours belong to the sample's renderer](../assets/foliage/cooked-sdk.png)

### Harvest one tree in a finite World

The installed SDK exercise in `tests/sdk_consumer/foliage.cpp` uses
`Ludus::GameplayPhysics` and `<ludus/gameplay/physics/interactive_tree.h>`.
It advances the World through explicit `TickDriver::Step` calls at the default
60 Hz fixed rate. The application owns the simulation demand and the save slot.
Painted plants stay decorative until the game binds one.

1. Construct an `InteractiveTree` with the World entity registry, geometry
   store and the collision world attached to that store. Give the tree exclusive
   ownership of one placement. Keep the services alive until tree destruction
   in a structural phase with all collision reads finished.
2. After committing terrain, validate its LUFOL page set against the domain and
   terrain revision. Call `TryInstall` with the page view and a `TreeRecipe`.
   Use the same lattice origin and sample spacing as `FoliageExtraction`.
   Supply the species key, the full placement key (domain, cell X/Z, layer,
   slot), and a positive mesh-space trunk radius and height. Height must
   exceed the diameter. The capsule starts at the cooked root and follows
   the scaled local Y axis. Yaw leaves its circular cross section unchanged.
3. At the structural Commit of a fixed tick, after releasing query views,
   call `TryCommit(frame.Version, hasDemand, TreeAction::UpdateDemand)`.
   Require success before simulating against the trunk. Leaving simulation
   range releases the collider and shape. Camera visibility never controls
   that decision. Resolve a ray hit against the current `Trunk` handle and
   retain the observed version with the interaction.
4. Commit `Harvest` for the resident tree. The same operation removes the
   proxy, suppresses its placement and creates a nonblocking harvest entity
   at `RootToWorld`. A full registry preserves the standing tree. `Reset`
   removes the entity and restores the proxy if demanded. Free capacity
   before retrying a failed transition. Discard stale commands after a
   version change and resolve the next hit again.
5. Copy the committed frame for extraction. Set `SuppressedKey` on every
   mesh part, advance the World geometry revision on replacement and skip
   empty stands. Keep the last drawable view and its version during a delay
   or failed upload. Publish ready work only if the captured session and
   revision still match. A stale image cannot supply a current hit.
6. Store the exact `TREE_SAVE_BYTES` returned through `TrySave` in the
   game's save. Pass the populated `TreeSave` to the next `TryInstall`
   before drawing or admitting collision. Reload resolves the placement by
   key and recreates a harvested entity with a fresh identity. If the version,
   key, species or state tag is invalid, retain the save and restore matching
   content before retrying. Passing no save explicitly starts a new tree.

For eviction and reload, restore the delta from the [prepared tile](#stream-a-native-world-view) before publishing the returning view.

## Qualification and backlog

Use a reproducible 256 × 256 m terrain, 32 m placement pages and 250,000 cooked
placements as a stress target. Include a negative-coordinate seam, a hole,
paths, mixed exclusions, a ground-level sweep, an off-camera caster and a dirty
page burst. Compare against the same terrain with foliage disabled for
incremental frame cost, and against small unbatched draws for output
correctness. Record p50/p95 timings, peak CPU/GPU bytes, upload bytes, cutout
overdraw and admitted/deferred instance counts. Initial targets on a named
native reference GPU at 1080p/60 Hz are 0.75 ms p95 incremental CPU cull and
submission and 2.5 ms p95 incremental GPU work. Browser software GPU runs
establish correctness. Browser performance claims require measurements on
declared hardware.

| Slice | Evidence |
| --- | --- |
| [F0 — Terrain placement and cook](https://github.com/The-Ludus-Project/Ludus/issues/1694) | Serial, shuffled, parallel and isolated seam cooks match golden bytes in the declared native/browser profile. Exercise negative coordinates, holes, dirty halos, occupancy and rejection of corrupt or excessive input. |
| [F1 — Direct raster](https://github.com/The-Ludus-Project/Ludus/issues/1695) | Verify depth, color, picking, off-camera shadows, LOD, failed uploads and the stress benchmark on declared profiles. |
| [F2 — World authoring and SDK](https://github.com/The-Ludus-Project/Ludus/issues/1696) | [Paint Foliage](#paint-foliage-in-world) paints, erases, inspects, undoes, saves and reopens with Properties hidden, and keeps the last view while a draft is pending or refused. The [installed SDK](#check-a-cooked-scene-against-its-world) mounts the Editor's cooked scene natively and in a browser with the same placement digest. Physical Vulkan and D3D12 adapters remain open in the [GPU coverage ledger](../development/gpu-coverage-ledger.md#ledger). |
| [F3 — Wind](https://github.com/The-Ludus-Project/Ludus/issues/1697) | Verify exact calm, bounded gusts, roots, pass agreement, rebases, long clocks and measured deformation cost. |
| [F4 — Interactive trees](https://github.com/The-Ludus-Project/Ludus/issues/1698) | Qualify one harvestable tree, matching collision, persistent promotion, failure rollback and independent collision residency. |
| [F5 — Streamed foliage](https://github.com/The-Ludus-Project/Ludus/issues/1701) | [Joint publication and retirement](#streamed-seam-evidence) under reordered completion, device loss, memory pressure and tree eviction. |
| [Conditional GPU visibility](https://github.com/The-Ludus-Project/Ludus/issues/1699) | Prototype only if CPU visibility or submission misses the budget. Compare same-scene visibility and LOD with bounded compaction, explicit overflow and direct fallback. Qualify compute-to-draw hazards and avoid synchronous count readback. Review indirect capabilities under [#1237](https://github.com/The-Ludus-Project/Ludus/issues/1237). |
| [RT1 instanced reference](https://github.com/The-Ludus-Project/Ludus/issues/3027) | Traverse shared species-variant BLASes through per-placement `LUFOL` transforms in both the CPU oracle and `ReferenceTraversal::GpuCompute`. Verify parity against expanded triangles on a small control and memory/trace budgets on the 250,000-placement fixture in World and the installed SDK. |

### Decision order for direct raster

For [F1](https://github.com/The-Ludus-Project/Ludus/issues/1695), first freeze a small unbatched scene and its expected
placement keys. Mark an interior bark pixel, an accepted and rejected leaf
sample, a caster visible only in the light view and a root at the page
seam. Verify that removing each contributor changes its intended probe.
Two empty passes could otherwise agree in color, depth and picking. Retain
the old page revision across a failed upload and a retry. Compare the
visible and committed keys as well as the images.

Then separate the decisions on the stress route.

| Vary | Hold fixed | Decision |
| --- | --- | --- |
| Placement count | One species, authored LOD and view | Check unique mesh bytes stay constant. Attribute growth to placement storage, upload and pass counts. |
| Density rank | Same cooked pages, eligible roots, fixed mesh LOD and retained count | Compare random and page-local ranks at the same poses. Require nested IDs and unchanged clearing and seam behavior before judging coverage. |
| Mesh LOD | Same density and root identities | Measure crown loss and frame-to-frame jumps on approach and retreat, including a stationary control. |
| Batching | Same eligible placements, per-pass visibility and measured quality | Compare the mixed-species pass costs against the direct baseline and the budgets above. |

Set local coverage tolerances before evaluating the sweep. For each run
record the camera track, resolution, adapter and per-pass work. Separate
a measured submission bottleneck from masked overdraw. The former can
justify the [visibility study](https://github.com/The-Ludus-Project/Ludus/issues/1699). The latter calls for a coverage
or material experiment. Keep the direct path when neither cost misses its
budget. Neither experiment blocks collecting the direct baseline.

## Reference decisions

The local `references/game-dev-gems-toc.md` identified the material below.
The proposal adapts the techniques to Ludus's current platform and World
contracts. Its performance targets require new measurements.

- Thanks to **Josh Klint**, *Vegetation Management in Leadwerks Game Engine 4*,
  *Game Engine Gems 3*, ch. 4, pp. 53–71. Compact placements share identity
  and transform across rendering and collision. Explicit cross-layer occupancy
  and persistent deltas cover the additional terrain use cases.
  [Existing chapter review](procedural-content-generation-gems-review.md#vegetation-placement-and-collision).
- Thanks to **Abdalla G. M. Ahmed, Till Niese, Hui Huang and Oliver Deussen**,
  *An Adaptive Point Sampler on a Regular Lattice*, ACM Transactions on Graphics
  36(4), article 138 (SIGGRAPH 2017), §§3–4 and 6. Their recursive square tiles
  hold one sample each, identified by Thue–Morse words, and rank child tiles so
  that any prefix of the samples is well spread. Ludus adapts the goal of ranked
  prefixes to the [cosmetic density rank](#raster-visibility-and-wind), ordering
  the placements themselves because thinning leaves most candidate cells empty.
  It does not adopt the tiles for placement. In a reimplementation with the
  paper's 64 × 64 IDs, the adaptive tiles placed 9 % more than the cook rule with
  a narrower jitter at the same spacing, and 91 % of neighbourhoods recurred
  within 96 × 96 tiles. They also assume one radius, while the cook resolves
  mixed radii, strata and keep-outs. [DOI](https://doi.org/10.1145/3072959.3073588).
- Thanks to **Tiago Sousa**, *Vegetation Procedural Animation and Shading in
  Crysis*, *GPU Gems 3*, ch. 16 §§16.1–16.2, and **Renaldas Zioma**,
  *GPU-Generated Procedural Wind Animations for Trees*, ch. 6 §§6.3–6.5.
  Adopt independent main bend and leaf detail with stateless GPU evaluation.
  Qualify weighted vertex motion before adding hierarchies for particular
  species. [Sousa chapter](https://developer.nvidia.com/gpugems/gpugems3/part-iii-rendering/chapter-16-vegetation-procedural-animation-and-shading-crysis),
  [Zioma chapter](https://developer.nvidia.com/gpugems/gpugems3/part-i-geometry/chapter-6-gpu-generated-procedural-wind-animations-trees).
- Thanks to **Sean Feeley**, *Interactive Wind and Vegetation in God of War*,
  SIGGRAPH 2019, slides 7–10, 72–78, 86 and 95–98, and **Rupert Renard**,
  *Wind Simulation in God of War*, GDC 2019. Their producer/receiver split
  informs the wind provider. Start with an analytic source, with a field and
  card cluster proxies available for later comparison against measured needs.
  [Feeley course](https://advances.realtimerendering.com/s2019/index.htm),
  [Renard slides](https://media.gdcvault.com/gdc2019/presentations/Renard_Rupert_Wind_Simulation.pdf).
- Thanks to **Kiyavash Kandar**, *Large Scale GPU-Based Skinning for Vegetation
  in Alan Wake 2*, GDC 2024, slides 13–23 and 26–31. Pre-skinning can reuse
  deformed vertices across passes and has a separate bandwidth, residency and
  synchronization cost. Benchmark it if repeated vertex work dominates in a
  named dense near-field workload.
  [Kandar slides](https://media.gdcvault.com/gdc2024/Slides/GDC%2Bslide%2Bpresentations/Kandar_Kiyavash_Large_Scale_GPU.pdf).
- Thanks to **Rense de Boer** (*Art by Rens*), *Exploring the limits of real
  time rendering*, YouTube showcase, February 6, 2018, 0:05–1:16. Its forest
  floor, fern carpet and backlit canopy shots motivate keeping compacted litter
  in terrain surface materials ([#2339](https://github.com/The-Ludus-Project/Ludus/issues/2339)),
  authoring 3D litter as terrain-aligned clump variants whose obstacle keep-out
  uses a separate exclusion class so clumps can overlap without clipping into
  trunks ([#2492](https://github.com/The-Ludus-Project/Ludus/issues/2492) for
  optional GPU detail expansion), benchmarking backlit leaf transmission
  separately ([#1954](https://github.com/The-Ludus-Project/Ludus/issues/1954)),
  and requiring two-level instanced `LUFOL` traversal in RT1
  ([#3027](https://github.com/The-Ludus-Project/Ludus/issues/3027)). The video
  publishes no frame times or memory counts, so Ludus budgets remain governed by
  the measured targets above.
  [Showcase video](https://www.youtube.com/watch?v=qlyzo9ll9Vw).
- Thanks to **Waylon Brinck and Andrew Maximov** (Naughty Dog), *The Technical
  Art of Uncharted 4*, SIGGRAPH 2016 Talks, slides 84–102. Their wind rotates
  each vertex about the object pivot, then two pivots baked per sub-object into
  vertex data, then adds normal-based tip flutter. This gives hierarchical
  motion without stored hierarchy. Vertices farther from a pivot lag in phase,
  normals rotate with the same axis and angle, and one world-anchored gust
  function feeds every wind consumer. Ludus already shares the gust phase
  ([#1705](https://github.com/The-Ludus-Project/Ludus/issues/1705)) and
  transforms the shading frame with the deformed geometry. A baked pivot chain
  is a candidate for [#1697](https://github.com/The-Ludus-Project/Ludus/issues/1697)
  when weighted motion moves a named species' sub-branches too uniformly. Their
  particle-written world-space influence target, read once per vertex at
  constant cost for any number of movers, is a control for contact bend in
  [#2379](https://github.com/The-Ludus-Project/Ludus/issues/2379).
  [Talk page](https://advances.realtimerendering.com/other/2016/naughty_dog/index.html)
- Thanks to **Yuewei Shao and Yixin Hu** (Tencent), *BroadLeaf: Real-Time
  Cinematic Rendering of Large-Scale Forests*, GDC 2023, slide PDF pp. 13–35.
  They store a few base leaves with per-leaf transforms, replace each leaf
  with a principal-axis quad, merge quads into a leaf-level hierarchy with a
  baked atlas per level, and select and cull quads per leaf in mesh shaders.
  Ludus keeps authored mesh LODs and direct instancing, because the RHI
  exposes no mesh shaders and the WebGPU and WebGL 2 profiles draw the same
  pages. The quad hierarchy is an offline LOD candidate in
  [#1695](https://github.com/The-Ludus-Project/Ludus/issues/1695) when a
  named tree misses its far-mesh budget. Leaf-cluster occlusion is a
  conditional trial in
  [#1448](https://github.com/The-Ludus-Project/Ludus/issues/1448). The talk's
  timings and its Nanite comparison come from the authors' scenes and
  cloud-gaming GPUs and do not set Ludus budgets.
  [Slides](https://media.gdcvault.com/gdc2023/Slides/BroadLeafRealTimeCinematic_Hu_Yixin.pdf).
- Thanks to **Dietger van Antwerpen, Edd Biddulph, Pascal Gautron, Christoph
  Kubisch, Jan Schmid, Martin Stich and Magnus Andersson** (NVIDIA), *Into the
  Woods: Bringing Animated Forests to Real-Time Path Tracing*, NVIDIA RTX
  Whitepapers, December 17, 2026, "What the demo does" items 1–5 and
  "Implementation: a frame on the GPU". It summarizes their HPG 2026 paper,
  *Real-time Path Tracing of Massive Dynamic Foliage*. The demo shares plant
  geometry across instances and LODs, merges moving parts into fewer rigid
  groups with distance and replaces distant leaves with masked proxy
  triangles. It stops animating plants whose motion it estimates is
  imperceptible and rebuilds only the TLAS partitions whose instances changed.
  Its cluster and partitioned acceleration structures and opacity micromaps
  need NVIDIA Vulkan extensions or a DirectX preview. Ludus has qualified
  native ray queries only on Metal
  ([#3852](https://github.com/The-Ludus-Project/Ludus/issues/3852)), so it
  does not adopt those APIs. The portable ideas are conditional trials:
  exact precomputed leaf-opacity classes in RT1 traversal
  ([#3027](https://github.com/The-Ludus-Project/Ludus/issues/3027)), rigid
  foliage groups and partitioned TLAS rebuilds in RT3
  ([#1249](https://github.com/The-Ludus-Project/Ludus/issues/1249)), a
  projected-motion wind cutoff in
  [#1697](https://github.com/The-Ludus-Project/Ludus/issues/1697) and a far
  forest tier in [#1701](https://github.com/The-Ludus-Project/Ludus/issues/1701).
  Ludus already evaluates wind statelessly, as the demo does. Its 60 frames per
  second and 6 GB come from an RTX 4090 with DLSS Ray Reconstruction blending
  LOD transitions, so they set no Ludus budget.
  [Blog](https://github.com/NVIDIA-RTX/Whitepapers/tree/main/blogs_demos/forest_blog),
  [paper](https://doi.org/10.1145/3820021).

## Foliage wind deformation (F3, #1697)

`Ludus::GraphicsRenderer` consumes an immutable `FoliageWindDescription`
presentation snapshot (mean wind, bounded gusts, climate/override layers and
local sources in m/s) without adding a dependency on `GameplayWeather`.

- **Default calm and ABI safety:** Calm is the default (exact rest pose, rest
  normals and zero wind buffer upload). Active stands share one vertex-stage
  `StructuredBuffer<float4>` at slot `11` (`LUDUS_FOLIAGE_WIND_BINDING`,
  mutually exclusive with `LUDUS_SKIN_INFLUENCE_BINDING`), preserving the
  existing `material_layout` ABI and keeping `Instance` at 192 bytes.
- **Root-preserving motion and anchored trunks:** `foliage_wind.cpp` and its
  LUSL twin `foliage_wind.luslh` evaluate quadratic root-preserving main bend
  (strictly zero for `y <= 0`, flat-clamped above `ReferenceHeightMetres`),
  optional bounded near-field detail flutter faded over distance, and the exact
  cofactor inverse-transpose normal / Jacobian tangent transform. Per-instance
  phase comes from Philox on `(Domain, CellX, CellZ, Layer, Slot)` dimension
  `1`, remaining invariant across World rebases and long clocks. Built-in tree
  trunks set `IsAnchored = true`.
- **Pass parity and fallback:** Color, depth prepass, directional shadow atlas
  and picking passes share `ApplyFoliageWind` and the same `ViewDescription::FoliageWind`
  snapshot. Lower-capability profiles lacking vertex storage buffers, explicit
  `FoliageWindMode::CalmFallback`, invalid snapshots, and rigid shaders under
  active wind keep the exact rest pose and report
  `ViewReport::IsFoliageWindCalmFallback`. The Environment wind preview lists
  the local wind vector and per-species deformation bounds (noting anchored
  trunks).
- **Measured verification (Apple M5, macOS 26.6, Metal):**
  - `ludus_renderer_tests "[foliage]"`: **406/406 assertions in 9 test cases**
    (`ComputeFoliageInstanceWind`: **174.5 ns/instance**), including calm,
    anchored trunks, rebase/long-clock phase invariance, I3D '01 LOD-switch
    continuity (holding World time, wind snapshot and placement IDs fixed),
    and the lit vertical ribbon normal check (`x = 0`, `y in [0, 1]`, bend
    `0.5 * y^2` along `+X`, 45° tip tilt, forward vs centered finite
    differences).
  - `ludus_foliage_wind_render_tests` (Metal): **727/727 assertions** —
    pixel-exact picking parity (`0` mismatch pixels), color/depth-prepass parity
    (`0` mismatch pixels), calm fallback and anchored trunk parity (`0` diff
    pixels), lit ribbon luminance shift (`7.36 -> 78.16`, `2,246` moved
    pixels), shadow receiver shift (`1,687` moved pixels, centroid X
    `71.78 -> 86.64`), and 10-frame 192×192 depth+color timing (`19.29 ms` calm
    vs `20.89 ms` active, dominated by readback sync).
  - `ludus_editor_tests "[foliage]"`: **21 passed, 1 Linux-only skipped,
    4,137/4,137 assertions**, including built-in species wind profile and
    anchored-trunk checks.

![Foliage wind GPU pass parity contact sheet on Metal](../assets/foliage/wind-evidence.png)

*Contact sheet from `ludus_foliage_wind_render_tests` (192×192 tiles on Apple M5 Metal). Top row: calm unlit color, active unlit color, colorized active picking mask (from key `(1, 0, 0)`), calm lit ribbon. Bottom row: active lit ribbon (`J^{-T}` normal gradient from root to tip), calm shadow receiver, active shadow receiver (curved ribbon shadow arcing `+X`), and shadow difference mask (red, 1,687 moved pixels).*

**Conditional trials kept deferred:** precomputed branch response (EG '97),
rotating wind basis (EG '09), curve-skeleton bend (TVCG 29(8)), baked pivot
chains (SIGGRAPH '16), static-pose projected-motion cutoff (NVIDIA forest demo),
and nonuniform branch sampling (SIGGRAPH Asia '14). None is triggered by the
current bounded species profiles.
