#include <ludus/graphics/renderer/dynamic_ray_scene.hpp>

#include "internal/skin_pose_table.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/sorted_map.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <new>

namespace ludus::graphics::renderer
{
using namespace foundation;
namespace
{
using Status = rhi::RasterStatus;
constexpr usize CORNERS = 3;
constexpr usize ROW_WIDTH = CORNERS + 1;
constexpr usize NO_SOURCE = ~usize{0};
static_assert(sizeof(math::Vector3) == CORNERS * sizeof(float32));

struct LocalGeometry final
{
    Array<math::Vector3> PositionsMesh;
    Array<uint32> Indices;
    rhi::RayGeometryHandle Handle{};
    usize BorrowedIndex = NO_SOURCE;
    bool IsOwned = false;
    bool IsMasked = false;
    bool IsReferenced = false;
};

template <typename Value>
bool AreEqual(const Array<Value>& left, const Array<Value>& right) noexcept
{
    if (left.GetSize() != right.GetSize())
    {
        return false;
    }
    for (usize i = 0; i < left.GetSize(); ++i)
    {
        if (left[i] != right[i])
        {
            return false;
        }
    }
    return true;
}

Status FreezeGeometry(const DynamicRayGeometry& input, usize budget, LocalGeometry& outGeometry) noexcept
{
    const usize count = input.PositionsMesh.GetSize();
    const usize indices = input.Indices.GetSize();
    const bool hasMorph = input.MorphDeltasMesh.IsEmpty() == false;
    const bool hasSkin = input.Influences.IsEmpty() == false;
    if (input.PositionsMesh.IsValid() == false || count == 0 || input.Indices.IsValid() == false || indices == 0 ||
        indices % CORNERS != 0 || input.MorphDeltasMesh.IsValid() == false ||
        (hasMorph == true && input.MorphDeltasMesh.GetSize() != count) || input.Influences.IsValid() == false ||
        input.Palette.IsValid() == false || (hasSkin == true && input.Influences.GetSize() != count) ||
        hasSkin == input.Palette.IsEmpty() || input.Palette.GetSize() > MAX_SKIN_PALETTE_ENTRIES)
    {
        return Status::InvalidDescription;
    }
    if (count > ~uint32{0} || indices > ~uint32{0} || count > budget / sizeof(math::Vector3) ||
        indices > (budget - count * sizeof(math::Vector3)) / sizeof(uint32))
    {
        return Status::CapacityExceeded;
    }
    for (const math::Affine3& entry : input.Palette)
    {
        if (math::IsFinite(entry) == false)
        {
            return Status::InvalidDescription;
        }
    }
    if (outGeometry.PositionsMesh.TryResize(count) == false || outGeometry.Indices.TryAddRange(input.Indices) == false)
    {
        return Status::OutOfMemory;
    }
    outGeometry.IsMasked = input.IsMasked;
    for (usize vertex = 0; vertex < count; ++vertex)
    {
        SkinnedVertex bind;
        bind.Position = input.PositionsMesh[vertex];
        if (hasMorph == true)
        {
            bind.Position = bind.Position + input.MorphDeltasMesh[vertex];
        }
        if (hasSkin == true)
        {
            SkinInfluence influence;
            SkinnedVertex posed;
            if (internal::TryNormalizeInfluence(input.Influences[vertex],
                                                static_cast<uint32>(input.Palette.GetSize()),
                                                influence) == false ||
                TrySkinVertex(influence, input.Palette, bind, posed) == false)
            {
                return Status::InvalidDescription;
            }
            outGeometry.PositionsMesh[vertex] = posed.Position;
        }
        else
        {
            outGeometry.PositionsMesh[vertex] = bind.Position;
        }
    }
    return Status::Ready;
}

void SetPlacement(const DynamicRayInstance& input,
                  math::Vector3d originWorld,
                  rhi::RayInstanceDescription& outPlacement) noexcept
{
    const math::Affine3& transform = input.MeshToWorld;
    const math::Vector3d offsetWorld = input.RegionWorld - originWorld;
    for (usize column = 0; column < CORNERS; ++column)
    {
        outPlacement.Transform[column] = transform.Columns[column].X;
        outPlacement.Transform[ROW_WIDTH + column] = transform.Columns[column].Y;
        outPlacement.Transform[2 * ROW_WIDTH + column] = transform.Columns[column].Z;
    }
    outPlacement.Transform[CORNERS] =
        static_cast<float32>(offsetWorld.X + static_cast<float64>(transform.Translation.X));
    outPlacement.Transform[ROW_WIDTH + CORNERS] =
        static_cast<float32>(offsetWorld.Y + static_cast<float64>(transform.Translation.Y));
    outPlacement.Transform[2 * ROW_WIDTH + CORNERS] =
        static_cast<float32>(offsetWorld.Z + static_cast<float64>(transform.Translation.Z));
    outPlacement.Mask = input.Mask;
    outPlacement.Opacity = input.Opacity;
    outPlacement.AlphaCutoff = input.AlphaCutoff;
}

bool IsSamePlacement(const rhi::RayInstanceDescription& left, const rhi::RayInstanceDescription& right) noexcept
{
    for (usize i = 0; i < ROW_WIDTH * CORNERS; ++i)
    {
        if (left.Transform[i] != right.Transform[i])
        {
            return false;
        }
    }
    return left.Mask == right.Mask && left.Opacity == right.Opacity && left.AlphaCutoff == right.AlphaCutoff;
}

enum class Stage : uint8
{
    Geometry,
    Scene,
};
} // namespace

struct DynamicRayScene::Revision final
{
    rhi::DeviceHandle Device{};
    usize Budget = 0;
    bool CanUpdate = false;
    bool ShouldRebuild = false;
    DynamicRayReport Report;
    SortedMap<uint64, usize> GeometryIds;
    Array<LocalGeometry> Geometry;
    Array<DynamicRayInstance> Items;
    Array<rhi::RayInstanceDescription> Placements;
    rhi::RaySceneHandle Scene{};
    bool IsSceneOwned = false;
    Stage Step = Stage::Geometry;
    rhi::RayResourceStats Before{};

