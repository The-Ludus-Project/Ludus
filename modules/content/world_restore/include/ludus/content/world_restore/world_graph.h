#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/identity/uuid.hpp>
#include <ludus/foundation/strings/static_string.hpp>

#include <ludus/content/content.h>
#include <ludus/gameplay/world/binding_table.h>
#include <ludus/gameplay/world/entity_id.h>
#include <ludus/gameplay/world/entity_registry.h>

namespace ludus::content::world_restore
{
/// Maximum records in one saved instance, including roots.
inline constexpr usize MAX_WORLD_GRAPH_RECORDS = 256;
/// Maximum type declarations in one trusted graph schema.
inline constexpr usize MAX_WORLD_GRAPH_TYPES = 64;
/// Maximum UTF-8 display name length, in bytes.
inline constexpr usize MAX_WORLD_GRAPH_NAME_BYTES = 64;
/// Maximum staged bytes for one resource reference.
inline constexpr usize MAX_WORLD_GRAPH_RESOURCE_BYTES = 4096;
/// Maximum total staged resource bytes in one graph.
inline constexpr usize MAX_WORLD_GRAPH_STAGED_BYTES = 65536;
/// Owned display name; graph admission checks UTF-8 and rejects embedded zero bytes.
using WorldGraphName = foundation::StaticString<MAX_WORLD_GRAPH_NAME_BYTES>;

/// A record ID scoped to one saved graph.
struct WorldGraphRecordId final
{
    /// Nonzero on a record. Zero denotes an absent edge.
    uint32 Value = 0;
    /// Compare document-local IDs.
    [[nodiscard]] constexpr bool operator==(const WorldGraphRecordId&) const noexcept = default;
};

/// A type ID scoped to the trusted graph schema.
struct WorldGraphTypeId final
{
    /// Nonzero on a declared type. Zero denotes that a type has no input port.
    uint32 Value = 0;
    /// Compare schema-local IDs.
    [[nodiscard]] constexpr bool operator==(const WorldGraphTypeId&) const noexcept = default;
};

/// Declares one record type's permitted edges and resource usage.
struct WorldGraphType final
{
    /// Nonzero schema-local ID. Keep IDs stable within the same schema version.
    WorldGraphTypeId Id{};
    /// Required input target type, or zero if the type has no input port.
    WorldGraphTypeId InputType{};
    /// Whether other records can nominate this type as their owning parent.
    bool CanOwnChildren = false;
    /// Whether records of this type may name an optional external asset.
    bool CanReferenceResource = false;
};

/// Trusted owner declarations. A save names these declarations by ID and version.
struct WorldGraphSchema final
{
    /// Non-nil v4 UUID of the schema.
    foundation::identity::Uuid Id;
    /// Nonzero version of the declared types and their semantics.
    uint32 Version = 0;
    /// Declarations borrowed for the duration of a build or load; never retained.
    foundation::BorrowedView<const WorldGraphType> Types;
};

/// Durable fields of one graph record. Order and display names carry no identity.
struct WorldGraphRecord final
{
    /// Record ID used by edges in this save.
    WorldGraphRecordId Id{};
    /// Stable authored identity used with the saved instance to resolve runtime entities.
    foundation::identity::SourceObjectId Object{};
    /// Record type declared by the owner.
    WorldGraphTypeId Type{};
    /// Owning record, or zero for a root.
    WorldGraphRecordId Parent{};
    /// Required non-owning input, or zero for a type without an input port.
    WorldGraphRecordId Input{};
    /// Optional asset identity. Only its ID is persisted.
    foundation::identity::AssetId Resource{};
    /// Owner-defined unsigned payload.
    uint32 Value = 0;
    /// Display label; labels may be empty or shared by multiple records.
    WorldGraphName Name{};
};

/// Published record and its live links. All handles belong to the same runtime graph.
struct WorldGraphNode final
{
    /// Original durable fields.
    WorldGraphRecord Record;
    /// Entity created for this record.
    gameplay::world::EntityId Entity;
    /// Resolved owning entity, or an invalid handle for a root.
    gameplay::world::EntityId Parent;
    /// Resolved input entity, or an invalid handle for a type without an input port.
    gameplay::world::EntityId Input;
};

/// Synchronous owner-supplied reader for external assets.
struct WorldGraphResourceSource final
{
    /// Fill the bounded candidate buffer and report the exact byte count on success.
    /// Return false for unavailable, invalid or oversized assets. The provided storage is
    /// valid only during the call. The callback must not publish resources or reenter
    /// mutation of the graph. Called once per nonnil reference after link validation.
    bool (*ReadOrNull)(void* contextOrNull,
                       foundation::identity::AssetId asset,
                       foundation::BorrowedView<uint8> destination,
                       usize& outWritten) noexcept = nullptr;
    /// Owner context borrowed through the build or load.
    void* ContextOrNull = nullptr;
};

/// Build, load or save outcome.
enum class WorldGraphStatus : uint8
{
    Success,             ///< The requested output was published.
    Malformed,           ///< Invalid framing, record data or field encoding.
    UnsupportedVersion,  ///< The file or trusted schema version does not match.
    InvalidSchema,       ///< Malformed trusted declarations or an unknown record type.
    InvalidIdentity,     ///< Invalid or duplicate record, instance, or object identity.
    MissingReference,    ///< A required link is absent or names no record.
    TypeMismatch,        ///< The link target's declared type is incompatible.
    OwnershipCycle,      ///< The parent edges form a cycle.
    LimitExceeded,       ///< Record, schema or staged-resource budget exceeded.
    ResourceUnavailable, ///< A required asset could not be staged.
    AllocationFailure,   ///< A fallible candidate allocation failed.
    IdentityExhausted,   ///< A fresh runtime registry identity cannot be issued.
    NoWorld,             ///< The graph has never been successfully populated.
};

/// Field involved in a failure, for tools to address the offending repair.
enum class WorldGraphField : uint8
{
    None,     ///< No individual record field is involved.
    Id,       ///< Document-local record ID.
    Object,   ///< Authored object UUID.
    Type,     ///< Schema-local type ID.
    Parent,   ///< Owning parent edge.
    Input,    ///< Non-owning input port.
    Resource, ///< External asset reference.
    Name,     ///< UTF-8 display name.
};

/// Identifies the offending record and field; default-initialized on success or a document-level error.
struct WorldGraphError final
{
    /// Offending graph-local ID when available.
    WorldGraphRecordId Record{};
    /// Offending authored ID when available.
    foundation::identity::SourceObjectId Object{};
    /// Offending field, or None for a document-level error.
    WorldGraphField Field = WorldGraphField::None;
};

/// Owns a published graph, its runtime handles and staged asset bytes.
/// Use on the owning thread. A failed build/load preserves all handles and borrows;
/// successful replacement invalidates every previous handle and borrow.
class WorldGraph final
{
public:
    /// Construct an unpublished graph without allocating.
    WorldGraph() noexcept = default;
    /// A graph is the sole owner of its runtime entities and assets.
    WorldGraph(const WorldGraph&) = delete;
    /// Replace graph contents through a checked build or load.
    WorldGraph& operator=(const WorldGraph&) = delete;

