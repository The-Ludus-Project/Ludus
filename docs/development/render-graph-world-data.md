# Send World Data to render graphs

Pack values from entities, transforms and optical geometry into buffers that a graph's shaders can read.
See [Save, validate and build render graphs](render-graph-authoring.md) for other render graph tasks.

## Resolve World optical geometry

Use `<ludus/graphics/renderer/world_optics.hpp>` and
`<ludus/graphics/renderer/render_graph.hpp>` from `Ludus::GraphicsRenderer`.
Resolve each role from the **same** immutable World and scene extraction.
`WorldQueryMember::SourceId` is the renderer key for that entity. Keep the
original key for diagnostics. Assign a nonzero `SourceGeneration` to the
description and renew it when the scene changes. Capture it with the match.
A hinge edit changes the child's field revision even when membership stays fixed.

```cpp
// member and generation were captured together when publishing the World query.
renderer::WorldKnifeEdge edge;
if (renderer::TryGetWorldKnifeEdge(scene, {member.SourceId, generation}, edge) == false)
{
    return false;
}
```

A unique half-plane supplies the same `ShapeToWorld` used for visibility and
the GPU detector. Pack `OriginWorld` (metres), `DirectionWorld` (unit local +Y)
and `CoveredDirectionWorld` (unit occupied X) into the project row. The line
extends both ways. Keep `Owner` and `Index` on the host. `NormalWorld` follows
local +Z even after covered-side reversal. The query admits rigid frames with
either handedness, including the X reflection used for reversal. It rejects
scale, shear, singular or nonfinite transforms and ambiguous or stale matches.
General analytic visibility still accepts invertible affine transforms.

`TryTestWorldEdgeLeg` takes the checked edge, a signed distance along it in
metres and the other endpoint. A noncoplanar segment can touch its own plane
only at the constructed start. All other analytic surfaces participate over the
closed segment, including at that start. Check the return value before reading
the blocked flag. Test mesh visibility separately.

