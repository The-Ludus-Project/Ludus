#include <ludus/gameplay/physics/interactive_tree.h>

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/identity/lifetime.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/status.hpp>

#include <ludus/content/foliage_pages/foliage_pages.h>
#include <ludus/physics/collision/convex_shape.h>

namespace ludus::gameplay::foliage
{
using namespace foundation;
namespace pages = content::foliage_pages;
namespace collision = physics::collision;
using Status = world::Status;
namespace
{
constexpr uint8 SAVE_VERSION = 1;
constexpr uint8 STANDING = 0x55;
constexpr uint8 HARVESTED = 0xAA;

TreeSave EncodeTree(const TreeRecipe& recipe, bool isHarvested) noexcept
{
    TreeSave bytes{};
    usize offset = 0;
    const auto append = [&]<typename Value>(Value value) noexcept {
        LUDUS_REQUIRE(TryWriteLittleEndian(value, {bytes.GetData() + offset, bytes.GetSize() - offset}) == true);
        offset += sizeof(Value);
    };
    append(SAVE_VERSION);
    append(recipe.Key.Domain);
    append(static_cast<uint32>(recipe.Key.CellX));
    append(static_cast<uint32>(recipe.Key.CellZ));
    append(recipe.Key.Layer);
    append(recipe.Key.Slot);
    append(recipe.SpeciesKey);
    append(isHarvested == true ? HARVESTED : STANDING);
    LUDUS_ASSERT(offset == bytes.GetSize());
    return bytes;
}

bool ResolveTree(const pages::FoliagePageSetView& view,
                 const TreeRecipe& recipe,
                 math::Affine3& outRootToWorld) noexcept
{
    if (view.IsValid() == false || view.GetHeader().DomainId != recipe.Key.Domain)
    {
        return false;
    }
    pages::FoliageLayer layer;
    for (uint32 index = 0; index < view.GetLayerCount(); ++index)
    {
        if (view.TryGetLayer(index, layer) != pages::FoliagePageStatus::Ok)
        {
            return false;
        }
        if (layer.Id == recipe.Key.Layer)
        {
            break;
        }
    }
    for (uint32 index = 0; index < view.GetPlacementCount(); ++index)
    {
        pages::FoliagePlacement placement;
        if (view.TryGetPlacement(index, placement) != pages::FoliagePageStatus::Ok)
        {
            return false;
        }
        if (pages::GetFoliageKey(recipe.Key.Domain, placement) == recipe.Key)
        {
            pages::FoliageSpecies species;
            return view.TryGetSpecies(placement.Species, species) == pages::FoliagePageStatus::Ok &&
                   species.Key == recipe.SpeciesKey &&
                   pages::TryGetFoliageTransform(placement,
                                                 layer,
                                                 recipe.OriginWorld,
                                                 recipe.SampleMetres,
                                                 outRootToWorld) == true;
        }
    }
    return false;
}

Status MapCollisionStatus(collision::Status status) noexcept
{
    switch (status)
    {
        case collision::Status::Success:
            return Status::Success;
        case collision::Status::CapacityExceeded:
            return Status::CapacityExceeded;
        case collision::Status::InvalidPhase:
            return Status::InvalidPhase;
        default:
            return Status::InvalidConfiguration;
    }
}
} // namespace

InteractiveTree::InteractiveTree(world::EntityRegistry& inoutRegistry,
                                 collision::GeometryStore& inoutGeometry,
                                 collision::CollisionWorld& inoutCollision) noexcept
    : mRegistry(inoutRegistry), mGeometry(inoutGeometry), mCollision(inoutCollision)
{
}

InteractiveTree::~InteractiveTree() noexcept
{
    if (mFrame.Trunk.IsNull() == false)
    {
        LUDUS_REQUIRE(mCollision.TryDestroyCollider(mFrame.Trunk) == collision::Status::Success);
    }
    if (mFrame.Harvest.World != 0)
    {
        LUDUS_REQUIRE(mRegistry.TryRelease(mFrame.Harvest) == Status::Success);
    }
}

Status InteractiveTree::TryInstall(const pages::FoliagePageSetView& pages,
                                   const TreeRecipe& recipe,
                                   const TreeSave* saveOrNull) noexcept
{
    if (mFrame.Version.Session != 0 || mRegistry.CanMutateStructure() == false || mCollision.IsInitialized() == false ||
        mGeometry.IsInitialized() == false)
    {
        return Status::InvalidPhase;
    }
    TreeFrame candidate;
    if (math::IsFinite(recipe.HeightMetres) == false || math::IsFinite(recipe.RadiusMetres) == false ||
        recipe.RadiusMetres <= 0 || recipe.HeightMetres <= 2 * recipe.RadiusMetres ||
        ResolveTree(pages, recipe, candidate.RootToWorld) == false)
    {
        return Status::InvalidConfiguration;
    }
    // A circular capsule is invariant under yaw. Centre it half a trunk above the cooked foot.
    const math::Vector3 axisWorld = candidate.RootToWorld.Columns[1];
    const math::Vector3 centreWorld = math::TransformPoint(candidate.RootToWorld, {0, recipe.HeightMetres * 0.5F, 0});
    collision::RigidPose pose;
    pose.PositionWorld = {static_cast<float64>(centreWorld.X),
                          static_cast<float64>(centreWorld.Y),
                          static_cast<float64>(centreWorld.Z)};
    const float64 scale = static_cast<float64>(math::Length(axisWorld));
    const float64 radius = scale * static_cast<float64>(recipe.RadiusMetres);
    const float64 segment = scale * static_cast<float64>(recipe.HeightMetres) * 0.5 - radius;
    if (math::TryRotationBetween({0, 1, 0}, axisWorld, pose.OrientationWorld) != math::MathStatus::Success ||
        math::IsFinite(centreWorld) == false || math::Abs(centreWorld.X) > collision::MAX_COORDINATE_METERS ||
        math::Abs(centreWorld.Y) > collision::MAX_COORDINATE_METERS ||
        math::Abs(centreWorld.Z) > collision::MAX_COORDINATE_METERS || radius > collision::MAX_QUERY_DISTANCE_METERS ||
        segment > collision::MAX_QUERY_DISTANCE_METERS)
    {
        return Status::InvalidConfiguration;
    }
    // There are exactly two canonical saves for this placement. Match every byte before issuing handles.
    const bool isHarvested = saveOrNull != nullptr && *saveOrNull == EncodeTree(recipe, true);
    if (saveOrNull != nullptr && isHarvested == false && *saveOrNull != EncodeTree(recipe, false))
    {
        return Status::InvalidConfiguration;
    }
    if (identity::TryIssueLifetimeId(candidate.Version.Session) != identity::LifetimeIdStatus::Success)
    {
        return Status::IdentityExhausted;
    }
    candidate.Version.Revision = 1;
    if (isHarvested == true)
    {
        const Status created = mRegistry.TryCreate(candidate.Harvest);
        if (created != Status::Success)
        {
            return created;
        }
        candidate.SuppressedKey = recipe.Key;
    }
    mRecipe = recipe;
    mPose = pose;
    mHalfSegmentMetres = segment;
    mRadiusMetres = radius;
    mFrame = candidate;
    return Status::Success;
}

Status InteractiveTree::createTrunk(collision::ColliderHandle& outTrunk) noexcept
{
    collision::ShapeHandle shape;
    const collision::Status added =
        mGeometry.TryAddPrimitive(collision::MakeCapsuleShape(mHalfSegmentMetres, mRadiusMetres), shape);
    if (added != collision::Status::Success)
    {
        return MapCollisionStatus(added);
    }
    const collision::Status created =
        mCollision.TryCreateCollider({ .Shape = shape, .Pose = mPose, .Binding = mFrame.Version.Session }, outTrunk);
    // Success acquired its own lease. On failure this releases the candidate's entire reservation.
    LUDUS_REQUIRE(mGeometry.TryRelease(shape) == collision::Status::Success);
    return MapCollisionStatus(created);
}

Status InteractiveTree::TryCommit(TreeVersion expected, bool hasDemand, TreeAction action) noexcept
{
    if (mRegistry.CanMutateStructure() == false || expected.Session == 0 || expected != mFrame.Version)
    {
        return Status::InvalidPhase;
    }
    const bool wasHarvested = mFrame.Harvest.World != 0;
    const bool wasResident = mFrame.Trunk.IsNull() == false;
    if (wasHarvested == true && mRegistry.IsActive(mFrame.Harvest) == false)
    {
        return Status::InvalidEntity;
    }
    bool isHarvested = wasHarvested;
    switch (action)
    {
        case TreeAction::UpdateDemand:
            break;
        case TreeAction::Harvest:
            if (wasHarvested == false && wasResident == false)
            {
                return Status::MissingComponent;
            }
            isHarvested = true;
            break;
        case TreeAction::Reset:
            isHarvested = false;
            break;
        default:
            return Status::InvalidConfiguration;
    }
    const bool isResident = hasDemand == true && isHarvested == false;
    if (isHarvested == wasHarvested && isResident == wasResident)
    {
        return Status::Success;
    }

    TreeFrame next = mFrame;
    if (TryAdd(next.Version.Revision, uint64{1}, next.Version.Revision) == false)
    {
        return Status::IdentityExhausted;
    }
    // No re-entry during Commit. Reserve the structural operation before the only fallible collision edit.
    if (isHarvested != wasHarvested)
    {
        const Status budget =
            mRegistry.CheckStructuralBudget(isHarvested == true ? 1 : 0, wasHarvested == true ? 1 : 0);
        if (budget != Status::Success)
        {
            return budget;
        }
    }
    if (isResident != wasResident)
    {
        const Status edited = isResident == true ? createTrunk(next.Trunk)
                                                 : MapCollisionStatus(mCollision.TryDestroyCollider(mFrame.Trunk));
        if (edited != Status::Success)
        {
            return edited;
        }
        if (isResident == false)
        {
            next.Trunk = {};
        }
    }
    if (isHarvested != wasHarvested)
    {
        if (isHarvested == true)
        {
            LUDUS_REQUIRE(mRegistry.TryCreate(next.Harvest) == Status::Success);
            next.SuppressedKey = mRecipe.Key;
        }
        else
        {
            LUDUS_REQUIRE(mRegistry.TryRelease(mFrame.Harvest) == Status::Success);
            next.Harvest = {};
            next.SuppressedKey = {};
        }
    }
    mFrame = next;
    return Status::Success;
}

bool InteractiveTree::TrySave(TreeSave& outSave) const noexcept
{
    if (mFrame.Version.Session == 0)
    {
        return false;
    }
    outSave = EncodeTree(mRecipe, mFrame.Harvest.World != 0);
    return true;
}
} // namespace ludus::gameplay::foliage