    ~Revision() noexcept
    {
        if (IsSceneOwned == true)
        {
            static_cast<void>(rhi::Destroy(Device, Scene));
        }
        for (LocalGeometry& geometry : Geometry)
        {
            if (geometry.IsOwned == true)
            {
                static_cast<void>(rhi::Destroy(Device, geometry.Handle));
            }
        }
    }

    // Re-sample between submissions. Detached builds and submitted query batches can still retain older scenes.
    Status SampleBudget(usize& outRemaining) noexcept
    {
        const Status status = rhi::GetRayResourceStats(Device, Before);
        if (status != Status::Ready)
        {
            return status;
        }
        if (Before.ResidentBytes > Budget || Before.BuildScratchBytes > Budget - Before.ResidentBytes)
        {
            return Status::CapacityExceeded;
        }
        outRemaining = Budget - Before.ResidentBytes - Before.BuildScratchBytes;
        RecordPeak({});
        return Status::Ready;
    }

    void RecordPeak(rhi::RayAllocation allocation) noexcept
    {
        // RHI admission bounds the new allocation by the remaining budget. Include even synchronous scratch.
        const usize resident = Before.ResidentBytes + allocation.ResidentBytes;
        const usize scratch = Before.BuildScratchBytes + allocation.ScratchBytes;
        if (resident > Report.PeakResidentBytes)
        {
            Report.PeakResidentBytes = resident;
        }
        if (scratch > Report.PeakScratchBytes)
        {
            Report.PeakScratchBytes = scratch;
        }
        if (resident + scratch > Report.PeakTotalBytes)
        {
            Report.PeakTotalBytes = resident + scratch;
        }
    }

    template <typename Handle>
    Status RecordAllocation(Handle handle) noexcept
    {
        rhi::RayAllocation allocation;
        const Status status = rhi::GetRayAllocation(Device, handle, allocation);
        if (status == Status::Ready)
        {
            RecordPeak(allocation);
        }
        return status;
    }

