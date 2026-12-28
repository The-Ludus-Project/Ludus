#pragma once

// Compiled plan of an element expansion: the provider's operation, its schema and the filter.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/runtime/world_data/elements.hpp>
#include <ludus/runtime/world_data/session.hpp>

#include "failure.hpp"

#include <string_view>

namespace ludus::runtime::world_data::internal
{
using content::Digest;
using content::ResourceId;
using content::identity_records::WorldQueryMember;
using foundation::Array;
using foundation::float64;
using foundation::int32;
using foundation::StaticArray;
using render_script_staging::HostType;
using render_script_staging::HostValue;

/// Lanes of a point or direction.
inline constexpr usize SPATIAL_LANES = 3;

struct ElementField final
{
    ResourceId Name;
    /// Unit and space that a column must declare.
    ResourceId Unit;
    ResourceId Space;
    HostType Type{};
    usize Lanes = 0;
    usize FirstLane = 0;
    WorldElementFieldKind Kind{};
};

struct ElementPredicate final
{
    usize Lane = 0;
    WorldElementComparison Comparison{};
    float64 Value = 0;
};

struct SavedElement final
{
    ResourceId Entity;
    Digest Key;
};

/// Compiled expansion. Without a provider the declaration has one row per entity.
struct ElementDefinition final
{
    WorldElementProvider* ProviderOrNull = nullptr;
    usize Operation = 0;
    ResourceId OperationId;
    usize MaxPerSource = 0;
    usize MaxElements = 0;
    usize FieldCount = 0;
    usize LaneCount = 0;
    StaticArray<ElementField, MAX_ELEMENT_FIELDS> Fields{};
    usize ComponentCount = 0;
    StaticArray<ResourceId, MAX_ELEMENT_COMPONENTS> Components{};
    usize PredicateCount = 0;
    StaticArray<ElementPredicate, MAX_ELEMENT_PREDICATES> Predicates{};
    /// Ascending and unique.
    Array<SavedElement> Subset;
    bool HasSubset = false;
    bool IsExactlyOne = false;
    bool ShouldRejectOmissions = false;
    /// Whether a point or direction follows the entity's pose.
    bool HasPose = false;
    bool HasDirection = false;

    [[nodiscard]] LUDUS_INLINE bool IsActive() const noexcept
    {
        return ProviderOrNull != nullptr;
    }
    [[nodiscard]] bool UsesComponent(std::string_view component) const noexcept;
    /// Whether elements cached for another definition stay valid for this one.
    [[nodiscard]] bool HasSameExtraction(const ElementDefinition& other) const noexcept;
    /// Whether an element passes the filter.
    /// @param lanes Lanes of the element in the space of the plan.
    [[nodiscard]] bool Keeps(std::string_view entity, const Digest& key, const HostValue* lanes) const noexcept;
};

/// Three-way comparison by bytes.
[[nodiscard]] int32 CompareDigests(const Digest& left, const Digest& right) noexcept;

/// Compile an expansion plan. A failure leaves a partial definition to discard.
[[nodiscard]] WorldDataStatus
CompileElements(const WorldElementPlan& plan, ElementDefinition& outDefinition, WorldDataError& outError) noexcept;

/// Check an Element column against the schema.
/// @param outFirstLane First lane of the field within an element.
[[nodiscard]] WorldDataStatus CompileElementColumn(const WorldDataColumn& column,
                                                   const ElementDefinition& definition,
                                                   usize& outFirstLane,
                                                   WorldDataError& outError) noexcept;
} // namespace ludus::runtime::world_data::internal