Resolve the point light with `TryGetWorldPointSource` and the passive plane
with `TryGetWorldSensorPlane` using each entity's own identity. The plane's
centre and orthonormal axes define the frame. Width and height bound sampling,
independent of the camera. The detector never enters the blocker list.
Call `ValidateDetectorMeasurement(scene.Inputs, graphWavelengthWorld)` when
a graph sets its own wavelength. Zero on the light or graph inherits the
detector control. Nonzero values must agree in metres before CPU measurement
or GPU preparation. See the [detector workflow](render-graph-diffraction-templates.md#measure-a-field-on-a-virtual-detector).

## Pack World Data from typed host values

Use this SDK path when a project already has typed rows and needs the bytes
that a named shader `Load` reads. The [knife-edge example](../architecture/rendering-workflows.md#declare-and-pack-just-three-fields)
defines `KnifeEdgeData` once in a shared LUSL header. Select that struct on
an ordered Buffer and opt into the generated layout in the graph file.

```json
{
  "id": "edges",
  "kind": "Buffer",
  "shader_struct": {
    "source": "main_shaders/knife_edge.luslh",
    "type": "KnifeEdgeData",
    "access": "PackedWords",
    "count": 16,
    "world_data": true
  }
}
```

Connect the Buffer to a [named reader](render-graph-ray-passes.md#access-an-ordered-buffer-by-port-name).
Build with `ludus_compile_render_graph`, link `Ludus::RenderScriptStaging`
and include `<ludus/runtime/render_script_staging/world_record.hpp>` and
the generated graph header. Select the `WORLD_RECORDS` entry by `Resource`
(for example `Main/edges`) and `Key.Target` in the generated graph namespace.
Only targets with a cooked scene kernel get entries. A manifest profile
alone does not guarantee that kernel. Use the following code inside a
function that receives the selected `layout` and a writable byte view
`output` and returns `WorldRecordResult`.

```cpp
using namespace ludus::runtime::render_script_staging;
constexpr ludus::foundation::usize LANES = 3;
const WorldRecordInput inputs[] = {
    {"Edge.Position", HostType::Float64, LANES, "m", "World"},
    {"Edge.DirectionWorld", HostType::Float32, LANES, {}, "World"},
};
const HostValue covered[] = {{HostType::Float32, 1}, {HostType::Float32, 0}, {HostType::Float32, 0}};
const WorldRecordMapping mappings[] = {
    {.Destination = "OriginWorld", .Source = "Edge.Position", .Unit = "m", .Space = "World",
     .Convert = Conversion::RoundToNearest},
    {.Destination = "DirectionWorld", .Space = "World"},
    {.Destination = "CoveredDirectionWorld", .Constant = covered, .Space = "World"},
};
WorldRecordPlan plan;
const WorldRecordResult compiled = plan.Compile(layout, inputs, mappings);
if (compiled.Code != Status::Ready)
{
    return compiled;
}
const HostValue row[] = {
    {HostType::Float64, 0}, {HostType::Float64, 0}, {HostType::Float64, 0},
    {HostType::Float32, 0}, {HostType::Float32, 1}, {HostType::Float32, 0},
};
return plan.Pack(layout.Key, 1, row, output);
```

Compile once and reuse the plan. Supply each row in input order, including
unused columns. Automatic projection matches the final name after a dot.
A missing or ambiguous name needs a full source ID or a typed constant.
Each destination accepts one mapping. The mapping declares the destination
unit and coordinate space because shader types alone carry neither.
Both IDs must match exactly. Transform or rescale the source before mapping.
Omitted annotations mean dimensionless and non-spatial. Constants use the
destination unit and space.

The first profile accepts up to `MAX_RECORD_FIELDS` source columns and
as many destinations, each a scalar or a vector of two to four lanes.
Use `float32`, `int32` or `uint32`. Float64 inputs require exact binary32
representation unless the mapping opts into rounding. Integer conversions
across types, nested records, arrays and native structured storage are
outside this profile. The three vectors above start at bytes 0, 16 and 32
and occupy a 48-byte stride. Use the generated offsets and stride in code.
Packing writes little-endian lanes, clears padding in active rows and leaves
unused capacity alone.

On a failed compile keep the old plan. On a failed pack keep the old bytes.
Inspect `Code`, `Repair`, `Field` and `Row` before retrying. Pass the active
target key on every pack. Rebuild the host when the interface identity
changes, even for a reorder that preserves stride. This operation ends at
host bytes. To keep them current, [refresh World Data after World transforms](#refresh-world-data-after-world-transforms).
To draw them, [publish them to the GPU](#publish-world-data-across-frames-in-flight)
or [bind them to a named graph input](#publish-world-data-to-a-named-graph-input).

The installed SDK regression in `tests/sdk_consumer/world_records` checks
the exact bytes of two edges and a mixed record. After building that
standalone CMake project, run `verify_loads.py <build-directory> <slangc> --target metal`
with Swift on macOS or `--target wgsl` with Python's `wgpu` package.
The probe dispatches the generated named views over those bytes and checks
all 13 returned lanes. It tests the load functions independently of the
graph's scene and presentation capabilities.

## Refresh World Data after World transforms

Use `WorldDataSession` when a host selects entities with a World query and
needs their packed records to follow the World. It extracts only what a
committed change reaches and publishes host bytes. Link `Ludus::WorldData`
and include `<ludus/runtime/world_data/session.hpp>` and
`<ludus/runtime/world_data/authored_world_source.hpp>`.

1. Derive a source from `AuthoredWorldSource` and implement `ReadPose` with the
   pose that visibility uses this frame, parents and interpolation included.
   Call `Bind` with the validated World and its schema, and again after every
   committed edit. A host without an authored document implements
   `WorldDataSource` instead.
2. Declare a query, a generated `WORLD_RECORDS` layout, one column per source
   field and the same mappings as `WorldRecordPlan`. A column reads a component
   property, the World position or a World axis. Set `Entity` to read one shared
   entity, such as a light, into every row.
3. Call `Activate` once for each World that the host enters. Entering the same
   World again also needs a new activation. Give the preview, Play and each World
   their own session.
4. In the [presentation phase](../architecture/frame-update.md#presentation-and-rendering),
   commit what changed, call `Present`, then `Prepare` for each view.

```cpp
using namespace ludus::runtime::world_data;
using ludus::runtime::variables::Progress;

bool PresentKnives(WorldDataSession& inoutSession, ludus::foundation::uint64 frame, bool hasKnifeMoved)
{
    const WorldChange moved{.Entity = "knife"};
    if (hasKnifeMoved == true && inoutSession.Commit({&moved, 1}) != Progress::Ready)
    {
        return false;
    }
    constexpr ludus::foundation::uint64 MAIN_VIEW = 1;
    return inoutSession.Present(frame) == Progress::Ready &&
           inoutSession.Prepare({.View = MAIN_VIEW, .Render = frame, .Revision = inoutSession.GetRevision()}) ==
               Progress::Ready;
}
```

`GetRecords` then returns the bytes, the entity behind each row, the changed
row ranges, the removed keys and whether rows moved to other entities. Patch
the ranges only onto the version directly before it. Copy in full from any
other base. The views last until the next `Present`, `Complete`, `CompleteProducer`, `Replace` or
`Activate`. Use `WorldDataCapture` to keep a version longer.

Choose the change kind by what happened. The session derives the affected
rows, including descendants and shared entities.

| Host event | Commit | Work at the next `Present` |
| --- | --- | --- |
| A tick, interpolation or edit moved an entity | `Placement` for that entity only | Its rows and those of its descendants |
| A property changed | `Component` with the component ID | Its row. Selects again if the query filters on that component's `enabled` or `kind` |
| Added, deleted, duplicated, reparented or restored by undo | `Structure` for each entity | Selects again and reads new or changed rows |
| Added or removed a tag or component | `Structure` with that component's ID | Selects again if the declaration uses it |
| Reloaded, or the changes are unknown | `Invalidate()` | Everything |
| Paused, another view, camera orbit or resize | Nothing | Nothing |

A move changes no membership, so it never repeats the query. A change to an
entity that no declaration reads costs one lookup. If the packed values, layout,
count and owners all stay the same, the version number stays too.

On failure `Present` returns Blocked, `GetError` names the entity and repair,
and the last complete version stays published. The failed work is kept.
A later relevant commit retries it, or call `Retry` after freeing memory.
A selection above capacity is rejected without truncation.

To pack on a worker, set `DeferredRows` and pass a `WorldDataJobRunner`.
Rows are still read on the owner thread. `Present` returns Pending until the
owner calls `Complete`. Report every accepted job before destroying the session.
Meanwhile `Prepare` still admits a render of a World revision that the published
version covers.

`GetCounters` separates fine changes from broad invalidations and reports
selections, row visits and bytes. For one moved record among 10,000 with a
48-byte stride, the regression requires one visit, 48 packed and changed bytes,
no selection and no allocation once earlier edits have sized the arrays. Moving
a parent of half the records visits 5,000 rows. A selection allocates, because
the World query does.

To get several rows from one entity, [expand entities into elements](#expand-entities-into-elements).

`modules/runtime/world_data/tests` drives the session from a fixed-tick host
loop and compares each settled version with a full extraction. The installed
fixture is `tests/sdk_consumer/world_data.cpp`. The Editor packs its previews with
the same session. See [Map World fields in the Editor](#map-world-fields-in-the-editor).

## Compute World Data in project C++

Keep the query, reflected record, graph port and LUSL loads when a value needs
arithmetic. Use the ordinary column mapping for direct reads. For example,
a direct mapping might read a knife's stored distance. A project callback can
instead compute that distance from the presented positions of the knife and
the light. Moving either then changes the value.

In a native SDK project, save this declaration as `distance.json`. The input
capacity must cover the query bound. The output capacity must fit the graph
layout. For a `Record` producer the two capacities are equal.

```json
{
  "version": 1, "name": "Distance", "mode": "Record",
  "input_capacity": 16, "output_capacity": 16,
  "reads": [
    {"name":"OriginWorld","kind":"PositionWorld","type":"Float32","lanes":3,"unit":"m","space":"World"},
    {"name":"SourceWorld","kind":"PositionWorld","entity":"light","type":"Float32","lanes":3,"unit":"m","space":"World"}
  ],
  "outputs": [{"name":"Distance","type":"Float32","unit":"m"}]
}
```

Add the following to the project after `find_package(Ludus CONFIG REQUIRED)`.
Replace `player` with your executable target. Use a distinct C++ name for
each producer. CMake generates the header during configuration and watches
the declaration and the project source.

```cmake
ludus_add_world_data_producer(distances SCHEMA distance.json SOURCE distance.cpp PREVIEW)
target_link_libraries(player PRIVATE distances)
```

In `distance.cpp`, implement the generated signature. The input and writer
last for this call only. A failed status discards the entire candidate.

```cpp
#include <ludus/foundation/math/vector.hpp>
#include <ludus_world/Distance.hpp>

namespace ludus_world::Distance
{
callbacks::Status Evaluate(const Input& input, Writer& inoutWriter) noexcept
{
    const ludus::foundation::math::Vector3 deltaWorld{
        input.OriginWorld[0] - input.SourceWorld[0],
        input.OriginWorld[1] - input.SourceWorld[1],
        input.OriginWorld[2] - input.SourceWorld[2]};
    if (inoutWriter.Emit({ludus::foundation::math::Length(deltaWorld)}) == false)
    {
        return callbacks::Fail(callbacks::Outcome::Failed, "Emit one distance per knife.");
    }
    return callbacks::Succeed();
}
}
```

Include the generated header in the player. Keep the executor alive for
the session. Starting with the declaration from the previous section, keep
the destination mapping for `Distance` with `Unit = "m"` and its source empty
for automatic name matching. Change the source before `Activate` or `Replace`.

```cpp
ludus::runtime::render_callbacks::StaticExecutor executor(ludus_world::Distance::GetRegistry());
declaration.Columns = {};
declaration.ProducerOrNull = &ludus_world::Distance::PRODUCER;
declaration.ExecutorOrNull = &executor;
```

- **Reads.** Use `Property` with `component` and `property`, or a pose kind
  (`PositionWorld`, `AxisXWorld`, `AxisYWorld`, `AxisZWorld`). Omit `entity`
  for a per-match value. Each list has 1–32 named fields with 1–4 lanes of
  `Float32`, `Float64`, `Int32` or `UInt32`. Units, spaces and conversions
  on the result follow the [packing rules](#pack-world-data-from-typed-host-values).
  Invalid fields and missing reads fail the operation. Producers cannot read
  other producers or their own result, so feedback cycles are rejected at generation.
- **Record.** The adapter calls the function once per dirty match. Emit exactly
  once. A match keeps its entity key even when its row moves.
- **Collection.** Set `mode` to `Collection` and implement
  `Evaluate(BorrowedView<const Input> inputs, Writer& inoutWriter)`. Any relevant
  change supplies the complete selection in ascending entity-key order.
  Call `inoutWriter.Emit(sourceIndex, localId, value)` zero or more times.
  The first two arguments are unsigned 32-bit integers. Choose a stable ID
  for each element of that source, independent of emission order. The host
  appends `#` and eight lowercase hex digits to the source key and sorts by
  the result. Reserve nine bytes of the entity key limit for this suffix.
  `SourceId` continues to identify the source entity. An empty selection can
  publish zero elements. A duplicate key, invalid index, nonfinite value or
  overflow rejects the entire update, even if project code ignores a failed emit.
  See `modules/runtime/world_data/tests/distance.cpp` for a variable count.
- **Preview.** Link a native preview host to `distances_schema`. Launch
  `distances_worker` with the [render callback worker](render-graph-authoring.md#write-a-render-callback-in-c),
  the generated `PRODUCER.Digest` and one operation. Use that worker as the
  declaration's dedicated executor. Forward its completion to
  `CompleteProducer(run, status, outputs)` on the session thread. Use
  `CancelProducer(declarationIndex)` to stop a pending run and resnapshot at the next
  presentation. For a code edit, rebuild, check the new worker handshake,
  then call `Replace` with the new producer and executor. A late reply from
  the retired run returns Stale. During motion, a valid older reply covers
  only its frozen revisions. Check `Prepare` before drawing. After a fault,
  fix the producer and replace it or use `Retry` for a transient error.
- **Limits.** Each callback direction fits 16 KiB including the full reserved
  rows, a four-byte count, a 64-byte digest on input and eight bytes per
  collection output identity. The worker runs trusted project code in a
  separate process. The installed player runs it synchronously. Omit
  `PREVIEW` to build only the static path. This is a native C++ host API.
  There is no World Data canvas command for project code, Luau or visual
  producer, browser worker, GPU preparation callback or device-handle access.
  The existing publication and named input paths consume the resulting bytes.

The Editor worker regression compares computed and stored distances during
motion. The installed `tests/sdk_consumer/external_inputs` project compares
the record producer with direct packing before submitting the project bytes
to the unchanged directions and probe shaders.

## Expand entities into elements

Use an element plan when one selected entity should yield zero, one or many
rows, such as the edges of every slot in a rack. A provider supplies the
elements. The session places, filters and packs them. Without a plan each
entity stays one row, and existing declarations need no change.

Use a [producer collection](#compute-world-data-in-project-c) instead when
project C++ computes the rows. One declaration uses either an element plan or
a producer, not both. `Replace` can switch between them.

The engine includes a provider for the [boundaries of evaluated screens](#enumerate-the-boundaries-of-a-screen).
A host can add its own by implementing `WorldElementProvider` from
`<ludus/runtime/world_data/elements.hpp>`.

```cpp
using namespace ludus::runtime::world_data;

void SelectRightEdges(WorldElementProvider& inoutRacks, WorldDataDeclaration& inoutDeclaration)
{
    static constexpr WorldElementPredicate IS_RIGHT{.Field = "Edge.Side", .Value = 1};
    constexpr ludus::foundation::usize MAX_EDGES = 64;
    inoutDeclaration.Elements.ProviderOrNull = &inoutRacks;
    inoutDeclaration.Elements.Operation = "slot-edges";
    inoutDeclaration.Elements.InputDomain = "rack";
    inoutDeclaration.Elements.ElementType = "edge";
    inoutDeclaration.Elements.MaxElements = MAX_EDGES;
    inoutDeclaration.Elements.Filter.Predicates = {&IS_RIGHT, 1};
}
```

Map an element field with an `Element` column whose `Property` names the field.
Every other column reads the source entity or a shared entity as before.

| Step | Contract |
| --- | --- |
| Select | The query matches entities. Its capacity and cardinality count entities, not rows. |
| Extract | `Inspect` returns a revision and an upper bound. `Extract` runs only for a new revision, in the entity's own space. |
| Transform | With `Space` World, the session applies the resolved pose once. Points follow the full pose. Directions follow the rotation. Values pass through. |
| Filter | Every predicate must pass, and a saved subset keeps only its elements. Predicates read placed values. |
| Pack | The columns and mappings of `WorldRecordPlan` apply to each kept element. |
| Publish | Bytes, row owners and counts change together. An empty result is a valid version. |

**Write a provider.** List each operation with its input domain, element type,
fields, the components that affect it and a bound per source. Follow these rules:

- Derive each element key from what generates it, such as a slot ID and side.
  An array position is not an identity.
- Change the revision whenever the elements, their order, dependencies or omissions
  change. Leave out the entity's own pose.
- Call `TryAddDependency` for every other entity that you read, such as a cutter,
  and for each parent that can move it relative to the source.
- Return Ready without elements for an empty source, Unsupported for geometry
  without this operation and Unresolved for a missing entity.
- Call `AddOmission` for each part that has no element. Set `CanProveCoverage`
  only if every such part is reported.

**Read the result.** `GetActiveCount` returns the rows. `Members` holds the
matched entities, and `Elements` the entity and element key behind each row.
`FindElement` locates a row by that pair, and `FindRows` the rows of one entity.
Compare `Members`, `ExtractedCount`, `GetActiveCount` and `Capacity` to see where
elements were dropped. Store the entity and element key to save a selection, then
pass the pairs as `Filter.Subset`.

| Failure | Cause | Repair |
| --- | --- | --- |
| `Unsupported` | The provider lacks the operation, cannot prove coverage, or an entity has other geometry | Choose another operation, accept partial coverage or exclude the entity |
| `Unresolved` | A saved element or a dependency is gone, or exactly one row was required | Rebind the element or pick one |
| `Incomplete` | Coverage is Complete and a source reported an omission | Repair the entity or accept partial coverage |
| `Limit` | The inspected bounds exceed `MaxElements`, or the kept elements exceed the record capacity | Narrow the selection or raise the bound |
| `InvalidValue` | A pose that mirrors, shears or scales unevenly moves directions, or the provider wrote invalid lanes | Repair the transform or the provider |

`GetError` names the entity, and the element if there is one. The last complete
version stays published. `MaxElements` is checked against the inspected bounds
before any source is extracted. A filter that would discard the excess does
not relax it.

Commit changes as in the table above. Name a changed component by the ID that the
operation declares. Moving an entity places its elements again without extraction.
Replacing only the filter reuses the extracted and placed elements. Any affected
declaration visits all of its matched entities to compact the rows. It reads
and packs only the affected ones.

These cases are not supported:

- Custom filters or transforms in code, sorting by value, merging elements and
  reductions. A provider can only add its own fields.
- Directions under mirroring, shear or uneven scale. Points accept any finite pose.
- Lengths that follow scale. Send two points instead.
- World-space points from a provider. Write them in the entity's own space.
- Two related element arrays in one version. Declare each one and compare revisions.
- Extraction on a worker. `DeferredRows` moves only the packing.
- An element plan together with a [project C++ producer](#compute-world-data-in-project-c)
  in one declaration. Activation rejects it.

The tests in `modules/runtime/world_data/tests` use a synthetic fence provider.
A provider that finds several generating parts at one place calls
`WorldElementWriter::TryAddMerged` for each part's own key. A saved selection of
such a key then asks for a rebind that names the merge.

## Enumerate the boundaries of a screen

For [finite contours](#publish-finite-segments-and-corners), choose **Planar Contours**.
The default **Enumerate Boundaries** operation lists the infinite lines that remain after a planar
screen is evaluated, one element per edge. Use it to give a diffraction graph
its edges without placing or tagging each one. The visibility of the scene comes
from the same evaluation, so both describe the same openings.

| Analytic Surface | Edges |
| --- | --- |
| Half Plane | 1 |
| Planar Mask with authored openings | 1 or 2 per opening |
| Planar Mask with a [saved construction](editor-workspace.md#save-a-planar-construction) | Every edge between an opaque and an open part. Covered seams are absent |
| Plane, or any surface with **Enabled** off | 0 |
| Sphere, mesh, finite or curved shape | Refused with the entity's name |

Each element has these fields. Origins and directions are in the requested space.

| Field | Lanes | Meaning |
| --- | --- | --- |
| `Origin` | 3 `Float32`, metres | Point of the edge at local y = 0 |
| `Direction` | 3 `Float32` | Unit vector along the edge, local +Y |
| `CoveredDirection` | 3 `Float32` | Unit vector in the screen, from the edge into its opaque side |
| `Domain` | 1 `UInt32` | 1 for an infinite line. The separate finite provider returns 2 |
| `Surface` | 2 `UInt32` | Source ID of the scene's surface, low word first |
| `BoundaryId` | 1 `UInt32` | Edge of that surface for `GetSceneScreenEdge`. Do not save it |

**In the Editor.** Follow [Map World fields in the Editor](#map-world-fields-in-the-editor)
with these choices:

1. In **Selection**, choose **Analytic Surface** and, for a World that also has
   spheres, a **Kind or shape** or a **Required tag**.
2. In **Extraction**, choose **Evaluated Geometry → Enumerate Boundaries**. Keep
   **World** as the target space. Add the condition `Domain` = 1 if the shader
   handles only infinite lines.
3. In **Mapping**, map `Origin`, `Direction` and `CoveredDirection` to the three
   vectors of the shader struct. The Transform of the screen has one position
   and cannot stand in for several edges.

**In a host.** Link `Ludus::WorldBoundaries` and implement `WorldScreenSource`
from `<ludus/graphics/renderer/world_boundaries.hpp>`. `ReadScreen` returns the
authored shape of one entity. Set `ScreenToEntity` for a common angle of its lines. Then select the operation:

```cpp
namespace renderer = ludus::graphics::renderer;

// Component IDs whose edits can change a screen. The provider borrows both arguments.
static constexpr std::string_view SCREEN_COMPONENT = "screen";
renderer::WorldBoundaryProvider boundaries(screens, {&SCREEN_COMPONENT, 1});

declaration.Elements.ProviderOrNull = &boundaries;
declaration.Elements.Operation = renderer::ENUMERATE_BOUNDARIES_OPERATION;
declaration.Elements.InputDomain = renderer::EVALUATED_GEOMETRY_DOMAIN;
declaration.Elements.ElementType = renderer::BOUNDARY_ELEMENT;
declaration.Elements.MaxElements = MAX_BOUNDARIES;
```

Build the visibility of the same World state from the provider's evaluations:

1. After `WorldDataSession::Present`, call `GetEvaluationOrNull` for each screen.
2. Call `TryMakeWorldScreenSurface` with the presented pose for every index below
   `GetSurfaceCount`. The count is zero for a screen without opaque parts.
3. When the records are uploaded, call `SetExternalInput` and then
   `RenderGraphActivation::Update` with the new `SceneShaderInputs::AnalyticSurfaces`.
   One update binds both. Until then keep drawing the previous pair. A capture
   keeps its own copy of both.

Motion places the stored edges again without another evaluation. An edit of the
shape evaluates only that screen. A filter or subset changes the records, never
what blocks light.

**Follow one edge.** Save the entity and element key of a row, not its index.

| Call | Result |
| --- | --- |
| `ResolveRows` | One owner per packed row, with its key, surface and boundary index |
| `FindBoundary` | **Found**, **Lost** when the edge no longer exists, or **Ambiguous** when it merged with another edge |
| `CheckOwner` | **Stale** after the screen was evaluated again. Look the edge up by its key |

A width, spacing or pose edit keeps the keys. Turning copies off removes their
edges, and turning them on again restores the same keys. After **Lost** or
**Ambiguous**, let the user pick another edge.

Limits:

- The default provider accepts infinite lines on parallel strips. For rectangles,
  use the [finite provider](#publish-finite-segments-and-corners).
- A scene surface holds two openings. The Editor gives every opaque interval of a
  larger version 2 construction its own surface, and `Surface` names the one that
  has the edge. A host does the same by filling `WorldScreen::IntervalSourceIds`.
  Without those IDs the construction is refused.
- Directions need a pose without shear or uneven scale. A mirrored pose is
  refused. Turn the entity instead.
- The Editor uses authored poses. A playing Sequence does not move analytic
  surfaces in the viewport, and World Data does not move their edges either.

`tests/sdk_consumer/world_boundaries` is a complete installed host. It compares
the shader's loads with the packed bytes and traces both sides of every edge.
They compare edits, motion, failures and repairs with a full extraction.
The installed fixture is `tests/sdk_consumer/world_elements.cpp`.

## Publish finite segments and corners

A host can expose a plane with a rectangular hole or a plate with clipped
cuts through two graph inputs. Link `Ludus::WorldBoundaries` and
`Ludus::WorldDataPublication`. Return `WorldScreenKind::Contours` from
`ReadScreen` and supply the node table, root, stable surface ID and byte
budget. The provider evaluates the local construction once per shape
revision and packs the visibility mask from the same directed segments.
An empty region contributes no surface. A full plane blocks rays even
though both arrays have zero rows.

```cpp
renderer::WorldBoundaryProvider provider(screens, components,
                                         renderer::WorldBoundaryDomain::FiniteSegment);
renderer::WorldContourDeclarations pair = provider.MakeContourDeclarations();
pair[0].Query = selection;
pair[1].Query = selection;
pair[0].Layout = edgeLayout;
pair[1].Layout = cornerLayout;
pair[0].Elements.MaxElements = maxSegments;
pair[1].Elements.MaxElements = maxCorners;
```

Use the [two shader structs](../architecture/rendering-workflows.md#map-two-arrays-on-the-canvas)
and their reflected layouts for the active target. Keep the provider alive
through session use. The bounds above apply before filtering. Each layout
has its own row capacity and active count.

| Operation | What it returns |
| --- | --- |
| Enumerate Boundaries, Finite Segment | Ordered endpoints in metres and the direction into the occupied side |
| Enumerate Corners | Turning vertices, outgoing and reverse-incoming directions and supporting normal |
| Enumerate Vertices | Every vertex including straight subdivisions, with incident segment and loop indices |
| Enumerate Boundary Loops | First segment, segment and corner counts, and opening flag |

The last two operations index the original local topology. To follow a
filtered row use its entity and construction key. Never use a row number
as an incidence index. Rebind a missing selection after a split or removal.
Ambiguous repeated provenance fails evaluation. A rigid pose change keeps
the topology and transforms both projections.

1. Activate the pair in one session. After a ready `Present`, call
   `provider.PrepareContours(session, consumer, coverage, scene)`. Declare
   finite sides and corner terms explicitly. An infinite-line consumer is
   unsupported. Complete coverage rejects filtered rows. Use partial coverage
   for intentional subsets. Filtering one array preserves the other and
   the entire visibility mask.
2. Submit both records and a required `WorldSceneInput::Visibility` at
   `scene.Revision` to a single publisher. Keep the scene and row owners in
   the visibility resource. Preparation checks the provider revision and
   recovers each member's extracted pose with `TryGetElementPose`.
3. Import both streams from the same ready snapshot. Bind its surfaces and
   both inputs in one graph update. Keep the previous snapshot during a
   pending or failed replacement. A frozen view holds its own snapshot.

The [canvas example](../architecture/rendering-workflows.md#send-a-rectangular-aperture-from-csg-to-lusl)
uses the same layouts as the installed `world_boundaries` consumer. The
Editor registers one `planarContours` provider for the two nodes. Select
**Partial** explicitly for filters that leave out features. This changes
only the selected records. A line projection still refuses a version 3
rectangle construction.

After [installing the SDK](project-sdk-workflow.md#install-an-sdk), configure
`tests/sdk_consumer/world_boundaries` as a separate CMake project with
`CMAKE_PREFIX_PATH` set to the installed prefix and the native SDK compiler
settings. Build it and run `ctest --test-dir <consumer-build> -V -R ludus_sdk_ray_storage_world_boundaries`.
The consumer compares every active GPU word bit for bit with the packed
host value. It also checks signed positions against independent rectangle
coordinates within 2 × 10⁻⁶ m per component, and directions within
2 × 10⁻⁶. Counts, spare zeros and visibility results must agree exactly.
The two views exercise a detector move, frozen replay, a transformed
opening, the finite plate and independent filters. This checks geometry
and visibility. It supplies no finite diffraction estimator. See [paired publication](../architecture/render-graph-authoring.md#publish-related-projections-together)
for the revision rules.

## Publish World Data across frames in flight

Use `WorldDataPublisher` to draw the records of a `WorldDataSession` while
earlier frames still read older ones. It uploads into buffers that nothing
reads and exposes a snapshot only when all of its inputs are complete. Link
`Ludus::WorldDataPublication` and include
`<ludus/runtime/world_data_publication/publisher.hpp>`. The device must admit
compute storage.

Between frames, call `Submit` after every `Present`, then `Advance`. Draw every
view from `GetSnapshot`.

```cpp
using namespace ludus::runtime::world_data;
using ludus::runtime::variables::Progress;
using SnapshotOwner = ludus::foundation::SharedPtr<const WorldDataSnapshot>;

bool PublishKnives(const WorldDataSession& session, WorldDataPublisher& inoutPublisher, SnapshotOwner& outSnapshot)
{
    const WorldDataRecords records = session.GetRecords(0);
    if (inoutPublisher.Submit({.Revision = session.GetRevision(), .Records = {&records, 1}}) == Progress::Denied)
    {
        return false;
    }
    if (inoutPublisher.Advance() == Progress::Blocked)
    {
        ReportToUser(inoutPublisher.GetStatus().Message);
    }
    outSnapshot = inoutPublisher.GetSnapshot();
    return outSnapshot.Get() != nullptr;
}
```

`ReportToUser` stands for the host's own error display. A Blocked result
keeps the previous snapshot, so the function still returns something to draw.

For a [named graph input](#bind-a-snapshot-by-name), import the snapshot
directly. For a hand-written binding, import `GetStream(i).Buffer` with
`ImportGraphBuffer` and bind it as read-only storage. It starts with the
16-byte `WorldDataBufferHeader`, then the packed
records. Bound shader loops by its active count. Later rows can hold bytes of an
older version. An empty selection still has a valid buffer with a count of zero.
Never write the buffer.

A browser validates new bindings asynchronously, so `CreateBindingSet` can return
Pending. Keep the snapshot together with the bindings that name its buffer, poll
them and draw both once they are Ready. Publication continues meanwhile.

Hold the snapshot until the view has submitted its frame. The device keeps the
buffer alive for the GPU after that. A capture that must repeat keeps its own
owner. `GetRevision` returns the World revision of the snapshot, and `FindRow`
maps an entity to its row in that version. When the declaration
[expands entities](#expand-entities-into-elements), use `FindRows` for an entity
and `FindElement` for one element. The active count is then the number of
elements, which `Elements` of the stream names row by row.

### Match the scene inputs

A snapshot also carries versions of the visibility, light and sensor inputs of
the same World revision. The host prepares them.

1. Pass the versions that already represent the revision in `SceneInputs`, in
   `WorldSceneInput` order.
2. Read `GetPreparation` and start the work for each input it marks as missing.
3. Report each result with `CompleteSceneInput` or `FailSceneInput` and the
   preparation's `Id`. A result for a replaced preparation returns Stale. A
   version that does not represent the revision returns Denied.

Derive from `WorldSceneInputResource` to keep an input's resources alive as long
as its snapshots. In `IsSceneInputRequired`, turn off inputs that no graph reads.
All three are required by default.

### Read the outcome

| `Advance` | Meaning | Next step |
| --- | --- | --- |
| Ready | The newest submission is drawable | Draw |
| Pending | `GetStatus().Wait` names what is missing | Draw the last snapshot and call again next frame |
| Blocked | `GetStatus()` has the cause, stream, byte counts and repair | Draw the last snapshot. Repair, then submit again or call `Retry` |

At most two submissions are held. The one being prepared always finishes, and
newer ones replace the one that waits. Continuous edits therefore cannot starve
publication. After a lost device there is nothing to draw. Create a new device,
call `Restore` and submit again.

### Choose the bounds

- Keep `BackingsPerStream` at least one above the number of different versions
  that views and captures hold at once. With fewer, publication waits for one to
  be released.
- `MaxBufferBytes` covers all buffers, including pinned ones.
- `MergeBytes` trades bytes for latency. Changes closer than this share a
  transfer, because transfers into one buffer run one after another. Zero writes
  only changed rows.
- `MaxTransfers` leaves upload ring slots for other work.

`GetCounters` reports bytes written, the bytes that full uploads would write,
transfers, waits and the latency in polls and nanoseconds. Set
`ShouldUploadInFull` to compare the two paths.

These runs move eight of 2,048 records of 32 bytes per World frame, delete one
and restore it, and draw 90 frames. `MergeBytes` is 1,024. Vulkan runs on
llvmpipe (Mesa 25.2.8) and polls once per millisecond. WebGPU runs on SwiftShader
in Chromium 159 and polls once per animation frame.

| Backend | Upload | Submissions | Snapshots | Bytes written | Same snapshots in full | Transfers | Longest latency |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Vulkan | Full | 90 | 29 | 1,900,752 | 1,900,752 | 26 | 5 polls, 8.2 ms |
| Vulkan | Changed rows | 90 | 27 | 473,808 | 1,769,680 | 59 | 7 polls, 8.9 ms |
| WebGPU | Full | 181 | 34 | 2,228,640 | 2,228,640 | 31 | 9 polls, 134 ms |
| WebGPU | Changed rows | 181 | 31 | 551,216 | 2,032,016 | 72 | 10 polls, 153 ms |

Changed rows write 27% of the bytes and need more transfers. The times describe
these loops on software adapters, not a physical GPU.

`tests/sdk_consumer/world_data_publication.cpp` is that run. Two views digest
the buffers in a compute shader, and the host compares each digest with the
bytes that it extracted. The browser runs the same source through
`tests/sdk_consumer/world-data-publication-browser-test.mjs`. `modules/runtime/world_data_publication/tests` controls
when each transfer and frame completes, so it covers late completion,
cancellation, exhausted buffers and device loss without a GPU.
[Hardware coverage](gpu-coverage-ledger.md#ledger) is tracked per backend.

## Publish World Data to a named graph input

A shader can read records that the host publishes without a compute pass that
writes them first. Declare the Buffer as an external input. It must use World
Data, a shared `.luslh` record and packed words.

```json
{
  "id": "edges",
  "kind": "Buffer",
  "shader_struct": {
    "source": "main_shaders/knife_edge.luslh",
    "type": "KnifeEdgeData",
    "count": 16,
    "world_data": true,
    "external_input": { "version": 1 }
  }
}
```

Connect `edges.buffer` to a Buffer port of a scene compute pass and do not add
a Writable Resource for that port. Read it through the
[named member](render-graph-ray-passes.md#access-an-ordered-buffer-by-port-name):

```text
for (uint32 index = 0; index < resources.Edges.GetActiveCount(); ++index)
{
    KnifeEdgeData edge = resources.Edges.Load(index);
    // Use edge.OriginWorld and edge.DirectionWorld.
}
```

`HasProvider()` is false for a placeholder supplied by `UseEmpty` and true for a
publication, including one with zero matches. A placeholder reserves revision
zero in the GPU header. Rebuild the graph and update the runtime together
before using this distinction. `GetActiveCount()` is the number of published records. `GetCount()` is the
declared capacity, 16 here, and never a loop bound over the records. `Load`,
`LoadWord` and the element accessors return zero at or beyond the active count,
so unused records stay unreachable. **Shader API** and completion after
`resources.Edges.` list the same members.

The `external_inputs` SDK sample paints each active edge's direction as a color.
The unused part of the capacity stays black:

![Four strips of raw pixels from the external input sample with 0, 1, 2 and 4 of 4 active records: each active record fills one colored block from the left, and the rest of the strip is black](images/world-data-external-input.png)

On the host, pack the records, publish them and bind the publication by name.
`layout` is the `WORLD_RECORDS` entry from
[host packing](#pack-world-data-from-typed-host-values) and `revision` is a nonzero number that changes whenever the records do.

```cpp
using namespace ludus::graphics;
renderer::RenderGraphExternalInput edges;
rhi::RasterStatus status = edges.Publish(device, {
    .Target = layout.Key.Target,
    .LayoutDigest = layout.Key.Digest,
    .Stride = layout.Stride,
    .Capacity = layout.Capacity,
    .Revision = revision,
    .ActiveCount = activeCount,
    .Records = packedBytes,
});
while (status == rhi::RasterStatus::Pending)
{
    status = edges.GetStatus(); // Return to the frame loop here on WebGPU.
}
if (status == rhi::RasterStatus::Ready)
{
    status = activation.SetExternalInput(layout.Resource, edges, revision);
}
```

Call these between frames on the RHI owner thread. The next `Update` binds the
records and their count together and restarts accumulation. `RenderGraph` has the
same call by input index. Include
`<ludus/graphics/renderer/external_input.hpp>` for the publication type.

### Bind a snapshot by name

When a [World Data publisher](#publish-world-data-across-frames-in-flight)
already holds the records on the device, call `Import` on the RHI owner thread.
It shares the storage without copying records or uploading them again. Here
`edges` is a persistent `RenderGraphExternalInput` and stream zero is the
declaration that matches the graph's `layout`.

```cpp
using namespace ludus::graphics;
using namespace ludus::runtime::world_data;
const ludus::foundation::SharedPtr<const WorldDataSnapshot> snapshot = publisher.GetSnapshot();
if (snapshot.Get() != nullptr)
{
    const WorldDataBufferView stream = snapshot->GetStream(0);
    rhi::RasterStatus status = edges.Import(snapshot, 0);
    if (status == rhi::RasterStatus::Ready)
    {
        status = activation.SetExternalInput(layout.Resource, edges, stream.Version);
    }
    // Update the graph only on Ready. Keep drawing the accepted frame otherwise.
}
```

Use the stream's `Version` for the expected revision. The snapshot's World
revision can advance while the records stay the same. A new World activation
can also restart the version sequence. Pass each new snapshot to the graph,
even if the version repeats. The graph reuses a work-item binding while its
buffer, version and activation match. The host still
[matches the scene inputs](#match-the-scene-inputs) to the snapshot.

If `Import` returns `NotReady`, retry between frames. A failed import leaves
`edges` intact. The generated `GetActiveCount` and `Load` work unchanged,
including when storage holds just the header or fewer rows than `count`.

Each imported owner pins the entire snapshot. Keep a copy to replay a capture.
Call `Reset` on unused copies and `ClearExternalInputs` when a graph or
activation no longer needs its requests. Prepared frames keep their own owners
until replaced or destroyed. Leave enough free buffers in `BackingsPerStream`
for publication to continue while captures are held.

### Share and validate inputs

- **Share it.** Two graphs, or two instances of one subgraph, can bind the same
  publication when their record type, stride, fields and `count` agree. The
  graph's name for the Buffer does not matter. Each binding keeps the storage
  alive until its frames finish.
- **Publish an empty set.** Zero active records is a valid publication. An input
  with no publication is not: `Update` returns `InvalidDescription` before any
  dispatch and draws nothing new.
- **Without a producer.** Call `SetMissingExternalInput(UseEmpty)` on the
  activation, or `BindEmptyExternalInputs()` on a graph. The Editor preview, the
  browser Editor and the sample players do this. The Editor's viewport status
  names each input that it draws with 0 records.

| Rejection | Repair |
| --- | --- |
| `Missing`, `Uninitialized` | Publish the records, or bind an empty set. |
| `NotReady` | Retry when the publication's `GetStatus()` is `Ready`. |
| `StaleRevision` | Publish the records of the revision that the caller expects. |
| `LayoutMismatch`, `TargetMismatch` | Rebuild the host with the graph's generated header and select the active target's layout. |
| `CapacityMismatch` | Use the same `count` in the graph and the publication. |
| `DeviceMismatch` | Publish again on the graph's device. |
| `CapacityExceeded` from `Publish` | Raise `count` in every graph that reads the input. Records are never truncated. |

`GetLastExternalInputRejection()` names the cause and the input. A rejected call
keeps the previous publication. While another graph draws,
`RenderGraphActivationReport::CandidateExternalInput` describes the replacement.
The build rejects a writable port, a hardware ray pipeline, a third external
input in one pass and more than eight in one configuration.

A pass can read two external inputs and two graph-owned Buffers. WebGPU
guarantees eight storage buffers per stage, so a `wgsl` build admits one external
input per pass and reports the limit for a second one. CPU graph execution
rejects external inputs. [Map World fields in the Editor](#map-world-fields-in-the-editor)
adds the Buffer for you. **Edit buffer sizing** keeps its `external_input`.

`tests/sdk_consumer/external_inputs` is a complete host. One graph paints each
active edge's direction as a color, a second stores what every accessor returned,
and both read one publication with 0, 2 and 4 of 4 records active. The sample
moves one edge while holding a capture, compares the raw GPU results with the
extracted records and reports the bytes uploaded with patches and full uploads.

## Prepare World collections on the GPU

Use the optional `Ludus::WorldPreparation` SDK target when several graphs
need the same derived records. The native example in
`tests/sdk_consumer/external_inputs` transforms local knife edges into
`KnifeEdgeData` once. The Directions and Probe graphs keep their existing
read-only ports. The Editor's World Data mapping continues to pack on the CPU.

1. Declare two streams in one [World Data publisher](#publish-world-data-across-frames-in-flight).
   Use identical capacity, activation and ordered entity keys. If both expand
   entities, match the element keys and owners too. For a rigid knife, stream
   zero holds the local origin, tangent and covered direction. Stream one holds
   the three rotation columns and translation. Keep their versions independent
   so moving a knife only stages the changed poses.
2. Compile a one-dimensional compute shader with `ludus_compile_shader`.
   In `orient.lusl` every field occupies one padded `uint32x4`. Element zero of
   each buffer holds the four header words. Guard the final group by the active
   count. Transform the origin as a point and the two directions as vectors.
   Write all active rows and padding. Leave the output header intact. The
   scheduler validates the slots and access modes. The kernel owns indexing,
   complete writes and the interpretation of the packed lanes.
3. Include `<ludus/graphics/renderer/world_preparation.hpp>`. Initialize once
   per World activation, device and shader. Select the two input keys from the
   source declarations and `layout` from the consuming graph's `WORLD_RECORDS`.
   Use the slots generated with the shader.

```cpp
using namespace ludus::graphics;
namespace slots = ludus::shaders::orient_edges::slots;
renderer::WorldPreparation producer;
renderer::WorldPreparationDescription plan;
plan.Reads[0] = {0, slots::GEOMETRY, local.Key, local.Stride};
plan.Reads[1] = {1, slots::POSES, poses.Key, poses.Stride};
plan.Output = {2, slots::ORIENTED, layout.Key, layout.Stride};
plan.Capacity = layout.Capacity;
plan.IsPersistent = true;
plan.Shader = ludus::shaders::orient_edges::Compute();
const rhi::RasterStatus setup = producer.Initialize(device, plan);
```

After setup returns `Ready`, call `Prepare(surface, snapshot)` on the device
thread during presentation, between frames, after the publisher has a
coherent snapshot. Use an offscreen surface. The producer submits its own
ordered graph. On `Pending` or `NotReady`, keep the previous view and poll
again next presentation. A zero-sized target skips submission and preserves
the graph for retry. An empty collection publishes a zero count without a
dispatch. A failed replacement leaves the last publication intact.

On `Ready`, get `producer.GetPublication()` and pass the same owner and its
`GetRevision()` to each activation's `SetExternalInput` before `Update`.
Check both binding results. Keep the snapshot with the publication for a
frozen capture. Replay the saved pair directly. Feeding an older snapshot
back into the live producer is rejected. `GetWorldRevision()` identifies
the last admitted snapshot. When the publisher itself reuses that snapshot,
`GetRepresentedRevision()` on the publisher tells how far it remains current.

**Limits and recovery**

- The admitted schedule is `Target` and `InputsChanged`. Use one persistent
  output with an index outside the snapshot table. A read of that index,
  another writable slot, an input with different owners or a transient
  output fails admission. Correct the declaration or selection and retry.
  Recreate the producer after re-entering a World or changing a shader.
- Each array must fit both the graph's 256 MiB buffer limit and the device
  storage range. The dispatch must fit the device's X group limit. At most
  three output versions can have live owners, including the candidate.
  Release unused captures or reduce capacity on `CapacityExceeded`. The RHI
  retains submitted uses through completion.
- A shader load requests no host copy. For diagnostics set `HasReadback`
  before initialization. Call `RequestReadback` on a nonempty publication,
  poll the returned ticket, copy the active rows and release the ticket.
  The copy must fit the device's transfer ring. This path excludes the header.
- The native sample builds SPIR-V on Linux and Metal on macOS. The producer
  needs compute storage and a matching cooked target. WebGL2 and CPU graph
  execution cannot run it. The browser would need event-loop polling and a
  single external input per consuming pass. See the
  [GPU coverage ledger](gpu-coverage-ledger.md) for physical device evidence.

**Compare the paths**

Run `ctest -R ludus_sdk_ray_storage_external_inputs -V` in the configured
consumer build. Each run starts with a full collection, then moves and turns
one more knife per presentation. The two CPU paths transform and pack either
all rows or just the changed row with `WorldRecordPlan`. Both publish through
the same staging service as the GPU inputs. The GPU recomputes every active
row when a pose changes. The test compares the raw GPU result with both CPU
results on every frame, including padding. Integer-valued positions and
quarter turns make this comparison exact.

On an Intel UHD Graphics 620 (WHL GT2) running Vulkan with Mesa 26.2.4,
the [installed SDK run](https://github.com/The-Ludus-Project/Ludus/issues/4211#issuecomment-8166966630)
gave these median totals over three runs of 32 presentations each, with
validation off. Wall time includes packing or staging, submission and
waiting for publication. Device time covers the preparation submissions
when timestamps are available. Both exclude the separate verification
readbacks of 49,152 and 6,291,456 bytes respectively.

| Rows | Path | Wall ms | Device ms | Groups | Resident input bytes | Output bytes per version | Staged bytes | Output initialization bytes |
| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 32 | Full CPU | 18.72 | — | 0 | 3,104 | 0 | 49,664 | 0 |
| 32 | Incremental CPU | 40.74 | — | 0 | 3,104 | 0 | 6,464 | 0 |
| 32 | GPU | 69.15 | 1.26 | 32 | 5,680 | 1,552 | 10,000 | 49,664 |
| 4,096 | Full CPU | 152.23 | — | 0 | 393,248 | 0 | 6,291,968 | 0 |
| 4,096 | Incremental CPU | 93.16 | — | 0 | 393,248 | 0 | 396,608 | 0 |
| 4,096 | GPU | 133.33 | 4.79 | 2,048 | 720,944 | 196,624 | 725,264 | 6,291,968 |

Resident bytes count publication buffers including headers. The CPU
publishes the packed input directly. GPU replacement holds the previous
output and a candidate, plus any retained capture within the version limit.
These figures exclude host scratch and driver allocations. Each dispatch
uses 64 lanes per group and initializes a full output buffer on the host.
That initialization cost remains even when staging a single changed pose.

For this sparse animation, full CPU packing won at 32 rows and incremental
packing won at 4,096. Keep CPU packing as the default. Measure with the
intended device, kernel and edit density before opting into GPU preparation.

## Map World fields in the Editor

The **World Data** window fills a named graph input from entities of the open
World, without host code. It saves `ludus.world-data.json` beside
`ludus.project.json`. The graph package keeps the shader struct and capacity,
so it stays free of World IDs and project tags.

Before you start, save the record struct in a
[shared `.luslh` file](render-graph-authoring.md#create-a-shared-shader-file) of the package and open a
project graph named `main.lurender.json`. Open a World too.

1. Right-click the empty canvas and choose **World Data → New World Data…**, or
   use **Tools → World Data**. For a Buffer that is already an external input,
   right-click its node and choose **Map World Data…**.
2. In **Selection**, choose a **Component** and optionally a **Required tag**,
   **Kind or shape** and **State**. **Listed entities** with **Use World
   Selection** binds exact entities of this World instead. **Locate** selects
   one match in the World and **Highlight All** selects every match.
3. In **Extraction**, keep **Read Component** for one record per entity. An
   operation of a registered provider yields several elements per entity. Set
   its target space, coverage, limit and conditions before mapping.
4. In **Output Layout**, name the **Graph input**, choose the struct and set the
   **Capacity**. The table lists each field's type and byte offset.
5. In **Mapping**, drag a **World source** onto a **Shader field**. With the
   keyboard, select both and press Return. The field's context menu has
   **Map From**, **Constant…** and **Clear**. **Auto Map…** proposes
   sources and gives the reason for each one. It maps only the rows you accept.
6. Check the records at the bottom of the window. Select a row and choose
   **Locate Source** to find the entity, and the element, that it came from.
7. Choose **Apply** (Ctrl+Return, or Command+Return on a Mac). Connect a new
   Buffer to a scene compute pass, then **Build & Preview**. **Save** writes the
   declaration. Saving the project writes it as well.

The Buffer's node then shows its active record count and capacity. Its context
menu edits the declaration and finds the matched entities, so none of these
steps needs the Properties panel.

![The graph canvas with Properties hidden: the edges Buffer feeds a compute pass and is labelled World Data, 2 of 4 records](images/world-data-canvas.png)

![The Mapping tab with World sources on the left and shader fields on the right: OriginWorld reads the World position, DirectionWorld the World X axis and Side a constant, with two packed records listed below](images/world-data-mapping.png)

Three lines above the records tell the states apart:

| Line | What it describes |
| --- | --- |
| **Draft** | Whether your edits are applied and saved |
| **Packed preview** | The version, active count, bytes and reason for the last pack of the draft |
| **Admitted render** | The version, active count and upload size that the drawn graph reads |

The counts read **Matched sources → Extracted elements → Active records →
Capacity**. Too many records are an error, never a truncated array. After a
failed mapping edit the window and the drawn graph keep the last valid version.

The viewport draws a World and its records together. After a World edit it keeps
the previous image until the new scene and its records are both ready. If the
mapping fails for the edited World, or the graph must be built again to read its
records, the viewport keeps the last complete image until you repair that.

![The Extraction tab with a test provider's operation, target space, coverage and one element condition, which keeps three of the six elements from two sources](images/world-data-extraction.png)

### Repair a mapping

A schema or shader edit can leave a mapping that no longer fits. The field names
the cause and offers a repair when one is known, such as **Move to PointWorld** for a
renamed field. The confirmation lists what changes and
**Cancel** is its default. The repair is one Undo step.

![The Mapping tab after a shader edit renamed OriginWorld: the old mapping needs repair, and the button offers to move it to PointWorld](images/world-data-repair.png)

| Message | Next step |
| --- | --- |
| The drawn graph was built with another capacity or record layout | **Build & Preview Graph** in **Output Layout**. The previous image stays until then. |
| More records than the capacity | Raise **Capacity**, or narrow the selection. |
| The file changed on disk or cannot be read | **Reload** to use the file, or **Replace File** to keep the declarations open here. |

### Know the limits

- Every declaration has **World** scope and follows **Inputs Changed**. The
  Editor packs after an edit has resolved parents and poses. Poses of a playing
  Sequence are not included.
- **Apply** can change the graph's Buffer and the declaration. Each document
  keeps its own Undo step, and the window says when both changed.
- The window selects by component or by listed entities. Named collections and
  sources on a second entity need [host packing](#pack-world-data-from-typed-host-values).
- A vector field needs a vector source. The window does not combine three number
  properties into one vector.
- The World axes follow the Transform. Select **Analytic Surface** with
  **Kind or shape → halfPlane** to map **World covered direction**. This
  unit vector follows visibility through **Flip Covered Side**. Keep **World
  X axis** for the unflipped axis. **World Y axis** gives the tangent.
- **Evaluated Geometry** is the only provider. It lists the
  [boundaries of planar screens](#enumerate-the-boundaries-of-a-screen).
- The [moving knife host](../architecture/rendering-workflows.md#reproduce-the-knife-in-an-installed-project)
  declares the same mapping in C++. Loading the Editor's `ludus.world-data.json`
  automatically in a player remains outside this workflow.
- The browser Editor cannot reflect a struct, so it neither packs nor draws
  records.