    /// Return the scope of the accepted graph, or nil before its first publication.
    [[nodiscard]] foundation::identity::InstanceId GetInstance() const noexcept;

    /// Borrow the currently accepted records in save order until replacement or destruction.
    [[nodiscard]] foundation::BorrowedView<const WorldGraphNode> GetNodes() const noexcept;

    /// Resolve an authored object within this instance; failure preserves outEntity.
    [[nodiscard]] bool TryResolve(foundation::identity::SourceObjectId object,
                                  gameplay::world::EntityId& outEntity) noexcept;

    /// Borrow a node for a live handle until replacement or destruction. Foreign and stale handles return null.
    [[nodiscard]] const WorldGraphNode* FindNodeOrNull(gameplay::world::EntityId entity) const noexcept;

    /// Borrow staged bytes until replacement or destruction. False preserves outBytes.
    /// An asset with zero bytes is still present. Entities without assets and stale handles return false.
    [[nodiscard]] bool TryGetResource(gameplay::world::EntityId entity,
                                      foundation::BorrowedView<const uint8>& outBytes) const noexcept;

private:
    WorldGraph& operator=(WorldGraph&& other) noexcept = default;

    foundation::identity::InstanceId mInstance;
    foundation::identity::Uuid mSchema;
    uint32 mSchemaVersion = 0;
    gameplay::world::EntityRegistry mRegistry;
    gameplay::world::WorldBindingTable mBindings;
    foundation::Array<WorldGraphNode> mNodes;
    foundation::Array<usize> mNodeIndices;
    foundation::Array<Bytes> mResources;

    friend WorldGraphStatus TryBuildWorldGraph(const WorldGraphSchema&,
                                               foundation::identity::InstanceId,
                                               foundation::BorrowedView<const WorldGraphRecord>,
                                               const WorldGraphResourceSource&,
                                               WorldGraph&,
                                               WorldGraphError&) noexcept;
    friend WorldGraphStatus TrySaveWorldGraph(const WorldGraph&, Bytes&) noexcept;
};

/// @brief Build a graph from owner-provided records and replace the active graph on success.
/// Call at a safe point. Records and trusted schema are borrowed for the call; the result
/// owns its state. Creates all entities before fixing links, then stages resources.
/// Errors preserve the active graph and identify the record and field when available.
[[nodiscard]] WorldGraphStatus TryBuildWorldGraph(const WorldGraphSchema& schema,
                                                  foundation::identity::InstanceId instance,
                                                  foundation::BorrowedView<const WorldGraphRecord> records,
                                                  const WorldGraphResourceSource& resources,
                                                  WorldGraph& inoutGraph,
                                                  WorldGraphError& outError) noexcept;

/// @brief Read a complete versioned graph and replace the active graph on success.
/// Bytes are borrowed for the call. Framing and the saved schema ID and version are checked before allocation.
/// Uses the same safe-point, error, resource and handle contract as TryBuildWorldGraph.
[[nodiscard]] WorldGraphStatus TryLoadWorldGraph(foundation::BorrowedView<const uint8> bytes,
                                                 const WorldGraphSchema& schema,
                                                 const WorldGraphResourceSource& resources,
                                                 WorldGraph& inoutGraph,
                                                 WorldGraphError& outError) noexcept;

/// @brief Encode the accepted graph, replacing outBytes only on success.
/// Serializes durable fields and identity only. The owner performs external I/O.
[[nodiscard]] WorldGraphStatus TrySaveWorldGraph(const WorldGraph& graph, Bytes& outBytes) noexcept;
} // namespace ludus::content::world_restore
