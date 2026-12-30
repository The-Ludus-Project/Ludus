# Procedural content generation architecture

Status: proposed Ludus architecture, October 13, 2026. The initial draft used
`ab49fe8`; integration boundaries were reconciled with `a8e041d`.
See [P0 room scatter](#p0-room-scoped-scatter) and
[P1 staged generation](#p1-staged-scatter-generation) for the implemented
scope. Outdoor coordination remains proposed. The
[Gems and research review](procedural-content-generation-gems-review.md) records
consulted sources and the [research queue](procedural-content-generation-gems-review.md#conference-and-journal-research-plan)
maps further reading to owners, delivery slices and acceptance evidence.

## Recommendation

Build an **artist-directed, deterministic content compiler** with a small runtime
executor. A versioned recipe produces a semantic plan, domain generators turn that
plan into content, validators accept a complete candidate, and the owning world or
asset system publishes it. Keep terrain, architecture, vegetation, characters,
garments and vehicles in separate domain packages over one small core.

The common abstraction is a transformation of immutable typed data. A forest
scatter, building grammar and garment fitter share identity, execution and
diagnostics, while retaining their own representations and algorithms. Their
outputs become ordinary engine content. Production quality comes from coherent
art direction, validated asset families and explicit gameplay constraints as well
as generation algorithms.

Use current production techniques where they fit: hierarchical generation,
incremental cooking, compact instances, grammar-driven assemblies, compatible
parametric assets, bounded constraint solving and optional GPU detail. Choose the
simplest implementation that meets measured content and platform budgets. There
is no universally fastest generator across these domains.

| Concern | Default | Add complexity when |
| --- | --- | --- |
| Authoring | Versioned text recipe, focused inspector, painted controls | A graph editor makes actual recipes easier to edit |
| Execution | Native typed stages and a serial reference | Coarse CPU jobs improve representative workloads |
| Asset construction | Cook topology, fitting, UVs, collision and LOD offline | A product requires bounded runtime construction |
| World generation | Coarse semantic plans with local refinements | Regional solvers are needed for connected structures |
| Randomness | Existing Philox addressed sampling | Another numerical contract passes explicit qualification |
| Variation | Curated modules, correlated traits and style profiles | New topology adds demonstrable visual or gameplay value |
| Constraints | Construct valid content, then validate | Bounded search is necessary for a specific combinatorial problem |
| GPU | Visual fields, scatter and renderer-owned detail | End-to-end profiling repays dispatch and transfer costs |

## Fit with Ludus

Reuse [Content](content-resources.md), [FoundationMath](../modules/foundation/math.md),
[randomness](randomness.md), [FoundationMemory](memory-management.md),
[Threading](threading.md), [level loading](level-data.md) and
[world ownership](gameplay-foundations.md). Follow Ludus coordinates: right-handed,
+Y up, meters in the proposed content profiles, radians, and existing transform
composition. Import adapters explicitly convert foreign units and conventions.

The [resource coordinator](resource-management.md) supplies bounded native
coordination, immutable CPU mesh products, required dependency DAGs and explicit
replacement transactions. The [RHI](rhi-gdi.md) supplies indexed/instanced raster,
completion-scoped resources and bounded buffer compute/indirect drawing on
Vulkan, Metal and WebGPU; WebGL 2 needs an authored CPU/direct variant.
[Renderer systems](renderer-systems.md) own scene extraction, materials and
presentation. Reuse those consumers rather than introducing a PCG resource
manager or device wrapper.

The existing [terrain architecture](terrain.md) and
[terrain generation](terrain-generation.md) own ground representation, surface
queries, noise, hydrology, erosion and terrain cooking. This proposal owns the
cross-domain recipe/execution contract and its composition with other generators.
General streamed-world activation, skeleton/garment content and navigation
preparation still need their respective domain slices. Procedural recipes and
asset families need a versioned catalog-kind extension or a game-owned manifest;
the existing version 1 audio catalog cannot accept them unchanged.

FoundationThreading currently admits one graph per `JobSystem` until `Wait`.
Integrate generation into the application's admission policy or a deliberately
budgeted separate system; it cannot assume unrestricted concurrent submissions.
Browser builds use the existing serial executor and cannot block the browser
event loop. Reflection currently handles bounded scalar records; complex recipes
need their own codecs and editor models under the
[reflection contract](reflection-serialization.md).

## Architecture and ownership

```mermaid
flowchart TD
    Author[Recipes controls asset families] --> Compile[Validate and compile]
    Compile --> Recipe[Immutable recipe plan]
    Recipe --> Semantic[Semantic layout and selections]
    Semantic --> Domains[Domain generators]
    Domains --> Products[Instances meshes bindings fields]
    Products --> Validate[Content and gameplay validation]
    Validate --> Candidate[Prepared immutable bundle]
    Candidate --> Owner[Owner publication boundary]
    Owner --> World[Static content and live instances]
    World --> Present[Renderer animation and dynamics]
    Overrides[Stable author overrides] --> Semantic
    Mutations[Saved world mutations] --> Owner
    Compile --> Trace[Provenance diagnostics and inspection]
    Domains --> Trace
    Validate --> Trace
```

Three layers keep responsibilities readable:

1. **Intent:** recipes, authored curves/masks, asset families, constraints, style
   profiles and persistent edits. Designers control meaning and composition.
2. **Construction:** pure stages producing semantic plans, assemblies, fields and
   cooked products. Jobs access immutable inputs and exclusive output ranges.
3. **Consumption:** content loading, world activation, rendering, animation,
   navigation and dynamics. Each existing subsystem retains its mutable state.

Generation never inserts an entity, registers a collider, submits RHI commands or
advances cloth while evaluating a stage. It returns data and explicit preparation
requests. An integration adapter resolves these requests with the corresponding
owner before publication.

| Owner | Owns |
| --- | --- |
| Recipe document | Mutable draft, source revision, stable stage IDs and undo |
| Compiler | Validation, type checking, dependency analysis and compiled plan |
| Generation coordinator | Request identities, admission, scratch, jobs, cache leases and cancellation |
| Domain package | Algorithms, typed intermediate data, asset compatibility and domain validators |
| Content cooker | Source acquisition, dependency closure, derived products and release manifest |
| World/session | Persistent objects, mutations, activation and dynamic promotion |
| Renderer/animation/dynamics | GPU resources, poses and live simulation state |

The coordinator owns a candidate until rejection or successful transfer. Every
retained view pins an immutable generation. Cancellation invalidates publication,
then drains work and releases its storage through the existing lifetime fence.

## Module boundaries

Initially implement one consumer with ordinary native functions. Extract the
common executor after environment scatter and modular assemblies demonstrate
the same contracts. P1 made that extraction once modular assembly became the
second consumer. The digest, validated cache, trace and the demand-driven stage
coordinator that stages and publishes candidates are in `Ludus::ProceduralCore`.
Scatter keeps its typed manifest, locks and explanations; the persistent cache
store is a Content adapter ([P1](#p1-staged-scatter-generation)). The following
target layout is proposed; the core, environment, architecture and storage
targets exist:

| Location and target | Responsibility and dependency boundary |
| --- | --- |
| `modules/content/procedural/core`, `Ludus::ProceduralCore` | Recipe IDs, stage plans, bounded views, execution, diagnostics and provenance; Foundation and the Content SHA-256 digest only |
| `modules/content/procedural/spatial`, `Ludus::ProceduralSpatial` | Reusable sampled fields, spatial indices, candidates and socket assembly; Core and Math |
| `modules/content/procedural/environment` | Terrain provider adapters, biome plans, ecology, scatter and regional road products; terrain keeps its own generation/cooking contract |
| `modules/content/procedural/architecture`, `Ludus::ProceduralArchitecture` | [Regional roads, parcels and assignments](#p5-regional-planning-and-streamed-execution), building/interior plans and module assembly |
| `modules/content/plan_format`, `Ludus::PlanFormat` | Plan cells and the cooked regional tile layout, shared by planner and game |
| `modules/content/region_tiles`, `Ludus::RegionTiles` | [Runtime reader of cooked regional tiles](#read-published-tiles-in-a-game) |
| `modules/content/procedural/character`, `Ludus::ProceduralCharacter` | [Neutral human inspection](human-character-generation.md#inspect-the-neutral-adult), [body shapes](human-character-generation.md#shape-a-body), [facial identities](human-character-generation.md#shape-a-face) and [adapted rigs](human-character-generation.md#rig-a-body), then appearance and wardrobe selection |
| `Ludus::ProceduralGarment`, `Ludus::GarmentFormat`, `Ludus::PhysicsGarment` | [Storm collar](#p4-fitted-storm-collar) fitting, cooked format and cosmetic playback |
| `modules/content/procedural/vehicle` | Chassis families, sockets, assembly and physical descriptors |
| Shared procedural format | Header-only INTERFACE schema target depending only on FoundationBase; fixed-width field layouts, limits and versions shared by tools and runtime |
| Content/tool adapters, including `modules/content/procedural/storage`, `Ludus::ProceduralStorage` | Catalog, file acquisition, importers, cache storage and cooking; use Content, the existing Resources coordinator and selected generators |
| Game integration | Plans to game-owned static cells and spawn definitions; depends on GameplayWorld and selected domains |
| Editor integration | Draft/preview/inspection in `apps/editor`; Qt remains private |

Garment fitting receives a body-surface descriptor shared by the character
content boundary; it does not import character simulation. Render/rig/collision
preparation adapters depend on the appropriate consumer modules. Foundation and
the core executor never depend on RHI, GameplayWorld, animation, dynamics or Qt.
Games choose the domain targets they link. Shared cooked formats belong to
neither a cooker nor a consumer. Reuse existing scene-format records where their
contract fits; procedural-specific schemas use an independent format target.
Serialize fields explicitly with fixed widths and byte order, never native struct
padding. A cooker does not link a renderer and runtime does not link a cooker.

Use public `include/` and private `src/internal/` directories, narrow headers,
Ludus aliases and fallible storage. Kernels return explicit statuses and are
`noexcept`. Keep parsers, heavy templates, external geometry libraries and file
operations behind implementation boundaries. Ordinary content errors use
structured diagnostics; logging failure cannot invalidate a successful result.

## Content contracts

| Record | Meaning |
| --- | --- |
| `RecipeSource` | Editable schema/version, persistent stages, parameters, constraints and dependencies |
| `CompiledRecipe` | Immutable typed operations, static dependencies, capacities and execution profiles |
| `GenerationRequest` | Exact recipe generation, root seed, scope, input leases, quality profile and request token |
| `SemanticPlan` | Roads, parcels, room adjacency, ecosystem strata, body traits or vehicle layout before geometry |
| `AssemblyPlan` | Stable part IDs, asset IDs, sockets, transforms, material choices and physical descriptors |
| `GeneratedBundle` | Validated products and their dependencies, bounds, identities and provenance |
| `OverrideSet` | Author locks, masks, replacements, additions, deletions and explicit rebases |
| `MutationSet` | World-owned harvested, damaged, moved or customized state relative to an exact base |

These are typed contracts, not a single universal variant that stores arbitrary
fields. Use contiguous arrays for homogeneous records; use structure-of-arrays
only for kernels that consume selected columns at scale. An editor projection may
expose searchable attributes without requiring string lookup in generation loops.

A product declares coordinate space, units, schema, bounds, element counts and
ownership. Fields additionally declare domain, lattice origin/spacing, sample
placement, interpolation, outside-domain policy and filter support. Density
fields declare which sign means solid. A density function is not automatically
a signed distance function; distance-based collision or sphere tracing needs a
separately qualified metric or conservative bound.

A field composed from authored primitives, such as a passage graph swept into
a cave field ([#2603](https://github.com/The-Ludus-Project/Ludus/issues/2603)),
declares how far each operator can move the zero set. Culling primitives per
cell is valid only under that declaration. A smooth union or subtraction must
equal the hard operation beyond its blend radius `r`, as
`min(a, b) - max(r - abs(a - b), 0)^2 / (4 r)` does. Each primitive's bounds
widen by the blend radius of every later operator that can reach it. Compute
cell bounds with FoundationMath's outward-rounded
[interval enclosures](../modules/foundation/math.md#outward-rounded-enclosures).
Two requirements belong to the evaluator's acceptance and are not quality settings:

- valid samples within the band the surface extractor reads on each side of
  the zero set;
- seamless results across cell splits.

Report the operators evaluated per cell as a diagnostic.
The accepted result remains an ordinary static mesh product.

Thanks to **Alex Evans** (Media Molecule), *Learning from Failure: A Survey
of Promising, Unconventional and Mostly Abandoned Renderers for "Dreams PS4", a
Geometrically Dense, Painterly UGC Game*, SIGGRAPH 2015 Advances in Real-Time
Rendering, slides 7–38. The talk describes an ordered list of add, subtract and
colour edits. Its bounded soft blend is credited to Dave Smith. Cells are refined
4×4×4 at a time with per-cell edit lists, interval arithmetic and max-norm bounds.
Meshing back ends needed one to one and a half voxels of valid data around the
surface. Ludus adopts the bounded blend, widened culling and per-cell diagnostics
for offline field cooks. It does not adopt runtime evaluation or the talk's
point-splat renderer.
[Slides](https://advances.realtimerendering.com/s2015/mmalex_siggraph2015_hires_final.pdf)

Mesh products carry indexed geometry, material slots, validated bounds and
source-part correspondence. Collision, navigation, rig, cloth and LOD products
have their own schemas and dependency versions. A mesh's existence does not prove
that its gameplay or deformation products are ready.

## Recipes and compiled execution

Start with explicit declarative stages in a versioned text asset. JSON codecs
reject duplicate IDs/keys, unknown fields/versions, invalid types, nonfinite
values, missing resources and out-of-range sizes. A read/validate/write round
trip preserves stable IDs and emits canonical ordering and explicit defaults.

This illustrative recipe shows the common structure; operator names and exact
domain schemas are proposed:

```json
{
  "schema": 1,
  "id": "environment/pine-clearing",
  "address_schema": 1,
  "style": "styles/alpine-forest",
  "inputs": {
    "surface": "terrain/north-region",
    "exclusions": "masks/clearing-and-paths",
    "family": "families/alpine-trees"
  },
  "stages": [
    {
      "id": 1001,
      "operator": "environment.scatter",
      "algorithm": 1,
      "inputs": ["surface", "exclusions"],
      "parameters": {"spacing_m": 4.0, "candidates_per_microcell": 2}
    },
    {
      "id": 1002,
      "operator": "environment.select-and-place",
      "algorithm": 1,
      "inputs": [1001, "family"],
      "parameters": {"minimum_scale": 0.85, "maximum_scale": 1.15}
    }
  ],
  "outputs": [1002]
}
```

The root seed and requested scope belong to the invocation and its saved base
manifest. They can be exposed as editable instance settings. Reordering stages,
renaming their display labels or adding a preview must preserve their IDs.

Compile the source into a sealed DAG with typed ports, topological order, input
liveness and checked amplification bounds. The compiler validates scope
compatibility and explicit conversions between regional, cell and object data.
Loops live inside named, bounded operators with iteration/search limits; graph
cycles are rejected. A reusable subrecipe has explicit inputs and outputs and
cannot read hidden globals. Its instance identity distinguishes repeated uses.

A native operator descriptor declares its persistent ID/version, input/output
schemas, supported execution profiles, locality, capacity estimator and kernel.
Use explicit registration at startup, with module lifetime leases when required.
Avoid static constructors, runtime class discovery and function addresses in
saved assets. Adding a kernel requires a descriptor, implementation, validator,
fixtures and attribution near code materially informed by a reference.

At execution, bind a typed input view, immutable parameters, preallocated output
builder, scratch view and bounded diagnostic sink. The kernel cannot discover
files, the active world, time or RNG through global services. Failure discards its
partial builder; caller-visible output remains unchanged. Parallel callbacks
write disjoint ranges, followed by stable compaction/merge. Data needed after a
graph ends must transfer into owned bundle storage, never retain scratch views.

## Determinism and persistent identity

A reproducible base manifest contains recipe source digest, stage algorithm and
schema versions, asset/dependency digests, root seed, address layout, scope,
numerical profile and selected product versions. A seed alone is insufficient.
The [randomness persistence contract](randomness.md#procedural-persistence)
already requires versioned regeneration and independent mutations.

Keep four identities separate: authored resource/stage identity, generated object
identity, transient execution request identity, and live engine entity identity.
Generated identity never contains a pointer, array position, worker ID, cache
path, camera position or runtime entity slot. Different mesh LODs retain the same
semantic object identity.

For generated children, persist a canonical tuple such as recipe-instance ID,
parent ID, emitting stage ID and semantic child key. Child keys are grammar
production/slot keys, floor-and-bay coordinates, or fixed scatter microcell and
candidate keys. Search attempts are not successful-object ordinals. A global
recipe revision belongs to provenance, rather than changing every object ID.
An explicit identity epoch marks a deliberate incompatible layout change.

Keep the tuple as authoritative identity. Compact digests/indices are accelerators:
check tuple equality on collision and reject an ambiguous duplicate. Hashing
coordinates into 64 bits does not prove injectivity over an arbitrary world.
Regeneration maps persistent tuples to runtime entities through the world owner.

Reuse the existing addressed RNG through a checked adapter. Its public address
has a `uint64` scope, `uint32` event and `uint16` dimension; it is not an unlimited
tuple. Pin a collision-checked scope manifest over the supported generation
domain, allocate stable numeric domains and semantic dimensions, and pack logical
attempt/occurrence fields with checked widths. An overflow or collision is an
explicit admission error; extending the supported space requires a versioned
address contract. Built-in bounded-sampling retries remain internal to that
sampler, separate from procedural search attempts.

Choose appearance, structure, materials, damage and population in separate
domains. Adding a window-color draw cannot shift room connectivity or equipment.
For weighted selection use qualified integer mapping, stable candidate ordering
and explicit weights. Correlated traits are sampled from shared latent style/body
parameters; independently randomizing every property creates incoherent content.

Guarantee exact random bits under the existing RNG contract, exact ordered
semantic choices for a qualified integer/quantized profile, and same-build CPU
regeneration for its pinned arithmetic profile. Floating-point geometry and GPU
results require declared tolerances and qualification. Portable authoritative
content uses shipped cooked bytes or a separately tested canonical quantized
generator. Do not infer cross-platform lockstep from a fixed seed or fixed tick.

## Incremental cooking and cache keys

Cache pure stage products by a cryptographic content digest over operator and
algorithm version, output schema, persistent stage/subrecipe identity, canonical
parameters, seed/address profile, scope, numerical/quality profile, input product
digests and declared dependency closure. Include external tool versions and
import settings where they affect bytes. Never hash native struct padding,
unordered traversal, machine paths or timestamps as content identity.

Track precise product dependencies. Changing tree color invalidates material
selection and presentation, while an exclusion-mask edit invalidates affected
scatter scopes. A road edit invalidates its bounded terrain influence, affected
placements, collision and navigation. Whole-source provenance can change without
invalidating unrelated pure products. A stage that discovers asset choices must
initially depend on the candidate-family manifest; after selection its downstream
products can depend on the exact selected assets. Hidden catalog or scene queries
make an operator ineligible for the pure cache.

The first implementation may hash entire input tiles. Spatial dirty regions and
per-tile digests are later improvements, with conservative influence expansion.
Keep a reverse dependency index for invalidation and record the reason for every
miss. Cache eviction follows byte budgets and leases; it cannot evict a bundle
still used by a job, world, renderer or preview.

Write cache products into private staging, verify lengths/digests/schema, and
publish a completion manifest last. A cache hit validates content, rather than
trusting filename existence. A corrupt entry is discarded and rebuilt. P1's
persistent store follows this order
([persistent store](#p1-staged-scatter-generation)). Packaged
content has a manifest rooted in ordinary Content identity and needs neither
authoring tools nor a developer cache. Sources and licenses remain under the
game's asset/version-control policy. Optional distributed cooking can use the
same keys and a sandboxed worker after local reproducibility is established.

## Author overrides and saved mutations

Author changes are durable input to generation. Offer lock selection, lock
transform, replace part, exclude region, delete generated object, add authored
object, edit spline and freeze a generated subtree as ordinary content. Each
override identifies its target, property, expected base revision and precedence.
Locks enter before affected constraints are solved; final overrides are validated
again. A locked building that blocks a required road produces a conflict.

Use a fixed precedence: generated base, validated author overrides, then live
world mutations. Tombstones suppress a stable generated identity across unload
and regeneration. Moving an object preserves its identity and transfers spatial
membership through the world owner. A static object promoted to a dynamic entity
has one owner and one collision representation; retirement of the old static
representation accompanies publication of the dynamic one.

Persist the exact base manifest plus overrides/mutations. When upgrading a
recipe or asset family, retain the old base, materialize it, or run an explicit
migration that maps identities and reports orphans/conflicts. Do not silently
apply an old deletion to a different new object. Changing a seed requires an
explicit rebase decision for locks and mutations. Undo restores source data and
regenerates affected products; it does not patch transient GPU buffers.

## Large worlds and locality

Use a hierarchy of **region plan, generation cell, content product**. A region
plan defines connected roads, drainage, settlements, landmarks and gameplay
routes. Cells refine it into local terrain, assemblies and placements. Render,
collision, navigation and generation grids may use different sizes with explicit
mappings. Region size and refinement depth are product settings, not an engine
promise of an unbounded connected world.

Every operator declares one locality contract:

| Locality | Required input |
| --- | --- |
| Object local | One asset/plan and its declared parameters |
| Finite neighborhood | A radius or bounded stencil around a requested scope |
| Parent planned | Immutable regional decisions and any finite local inputs |
| Regional/global | A bounded region or complete offline domain, with explicit boundary conditions |

Propagate influence bounds through the DAG, including resampling, displacement,
filtering and a bounded number of solver iterations. Reject runtime locality
claims with unknown/unbounded support. Hydrology, global road connectivity and
erosion cannot be made independent by inventing a small halo. Resolve them in a
regional/offline plan, declare boundary conditions and publish its revision.
Cross-region connections are canonical boundary records agreed before local
refinement. Moving upstream decisions invalidates dependent regions.

Use integer cell/lattice coordinates with mathematical floor division for negative
locations, checked arithmetic and declared extent. World origin rebasing affects
consumer transforms without changing generation coordinates or identity. Store
local floating-point offsets alongside integer origins for large worlds.

Each root object has one immutable home partition defined by the identity
schema. Neighbor queries can inspect padded data but publish only objects owned
by the requested partition. Bounds may cross cells; residency dependencies load
the owning object rather than spawning another copy. A movable override changes
spatial membership without choosing a new procedural identity. Shared edges,
road crossings and mesh boundary samples use canonical boundary coordinates and
ownership independent of load order.

For terrain boundaries, share sample values and derivative support; identical
vertex positions alone do not ensure matching normals or materials. Include
filter, AO and displacement support in the halo and dirty region. Validate LOD
joins and temporal transitions separately from same-resolution joins. See the
[terrain chapter review](procedural-content-generation-gems-review.md#terrain-boundaries-and-noise).

## Constraints and failure

Construct hard invariants before optimizing soft preferences. A building plan
must connect required rooms and exits; aesthetics can then choose among valid
facades. Constraint records name their subject, source, tolerance, severity and
validator. A result records failed constraints and why a candidate was rejected.

Prefer direct construction, catalog filtering and deterministic greedy selection.
Use a small local solver for socket matching or room/module alternatives. A
Wave Function Collapse or model-synthesis operator can fill bounded adjacency
problems, but local tile consistency does not prove global connectivity. Validate
the resulting gameplay graph separately. Merrell's
[Example-Based Model Synthesis](https://paulmerrell.org/wp-content/uploads/2021/06/model_synthesis.pdf)
informs this optional family of local arrangement tools.

Search orders use stable IDs, deterministic tie breaks and an addressed attempt
index. Bound expansions, productions, candidates, solver operations and retained
history. Deterministic operation limits define outcomes; wall-clock limits only
pause/cancel work and cannot select a different successful base. A resumable
operator stores explicit continuation state and is tested against uninterrupted
execution. Ordinary coarse kernels need no coroutine framework.

Failures distinguish invalid input, unsupported profile, exhausted capacity,
out of memory, unmet constraints, search exhaustion, dependency failure,
cancellation and stale request. Bounded fallback is an authored alternative that
must satisfy the same hard constraints. Otherwise preserve the active content
and return failure. Automatic retries cannot run forever or silently relax
requirements. Validate cheap semantic failures before generating expensive meshes.

## Environment terrain and ecology

The [editable environment design](environment-generation.md) specifies
the inputs and invalidation rules for this consumer. Its preset dialog,
viewport tools, optional graph and headless build all use the recipe and
override contracts above.

### Terrain and natural structures

Consume the canonical surface and derived products defined by
[terrain systems](terrain.md) and its [generation pipeline](terrain-generation.md).
Those owners define height fields, separate cave/cliff meshes, layer ordering,
noise/filtering, hydrology, erosion, terrain queries and tile/LOD boundaries.
A sparse volumetric generator remains an optional domain for pervasive digging;
its density and meshing contracts do not replace ordinary terrain by default.

The procedural coordinator treats a terrain recipe as a typed provider with
immutable inputs, exact product revisions and declared influence support.
It supplies final surface, slope, moisture/drainage and exclusion products to
settlement and vegetation consumers. Terrain edits can alter final drainage;
downstream ecological decisions must depend on the final validated products,
not an earlier intermediate field. Regional dependencies retain the terrain
owner's boundary conditions and invalidation rules.

The [regional authoring workflow](world-building.md#routes-and-settlements)
connects routes to access points before resolving individual lots. Validate
final entrances and crossings after terrain edits. Keep an unresolved
connection visible even when the proposed centerline looks continuous.

Road and settlement plans supply stable centerlines, junction ports, protected
footprints and grading constraints to authored terrain layers. Regenerating or
moving them recomputes their influence while preserving the unmodified base.
The road domain owns grade, cross slope, curvature, bridge/tunnel decisions and
traffic clearance; terrain owns how those validated controls change its surface.
The [road review](procedural-content-generation-gems-review.md#roads-and-reversible-terrain-editing)
explains that separation. Render/physical LOD and query residency remain in the
terrain contract, independently of placement scheduling and camera movement.

### Vegetation and scatter

The [terrain foliage architecture](foliage.md) connects these generation
primitives to the foliage cook, World authoring and packaged play.

Represent dense static vegetation as compact placements referencing reusable
species assets. Derive suitability from elevation/slope, moisture, light,
distance fields and authored masks. Generate large obstacles and trees before
small strata, with an explicit occupancy product consumed by later strata.
Same-stratum candidates resolve conflicts by stable priority. Include roots,
canopies, rocks, paths and required interaction clearance in conflict policy.

For order-independent local generation, start with a fixed bounded candidate set
per global microcell. Give each candidate an addressed position and a total
priority `(sampled priority, persistent identity)`. Reject candidates conflicting
with higher-priority candidates in the full required neighborhood, including
candidates those neighbors may themselves reject. This local thinning rule
guarantees pairwise exclusion with finite support; it can underfill and is not a
maximal blue-noise sampler. Bound the pairwise exclusion radius for variable
species sizes and use symmetric conflict tests. Acceptance and transforms must
match whether a cell is built alone or with neighbors.

For finite offline regions, Bridson's
[Fast Poisson Disk Sampling in Arbitrary Dimensions](https://www.cs.ubc.ca/~rbridson/docs/bridson-siggraph07-poissondisk.pdf)
is a separate quality candidate. Its evolving active list must not be run
independently per streamed cell and assumed to preserve boundaries. Measure
spacing, clustering and anisotropy for both choices on actual species mixtures.

Cook a curated library of branch/trunk/leaf variants first. Add a bounded
botanical grammar when structural variety matters, with explicit branch/leaf
counts, pruning and wind metadata. Population scatter and individual plant
geometry are separate recipes. Promotion handles trees that are harvested,
damaged or simulated; cosmetic grass needs no entity per blade.

The [Leadwerks chapter review](procedural-content-generation-gems-review.md#vegetation-placement-and-collision)
motivates compact regenerable placement, explicit cross-layer occupancy and
shared rendering/physics data. Interactive obstacles use a common CPU/cooked
placement product. GPU cosmetic detail may differ within declared visual
tolerances, but cannot move the visible trunk away from its collider. Collision
residency follows simulation/query demand, independently of camera visibility.

## Architecture buildings and interiors

Generate meaning before mesh detail: district/road network, parcel, building
envelope, floor layout, room/door adjacency, circulation and finally facade/detail.
Reserve landmarks and required gameplay connections in the semantic plan. A
facade grammar cannot certify an interior layout. Keep a module library with
units, dimensions, pivots, sockets, material slots, collision, LOD and clearance
metadata under a named style profile.

Use bounded split/repeat/select operations for envelopes and facades. Stable
production and slot IDs identify floors, bays, doors and windows. A production
declares its allowable dimensions and expansion ceiling. Modular spans close
exactly within a qualified tolerance; exceptional corners and residual spans
select authored adapters or fail validation. Pascal Müller, Peter Wonka, Simon
Haegler, Andreas Ulmer and Luc Van Gool's
[Procedural Modeling of Buildings](https://doi.org/10.1145/1179352.1141931)
informs hierarchical shape grammar; Ludus additionally owns gameplay topology.

Rooms use a typed adjacency graph with required entrances, traversable routes,
stairs, door clearances and activity slots. Prefer authored room clusters and
bounded packing; add local search when the game needs it. Furniture placement
consumes activity and clearance zones, rather than scattering props over floors.
Connectivity tests operate on the selected navigation/collision representation.
Wall/perimeter generators take protected footprints and movement/buildability
capabilities as distinct inputs, following the
[wall-building review](procedural-content-generation-gems-review.md#architecture-and-territory-boundaries).

Emit ordinary modular instances first. Merge geometry only where measured draw
cost repays loss of editing, culling and reuse. Collision uses qualified simple
shapes or cooked geometry; lighting and occlusion products depend on the final
material/geometry revisions. The original semantic plan remains inspectable
after meshes have been merged.

## Characters and population

The [human character design](human-character-generation.md) takes the first
family from a measured neutral mesh through body and face edits, wardrobe
fit and playback in a packaged game. Its [delivery plan](human-character-generation.md#delivery-plan)
separates the human work from shared P3 assembly and P4 garment dynamics.

Separate a character's persistent gameplay definition, body/rig compatibility
family, appearance recipe and live animation state. Population plans assign
roles and meaningful trait correlations before choosing appearance. Games own
names, occupations, capabilities and social/gameplay rules; the generation core
does not infer them from mesh properties.

Start with validated fixed-topology body/head archetypes, compatible modular
parts, authored blend shapes and material variations. A rig family pins hierarchy,
joint/socket semantics, skinning conventions and bind-pose revision. Body shape
parameters stay within a cooked admissible envelope. Extreme proportions select
another validated family instead of silently stretching one rig arbitrarily.

Cook or validate selected morph combinations for seams, bind poses, skin weights,
joint limits, bounds, collision proxies and representative motion poses. Body
shape changes invalidate affected garment fit and contact/socket calibration.
Produce a character definition plus bindings consumed by the
[skeletal animation architecture](skeletal-animation.md); generation never runs
animation control or chooses combat timing.

Use population-level diversity quotas and style distributions where requested,
with bounded assignment and explicit conflicts. They are regional planning
inputs; independent per-character draws cannot guarantee a group quota. Cache
shared rig/material/garment products and avoid a new unique mesh for every color.
Hair uses curated groom/mesh families and fit metadata first; detailed groom
growth is an optional offline generator.

## Clothing and garment construction

Clothing has three distinct tasks: wardrobe selection, garment construction and
runtime deformation. The first slice selects compatible authored garments by
body family, layer/slot, theme and size. It produces ordinary skinned parts and
visibility masks with stable garment identities. This is a useful production
feature before a pattern generator or cloth simulator exists.

For parametric garments, use authored pattern panels with stable seam IDs,
measurements, grain direction, ease and closure metadata. Parameter changes
preserve panel and seam correspondence within the template's supported envelope.
Validate closed seam pairing, orientation, allowances, panel intersections and
material limits before fitting. Triangulation, remeshing and UV generation are
offline stages with versioned correspondence; a topology change invalidates skin,
cloth and LOD bindings explicitly.

Fit to a qualified body family offline. Store body-dependent rest geometry or
bounded deformation coefficients, transferred skin weights, seam constraints,
collision proxies and fit bounds. A coarse simulation mesh drives a separate
render mesh through validated barycentric/cage bindings. Test fit at envelope
boundaries and representative poses; interpolation among fitted bodies is not a
proof against clipping. Epic's
[parametric outfit workflow](https://dev.epicgames.com/documentation/metahuman/create-a-metahuman-parametric-outfit-asset)
supports treating body/cloth correspondence as explicit content dependencies.

Layered garments declare clearance, coverage and exclusions. A body-hide mask
can prevent hidden surface rendering, but cannot establish cloth collision
correctness. An unsupported outfit returns a compatibility error or selects an
authored alternative. Preserve hero details through art review and replacement
assets rather than escalating solver complexity automatically.

Live cloth belongs to a dynamics owner after publication. The generated asset
supplies rest state, constraints, pins, material parameters and render bindings.
Begin with a qualified XPBD implementation for cosmetic cloth if the product
needs dynamics, with fixed substeps/operation budgets, reset and LOD transition
policies. [Macklin, Müller and Chentanez's XPBD paper](https://matthias-research.github.io/pages/publications/XPBD.pdf)
informs compliance semantics; collision, convergence and visual quality still
need testing. Distance reduces simulation detail without changing the wardrobe.
Gameplay-significant cloth requires a separate authority/replay contract.
The [cloth Gem](procedural-content-generation-gems-review.md#garments-and-live-cloth)
informs buffer separation and connectivity, rather than garment construction.

## Vehicles and mechanical assemblies

Generate a validated vehicle definition from a chassis family, rather than
arbitrarily attaching random parts. Families define supported wheel/axle layouts,
wheelbase/track ranges, clearance, body envelope, attachment sockets, suspension
travel, drivetrain capabilities and compatible visual modules. Aircraft, boats
and tracked vehicles use their own typed family constraints.

Use the shared socket assembly vocabulary: connector ID/type, local frame,
permitted transform range, compatibility and clearance. The vehicle package
adds physical and mechanical constraints. Validate wheels within travel range,
steering/door sweeps, axle alignment, body clearance and attachment transforms.
Materials, trim and wear vary independently of structural domains.

Emit one inspectable assembly plan and separate render, collision, rig/control
and physical products. Aggregate mass, center of mass and inertia from qualified
part descriptors in the common coordinate frame, including rotation and
parallel-axis translation. Reject nonfinite or invalid physical values. A
decorative mesh edit does not alter handling unless its physical descriptor
changes. Breakable parts retain semantic identity through dynamic promotion.

Cook meshes, collision and common variants. Runtime customization selects
compatible parts, evaluates bounded assembly constraints and prepares a candidate
vehicle before replacement. The dynamics system owns motion and contacts;
generation does not become a second vehicle-physics engine. Test the complete
selected definition against the game's vehicle controller and terrain profiles.

## Runtime activation streaming and cancellation

Requests carry session/world identity, request generation, recipe/input revisions,
target scope, mutation revision and execution profile. Completion does not grant
publication rights. The coordinator discards stale results after any relevant
identity or revision changes, even if their bytes are otherwise valid.

Use the states Requested, Admitted, Generating, Validating, Preparing, Ready,
Published and Retiring, with explicit Failed/Cancelled exits before publication.
External I/O completes through owned input records; it never blocks a CPU job.
Reserve active-plus-candidate peak memory and all required consumer capacity.
Pin dependencies through jobs and through each consumer's retirement fence.

Preparation must resolve required collision/navigation/rig/resource products
before activation. Publication runs on the world owner at a structural safe point.
Within an activation unit, prepare a no-fail commit or swap one prepared immutable
cell/asset handle. If consumer registration can still fail, stage it in an
inactive candidate and discard that candidate on failure. Do not claim a
transaction across arbitrary RHI, physics, audio and world calls. The previous
revision remains active until the replacement is fully prepared.

For live replacement, preflight conflicts with players, dynamic bodies and saved
mutations. Game policy can defer activation or relocate through a checked command.
Switch collision/navigation and semantic identity consistently; visual products
may lag only under a declared safe fallback. Never place a player into terrain
whose collider is awaiting generation.

Prioritize runtime work by gameplay dependency, travel horizon and residency
sources. Add hysteresis to loading/eviction, bound pending requests and coalesce
superseded edits. Cosmetic quality can drop under load. Required content either
stays resident, delays entry with game-owned behavior, or reports a fault. The
schedule changes availability, not the chosen procedural base.

## Performance and capacity

Reduce repeated work and output size first: share semantic plans, reuse mesh
modules, generate only required products, batch homogeneous candidates and avoid
entities/colliders for cosmetic instances. Precompute immutable selection and
compatibility tables. Coarse range jobs amortize scheduling; stable prefix sums
and compaction can construct dense outputs without contested append counters.

Use two passes when useful: count/validate amplification, reserve checked
capacity, then emit into exclusive ranges. Both passes see identical inputs and
addressed choices. Variable searches retain bounded choices/results between
passes or use a conservative ceiling rather than rerunning a different search.
Scratch allocation is per request/worker, accounted and reused. Promote only
owned results out of scratch.

Initial guardrails below are proposed admission defaults, not measured limits:

| Quantity | Initial policy |
| --- | --- |
| Source recipe | 1 MiB, 32 nesting levels |
| Expanded stage DAG | 128 stages, 256 dependency edges, 8 nested subrecipe levels |
| Unbounded repetition or recursion | Rejected |
| Instances, vertices, indices, candidate expansions | Explicit ceilings supplied by each content profile |
| Scratch, result bytes, staging bytes, diagnostics | Separate explicit byte/count budgets |
| Pending work and active candidates | Bounded by coordinator admission and peak-memory budget |
| Solver work | Deterministic operation/iteration budgets per operator |

Calculate peak memory from active content, all admitted candidates, retained
inputs/cache leases, scratch, merge buffers, preparation staging and GPU uploads.
Checked products/sums reject overflow before allocation. Raising a limit needs
measurements for the supported platforms. Quality profiles can reduce cosmetic
output but cannot relax hard constraints or alter authoritative identity.

An optional GPU backend handles sufficiently large visual arrays or fields and
keeps consecutive kernels/data on the GPU. CPU fallback uses the same semantic
inputs; parity is declared per product. Measure dispatch, uploads, readbacks,
compaction, synchronization, renderer consumption and contention with rendering.
Epic's [PCG GPU guidance](https://dev.epicgames.com/documentation/unreal-engine/using-pcg-with-gpu-processing-in-unreal-engine?lang=en-US)
supports minimizing transfer boundaries. Use the RHI's existing qualified buffer
compute and direct/indirect profiles; stages needing storage textures or other
unsupported capabilities retain a CPU/cooked path until those features ship.
GPU execution never implies free speedups on small graphs or integrated GPUs.

## Authoring debugging and external tools

The initial workflow is edit recipe, generate selected scope, inspect plan and
rejections, compare changes, accept or keep the current content. Offer focused
domain inspectors and bounded thumbnails/overlays before a general node canvas.
The optional canvas edits the same schema and displays compiled stages, scopes,
cache hits and transfer boundaries. Saving it never requires an opaque executable
graph or an additional language implementation.

Evaluate the P1 authoring slice with a task suite: preserve a landmark while
changing surrounding density, lock an accepted assembly, explain a rejection,
undo an edit and regenerate its scope. Record completion, intervention count,
explanation accuracy and edit-to-preview latency. The
[developer-survey review](procedural-content-generation-gems-review.md#developer-control-and-transparency)
motivates these Ludus-selected tasks; it does not establish their usability.

Every selected object can answer which recipe/stage/parent/asset created it,
which choices were made, which constraints passed and which overrides apply.
Diagnostics include resource ID, stage, scope, persistent object, source property,
status and relevant values. Trace buffers are bounded and disabled or sampled in
shipping; trace saturation records dropped entries without altering generation.

Provide serial stepping, intermediate views, lock-and-isolate stage inputs,
wireframe/bounds/socket views, constraint heatmaps and candidate rejection reasons.
A reproduction package records exact input digests, versions, seed, scope,
profile and overrides; it includes required input bytes or resolvable immutable
references. GPU faults can replay semantic inputs on CPU without claiming
identical floating-point output. Inspectors read snapshots and never advance RNG
or simulation. Compare outputs by persistent identity and product type.

Offline DCC adapters may use Houdini, Blender or garment tools through explicit
import/export manifests. Pin tool/settings versions; validate their output through
the same content gates. Houdini is optional authoring infrastructure. SideFX's
[PDG workflow](https://www.sidefx.com/docs/houdini/tops/intro.html) informs explicit
work items and dependency visibility; its mutable runtime is not an engine
dependency. External tools run outside exception-free engine translation units.

Learned or generative tools can propose masks, designs or asset candidates offline.
Once accepted, their concrete outputs become versioned inputs to the deterministic
compiler. Pin model/tool/input provenance and review topology, rig compatibility,
licenses and gameplay constraints. A model service is optional; model inference
does not define the shipped world's reproducibility contract.

## Implementation sequence and acceptance

Each slice must ship one useful consumer and its evidence before expanding the
framework. Existing modules retain their contracts.

| Slice | Deliverable | Acceptance gate |
| --- | --- | --- |
| P0 | Headless recipe codec, identity adapter, serial plan and compact environment scatter | Same fixtures under reordered work, bounded errors, stable property draws and exact save manifest |
| P1 | Shared executor, provenance, cache and author overrides demonstrated by scatter and modular assembly | Precise invalidation, lock/delete/rebase conflicts, corruption recovery and no publication on failure |
| P2 | Tiled terrain, occupancy, modular building/room plan and candidate world adapter | Seam/LOD matrix, cross-layer exclusions, required routes and active/candidate budget handling |
| P3 | Character/wardrobe families and chassis assembly | Rig/socket/clearance/physical validation and round-trip customization |
| P4 | Offline parametric garment pipeline and selected dynamics integration | Envelope/pose fit, seams, render/simulation correspondence and safe reset/LOD transitions |
| P5 | [Regional planning/streaming](#p5-regional-planning-and-streamed-execution), measured jobs and optional GPU stages | Residency-order independence, supported browser scheduling, end-to-end quality/cost comparisons |

P0/P1 establish headless correctness first. Presentation then consumes existing
mesh/instance renderer profiles and qualified RHI compute through explicit
adapters; skinning, cloth and other missing domain products retain their own
implementation gates. Editor graphs, regional solvers and runtime topology
construction are conditional extensions with their own product justification.

Qualification fixtures cover:

- Stable choices under worker-count changes, cell traversal order, instrumentation,
  cache hits/misses, pause/resume and irrelevant material edits.
- Neighbor generation alone/together, negative coordinates, rebase, every supported
  boundary/LOD case, and shading/collision consistency.
- Room/route connectivity, socket dimensions, garment seam/fit correspondence,
  vehicle clearances and cross-layer occupancy.
- Missing assets, malformed recipes, address collisions/overflow, capacity/OOM,
  solver exhaustion, cancellation, stale results and failed consumer preparation.
- Save/load after harvesting, movement, dynamic promotion, customization and
  recipe upgrades, including identity-migration conflicts.
- Browser serial responsiveness and native serial/parallel agreement within each
  declared numerical profile.

Benchmark sparse/dense forests, edited terrain with roads, repeated building
blocks and interiors, character/wardrobe populations and vehicle variants.
Report hardware/tool versions, content/output counts, cold/hot cook time, edit
latency, p50/p95/p99 work and publication cost, peak bytes, cache reuse,
constraint failures and visual/gameplay quality. Compare optimized kernels with
the serial reference at equal output quality. Establish platform budgets from
these workloads before accepting optimization claims.

Implementation must pass the repository's pinned warning-clean build, meaningful
unit/property tests, ASan/UBSan and format/tidy gates. Reference-inspired kernels
retain author/title/section attribution near the implementation, with links to
the relevant review. Follow the
[conference and journal research plan](procedural-content-generation-gems-review.md#conference-and-journal-research-plan)
when investigating an observed shortfall; preserve the serial baseline and the
owning domain contracts. Documentation uses the pinned local-index, strict wiki,
coverage/link/search and documentation-regression checks.

### P0: room-scoped scatter

P0 starts with a scatter of static placements in the rooms of `apps/world_demo`.
It is also milestone 1 of the [randomness architecture](randomness.md#milestone-1-procedural-placement),
which owns its domains, root seed and event rules. This section owns the recipe,
the placement identity, the thinning rule and the kernel. The recipe is read
from the level files the world demo already parses; a separate recipe codec,
provenance, caching and author overrides wait for P1. Layers are independent:
cross-layer occupancy, where trees claim space before smaller plants, waits for
P2, so in P0 only authored keep-out rectangles constrain every layer.

**Kernel.** `Ludus::ProceduralEnvironment` (`modules/content/procedural/environment`)
is available to installed SDK consumers through the `ProceduralEnvironment`
CMake component. It is headless and depends only on FoundationBase,
FoundationContainers and FoundationMath. It never depends on GameplayWorld, so it builds for native and
browser targets alike. It is the serial reference: one call generates one layer
over a requested range of cells into caller storage, without allocating. Job
scheduling belongs to the caller. Generating a range in pieces and merging them
in canonical order gives the same result as one call, which the tests verify with
the job system.

**Coordinates.** The kernel works in integer lattice units; the game maps them to
world space. The region and keep-outs are half-open integer rectangles. Cells are
`cellSize` units square, cell coordinates use floor division so negative
positions work, and each must fit in `int16`. Candidate positions, conflict tests
and acceptance are exact integer arithmetic, so native and web builds accept the
same placements. Rotation and scale are integers too; the game converts them to
floating point for presentation.

**Identity.** A placement is identified by the tuple (room, layer, cell X, cell Y,
candidate). Room is a nonzero ordinal from the game's room catalog, layer is the
recipe's authored layer ID, and candidate is the index of the candidate within its
cell. The tuple packs exactly into the 64-bit address scope:

| Bits | Field | Range |
| --- | --- | --- |
| 63-48 | Room | 1 to 65535 |
| 47-40 | Layer ID | 0 to 255 |
| 39-32 | Candidate | 0 to 255, below the layer's candidate count |
| 31-16 | Cell X | `int16`, stored as its two's-complement bits |
| 15-0 | Cell Y | `int16`, stored as its two's-complement bits |

The packing is injective within these ranges, so the scope is the identity rather
than a digest of it. Validation rejects a recipe that cannot be packed; nothing
is truncated or hashed. Candidate indices are fixed per cell, so a search attempt
never becomes an identity.

**Random layout.** The game derives three keys from the session's world seed and
its manifest domains, and the kernel samples them at event zero:

| Domain | Dimension | Meaning | Mapping |
| --- | --- | --- | --- |
| Placement | 0 | X offset within the cell | `TrySampleBounded` below `cellSize` |
| Placement | 1 | Y offset within the cell | `TrySampleBounded` below `cellSize` |
| Placement | 2 | Thinning priority | `SampleUInt32` |
| Variant | 0 | Variant index | `TrySampleBounded` below the variant count |
| Transform | 0 | Rotation in 1/65536 turns | high 16 bits of `SampleUInt32` |
| Transform | 1 | Scale | minimum plus `TrySampleBounded` below the range width |

Rotation and scale are drawn only for accepted candidates, and nothing in
acceptance reads them, so changing the transform ranges cannot move or remove a
placement. A new property uses an unused dimension or a new domain.

**Thinning.** Each cell holds a fixed number of candidates. A candidate is eligible
when its position lies inside the region and outside every keep-out. Two eligible
candidates conflict when the squared distance between them is less than the
square of the sum of their variants' exclusion radii. The test is symmetric. An
eligible candidate is accepted unless it conflicts with an eligible candidate of
higher priority, where priority compares the sampled word and then the packed
identity. The ordering is total, so ties cannot occur. Validation limits each
exclusion radius to the cell size, so a conflict reaches at most two cells in each
direction. Acceptance therefore depends only on nearby cells, so a cell gives the same
result whether it is generated alone or with its neighbours, in any order. The rule
can leave gaps; it is not a maximal Poisson-disk sampler.

**Output and failure.** Placements are written in canonical order: cell Y, then
cell X, then candidate, all ascending. Validation reports the first problem with
its index. Generation checks the room, layer, cell range and storage capacity
before writing anything. If a bounded draw exhausts its attempts, which needs
65,536 consecutive rejections, generation reports it, the reported count is
unchanged and the storage contents are unspecified.

**Acceptance.** The kernel tests cover the golden placement digest on native and
Emscripten, ordering independence across worker counts, chunk sizes, traversal
order and isolated cells, property isolation, and rejection of every invalid
recipe field. The world demo integrates the kernel: its rooms author the recipe
as `scatter`, `scatter_layer` and `scatter_variant` entities, its checked-in
catalog assigns room ordinals, placements are generated when a room is prepared
and drawn behind entities, and its tests cover the presentation, content and
rejection rows of milestone 1 ([guide](../examples/world-demo.md#scatter-placements)).

**Harvesting and regrowth (delivered).** P0 is delivered. One `scatter_layer`
may be marked `harvestable` (at most one per room). Overlapping the player with
one of its placements records a tombstone keyed by the placement's packed scatter
scope — a world mutation that regeneration reapplies, so it survives leaving and
re-entering the room. A harvested placement regrows a new variant drawn with
`TrySampleBounded` at `(regrow domain, placement scope, ordinal, 0)`; the
ordinal starts at 1 and advances exactly once in the committing tick's `Commit`
phase, and an ordinal that would pass `UINT32_MAX` fails the regrow and leaves
the placement harvested. Tombstones and ordinals enter the world replay hash;
cosmetic samples do not. The randomness architecture owns these event rules
([milestone 1](randomness.md#milestone-1-procedural-placement)). Deferred to P1
and later: the recipe codec, provenance, caching, author overrides, cross-layer
occupancy and checkpoint persistence of tombstones and ordinals.

### P1: staged scatter generation

P1 began with room scatter as the first consumer of a staged, cached and
explained generation request. Modular assembly is the second consumer, and the
executor they share now serves requests for a single scope's output over a
persistent cache store. Author locks enter thinning before its conflicts are
decided, and a candidate whose authored input changed while it was pending is
stale; its override conflicts are named by placement and property, and the
Editor's Scatter tab repairs them. Each World-demo World saves its room's
overrides and accepted placements, and the World demo places exactly the saved
accepted placements. The comparison of serial and bounded-worker preparation
follows as a separate change under the same acceptance gate.

**Modules.** `Ludus::ProceduralCore` (`modules/content/procedural/core`) holds
the parts no domain owns: canonical little-endian byte encoding
(`GenerationByteWriter`, `GenerationByteReader`), content digests
(`GenerationDigest`, the Content module's SHA-256), the validated product cache,
a bounded stage trace and the demand-driven `GenerationCoordinator`
(`generation_executor.h`). It depends on Foundation and Content only and builds
for native and browser targets. `Ludus::ProceduralEnvironment` adds
`scatter_generation.h` and `environment_fields.h`. Its `ScatterGenerationCoordinator` wraps the shared
coordinator with a typed scatter manifest and author locks, and `environment_fields.h`
([EG0](environment-generation.md#shared-field-contract-eg0-implemented)) binds
`Ludus::ContentTerrain` fields and optional static `Ludus::WeatherFormat` climate
normals into a versioned spatial sampling contract with static cache keys and
incremental invalidation.
`Ludus::ProceduralArchitecture` (`modular_assembly.h`) adds the module catalog
and span assembly stages. `Ludus::ProceduralStorage`
(`file_generation_cache.h`) adds the persistent cache store on Content's file
adapter.

**Plans and stages.** A plan is an ordered list of `GenerationStage` values.
Each has a scope and stage ID, a persistent operator ID and version, a product
schema, canonical parameter bytes, the plan indices of its upstream inputs and a
`GenerationStageKernel`. A kernel derives its product only from the stage's
parameters, its input products and its connected assets, which are exactly the
inputs of the stage key. A cached product therefore cannot disagree with what the kernel would
generate. The key is the digest of the key version, operator and version,
schema, scope, stage, parameters, and each input's scope, stage and output
digest. Keys cover input product digests rather than input parameters. An
upstream edit that reproduces the same bytes, such as reordering an authored
module library, reruns the upstream stage and leaves every dependent cached.
`ValidateGenerationPlan` checks bounds, that each input precedes its consumer,
unique scope and stage pairs and present kernels. Operator IDs are allocated
across domains: scatter layers use 1, module catalogs 2 and span assemblies 3.

**Asset connections.** A stage can also read assets through explicit
connections (`GenerationStage::Assets`). Each connection names an owner-defined
asset ID and borrows the bytes of the revision connected now. The coordinator
digests those bytes itself. The stage's declared dependency closure is each
connected asset's ID and content digest, in the kernel's declared order. A stage
with connections appends that closure to its key. A stage without them keeps the
key it had before connections existed. Switching a connection to another asset,
or connecting another revision, changes the key. An edit to an asset that the
stage does not connect leaves the key unchanged, so that stage's work stays
reusable. The plan digest covers every connection's content digest. A connected
asset edited while a candidate is pending makes the next request fail as
`InvalidInput`, so the edited bytes cannot reach that candidate.
`ValidateGenerationPlan` limits each stage to `MAX_GENERATION_ASSET_DEPENDENCIES`
connections with distinct IDs and `MAX_GENERATION_ASSET_BYTES` each. A kernel
reads an asset only through a connection, never by looking it up.

**Scatter stages.** A request (`ScatterGenerationInput`) carries the world
seed, the scatter domains and one or more scopes in ascending room order. Each
scope is a room's recipe plus its author locks. `TryAddScatterStages` appends one
pure stage per layer, with the room as its scope and the layer ID as its stage.
Its parameters encode the scatter layout version, seed, domain IDs, room, the
layer's own fields and variants, the layer's author locks in canonical order,
the region and the keep-outs. `ScatterLayerKernel` decodes them and generates
the layer from them alone. Other layers and their locks are not parameters. A
scale edit or a lock edit therefore reruns only its layer, and an edit in one
room leaves every other room's products cached. A layer product is a placement count followed by
fixed 24-byte placement records, written field by field in little-endian order.

**Modular assembly.** A module catalog stage (`TryAddModuleCatalogStage`) turns
an authored library into a canonical catalog product sorted by module ID. Each
module has an ID, a width in lattice units and a role: repeat, or an authored
adapter that closes residual spans. A span assembly stage
(`TryAddSpanAssemblyStage`) reads one catalog product and a scope's local spans.
It closes every span exactly with the fewest adapters, then the fewest modules.
From the span's start, each slot takes the lowest-ID module that still allows
an optimal closure of the remainder. A catalog can instead read its library from
a connected module library asset (`TryAddModuleLibraryCatalogStage`). The asset
is version `MODULE_LIBRARY_ASSET_VERSION`, a count, then the module records in
authored order (`TryWriteModuleLibraryAsset`), and it produces the same catalog
as the same modules given as parameters. A span with no exact closure fails the
stage with `ConstraintFailed`. Every instance has a persistent identity: its
scope, span ID and slot. Several assemblies can share one catalog stage. The
repeat split of Müller, Wonka, Haegler, Ulmer and Van Gool's
[Procedural Modeling of Buildings](https://doi.org/10.1145/1179352.1141931)
informs the closure; Ludus requires an exact closure in integer lattice units.

**Demand-driven requests.** `TryBeginCandidate` binds a candidate to a plan's
digest and the accepted revision, with every product pending.
`TryRequestScope` evaluates exactly the requested scope's stages and their
pending upstream closure; `TryRequestAll` evaluates every stage. Other scopes
stay pending, and products already ready are not evaluated again, so a later
request for another scope reuses the shared upstream product in the same
candidate. A request with an edited plan is refused: an edit begins a new
candidate. A failing stage is marked failed and latches the candidate's status;
products evaluated earlier stay ready. The demand-driven execution of
Schroeder, Martin and Lorensen's *The Visualization Toolkit*, 4th edition,
[section 4.4](https://book.vtk.org/en/latest/VTKBook/04Chapter4.html#executing-the-pipeline)
and Figure 4-6, informs the request: an output updates only the branch it
depends on. Ludus decides what is out of date from content digests rather than
modification times.

**Cache.** `GenerationCacheStore` stores opaque bytes by key.
`MemoryGenerationCacheStore` is the in-process store with fixed entry and byte
budgets; it refuses a write over budget rather than evicting. Each entry carries
its framing version, key, schema, payload length and payload digest, and every
hit verifies all of them. A product of a stage with asset connections is stored
with version-2 framing, which also records its dependency closure. A hit also
requires the recorded closure to equal the stage's current one, in order.
Otherwise the entry is removed and rebuilt, and the trace names the miss
`DependencyMismatch`. An entry without a closure never serves a stage that has
connections, and the reverse. The key already covers the closure; checking the
recorded closure as well means a foreign or mis-stored entry under that key is
not reused for the wrong revision. Roger Hoover's
[Alphonse: Incremental Computation as a Programming Abstraction](https://research.ibm.com/publications/alphonse-incremental-computation-as-a-programming-abstraction),
PLDI '92, pp. 261–272, records the dependencies a computation used and checks
them before reusing its result. Ludus applies this to dependencies that stages
declare, rather than ones found by tracing kernels. The stage kernel then checks
the payload's content.
The scatter kernel checks the room, layer, candidate, variant and scale ranges,
plus strict canonical order. The assembly kernel checks that every span closes
with catalog modules at contiguous offsets. An entry that fails any check is
removed and rebuilt, and the trace names the miss as `Corrupt`. A refused or
failed store write never changes a result.

**Persistent store.** `FileGenerationCacheStore` keeps entries in one existing
directory through Content's `ReadFile` and atomic `SaveFile`. A write first
stages the bytes privately as a content-addressed object,
`<key>-<object digest>.object`, and reads it back to verify its length and
digest. It then publishes the key's completion record, `<key>.entry`, last.
The record holds its version, the key, the object's length and digest, and a
digest of its own fields. A read trusts neither names nor existence. It verifies
the record, then the object's length and digest, and reports any mismatch,
truncation or missing object as `Corrupt`. A store-level `Corrupt` result
replaces the record with a removal record and the stage is rebuilt. An
interrupted write leaves the previous entry or no entry. An object that no
record names is never read. Content has no delete operation, so such objects
remain until a later eviction policy removes them. SaveFile's digest check
refuses a concurrent writer instead of coordinating it.

**Trace.** Each stage evaluation records its scope, stage, key, output digest,
whether it was a cache hit, executed or failed, the cache outcome that names
every miss, whether the product was stored, and the dependency closure it was
validated against or stored with. The trace is bounded and counts
the records it drops; it never changes generation.

**Candidates and publication.** `GenerationCoordinator::TryPublish` accepts a
candidate only when it succeeded, every product is ready and it was begun
against the current accepted revision. A candidate with a pending or failed
stage is `NotReady`, and one begun against an older revision is
`StaleCandidate`. The accepted `GenerationManifest` holds every product and a
digest over the scopes, stage IDs, keys and output digests. The scatter
coordinator's `TryStage` requests every scatter stage, decodes the products
into a typed manifest with that digest and checks locks. It records the
candidate's staged locks and `TryComputeScatterInputDigest`, a digest of the
request's canonical encoding: seed, domains, every scope's room, region,
keep-outs and layers, and every lock in room, layer and canonical identity
order. Its `TryPublish` takes the current authored request. It refuses a
candidate with an unsatisfied lock (`ConstraintFailed`) as `NotReady`, and one
staged from any other input as `StaleCandidate`. `Reject` discards a candidate.
Staging, requesting and rejecting never change the accepted manifest, and every
failure leaves it and the revision unchanged.

**Locks.** A lock is an author override of one placement's position, variant,
rotation and scale, such as an accepted placement the author protects or turns.
Each layer's locks enter its thinning as `ScatterLayer::Locks` in place of the
candidates' sampled values, before the conflicts around them are decided. A
lock is honourable when its identity names a candidate of the layer, its
position lies in that identity's cell, in the region and outside every keep-out,
and its variant and scale are in the layer's range. The cell bound keeps every
conflict a lock can cause within the kernel's neighbour search. An honourable
lock outranks every unlocked candidate, so thinning removes the unlocked
candidates it conflicts with, and the locked placement is generated with exactly
the lock's values. Two conflicting locks are ranked by the ordinary priority.
Locking an accepted placement at its own values removes nothing, since it
already outranks every candidate it conflicts with. A lock that is not
honourable, or that another lock outranks, removes its candidate and becomes a
`ScatterLockConflict` that names the lock and the reason for its removal:
`LockOutsideRecipe`, a keep-out, the region, the outranking lock or a removed
layer. The final check still compares each lock with the candidate, so the
overrides are validated again after generation.

**Override conflicts.** An author can edit a lock while a candidate is pending.
The candidate then no longer matches the authored input, so it is stale and the
accepted World is unchanged. `TryFindScatterOverrideConflicts` names the edits
by placement and property. For every current lock, the candidate's placement
must exist (`Presence`) and match the lock's position, variant, rotation and
scale; each differing property is one conflict that carries both the authored
and the candidate values. A lock the candidate was staged with and the author
has since removed is a `Lock` conflict. Keeping the authored values is a retry:
staging the current input again reruns only the edited lock's layer and reuses
every other cached product.

**Editor repair.** The World workspace's Scatter tab
([task guide](../development/editor-workspace.md#repair-a-stale-scatter-candidate))
holds one `ScatterGenerationCoordinator` over an in-process cache for the
World-demo rooms: the open World's draft and the rooms saved beside it. Both the
tab and the World demo build each room's recipe with `TryBuildRoomScatterRecipe`
(`apps/world_demo/internal/room_scatter.h`), so they generate from the same stage
bytes. The author locks a placement's position, variant, rotation and scale,
stages a candidate and publishes it. A refused publication shows each
`ScatterOverrideConflict` by placement and property with both values, in the tab
where the author acted. **Keep Authored Values and Retry** stages the current
input and publishes it; **Reject Proposal** calls `Reject`. Either way the
accepted manifest changes only on a valid publication. Holter et al.'s
[agency distribution and attribution framework](https://www.steffenholter.com/papers/towards-agency.pdf)
and Amershi et al.'s
[Guidelines for Human-AI Interaction](https://www.microsoft.com/en-us/research/wp-content/uploads/2019/01/Guidelines-for-Human-AI-Interaction-camera-ready.pdf)
(Table 1, G8 efficient dismissal and G9 efficient correction) motivate offering
both decisions at the refusal rather than resolving the conflict silently.

**Saved accepted manifest.** A World-demo World saves its room's state in an
optional root member, `scatter_generation`, owned by the game's level codec
(`world_demo::RoomScatterGeneration`, `apps/world_demo/internal/level.h`). It
holds a version, the room's overrides and, once published, the accepted
placements with two digests: `input`, the room's `TryComputeScatterInputDigest`
(its recipe and overrides alone) at publication, and `digest`,
`TryComputeScatterScopeDigest` over the room's accepted layers. Stage keys
depend only on each layer's own inputs, so a room's scope digest equals the
manifest digest of that room staged alone. Placements are saved without a room;
the room is the World's catalog ordinal. The member travels with the level text,
so the built-in, provided and browser-packed rooms carry it alike.

The game reads only the accepted placements. When a World saves them,
`GameWorld::Prepare` checks each one against the room's recipe
(`ValidateRoomAcceptedScatter`): a layer of the recipe in recipe order,
canonical order within the layer, a candidate of the layer, a position in its
cell and the region, and a variant and scale in range. It then places exactly
those placements and never runs the kernel, whatever the session seed. A
placement that no longer fits fails the load with `InvalidConfiguration`.
Without accepted placements, the room is generated from its recipe as in P0, and
saved overrides are only authoring input.

In the Editor, applying or removing an override and publishing are undoable
"Edit Scatter" World edits of the open room's record, validated by the game's
`ReadScatterGenerationRecord`. A World can override only its own room, since a
sibling World's record is in its own file. Each room's overrides come from its
saved record. When a room's saved placements differ from the session's accepted
manifest, such as after reopening, the session stages the current input. It
publishes the result only when every saved room's placements, scope digest and
input digest are reproduced exactly. Otherwise the accepted manifest is
unchanged. The tab reports each room's saved state: none, current, unpublished
(recipe or overrides changed since publication), out of date (the saved
placements no longer regenerate) or unloadable (they no longer fit the recipe).
The game keeps placing out-of-date placements until the room is published
again. Undoing a publication restores the World's previous record. The session
can reinstate those placements only when the current overrides regenerate them,
and otherwise reports them as out of date.

**Overrides follow persistent identity.** An override names its placement by
persistent identity (room, layer, cell and candidate), never by its index in
the output. When another layer's edit moves the placement in the output, the
override still applies to it, and only the edited layer runs again. When the
placement's identity is no longer generated, for example because a keep-out now
covers it, its candidate index left the layer or its layer was removed, the
override is orphaned. The candidate then fails with `ConstraintFailed` and names
the identity and the stage that excluded it. A similar placement nearby keeps
its own generated values: the override is never transferred to another identity,
however close or alike. The accepted manifest stays until the author edits or
removes the orphaned override and publishes. Cascaval et al.'s
[*A Lineage-Based Referencing DSL for Computer-Aided Design*](https://dcascaval.github.io/lineage-based-cad-referencing-pldi23.pdf)
(PLDI 2023, sections 1-2) keeps geometric references meaningful across model
edits through feature-creation lineage. Ludus applies the same principle to
overrides through stage provenance and persistent identities, and it reports an
orphan instead of guessing a replacement target.

**Explanations.** `TryCompareScatterManifests` compares an accepted manifest with
a candidate by persistent placement identity. It reports Removed, Changed and
Added entries. For a removed placement it reports the first responsible stage
and the input or rule that excluded it: a removed scope or layer, a candidate
index or cell outside the recipe, a position outside the region, the first
keep-out that contains it, or the first higher-priority eligible candidate that
conflicts with it in canonical order. The kernel's `TryExplainScatterCandidate`
re-evaluates one candidate by the same rule `TryGenerateScatter` applies, so an
accepted explanation is exactly a generated placement. Removing a keep-out-edit
neighbour can admit a candidate that thinning rejected before; such a placement
is reported as Added. Hähnlein, Bernstein and Schulz's
[*DeCAD*](https://obikate.github.io/papers/decad.pdf) (UIST 2024, sections
4.1-4.3 and 6.1) traces a difference between two model versions to the
operation that produced it. Ludus adapts that idea: it uses persistent placement
identities and re-evaluates the deterministic kernel rather than reading an
edit history.

**Placement quality.** A placement count alone hides which rule kept or excluded
each candidate. `TryGenerateScatter` can count a range's candidates by deciding
rule (`ScatterDecisionCounts`):

- accepted, and accepted with a lock
- a lock outside the recipe (recipe stage)
- outside the region or inside a keep-out (eligibility stage)
- outranked by a conflicting candidate (thinning stage)

The counts partition the candidates and agree with `TryExplainScatterCandidate`
for every candidate. `ScatterGenerationCoordinator::TryStage` gives each run the
next candidate revision. For each manifest layer it reports a
`ScatterLayerEvidence`: the room, the layer (its stage), the stage key (the
digest of its inputs), the counts and their source.

- **Executed:** the layer ran in this run.
- **Reused:** the layer came from the cache, and an earlier run of this
  coordinator recorded counts under the same key. The evidence names that run's
  revision as its origin.
- **Missing:** the layer came from a cache entry for which the coordinator has
  no counts. Examples are a reopened persistent cache, another coordinator's
  work, or a full evidence bound of `MAX_SCATTER_EVIDENCE_ENTRIES` keys.

Evidence is advisory and never changes a product, key or manifest. Publication
keeps the accepted manifest's evidence (`GetAcceptedEvidence`).
`TryCompareScatterQuality` sets each layer's accepted evidence beside the
candidate's. It also lists the first `MAX_SCATTER_QUALITY_IDENTITIES` of the
layer's changed placement identities, so the comparison stays bounded, and
counts the rest. The Editor's Scatter tab shows the comparison, and selecting a
changed identity shows its rule. Christian Bors, Theresia Gschwandtner and
Silvia Miksch's
[Capturing and Visualizing Provenance From Data Wrangling](https://www.cvast.tuwien.ac.at/sites/default/files/2019-09/CG%26ASI-2019-04-0039.R2_Bors.pdf)
(IEEE Computer Graphics and Applications, 2019, pp. 61–75) attach data-quality
measures to transformation states. VisTrails
([Tackling the Provenance Challenge One Layer at a Time](https://onlinelibrary.wiley.com/doi/full/10.1002/cpe.1237))
links derived products to the workflow versions that produced them. Ludus
applies both ideas to one measurable property of its deterministic scatter
stages.

**Acceptance so far.** The kernel tests check every candidate of the golden
recipe: its explanation agrees with generation, and every rule occurs. The
coordinator tests use a fixed-seed fixture with two independently keyed rooms.
A keep-out edit in one room, with a protected placement, removes exactly the
known placements. Each removal is explained by the eligibility stage and the
edited keep-out. The protected placement and the unaffected room keep their
identities and values, the unaffected room is a cache hit, and the candidate
equals a clean cook of the same inputs with an empty cache. Rejecting the
candidate preserves the accepted manifest. Further tests cover precise
invalidation per layer, seed and lock edits; lock conflicts by keep-out, by a
lock moved out of its cell or past the layer's scale range, and by a removed
layer; stale candidates; corrupt and mis-shaped cache entries rebuilt to the
same manifest; a store that refuses every write; and invalid requests,
including duplicate locks, that stage and publish nothing.

The lock tests check every candidate of a locked golden layer: its explanation
agrees with generation, an honourable lock is generated with exactly its values,
and unhonourable locks are explained by `LockOutsideRecipe` or the candidate
index. In the fixture, locking a thinned tree beside the accepted tree that
outranked it generates the lock and removes that tree, explained by thinning
against the lock. Only the locked layer runs again, and the result equals a
clean cook. The override fixture stages a candidate with a rotation override of
a room-B placement, then edits the override while the candidate is pending.
Publication is refused as stale and the accepted manifest and revision are
unchanged. The conflict report names that placement's rotation with the authored
and candidate values. Retrying runs only room B's layer, with room A all cache
hits, and publishes the authored value. Further sections cover two edited
properties, a removed override, a new override of a placement the candidate
lacks, and rejecting the stale candidate. The Editor cases repeat the
override fixture on the two World-demo rooms through the Scatter tab's controls,
offscreen: the stale refusal leaves the accepted manifest and revision unchanged,
the conflict row names the open room's placement and its rotation with both
values, and retrying publishes the authored value with the second room all cache
hits and only the overridden layer of the first room executed. Rejecting keeps
the accepted manifest and the override, and the next publication carries it. An
override inside a keep-out is listed with its reason and cannot publish until
removed.

The save fixture publishes the open room, overrides one placement's rotation
and publishes again. Each step is a World edit. Undo reports the previous record
as out of date, since the current override does not regenerate it, and redo
makes it current again. The saved World holds the override and the accepted
placements, and the World demo, reading the saved text, places exactly those
placements. Reopening the World in a fresh workspace restores them as the
accepted manifest at revision 1, with the override and a clean document. A
recipe edited outside the Editor leaves the saved placements in place for the
game and reports them as out of date until the room is published again. The
World demo cases place a saved record with an overridden rotation in two
session seeds, generate a room whose record has overrides but no accepted
placements, refuse placements outside their cell or variant range, and reject
malformed digests, repeated overrides and unknown members.

The lineage fixture saves a rotation override of a first-room stone that has a
nearby stone of the same variant. A third shrub candidate per cell moves the
stone in the output while its identity remains. Restaging runs only the shrubs,
with the stones a cache hit, and the override still applies to the stone's
identity. The result equals a clean cook. Two edits then orphan the override:
moving the guard onto the stone, which makes a keep-out there, or deleting the
stones layer. The Scatter tab names the missing placement with its room and
layer, marked as removed in the second case, together with the excluding rule.
The accepted manifest stays, and the nearby stone keeps its own values.
Selecting the conflict selects the placement, and removing its override there
repairs the candidate. After publishing and saving, the accepted manifest, the
saved World and the World demo's placements equal a clean cook of the saved
rooms.

The demand fixture extends the two rooms into one plan. A shared module catalog
stage feeds a span assembly in each room, beside the rooms' scatter layers, and
room B's spans are its separately editable local input. After an edit to B's
spans, requesting room A records four cache hits: the catalog, A's two layers
and A's assembly, with no execution and no evaluation of B. B stays pending and
the candidate cannot publish. Requesting B then runs only B's assembly, reusing
its cached layer. The final products equal a clean full cook with an empty
cache stage by stage, and every placement and unedited instance keeps its
identity. A module width edit invalidates the catalog and both assemblies as
each room is requested. Reordering the library reruns only the catalog. The
recovery run cooks the fixture into a persistent store and reopens it as a
fresh session in which every stage is a hit. It then deletes the catalog's
object, truncates A's assembly record, flips a byte of B's layer object and
adds an orphan object. Requesting each room rebuilds exactly the damaged
entries, the recovered manifest equals the clean cook, every placement and
instance identity is unchanged, and a third session is all hits. Executor,
assembly and store tests cover plan validation, latched failures, stale
candidates, span closure, invalid libraries and spans, and damaged records and
objects.

The asset dependency fixture connects the demand fixture's shared catalog to
library A or library B. The rooms' scatter layers read no asset and are the
reuse control. Each step publishes and is checked against a clean full cook,
product by product. The scatter placements keep their identities and values
throughout.

1. With A connected, every stage runs.
2. Switching to B runs the catalog and both assemblies, and records B's
   revision as the validated closure.
3. Editing A while B is connected reuses every product.
4. Editing B runs the catalog and both assemblies again.
5. Reconnecting A connects its edited revision. The catalog key differs from the
   warm one and the catalog runs; the product of A's first revision is never
   reused.
6. Restoring A's first revision reuses the warm products exactly.

Reordering a connected library runs the catalog without changing its product,
so both assemblies are reused. An entry stored under the catalog's key with
library B's closure, or with none, is reported as `DependencyMismatch` and
rebuilt, and both assemblies are reused. An in-place edit of the connected
library under a pending candidate is refused, and the accepted manifest is
unchanged. The P1 catalog comparison stops at assembly products. The P2 courtyard
exercises the World-to-SDK handoff for a tiled plan.

The quality fixture stages two revisions of the two-scope fixture against the
same accepted manifest, each with the same placement count. Both are checked
against a clean cook. In both, the layers the edit does not reach are reused
from the first run with its counts, and rejecting the candidate keeps the
accepted manifest and its evidence.

- **Keep-out:** a one-unit keep-out over an accepted tree removes it, and the
  tree it outranked survives. Room A's tree layer then counts one more keep-out
  exclusion and one fewer thinning conflict. Its changed identities are exactly
  those two trees, and the removal is explained by the keep-out.
- **Lock:** a lock on the thinned tree makes it outrank its neighbour. The
  counts by exclusion rule are unchanged and only the accepted lock count rises,
  so the changed identities show the exchange.

Restaging the accepted input reuses every layer with the first run's revision.
A second coordinator over the same warm cache reports every layer as Missing.
After its publication, an executed layer compares against that Missing accepted
evidence. A scale edit lists eight changed trees and counts the rest. The kernel
test checks that the counts agree with every candidate's explanation, for
unlocked and locked layers, and that two ranges' counts add up to those of their
union. The Editor case moves a guard onto an accepted stone. The Scatter tab
then shows each layer's accepted counts as run in candidate 1 and the
candidate's as run in candidate 2, or reused from candidate 1 for the other
room. It lists the stone under its layer with the eligibility rule that removed
it and selects it in the placement list. After rejecting, saving and reading
the World, the World demo places the accepted placements.

### P2: inspect and play a tiled courtyard

Open a World Demo room in the Editor. On **Scatter**, choose **Inspect courtyard
building trial**. This offline exercise owns a separate World. Accepting an
example replaces the trial World without editing the open room. The left grid
shows the candidate before mesh assembly. The right grid reads the accepted
World's floor and facade components.

![The selected entrance spans the two terrain pages. The blocked cell is marked with a cross.](../assets/editor/courtyard-clearance.png)

1. With **Obstruction and pending check**, select a failed check to highlight
   its full clearance. Select a clearance cell to locate the same check.
   The detail line gives the candidate revision, doorway ID, extent and pages.
   **Pending** means evidence is missing. Only a fully checked plan can publish.
2. To compare inspection methods, turn **Link plan and checks** off and on.
   Each change starts a fresh trial and clears the selection. In each mode,
   select the door needing an edit and then the door needing evidence. Click
   the obstructed cell in the candidate grid to stop the timer. Once both
   trials finish, compare their elapsed times and wrong selections below the
   plan. Only the linked mode coordinates selection between the two views.
3. Choose **Restore entrance** to undo the obstruction and supply the missing
   check. **Accept** installs the new World. Compare **Seed 23** with seed 17.
   The entrance and its reserved footprint stay fixed. A floor can change
   between stone (50) and timber (51).
4. Try moving the switch behind the gate, disabling its transition, removing
   a required door or adding a shortcut. Inspect the affected room IDs.
   **Learn from disconnected rooms** removes the two links to the south.
   **Skip a route step** keeps the doors and breaks the walk at the entrance.
   **Discard** clears the candidate and retains the last accepted World.
5. Choose **Change shared windows**. Compare the two ground branches with
   the upper storey before accepting. The pairs in each bay give slot and
   module. Hover for the sill height. **Add neighboring lot** tests the same
   facade against a frozen projection of adjacent occupancy.

![Two ground branches change to module 60. The upper slots keep module 40 and the entrance stays open.](../assets/editor/courtyard-facade.png)

#### Plan and publication contract

Link `Ludus::ProceduralArchitecture` and include
`<ludus/content/procedural/architecture/building_plan.h>`. Supply a
`BuildingInput`, a generation cache and a separate output `BuildingPlan` to
`TryPlanBuilding`. Borrowed input arrays live through the call. The solver
replaces the preview on every attempt. Check the returned `GenerationStatus`
before cooking. A failed plan can contain partial geometry and a subject,
related room and conflict cell. Keep the last accepted product separately.

The horizontal grid is at most 32 by 32 terrain cells. The origin is signed.
Every cell has exactly one owner, resolved by terrain floor division. Supply
the complete intersecting tile set from one revision. Duplicate owners, missing
tiles and inconsistent edge or corner samples fail. Visual LOD never changes
the occupancy lattice. This planar fixture requires level ground. Authors
supply protected land as exclusions and solids as obstacles. It does not infer
slope limits or foundations from the elevation samples.

The courtyard spans two eight-cell pages at X −1 and 0. Its apron starts at
local (7, 0). Door 11 reserves columns 7 and 8 across rows 0 and 1. The court
occupies columns 6 through 9 in rows 3 through 5. A separate notch opens to
the west. A row-major mask checks the footprints independently. A second cook
uses four-cell pages so the walk crosses distinct X and Z boundaries. Floor
IDs use building scope, span zero and slot `32 * z + x`. Repacking pages and
changing the seed preserve the IDs.

Movement uses four neighbors. Shared walls require explicit openings even
when a different path reaches the goal. The solver checks direct links before
searching the cell graph with a closed and an open state. A single optional
action can unlock one opening. The fixture owns switch 21 and gate 16.
An authored sketch must also work in order, including the interaction.
An expansion limit bounds the search. There are no automatic retries.
The switch, held-input behavior and door script are sample rules, with no
general scripting interpreter in the generator.

The front of building 1204 uses facade 30. The reserved two-cell gap leaves
seven cells on each side. With minimum width three, the last bay absorbs one
cell. Slot identity uses a separate range of 32 ordinals per side and floor.
The upper selector sets a 90 cm sill on slots 65 and 96 in one rule. Slots
0, 1, 32 and 33 share a ground production. A separate upper production starts
with the same window. Full, partial and absent lot coverage choose wall,
screen and window respectively. Each branch reads only its own projected
coverage. The shared generation executor caches the four branches separately.

`BuildingSession` in the World demo checks active plus candidate placement
counts and encoded bytes before cooking. These limits exclude allocator
overhead, solver scratch and the separately bounded generation cache. A
successful cook writes a versioned little-endian product with a digest.
Publication checks the candidate revision and loads into a fresh entity
registry before replacing the active one. The trial uses cell navigation
and modular placements. It does not generate render meshes.

#### Reproduce the checks

Run `ludus_building_tests` for the mask, seam, LOD, adjacency, action,
facade and admission cases. The World demo filters its fixed ports using
the directed neighbors observed in the example layout. The authored catalog declares six directed pairs.
One complete example reproduces those six pairs. Omitting the two connections
to the south room strands the switch even though every retained pair is
allowed. For the final east wing, ordinary enumeration visits eleven offsets
and pairwise intersection visits one. A one-cell shift puts the aligned ports
in the excluded courtyard. Search time is a diagnostic, never a tie breaker.

The native installed SDK consumer builds `ludus_building_replay` under
`gameplay_agents`. Run it first with `cook <directory>`, then in a fresh
process with `play <directory>`, using the same existing writable directory.
The cook accepts behavior revision 1, rejects revision 2 with the transition
disabled and saves restored revision 3. The player loads `courtyard.building` and
four separately cooked edits for seed 23, the shared windows, the wider
right bay and the adjoining lot. For each product it checks all floor IDs,
openings, facade slots and sills against the fixture's expected layout. It
walks the loop, tries the closed gate with a held interaction, returns to the
switch and presses again to reach the exit.

### P3: character families, wardrobe and chassis assembly

P3 adds three connected building blocks over the P1 executor and
`Ludus::Animation`, without introducing a renderer, simulation or physics-engine
dependency into generation:

- **`Ludus::ProceduralSpatial`** (`modules/content/procedural/spatial`):
  shared socket assembly validation (`socket_assembly.h`), staged wardrobe and
  outfit binding resolution (`wardrobe_assembly.h`), and chassis physical
  compatibility aggregation (`chassis_assembly.h`).
- **`Ludus::ProceduralCharacter`** (`aquatic_family.h`): a parametric aquatic
  character family sharing one `animation::Skeleton` compatibility identity,
  stable bone and socket IDs, skin-weight checks, and a looping swim clip across
  body depth and fin proportion variants.
- **World demo & Editor trial** (`apps/world_demo/assembly/`,
  `apps/world_demo/editor/assembly_preview.cpp`): open a World-demo room in the
  Editor and select **Inspect character & assembly trial…** on the **Scatter**
  tab to inspect wardrobe inheritance, break and repair bindings with undo/redo
  and save/reopen, scrub the aquatic swim loop across variants, and check
  chassis clearance and mass/inertia invariance under decorative edits.

![Deep-Sea Guard wardrobe showing a broken material binding diagnostic, compatible repair offer and preserved accepted view.](../assets/editor/assembly-wardrobe-repair.png)

![Deep Keel aquatic variant with shared landmarks, swim-loop frame readout and preserved accepted variant after rejecting an oversized body depth.](../assets/editor/assembly-aquatic-rig.png)

![Top-down scout chassis sockets, steering sweep clearances and aggregated center of mass preserved after rejecting low ground clearance.](../assets/editor/assembly-chassis.png)

#### Aquatic shape-parameter decision

Two deliberately distinct variants (`reef-runner`, body depth 0.18 m, dorsal
0.11 m, tail 0.24 m; `deep-keel`, body depth 0.36 m, dorsal 0.22 m, tail 0.40 m)
cook against the identical 7-bone rest hierarchy (`100`–`106`) and 4 socket IDs
(`200`–`203`) with one shared 1.0 s, 24 Hz swim loop clip. Both pass
skin-weight normalization (tolerance `1e-5`), local twist continuity (limit
`0.65 rad/sample`) and body-to-fin clearance (minimum `0.02 m`) while producing
distinct tail and pectoral landmark trajectories at matched clip times. An
out-of-range proportion (`BodyDepthMetres = 0.62 m`, above `0.42 m`) fails
explicitly with the parameter name, measured value and limits while preserving
the accepted variant.

**Decision:** support bounded shape parameters (`BodyLengthMetres`,
`BodyDepthMetres`, `BodyWidthMetres`, `DorsalFinHeightMetres`,
`PectoralFinSpanMetres`, `TailFinHeightMetres`) directly in the aquatic
character-family recipe, keyed against one shared animation rig and clip, and
reject proportions outside the declared envelope rather than silently clamping
or distorting the rig.

Thanks to the authors of
[*Procedural Fish Modeling*](https://graphics.csie.ntust.edu.tw/pub/ProceduralFish/index.html)
and to Xiaoyuan Tu and Demetri Terzopoulos,
[*Artificial Fishes: Physics, Locomotion, Perception, Behavior*](https://doi.org/10.1145/192161.192170)
(SIGGRAPH 1994), for the lateral-reference parameterization and separation of
body geometry from locomotion.

#### Wardrobe reuse and cost accounting

The P3 wardrobe fixture separates player-facing outfit choices from internal
runtime slots (`Torso`, `Harness`, `Dorsal Crest`), reusing `harness-core`
(`2001`) across both outfits with inherited shared (`slate-shared`) and
override (`amber-override`, `kelp-override`) materials. The executor splits
cooking into a geometry stage (`WDGE`) and a binding stage (`WDBD`), so:

- reordering source parts yields identical resolved IDs and digests and hits
  both cached stages;
- recolouring or repairing a material binding reuses the cached geometry stage
  without cooking a new mesh;
- a broken binding names the affected slot, part and missing material, offers
  compatible material IDs, and keeps the last accepted view until repaired;
- a missing outfit choice resolves through an authored fallback when configured
  or returns `WardrobeIssueKind::MissingChoice` when not.

| Outfit choice | Slots | Unique meshes | Unique vertices | Unique geometry | Unique textures | Total unique |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `coastal-scout` (1) | 2 | 2 | 730 | 34.2 KiB | 64.0 KiB | 98.2 KiB |
| `deep-sea-guard` (2, worst case) | 3 | 3 | 1510 | 70.8 KiB | 192.0 KiB | 262.8 KiB |

Ordinary cooked parts are the baseline; no draw merging or atlas packing is
introduced until measured state changes, residency or package size exceed a
declared budget.

Thanks to Natalya Tatarchuk and Hao Wang,
[*Creating Content to Drive Destiny's Investment Game*](https://advances.realtimerendering.com/destiny/siggraph2014/bungie_gear_production_siggraph_2014_web_ready.pdf#page=61)
(SIGGRAPH 2014 Advances in Real-Time Rendering, slides 61–62, 81–84, 98,
114–115 and 144–147), for distinguishing player choices from runtime slots,
part reuse, arrangement cost accounting and resolved dye inspection.

#### Reproduce the checks

Run `ludus_procedural_spatial_tests`, `ludus_procedural_character_tests` and
`ludus_assembly_tests` for socket, wardrobe, aquatic swim and chassis physics
checks, and `ludus_editor_tests` for the interactive preview dialog. The clean
installed-SDK native consumer builds `ludus_assembly_replay` under
`gameplay_agents`: run `ludus_assembly_replay cook <directory>` followed by
`ludus_assembly_replay play <directory>` in a fresh process.

### P4 fitted storm collar

In the native Editor, open a World-demo room and choose **Scatter → Inspect
character & assembly trial… → Storm Collar**. Scrub from neutral through the
reach at 500 ms to recovery at one second. The white yoke joins the shell and
lining. The section at right exaggerates forward separation four times.
The gold button and hem trim follow the shell without adding particles.
Toggle **Distant LOD** at the reach to see the 20 mm rest opening. Return to
dynamic playback to see the fold close to 3 mm. **Reset to neutral** rewinds
the preview.

![Storm collar at tick 60 with a local left pull. The red yoke segment exceeds the extension limit while the right side stays within it.](../assets/editor/assembly-collar-load.png)

**Test a pull on the left yoke** applies a localized outward load to the first
free row. The overlay compares each region's greatest longitudinal extension
with an authored 4% limit. At tick 60 the left region reaches 11.29%, the
right 1.10% and the mean over all 20 longitudinal edges 2.15%. The seam stays
closed. Reduce the pull even though the mean passes. The control reach passes
without the extra load.

#### Cook and play

1. Link the offline tool to `Ludus::ProceduralGarment`. Supply two rectangular
   cuts with different nonzero panel IDs. Use the same nonzero seam ID on
   both top edges, directed left to right on the lining and right to left on
   the shell. Match both stitch spans to shoulder width plus ease. The supported
   shoulder is 300–560 mm wide, ease 0–40 mm, total span at most 560 mm and
   drop 160–320 mm. Both cuts have the same drop.
2. Call `TryCookCollar(pattern, bytes)`. The lining starts 3–40 mm above a
   curved shoulder proxy. For a low start, the cook translates the sewn pair
   outward to 3 mm only within the requested placement budget (0–12 mm).
   An offset of −2 mm needs 5 mm. A 4 mm budget rejects it and preserves
   the previous bytes. The outer offset increases by 5 mm per row.
3. Save `bytes.GetBytes()` on `CollarIssue::None`. The 268-byte LCOL v1 record
   contains the fitted dimensions, identities, mass-normalized stiffness,
   drag, paired rest offsets and an integrity digest. The format fixes the
   two 5 × 5 grids, their triangle diagonals, the collision proxy and the
   shared pinned row. A topology change requires a new version.
4. Link playback to `Ludus::PhysicsGarment`. Load with `CollarPlayback::TryLoad`.
   On each [fixed tick](frame-update.md), supply the accepted shoulder pose
   after pose evaluation and call `TryStep` before presentation. The World
   trial and native `ludus_collar_replay` loop use 1/120 s and four sweeps.
   The slider replays from neutral to the requested tick. For a live LOD
   change call `TryReset` at the current pose. Both directions discard
   velocities, slip and contacts. Bound mode follows the joint rigidly.
5. Bind each render vertex with the asset digest, panel ID and normalized
   pattern coordinates. `TrySample` returns the triangle position and outward
   face normal. World publishes two 9 × 9 render grids together. Reject stale
   bindings, keep the last mesh on failure and rebuild from the accepted
   asset. A failed load, reset or interval preserves playback state.

The consumer models a supported cosmetic facing with implicit damped springs
along the shoulder normal and one shared tangential displacement. Both
surfaces share pattern coordinates. At a fixed time their axial separation
is linear within each triangle. Along a linear step in the joint frame, the
smallest gap at a vertex occurs at an endpoint. Clamping the lining to the
body and then the shell to the lining enforces 3 mm at free samples, tapering
to zero between layers at the stitch. Contact drag is viscous. At 40 per
second the first loaded step slips 0.093 mm versus 0.119 mm without drag.
The model excludes free tangential folding, arbitrary triangle contacts,
additional layers, measured woven anisotropy and gameplay authority.

#### Replay evidence

Run `ludus_assembly_tests` and the Editor's `[collar]` case. Build
`ludus_collar_replay` from the source tree or link the
`tests/sdk_consumer/gameplay_agents` consumer against an installed SDK. Run `ludus_collar_replay cook
<directory>` and then `ludus_collar_replay play <directory>` in a second
process. The driver compares presentation cadences, checks the shoulder
transform and a one-tick lag control, switches LODs and repeats after reset.
The cost line measures integration through publication in nanoseconds,
excluding the independent checks.

The trial drives the same one-second reach and one-second settle, matching
samples at 30 Hz against 960 Hz with 16 sweeps. Limits are 4 mm maximum
shell position error, 0.1 nm pin and contact tolerance, 10% maximum
longitudinal extension and 1 mm/s final normal speed. The local cost target
is 0.25 ms per published step on average. Timing is evidence for review,
not a portable CI threshold.

| Stiffness (s⁻²) | Rate (Hz) | Error, one sweep (mm) | Error, four sweeps (mm) | Peak extension, four sweeps |
| ---: | ---: | ---: | ---: | ---: |
| 720 | 30 | 2.051 | 1.165 | 1.68% |
| 720 | 60 | 1.186 | 0.647 | 1.76% |
| 720 | 120 | 0.637 | 0.593 | 1.79% |
| 1440 | 30 | 1.323 | 0.932 | 2.06% |
| 1440 | 60 | 0.789 | 0.532 | 2.10% |
| 1440 | 120 | 0.433 | 0.342 | 2.11% |

On Linux x86-64 with Clang 23 in Development, the largest tested interval
meeting these limits was 1/30 s. The preview uses 1/120 s to resolve the
reach more closely. At that cadence the deliberately delayed proxy differs
by up to 2.85 mm. The synchronized replay preserves the 3 mm gap.

### P5: regional planning and streamed execution

A region is a strip of up to four terrain tiles with one through road, one
residential block and authored assignments. Tiles can arrive in any order.
The accepted bytes always equal a serial plan of the whole strip.

Open a World Demo room in the Editor. On **Scatter**, choose **Inspect regional
crossing trial**. The trial has its own World and never edits the open room.
The upper grid shows the candidate, the lower one the accepted World.

![Tiles 0 and 1 have no common crossing. Closed ends are highlighted at column 15 of row 13 and column 16 of row 9. The accepted World keeps its road.](../assets/editor/region-boundary.png)

1. Choose **Leave one common crossing**. The west alone would take crossing 1,
   which the east cannot use. Both tiles agree on crossing 2 before either
   road is refined.
2. Choose **Leave no common crossing**. The status names the two tiles and what
   each can use. The closed ends are highlighted. The accepted World stays.
   **Restore** returns to the authored region.
3. Turn on **East arrives first** or **Hold the second tile**. The order does not
   change the candidate. A held tile leaves it waiting and unpublishable.
4. Choose **Widen lots, landmark by selector**. The corner parcel gets a new
   identity and the landmark follows its junction. **Landmark by lot** names the
   old parcel, so it asks for a repair at anchor 7.
5. Choose **Shorten the street** or **Draw a lot over the notch** to see the
   parcel or cell that needs an edit.

#### Plan a region

Link `Ludus::ProceduralArchitecture` and include
`<ludus/content/procedural/architecture/region_plan.h>`. Fill a `RegionInput`
and call `TryPlanRegionSerial` for the baseline, or use `RegionPlanner`:

1. `TryBegin` copies the input and starts a new revision.
2. `TryArrive` takes each terrain tile once, in any order. It checks revision,
   layout and the shared edge with neighbors already present.
3. `Step` runs one bounded unit. Call it once per frame while `GetProgress`
   reports `Working`. `Waiting` means that a tile is absent.
4. `TryPublish` takes the revision from `GetRevision` and replaces the accepted
   plan. A failed or superseded candidate cannot be published.

Each arriving tile is surveyed at once. The survey records the road cost between
every pair of its western and eastern interfaces. The planner keeps that survey, so
a cache that refuses to store it never causes a second search. When all surveys exist, one
stage chooses the cheapest legal interface for every boundary. Only then are
tile roads refined. No tile is refined twice, so there is no backtracking.
Equal costs resolve to the lowest interface ID, then to the first of east,
south, west and north. The serial search applies the same rule to the strip.

Lots are split along the authored street. A lot has at least the minimum
frontage. A strip too short for another lot joins its neighbor. Cells
without frontage are rejected unless the author marked them as an interior.
An authored partition replaces the split but must pass the same coverage,
overlap and frontage checks. Each authored lot must be connected, so
land without access cannot hide behind another part's frontage. Lot identity uses the region, the block and the
first frontage cell. A lot across a tile boundary belongs to the tile
holding that cell.

An assignment belongs to a named anchor on the street. `ExplicitLot` keeps one
parcel. `Selector` accepts the only lot within `Reach` street cells that has
`MinimumFrontage`. It never picks the nearest of several. Read
`Resolutions` for the candidates and lots tested.

| `RegionFailure` | Named input | Repair |
| --- | --- | --- |
| `Terrain` | Tile and row | Cook neighboring tiles from one revision |
| `Corridor` | Tile, stop and cell | Open a path or move the stop |
| `Boundary` | Boundary and the interfaces usable on each side | Open one interface on both sides |
| `Overlap`, `Coverage` | Lot and cell | Redraw the authored lot |
| `Frontage` | Street, parcel, cell and edges found | Extend the street, join the parcel or admit an interior |
| `AnchorMissing`, `AnchorAmbiguous`, `AnchorContested` | Anchor and assignment | Rebind the assignment or change its selector |

Limits: a strip runs along +X and has at most 32 columns. The street is straight
and is not checked for climb. Each tile holds at most one stop. A plan uses no
random seed, so equal inputs always give equal bytes. Stages run on the calling
thread. There are no parallel jobs or GPU stages: the measurements below give
no reason for them.

#### Read published tiles in a game

Link `Ludus::RegionTiles` and call `TryDecodeRegionTile` from
`<ludus/content/region_tiles/region_tile.h>`. It links no planner, cache or terrain
code. `Ludus::PlanFormat` owns the byte layout, limits and flags in
`region_tile_format.h`. The planner writes through the same records. The reader checks
the digest, the limits, the road's continuity and every parcel, and keeps the
caller's tile on failure. A changed record needs a new `REGION_TILE_SCHEMA`.

#### Resume an interrupted cook

`ludus_region_replay` keeps stage products in a `FileGenerationCacheStore`. Each
step below is a separate process:

| Step | Result |
| --- | --- |
| `serial` | Writes the reference manifest of the edited region |
| `publish` | Publishes the first revision |
| `stop` | Begins the edited region and exits when tile 0 is cooked: 8 stages performed, nothing published |
| `resume` | Plays the first revision, reuses those 8 stages and performs 3. The manifest bytes equal the serial reference |
| `play` | Loads the result in both orders, walks to the goal and finds the landmark lot |

Tiles are stored under their digest and the manifest is written last. Until then
a player sees the previous revision. `RegionWorld` in the World demo rejects a
tile that its manifest does not name, so two loaded tiles always share a crossing.

#### Evidence

Measured on 28 December 2026 on an Apple M5 with the
`macos-clang-development` build. Times are the fastest of 1,001 runs because other
jobs shared the machine.

| Plan of the authored region | Search states | Largest unit | Stages run | Time | Longest call |
| --- | ---: | ---: | ---: | ---: | ---: |
| Serial | 806 | 806 | none | 0.17 ms | 0.17 ms |
| Streamed, empty cache | 1,999 | 774 | 11 | 0.52 ms | 0.13 ms |
| Streamed, all stages cached | 0 | 0 | 0 | 0.21 ms | 0.05 ms |

Streaming settles 2.5 times the states because each tile is surveyed before
its road is refined. The cooked tiles are the same 1,116 bytes with route cost
692 in every row. With one common crossing, a cook that commits the west first
must withdraw one choice. The agreement rules that interface out once and no
tile runs twice. It costs 1,983 states against 798 for the serial plan.

In 150 random obstacle sets, 117 regions had a road. Their cost equals the
enumerated minimum. Committing the west first would have needed 39 retries in
total. In Chrome 159 the page planned both arrival orders in 34 frames: 14 units
and 20 frames waiting for a tile. The longest unit took 0.5 to 1.4 ms in two loads.
Browser clocks are coarse, so read these as an upper range.

Author effort in the fixture: the hand-drawn partition needed one correction,
where a lot crossed the notch. The split rule needed none and gives the same
bytes as the corrected drawing. After the lots widen, the selector keeps the
landmark and its placement slot changes from 214 to 213. It tests five lots.
The explicit binding is retained unchanged and reported missing until the author
rebinds it.

Reproduce the checks with these targets:

- `ludus_region_tests` compares every arrival order with the serial plan and with
  an independent enumeration in `region_oracle.h`. It includes 150 random obstacle
  sets. Its hidden `[.report]` case prints the costs above.
- `ctest -R ludus_region_` also runs the five replay steps.
- `./scripts/install-sdk` builds and runs the replay from the installed SDK.
- `tools/web-region-probe` runs the same tests in Wasm under Node. Its page
  performs one unit per animation frame. Serve
  `out/build/<preset>/tools/web-region-probe` over localhost to open it.

The approach draws on published work. Karth and Smith describe wave function
collapse as propagation plus a greedy solver that restarts on conflict
(*WaveFunctionCollapse is Constraint Solving in the Wild*, FDG 2017,
[sections 2.2 and 4](https://doi.org/10.1145/3102071.3110566)). Heese conditions
each partition on those already fixed
(*Quantum Wave Function Collapse for Procedural Content Generation*,
[section 4.3](https://arxiv.org/abs/2312.13853)). Here each boundary is
the variable and its interfaces are the domain. It is solved before any tile, so
nothing restarts. Assignments kept apart from the layout with an anchor follow
Lipp and others, *Interactive Modeling of City Layouts using Layers of
Procedural Content*
([2011, section 5](https://doi.org/10.1111/j.1467-8659.2011.01865.x)). The
resumable replay follows Spinellis, *Engineering Data Processing Workflows*
([2024, "Split Data and Tasks"](https://doi.org/10.1109/MS.2024.3385665)). Ludus
decides what to reuse from content digests, not from files that exist.