    Status PrepareGeometry(const DynamicRayGeometry& input,
                           usize index,
                           const Revision* previousOrNull,
                           bool shouldRebuild) noexcept
    {
        LocalGeometry& geometry = Geometry[index];
        const Status frozen = FreezeGeometry(input, Budget, geometry);
        if (frozen != Status::Ready)
        {
            return frozen;
        }
        const usize* sourceOrNull = previousOrNull == nullptr ? nullptr : previousOrNull->GeometryIds.Find(input.Id);
        bool canRefit = false;
        rhi::RayGeometryHandle source{};
        if (sourceOrNull != nullptr && shouldRebuild == false && input.ShouldRebuild == false)
        {
            const LocalGeometry& old = previousOrNull->Geometry[*sourceOrNull];
            if (old.IsMasked == geometry.IsMasked && old.PositionsMesh.GetSize() == geometry.PositionsMesh.GetSize() &&
                AreEqual(old.Indices, geometry.Indices) == true)
            {
                if (AreEqual(old.PositionsMesh, geometry.PositionsMesh) == true)
                {
                    geometry.BorrowedIndex = *sourceOrNull;
                    geometry.Handle = old.Handle;
                    ++Report.Reused;
                    return Status::Ready;
                }
                canRefit = CanUpdate;
                source = old.Handle;
            }
        }

        rhi::RayGeometryDescription description;
        const Status sampled = SampleBudget(description.ByteBudget);
        if (sampled != Status::Ready || description.ByteBudget == 0)
        {
            return sampled != Status::Ready ? sampled : Status::CapacityExceeded;
        }
        description.Positions = geometry.PositionsMesh.GetData();
        description.VertexCount = geometry.PositionsMesh.GetSize();
        description.Indices = geometry.Indices.GetData();
        description.IndexCount = geometry.Indices.GetSize();
        description.OpaqueTriangleCount =
            geometry.IsMasked == true ? 0 : static_cast<uint32>(description.IndexCount / CORNERS);
        description.ShouldAllowUpdate = CanUpdate;
        const Status status = canRefit == true ? rhi::UpdateRayGeometry(Device, source, description, geometry.Handle)
                                               : rhi::CreateRayGeometry(Device, description, geometry.Handle);
        if (status != Status::Ready && status != Status::Pending)
        {
            return status;
        }
        geometry.IsOwned = true;
        if (canRefit == true)
        {
            ++Report.Refitted;
        }
        else
        {
            ++Report.Built;
        }
        return RecordAllocation(geometry.Handle);
    }

    Status Prepare(const DynamicRayFrame& frame, const Revision* previousOrNull) noexcept
    {
        rhi::RayCapabilities capabilities;
        const Status queried = rhi::GetRayCapabilities(Device, capabilities);
        if (queried != Status::Ready)
        {
            return queried;
        }
        CanUpdate = capabilities.Updates;
        Budget = frame.ByteBudget;
        ShouldRebuild = frame.ShouldRebuild;
        Report.Generation = frame.Generation;
        const usize count = frame.Instances.GetSize();
        if (frame.Geometry.IsValid() == false || frame.Instances.IsValid() == false || Budget == 0 ||
            math::IsFinite(frame.OriginWorld) == false || frame.Geometry.GetSize() > count)
        {
            return Status::InvalidDescription;
        }
        if (count > capabilities.MaxInstances)
        {
            return Status::CapacityExceeded;
        }
        SortedMap<uint64, usize> identities;
        if (Geometry.TryResize(frame.Geometry.GetSize()) == false || Items.TryAddRange(frame.Instances) == false ||
            Placements.TryResize(count) == false || identities.TryEnsureCapacity(count) == false ||
            GeometryIds.TryEnsureCapacity(Geometry.GetSize()) == false)
        {
            return Status::OutOfMemory;
        }
        for (usize i = 0; i < count; ++i)
        {
            const DynamicRayInstance& item = Items[i];
            if (item.GeometryIndex >= Geometry.GetSize() || item.SourceId == 0 ||
                identities.TryAddInPlace(item.SourceId, i).Inserted == false)
            {
                return Status::InvalidDescription;
            }
            Geometry[item.GeometryIndex].IsReferenced = true;
            SetPlacement(item, frame.OriginWorld, Placements[i]);
        }
        for (usize i = 0; i < Geometry.GetSize(); ++i)
        {
            const DynamicRayGeometry& input = frame.Geometry[i];
            if (Geometry[i].IsReferenced == false || input.Id == 0 ||
                GeometryIds.TryAddInPlace(input.Id, i).Inserted == false)
            {
                return Status::InvalidDescription;
            }
            const Status status = PrepareGeometry(input, i, previousOrNull, frame.ShouldRebuild);
            if (status != Status::Ready)
            {
                return status;
            }
        }
        return Status::Pending;
    }

