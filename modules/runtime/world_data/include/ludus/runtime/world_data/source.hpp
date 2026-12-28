#pragma once

// Host adapter that World Data extraction reads (WD3). The design is in
// docs/architecture/render-graph-authoring.md#world-data-inputs.

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/transform.hpp>

#include <ludus/content/content.h>
#include <ludus/content/identity_records/world_query.h>
#include <ludus/runtime/render_script_staging/staging.hpp>

#include <string_view>

namespace ludus::runtime::world_data
{
using foundation::BorrowedView;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;

/// Outcome of a declaration check or an extraction step.
enum class WorldDataStatus : uint8
{
    Ready,        ///< Accepted.
    InvalidPlan,  ///< Repair the declaration, mapping or shader layout.
    Unresolved,   ///< An entity, component, parent or saved element is missing. Rebind it.
    InvalidValue, ///< Supply a finite value of the declared type.
    Limit,        ///< Narrow the selection or raise the declared bound.
    OutOfMemory,  ///< Free memory and retry.
    Unsupported,  ///< The provider or an entity lacks the element operation. Choose another one.
    Incomplete,   ///< Part of a source has no element. Repair it or accept partial coverage.
};

/// Names one component property of one entity.
struct WorldPropertyPath final
{
    /// Stable entity key.
    std::string_view Entity;
    /// Component ID.
    std::string_view Component;
    /// Property ID.
    std::string_view Property;
};

/// Reads one World at the inspected tick, after the host resolved parents and interpolation.
///
/// The session calls it on the owner thread, only inside Present and Prepare. Every answer within one of
/// those calls must describe the same World state. An implementation must not call back into the session.
class WorldDataSource
{
public:
    /// Resolve a query against the active World, as ResolveWorldQuery does.
    /// @param query Selection, cardinality and capacity of one declaration.
    /// @param outResult Unique matches in ascending key order. Each FieldRevision must change with the
    /// authored fields or placement of that entity. Replaced on success only.
    /// @param outError Cause and repair on failure.
    [[nodiscard]] virtual content::identity_records::IdentityRecordStatus
    Select(const content::identity_records::WorldQuery& query,
           content::identity_records::WorldQueryResult& outResult,
           content::identity_records::IdentityRecordError& outError) noexcept = 0;
    /// Read the entity whose pose the given entity inherits.
    /// @param entity Stable key.
    /// @param outParent Stable parent key, empty for a root.
    /// @return Ready, or Unresolved for an unknown entity.
    [[nodiscard]] virtual WorldDataStatus ReadParent(std::string_view entity,
                                                     content::ResourceId& outParent) noexcept = 0;
    /// Read the presented pose that visibility uses for the same frame.
    /// @param entity Stable key.
    /// @param outEntityToWorld Entity to World transform in metres, with parents applied.
    /// @return Ready, or Unresolved for an unknown entity.
    [[nodiscard]] virtual WorldDataStatus ReadPose(std::string_view entity,
                                                   foundation::math::Affine3& outEntityToWorld) noexcept = 0;
    /// Read one component property.
    /// @param path Entity, component and property.
    /// @param type Type to write in every lane.
    /// @param outLanes One value per declared lane. Ignored on failure.
    /// @return Ready, Unresolved when the entity or component is missing, or InvalidValue for another type
    /// or lane count.
    [[nodiscard]] virtual WorldDataStatus
    ReadProperty(const WorldPropertyPath& path,
                 render_script_staging::HostType type,
                 BorrowedView<render_script_staging::HostValue> outLanes) noexcept = 0;

protected:
    /// Owned and destroyed by the host, never through this interface.
    ~WorldDataSource() = default;
};
} // namespace ludus::runtime::world_data
