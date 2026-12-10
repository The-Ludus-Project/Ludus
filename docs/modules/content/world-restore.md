# World restore and graph persistence

Link `Ludus::WorldRestore` from an installed SDK and include
`<ludus/content/world_restore/world_graph.h>` to save and load a bounded World
graph. The bridge uses the existing [GameplayWorld registry and durable
bindings](../gameplay/world.md#durable-binding-table).

```cmake
find_package(Ludus CONFIG REQUIRED COMPONENTS WorldRestore)
target_link_libraries(game PRIVATE Ludus::WorldRestore)
```

The version-2 authored World JSON adapter is described [below](#authored-world-json-adapter).

## Save and load a World graph

1. Define a trusted `WorldGraphSchema` in the owning game. Assign it a version-4
   UUID and a nonzero version. Give each of its at most 64 types a nonzero ID
   and declare whether
   other records can name it as their owning parent, which type it requires on
   its input port, and whether it may reference an asset.
2. Pass the schema, the persisted `InstanceId`, and your typed records to
   `TryBuildWorldGraph` at an owner-thread safe point. Each record has a nonzero
   document-local ID, a unique authored `SourceObjectId` within the instance,
   an optional owning parent, an input as required by its type, an optional
   `AssetId`, a uint32 payload, and a display name.
3. Use `TrySaveWorldGraph` to produce owned bytes. The application controls
   file I/O and storage. Pass a complete save and the same trusted schema to
   `TryLoadWorldGraph` to replace an accepted graph.
4. Use `TryResolve` with the authored object ID to obtain its current runtime
   entity. Use `FindNodeOrNull` and `TryGetResource` to inspect the accepted
   links and staged bytes. Reacquire handles and views after a successful load.

The parent and input fields name records by their local IDs. Moving a subtree
changes its parent edge while retaining its authored UUIDs. Renaming or
reordering records likewise preserves identity. Two records may share a name.
Build and load first create every candidate entity and establish remapping.
The second pass resolves forward and backward edges, checks input target types
and parent capabilities, and rejects cycles in the owning parent relation.
Non-owning inputs express references and can be cyclic when their types allow
it. The owner evaluates dependencies.

After validation, the owner's resource reader receives each nonnil asset ID
and a bounded destination. It may read or decode a resource into this
destination. It must not publish a live resource or reenter graph mutation.
The candidate owns copies of the staged bytes. Loading accepts empty assets as
present, admits at most 4 KiB per reference and budgets 64 KiB across the graph.
Resource readers should reject unavailable or invalid assets and report the
exact byte count on success.

A successful operation publishes the complete graph and retires the old
registry, bindings, and resource bytes. A failed one preserves all of them,
including existing borrowed views. When an error names a record and field,
use the authored UUID or local ID to find the record and repair the field
before retrying. For a typed input, check that its target both exists and has
the type declared by the owner. For a resource failure, check that the owner
can read the named asset within the stated limits.

## LWGR version 1

The 48-byte header contains, in order, the ASCII magic `LWGR`, wire version
`1`, schema UUID, instance UUID, schema version, and record count. Every
integer in the header and records is an unsigned little-endian 32-bit word.
UUIDs use their canonical 16 bytes. The graph retains record order and accepts
zero through 256 records. Each record occupies 120 bytes.

| Byte offset | Field |
| --- | --- |
| 0 | Local record ID |
| 4 | Authored object UUID |
| 20 | Trusted type ID |
| 24 | Owning parent local ID, zero for a root |
| 28 | Input target local ID, zero when the type has no input port |
| 32 | Resource asset UUID, nil when absent |
| 48 | Owner payload |
| 52 | Display name length in bytes |
| 56 | 64-byte UTF-8 display name storage, with zero padding and no embedded NUL |

The loader requires the exact size, schema ID and schema version. Runtime
registry tokens, slots, generations, addresses, and staged resource bytes
have no wire representation. The v1 reader supports one schema version per
trusted declaration and requires an explicit migration before reading data
with changed declarations.

## Authored World JSON adapter

### Two passes

`TryRestoreWorld(recordJson, schemaJson, instance, inoutRegistry, inoutBindings,
outSummary, outError)` restores transactionally at the World boundary:

- **Pass 1** creates one entity per record entity in the registry and records its
  `SourceObjectId -> EntityId` mapping, resolving no links. Duplicate entity
  UUIDs and non-version-4 UUIDs are rejected here.
- **Pass 2** resolves every required local link — an entity-typed component
  property that names another entity's `SourceObjectId` — against the entities
  created in pass 1, so a reference whose target appears **later** in the record
  still resolves (forward references). A link that names no entity of the record
  is reported as `UnresolvedReference`.

The durable keys are then published to the binding table with one atomic
`TryActivate`. The caller supplies the activating `InstanceId` — a standalone
level takes it from its placement or save scope, not minted per restore — and a
registry with spare capacity for every record entity.

### Transaction and serialization contract

If any step fails, the adapter releases the entities created in pass 1 and
publishes no new binding. Its caller-supplied registry retains its existing
entities. Candidate creation and release can advance that registry's revisions
and slot generations. The schema identifies the
entity-typed properties; an empty reference string is an explicit "no target" and
is not a link.

The adapter validates the existence of entity-typed targets and reports the
number resolved. It returns registry entries and bindings. The graph API
above retains the fixed links and supports replacement of an entire graph.

`RestoreStatus` values are `Success`, `Malformed`, `UnsupportedVersion`,
`InvalidSchema`, `InvalidIdentity`, `UnresolvedReference`, `CapacityExceeded` and
`OutOfMemory`; `RestoreError` carries the status and a bounded message, and
`RestoreSummary` reports the created/published/resolved counts on success.

See [object handles and persistent UUIDs](../../architecture/object-handles-uuid.md#resolution-and-streaming)
for the full contract and [gameplay world storage](../gameplay/world.md) for the
registry and binding table this restore drives.