    Status Advance(const Revision* previousOrNull) noexcept
    {
        if (Step == Stage::Scene)
        {
            return rhi::GetStatus(Device, Scene);
        }
        for (const LocalGeometry& geometry : Geometry)
        {
            const Status status = rhi::GetStatus(Device, geometry.Handle);
            if (status != Status::Ready)
            {
                return status;
            }
        }
        bool isCompatible =
            ShouldRebuild == false && previousOrNull != nullptr && previousOrNull->Items.GetSize() == Items.GetSize();
        bool isUnchanged = isCompatible;
        for (usize i = 0; i < Items.GetSize(); ++i)
        {
            const LocalGeometry& geometry = Geometry[Items[i].GeometryIndex];
            Placements[i].Geometry = geometry.Handle;
            Placements[i].AlphaMasked = geometry.IsMasked;
            // A BLAS refit creates a new incarnation. R16b requires a fresh TLAS even with identical indices.
            isCompatible = isCompatible == true && geometry.BorrowedIndex == previousOrNull->Items[i].GeometryIndex;
            isUnchanged = isUnchanged == true && isCompatible == true &&
                          IsSamePlacement(Placements[i], previousOrNull->Placements[i]) == true;
        }
        rhi::RaySceneDescription description;
        const Status sampled = SampleBudget(description.ByteBudget);
        if (sampled != Status::Ready)
        {
            return sampled;
        }
        if (isUnchanged == true)
        {
            Scene = previousOrNull->Scene;
            return rhi::GetStatus(Device, Scene);
        }
        if (description.ByteBudget == 0)
        {
            return Status::CapacityExceeded;
        }
        description.Instances = Placements.GetData();
        description.Count = Placements.GetSize();
        description.ShouldAllowUpdate = CanUpdate;
        Report.IsSceneRefitted = CanUpdate == true && isCompatible == true;
        Report.IsSceneBuilt = Report.IsSceneRefitted == false;
        const Status status = Report.IsSceneRefitted == true
                                  ? rhi::UpdateRayScene(Device, previousOrNull->Scene, description, Scene)
                                  : rhi::CreateRayScene(Device, description, Scene);
        if (status != Status::Ready && status != Status::Pending)
        {
            return status;
        }
        IsSceneOwned = true;
        Step = Stage::Scene;
        const Status recorded = RecordAllocation(Scene);
        return recorded == Status::Ready ? status : recorded;
    }

    void AdoptReused(Revision& inoutPrevious) noexcept
    {
        if (IsSceneOwned == false)
        {
            inoutPrevious.IsSceneOwned = false;
            IsSceneOwned = true;
        }
        for (LocalGeometry& geometry : Geometry)
        {
            if (geometry.BorrowedIndex != NO_SOURCE)
            {
                inoutPrevious.Geometry[geometry.BorrowedIndex].IsOwned = false;
                geometry.IsOwned = true;
            }
        }
    }
};

DynamicRayScene::DynamicRayScene(rhi::DeviceHandle device) noexcept : mDevice(device) {}
DynamicRayScene::~DynamicRayScene() noexcept = default;

Status DynamicRayScene::Queue(const DynamicRayFrame& frame) noexcept
{
    if (frame.Generation <= mLatest)
    {
        return Status::InvalidState;
    }
    mLatest = frame.Generation;
    mPending.Reset(new (std::nothrow) Revision);
    if (mPending.Get() == nullptr)
    {
        return Status::OutOfMemory;
    }
    mPending->Device = mDevice;
    const Status status = mPending->Prepare(frame, mAccepted.Get());
    if (status != Status::Pending)
    {
        mPending.Reset();
    }
    return status;
}

Status DynamicRayScene::Poll() noexcept
{
    if (mPending.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    const Status status = mPending->Advance(mAccepted.Get());
    if (status == Status::Ready)
    {
        if (mAccepted.Get() != nullptr)
        {
            mPending->AdoptReused(*mAccepted);
        }
        mAccepted = Move(mPending);
    }
    else if (status != Status::Pending)
    {
        mPending.Reset();
    }
    return status;
}

rhi::RaySceneHandle DynamicRayScene::GetScene() const noexcept
{
    return mAccepted.Get() == nullptr ? rhi::RaySceneHandle{} : mAccepted->Scene;
}

DynamicRayReport DynamicRayScene::GetReport() const noexcept
{
    return mAccepted.Get() == nullptr ? DynamicRayReport{} : mAccepted->Report;
}

uint64 DynamicRayScene::GetSourceId(uint64 generation, usize index) const noexcept
{
    if (mAccepted.Get() == nullptr || mAccepted->Report.Generation != generation || index >= mAccepted->Items.GetSize())
    {
        return 0;
    }
    return mAccepted->Items[index].SourceId;
}
} // namespace ludus::graphics::renderer
