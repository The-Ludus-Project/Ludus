#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <ludus/content/foliage_pages/foliage_transform.h>
#include <ludus/gameplay/world/entity_registry.h>
#include <ludus/physics/collision/collision_world.h>
#include <ludus/physics/collision/geometry_store.h>

namespace ludus::gameplay::foliage
{
/// Bind one interactive species to a cooked placement. Dimensions are in unscaled mesh metres.
struct TreeRecipe final
{
    content::foliage_pages::FoliageKey Key{}; ///< Persistent placement, independent of page order.
    foundation::uint64 SpeciesKey = 0;        ///< Refuse a replacement species at the same address.
    foundation::math::Vector3 OriginWorld{};  ///< Same lattice origin as foliage extraction, in metres.
    foundation::float32 SampleMetres = 1;     ///< Horizontal spacing in metres per terrain sample.
    foundation::float32 HeightMetres = 0;     ///< Total capsule height along mesh +Y, greater than the diameter.
    foundation::float32 RadiusMetres = 0;     ///< Positive trunk radius.
};

/// Version, domain, signed cell coordinates, layer, slot, species and harvested byte, little endian.
inline constexpr foundation::usize TREE_SAVE_BYTES = sizeof(foundation::uint8) + sizeof(foundation::uint64) +
                                                     2 * sizeof(foundation::int32) + 2 * sizeof(foundation::uint16) +
                                                     sizeof(foundation::uint64) + sizeof(foundation::uint8);

/// Portable single-placement save. Contains no transient handles or simulation residency.
using TreeSave = foundation::StaticArray<foundation::uint8, TREE_SAVE_BYTES>;

/// Compare the complete token when applying input or accepting a prepared presentation.
struct TreeVersion final
{
    foundation::uint64 Session = 0;  ///< New on each successful install, including reload.
    foundation::uint64 Revision = 0; ///< Advances on each change, zero before installation.
    /// Compare the session and revision.
    [[nodiscard]] constexpr bool operator==(const TreeVersion&) const noexcept = default;
};

/// Committed simulation state. Copy before queuing presentation, and retain the last displayed version until ready.
struct TreeFrame final
{
    TreeVersion Version{};                      ///< Command and presentation identity.
    foundation::math::Affine3 RootToWorld{};    ///< Cooked transform of the trunk or promoted harvest.
    physics::collision::ColliderHandle Trunk{}; ///< Live only for a demanded standing tree.
    world::EntityId Harvest{}; ///< Active nonblocking harvest entity at RootToWorld, or null while standing.
    content::foliage_pages::FoliageKey SuppressedKey{}; ///< Pass to all FoliageExtraction mesh parts.
};

/// Operation at the structural commit of a fixed World tick.
enum class TreeAction : foundation::uint8
{
    UpdateDemand, ///< Reconcile simulation residency without changing the durable state.
    Harvest,      ///< Replace a resident trunk with one nonblocking harvest entity.
    Reset,        ///< Remove the harvest and restore the plant under current simulation demand.
};

/// One placement in a finite World. Single owner thread. The caller reserves this key exclusively and
/// keeps the registry, geometry store and its collision world alive and stationary through destruction.
/// Only this object may mutate its collider and harvest entity. No renderer or page storage is retained.
class InteractiveTree final
{
public:
    /// Borrow the world's services. No registration until installation and simulation demand.
    InteractiveTree(world::EntityRegistry& inoutRegistry,
                    physics::collision::GeometryStore& inoutGeometry,
                    physics::collision::CollisionWorld& inoutCollision) noexcept;
    /// Release any live registration. Destroy during structural commit with collision readers released.
    ~InteractiveTree() noexcept;
    /// Registrations have a single owner.
    InteractiveTree(const InteractiveTree&) = delete;
    /// Registrations have a single owner.
    InteractiveTree& operator=(const InteractiveTree&) = delete;

    /// Resolve by key in a validated page set, optionally restoring a save before the first extraction.
    /// Call once in the structural phase. Bad input or a failed entity allocation leaves the tree uninstalled.
    [[nodiscard]] world::Status TryInstall(const content::foliage_pages::FoliagePageSetView& pages,
                                           const TreeRecipe& recipe,
                                           const TreeSave* saveOrNull = nullptr) noexcept;

    /// Apply one command for the observed version at Commit. Demand comes from simulation, even off camera.
    /// Stale tokens, an absent harvest target, active collision readers or insufficient capacity reject the
    /// transaction without changing the frame. Repeating an accepted state with a current token is a no-op.
    [[nodiscard]] world::Status TryCommit(TreeVersion expected, bool hasDemand, TreeAction action) noexcept;

    /// Return the latest simulation state. The reference changes on commit.
    [[nodiscard]] LUDUS_INLINE const TreeFrame& GetFrame() const noexcept
    {
        return mFrame;
    }

    /// Copy the durable delta to caller storage. Before install return false and leave the output unchanged.
    [[nodiscard]] bool TrySave(TreeSave& outSave) const noexcept;

private:
    [[nodiscard]] world::Status createTrunk(physics::collision::ColliderHandle& outTrunk) noexcept;
    world::EntityRegistry& mRegistry;
    physics::collision::GeometryStore& mGeometry;
    physics::collision::CollisionWorld& mCollision;
    TreeRecipe mRecipe;
    TreeFrame mFrame;
    physics::collision::RigidPose mPose;
    foundation::float64 mHalfSegmentMetres = 0;
    foundation::float64 mRadiusMetres = 0;
};
} // namespace ludus::gameplay::foliage
