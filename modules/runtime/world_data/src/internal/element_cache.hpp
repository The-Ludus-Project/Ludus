#pragma once

// Elements extracted from the selected entities of one declaration. The cache knows nothing about rows,
// layouts or publication.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/transform.hpp>

#include <ludus/runtime/world_data/session.hpp>

#include "element_definition.hpp"

#include <string_view>

namespace ludus::runtime::world_data::internal
{
/// Elements of one source. Every part is validated by the inputs it was derived from, so a failed or dropped
/// extraction leaves nothing to undo.
struct SourceElements final
{
    ResourceId Entity;
    WorldElementInspection Inspection;
    /// Revision of Keys and Local.
    Digest Revision;
    Array<Digest> Keys;
    /// Element indices in ascending key order.
    Array<uint32> Order;
    /// Lanes as the provider wrote them.
    Array<HostValue> Local;
    /// Lanes in World space for Pose. Unused without a pose.
    Array<HostValue> World;
    /// Hashed keys of other entities.
    Array<uint64> Dependencies;
    /// Keys whose elements now coincide with others.
    Array<Digest> Merged;
    /// One flag per element that passed the filter.
    Array<uint8> IsKept;
    foundation::math::Affine3 Pose;
    usize OmittedCount = 0;
    bool HasElements = false;
    bool HasPose = false;
    bool ShouldInspect = true;
    /// Whether the elements were replaced since the last publication.
    bool IsReplaced = false;

    /// Find an element by key. Returns the element count when it is absent.
    [[nodiscard]] usize Find(const Digest& key) const noexcept;
    /// Whether the element of a key now shares another element.
    [[nodiscard]] bool IsMerged(const Digest& key) const noexcept;
};

/// Extracted, placed and filtered elements of the newest gathered members.
class ElementCache final
{
public:
    /// Drop everything, for a different operation.
    void Reset() noexcept;
    /// Require every source to be inspected.
    LUDUS_INLINE void InspectAll() noexcept
    {
        mShouldInspectAll = true;
    }
    /// Record a committed change. Returns whether a source must be inspected again.
    [[nodiscard]] bool Mark(const ElementDefinition& definition, const WorldChange& change) noexcept;
    /// Match the sources to the selected members, both in ascending key order. New sources await inspection.
    /// A failure leaves the cache valid but unaligned.
    [[nodiscard]] WorldDataStatus Align(BorrowedView<const WorldQueryMember> members,
                                        WorldDataError& outError) noexcept;
    /// Bring all sources up to date.
    /// @param inoutIsDirty One flag per source whose rows must be read again. Sources with new elements are added.
    [[nodiscard]] WorldDataStatus Expand(WorldDataSource& inoutSource,
                                         const ElementDefinition& definition,
                                         BorrowedView<uint8> inoutIsDirty,
                                         WorldDataCounters& inoutCounters,
                                         WorldDataError& outError) noexcept;
    /// Accept the replaced elements as published.
    void Publish() noexcept;

    [[nodiscard]] LUDUS_INLINE const SourceElements& GetSource(usize member) const noexcept
    {
        return mSources[member];
    }
    /// Lanes of every element of one source, in extraction order, as columns and predicates read them.
    [[nodiscard]] const HostValue* GetLanes(const ElementDefinition& definition, usize member) const noexcept;

private:
    /// Reverse edge from a hashed entity key to a source derived from it.
    struct Link final
    {
        uint64 Entity = 0;
        uint32 Source = 0;
    };

    [[nodiscard]] WorldDataStatus expand(WorldDataSource& inoutSource,
                                         const ElementDefinition& definition,
                                         BorrowedView<uint8> inoutIsDirty,
                                         WorldDataCounters& inoutCounters,
                                         WorldDataError& outError) noexcept;
    [[nodiscard]] WorldDataStatus
    inspect(const ElementDefinition& definition, WorldDataCounters& inoutCounters, WorldDataError& outError) noexcept;
    [[nodiscard]] WorldDataStatus extract(const ElementDefinition& definition,
                                          SourceElements& inoutItem,
                                          WorldDataCounters& inoutCounters,
                                          WorldDataError& outError) noexcept;
    [[nodiscard]] WorldDataStatus checkSubset(const ElementDefinition& definition,
                                              WorldDataError& outError) const noexcept;
    [[nodiscard]] bool linkDependencies() noexcept;
    [[nodiscard]] bool markSource(std::string_view entity) noexcept;

    Array<SourceElements> mSources;
    Array<Link> mLinks;
    bool mShouldInspectAll = false;
    /// Whether mLinks predate the sources or their dependencies.
    bool mAreLinksStale = false;
    /// Whether the last expansion failed, which can leave dependencies unknown.
    bool mHasFailed = false;
};
} // namespace ludus::runtime::world_data::internal
