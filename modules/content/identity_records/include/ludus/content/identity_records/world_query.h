#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <ludus/content/content.h>
#include <ludus/content/identity_records/migration_manifest.h>

namespace ludus::content::identity_records
{
/// How to select candidates within a single active World.
enum class WorldQuerySource : uint8
{
    Component,  ///< Search the World for the requested component.
    Entities,   ///< Bind an explicit array of stable keys.
    Collection, ///< Look up a named array of stable keys.
};

/// Optional boolean predicate on the selected component.
enum class WorldQueryEnabled : uint8
{
    Any,      ///< No enabled property needed.
    Enabled,  ///< Keep rows with enabled set.
    Disabled, ///< Keep rows with enabled clear.
};

/// Contract for the number of distinct matching keys.
enum class WorldQueryCardinality : uint8
{
    Array,      ///< Accept zero through Capacity.
    ExactlyOne, ///< Reject both zero and multiple matches.
};

/// One selection. Keep the JSON owners alive and unchanged until ResolveWorldQuery returns.
struct WorldQuery final
{
    /// Select candidates before applying filters.
    WorldQuerySource Source = WorldQuerySource::Component;
    /// Required component ID for a predicate. Optional type constraint on bound targets.
    ResourceId Component;
    /// Additional required zero-field component. Absent tags filter out candidates.
    ResourceId Tag;
    /// Optional predicate on the component's boolean enabled property.
    WorldQueryEnabled Enabled = WorldQueryEnabled::Any;
    /// Optional enum choice in kind or, when absent, shape.
    ResourceId Kind;
    /// Array of World keys for Entities, or object mapping names to key arrays for Collection.
    foundation::parsing::JsonValue Bindings;
    /// Stable collection name, used only for Collection.
    ResourceId Collection;
    /// Select the count contract.
    WorldQueryCardinality Cardinality = WorldQueryCardinality::Array;
    /// Positive maximum number of array members. Ignored for ExactlyOne.
    usize Capacity = 1;
};

/// An owned match, independent of the JSON documents.
struct WorldQueryMember final
{
    /// Version-one scoped ID or version-two UUID, never the label or display name.
    ResourceId Key;
    /// Content revision of the selected component and pose, including scene ancestors.
    Digest FieldRevision;
    /// Renderer identity derived from the stable key. Resolve in the same scene generation and reject collisions.
    uint64 SourceId = 0;
};

/// One accepted publication, scoped to the caller's active World and query.
struct WorldQueryResult final
{
    /// Unique matches in bytewise key order.
    foundation::Array<WorldQueryMember> Members;
    /// Revision of the ordered keys alone. Compare field revisions by key across publications.
    Digest MembershipRevision;
};

/// @brief Resolve against the active validated World and its effective schema, including project tags.
/// @param world Version-one or version-two authored World. The owner validates component payloads.
/// @param schema Matching World schema with optional zero-field definitions in components.
/// @param query Selection and cardinality. JSON inputs are borrowed for this call only.
/// @param outResult Replaced only on success, including a valid empty array.
/// @param outError Reset on success. On failure identifies the binding, type or count repair.
/// @return Success, Malformed, InvalidIdentity, DuplicateIdentity, UnresolvedReference, Unsupported,
/// Limit or OutOfMemory. Reordering JSON object fields may conservatively invalidate a field revision.
[[nodiscard]] IdentityRecordStatus ResolveWorldQuery(foundation::parsing::JsonValue world,
                                                     foundation::parsing::JsonValue schema,
                                                     const WorldQuery& query,
                                                     WorldQueryResult& outResult,
                                                     IdentityRecordError& outError) noexcept;
} // namespace ludus::content::identity_records
