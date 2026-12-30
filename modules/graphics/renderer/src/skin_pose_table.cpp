#include "internal/skin_pose_table.h"

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/math/queries.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/status.hpp>

#include "../shaders/skinning_layout.h"

namespace ludus::graphics::renderer::internal
{
namespace
{
using Status = rhi::RasterStatus;
constexpr uint64 LAST_GENERATION = ~uint64{0};
constexpr usize PALETTE_ENTRY_BYTES = LUDUS_SKIN_PALETTE_ROWS * sizeof(math::Vector4);
/// Influences, the current palette and the previous palette.
constexpr usize MOTION_BINDING_COUNT = 3;
/// Bounds growth relative to the largest coordinate: covers binary32 blending of weights whose sum rounds to
/// within a few units in the last place of one.
constexpr float32 BOUNDS_ROUNDING = 4e-6F;
static_assert(sizeof(SkinInfluenceRecord) == LUDUS_SKIN_INFLUENCE_WORDS * sizeof(math::Vector4));
static_assert(offsetof(SkinInfluenceRecord, Weights) == LUDUS_SKIN_INFLUENCE_WEIGHT_WORD * sizeof(math::Vector4));

bool IsAccepted(Status status) noexcept
{
    return status == Status::Ready || status == Status::Pending;
}
bool IsPaletteFinite(BorrowedView<const math::Affine3> palette) noexcept
{
    for (const math::Affine3& entry : palette)
    {
        if (math::IsFinite(entry) == false)
        {
            return false;
        }
    }
    return true;
}
float32 GetLargestCoordinate(const math::Aabb3& bounds) noexcept
{
    const math::Vector3 low{math::Abs(bounds.Min.X), math::Abs(bounds.Min.Y), math::Abs(bounds.Min.Z)};
    const math::Vector3 high{math::Abs(bounds.Max.X), math::Abs(bounds.Max.Y), math::Abs(bounds.Max.Z)};
    return math::Max(math::Max(math::Max(low.X, low.Y), low.Z), math::Max(math::Max(high.X, high.Y), high.Z));
}
} // namespace

bool TryNormalizeInfluence(const SkinInfluence& influence, uint32 paletteSize, SkinInfluence& outNormalized) noexcept
{
    float32 sum = 0;
    for (usize i = 0; i < MAX_SKIN_INFLUENCES; ++i)
    {
        if (influence.Palette[i] >= paletteSize || math::IsFinite(influence.Weights[i]) == false ||
            influence.Weights[i] < 0)
        {
            return false;
        }
        sum += influence.Weights[i];
    }
    if (math::Abs(sum - 1) > SKIN_WEIGHT_SUM_TOLERANCE)
    {
        return false;
    }
    outNormalized = influence;
    for (float32& weight : outNormalized.Weights)
    {
        weight /= sum;
    }
    return true;
}

Status EncodeSkinInfluences(BorrowedView<const SkinInfluence> influences,
                            BorrowedView<const math::Vector3> positionsBind,
                            uint32 paletteSize,
                            Array<SkinInfluenceRecord>& outRecords,
                            Array<math::Aabb3>& outBounds) noexcept
{
    if (influences.IsValid() == false || influences.IsEmpty() == true ||
        influences.GetSize() != positionsBind.GetSize() || paletteSize == 0 || paletteSize > MAX_SKIN_PALETTE_ENTRIES)
    {
        return Status::InvalidDescription;
    }
    if (outRecords.TryResize(influences.GetSize()) == false || outBounds.TryEnsureCapacity(paletteSize) == false ||
        outBounds.TryResize(paletteSize) == false)
    {
        return Status::OutOfMemory;
    }
    for (math::Aabb3& bounds : outBounds)
    {
        bounds = math::EmptyAabb3();
    }
    for (usize vertex = 0; vertex < influences.GetSize(); ++vertex)
    {
        const SkinInfluence& influence = influences[vertex];
        SkinInfluence normalized;
        if (TryNormalizeInfluence(influence, paletteSize, normalized) == false)
        {
            return Status::InvalidDescription;
        }
        SkinInfluenceRecord& record = outRecords[vertex];
        for (usize i = 0; i < MAX_SKIN_INFLUENCES; ++i)
        {
            record.Entries[i] = influence.Palette[i];
            record.Weights[i] = normalized.Weights[i];
            if (influence.Weights[i] > 0)
            {
                math::Aabb3& bounds = outBounds[influence.Palette[i]];
                bounds = math::Merge(bounds, {positionsBind[vertex], positionsBind[vertex]});
            }
        }
    }
    return Status::Ready;
}

bool TryComputeSkinnedBounds(BorrowedView<const math::Affine3> palette,
                             BorrowedView<const math::Aabb3> entryBounds,
                             math::Aabb3& outBounds) noexcept
{
    if (palette.GetSize() != entryBounds.GetSize() || IsPaletteFinite(palette) == false)
    {
        return false;
    }
    math::Aabb3 bounds = math::EmptyAabb3();
    for (usize i = 0; i < palette.GetSize(); ++i)
    {
        if (math::IsEmpty(entryBounds[i]) == true)
        {
            continue;
        }
        math::Aabb3 posed;
        if (math::TryTransformAabb(palette[i], entryBounds[i], posed) != math::MathStatus::Success)
        {
            return false;
        }
        bounds = math::Merge(bounds, posed);
    }
    if (math::IsEmpty(bounds) == true)
    {
        return false;
    }
    const float32 margin = GetLargestCoordinate(bounds) * BOUNDS_ROUNDING;
    const math::Vector3 padding{margin, margin, margin};
    bounds = {bounds.Min - padding, bounds.Max + padding};
    if (math::IsFinite(bounds) == false)
    {
        return false;
    }
    outBounds = bounds;
    return true;
}

usize SkinPoseTable::GetHostBytes(usize capacity) noexcept
{
    usize bytes = 0;
    return TryMultiply(capacity, sizeof(Record), bytes) == true ? bytes : ~usize{0};
}
bool SkinPoseTable::Reserve(usize capacity) noexcept
{
    if (mRecords.TryEnsureCapacity(capacity) == false || mRecords.TryResize(capacity) == false)
    {
        mRecords.Clear();
        return false;
    }
    return true;
}
Status SkinPoseTable::uploadPalette(rhi::DeviceHandle device,
                                    BorrowedView<const math::Affine3> palette,
                                    rhi::BufferHandle& outBuffer) noexcept
{
    const usize rowCount = palette.GetSize() * LUDUS_SKIN_PALETTE_ROWS;
    if (mStaging.GetSize() < rowCount && mStaging.TryResize(rowCount) == false)
    {
        return Status::OutOfMemory;
    }
    for (usize i = 0; i < palette.GetSize(); ++i)
    {
        const math::Affine3& entry = palette[i];
        math::Vector4* rows = mStaging.GetData() + i * LUDUS_SKIN_PALETTE_ROWS;
        rows[0] = {entry.Columns[0].X, entry.Columns[1].X, entry.Columns[2].X, entry.Translation.X};
        rows[1] = {entry.Columns[0].Y, entry.Columns[1].Y, entry.Columns[2].Y, entry.Translation.Y};
        rows[2] = {entry.Columns[0].Z, entry.Columns[1].Z, entry.Columns[2].Z, entry.Translation.Z};
    }
    const usize bytes = palette.GetSize() * PALETTE_ENTRY_BYTES;
    return rhi::CreateBuffer(device,
                             {rhi::BufferRole::Storage, bytes},
                             {reinterpret_cast<const uint8*>(mStaging.GetData()), bytes},
                             outBuffer);
}
Status SkinPoseTable::GetMotionLayout(rhi::DeviceHandle device, rhi::BindingLayoutHandle& outLayout) noexcept
{
    if (mHasMotionLayout == false)
    {
        StaticArray<rhi::RasterBinding, MOTION_BINDING_COUNT> bindings;
        const StaticArray<uint32, MOTION_BINDING_COUNT> slots{LUDUS_SKIN_INFLUENCE_BINDING,
                                                              LUDUS_SKIN_PALETTE_BINDING,
                                                              LUDUS_SKIN_PREVIOUS_PALETTE_BINDING};
        for (usize i = 0; i < bindings.GetSize(); ++i)
        {
            bindings[i].Binding = slots[i];
            bindings[i].Kind = rhi::RasterBindingKind::StorageRead;
            bindings[i].Visibility = rhi::RasterVisibility::Vertex;
            bindings[i].MinSize = sizeof(math::Vector4);
        }
        const Status created = rhi::CreateBindingLayout(
            device,
            HasCompute() == true ? BorrowedView<const rhi::RasterBinding>{&bindings[2], 1}
                                 : BorrowedView<const rhi::RasterBinding>{bindings.GetData(), bindings.GetSize()},
            mMotionLayout);
        if (created != Status::Ready)
        {
            return created;
        }
        mHasMotionLayout = true;
    }
    outLayout = mMotionLayout;
    return Status::Ready;
}
Status SkinPoseTable::Create(rhi::DeviceHandle device,
                             const SkinPoseMesh& mesh,
                             const SkinPoseDescription& description,
                             SkinPoseIdentity& outIdentity) noexcept
{
    if (description.Palette.IsValid() == false || description.PreviousPalette.IsValid() == false ||
        description.Palette.GetSize() != mesh.EntryBounds.GetSize() ||
        (description.PreviousPalette.IsEmpty() == false &&
         (description.PreviousPalette.GetSize() != mesh.EntryBounds.GetSize() ||
          IsPaletteFinite(description.PreviousPalette) == false)))
    {
        return Status::InvalidDescription;
    }
    math::Aabb3 bounds;
    if (TryComputeSkinnedBounds(description.Palette, mesh.EntryBounds, bounds) == false)
    {
        return Status::InvalidDescription;
    }
    usize slot = mRecords.GetSize();
    bool isExhausted = false;
    for (usize i = 0; i < mRecords.GetSize() && slot == mRecords.GetSize(); ++i)
    {
        if (mRecords[i].IsUsed == false && mRecords[i].Generation != LAST_GENERATION)
        {
            slot = i;
        }
        isExhausted = isExhausted == true || mRecords[i].IsUsed == false;
    }
    if (slot == mRecords.GetSize())
    {
        return isExhausted == true ? Status::IdentityExhausted : Status::CapacityExceeded;
    }
    Record& record = mRecords[slot];
    Status status = uploadPalette(device, description.Palette, record.Palette);
    if (IsAccepted(status) == false)
    {
        return status;
    }
    record.IsUsed = true;
    record.IsOwned = true;
    record.HasHistory = description.PreviousPalette.IsEmpty() == false;
    record.MeshSlot = mesh.Slot;
    record.MeshGeneration = mesh.Generation;
    record.Influences = mesh.Influences;
    record.InfluenceBytes = mesh.InfluenceBytes;
    record.PaletteBytes = description.Palette.GetSize() * PALETTE_ENTRY_BYTES;
    record.Bounds = bounds;
    if (HasCompute() == true)
    {
        status = prepareOutput(device, mesh, record);
    }
    else if (record.HasHistory == true)
    {
        status = uploadPalette(device, description.PreviousPalette, record.PreviousPalette);
    }
    const uint64 generation = record.Generation;
    if (IsAccepted(status) == true)
    {
        status = GetStatus(device, slot, generation);
    }
    if (IsAccepted(status) == false)
    {
        Detach(device, slot);
        return status;
    }
    outIdentity = {slot, generation};
    return status;
}
Status SkinPoseTable::GetStatus(rhi::DeviceHandle device, usize slot, uint64 generation) noexcept
{
    if (IsOwned(slot, generation) == false)
    {
        return Status::InvalidHandle;
    }
    Record& record = mRecords[slot];
    if (record.Setup != Status::Pending)
    {
        return record.Setup;
    }
    Status status = rhi::GetStatus(device, record.Palette);
    if (status == Status::Ready && HasCompute() == true)
    {
        record.Setup = pollOutput(device, record);
        return record.Setup;
    }
    if (status == Status::Ready && record.HasHistory == true)
    {
        status = rhi::GetStatus(device, record.PreviousPalette);
    }
    if (status == Status::Ready && record.HasBindings == false)
    {
        StaticArray<rhi::RasterBindingResource, MOTION_BINDING_COUNT> resources{};
        resources[0].Binding = LUDUS_SKIN_INFLUENCE_BINDING;
        resources[0].Buffer = record.Influences;
        resources[0].Size = record.InfluenceBytes;
        resources[1].Binding = LUDUS_SKIN_PALETTE_BINDING;
        resources[1].Buffer = record.Palette;
        resources[1].Size = record.PaletteBytes;
        resources[2].Binding = LUDUS_SKIN_PREVIOUS_PALETTE_BINDING;
        // Without history the previous pose repeats the current one, which leaves the rigid and camera motion.
        resources[2].Buffer = record.HasHistory == true ? record.PreviousPalette : record.Palette;
        resources[2].Size = record.PaletteBytes;
        rhi::BindingLayoutHandle layout;
        status = GetMotionLayout(device, layout);
        if (status == Status::Ready)
        {
            status = rhi::CreateBindingSet(device,
                                           layout,
                                           {resources.GetData(), resources.GetSize()},
                                           record.MotionBindings);
        }
        record.HasBindings = IsAccepted(status);
    }
    if (status == Status::Ready)
    {
        status = rhi::GetStatus(device, record.MotionBindings);
    }
    record.Setup = status;
    return status;
}
bool SkinPoseTable::IsOwned(usize slot, uint64 generation) const noexcept
{
    return slot < mRecords.GetSize() && mRecords[slot].IsUsed == true && mRecords[slot].IsOwned == true &&
           mRecords[slot].Generation == generation;
}
bool SkinPoseTable::IsForMesh(usize slot, usize meshSlot, uint64 meshGeneration) const noexcept
{
    return mRecords[slot].MeshSlot == meshSlot && mRecords[slot].MeshGeneration == meshGeneration;
}
void SkinPoseTable::Retain(usize slot) noexcept
{
    ++mRecords[slot].References;
}
void SkinPoseTable::Unretain(rhi::DeviceHandle device, usize slot) noexcept
{
    --mRecords[slot].References;
    dropIfUnused(device, slot);
}
void SkinPoseTable::Detach(rhi::DeviceHandle device, usize slot) noexcept
{
    mRecords[slot].IsOwned = false;
    dropIfUnused(device, slot);
}
const math::Aabb3& SkinPoseTable::GetBounds(usize slot) const noexcept
{
    return mRecords[slot].Bounds;
}
bool SkinPoseTable::HasHistory(usize slot) const noexcept
{
    return mRecords[slot].HasHistory;
}
rhi::BufferHandle SkinPoseTable::GetPalette(usize slot, usize& outBytes) const noexcept
{
    outBytes = mRecords[slot].PaletteBytes;
    return mRecords[slot].Palette;
}
rhi::BindingSetHandle SkinPoseTable::GetMotionBindings(usize slot) const noexcept
{
    return mRecords[slot].MotionBindings;
}
void SkinPoseTable::Clear(rhi::DeviceHandle device) noexcept
{
    for (usize slot = 0; slot < mRecords.GetSize(); ++slot)
    {
        if (mRecords[slot].IsUsed == true)
        {
            mRecords[slot].IsOwned = false;
            mRecords[slot].References = 0;
            dropIfUnused(device, slot);
        }
    }
    static_cast<void>(rhi::Destroy(device, mPipeline));
    static_cast<void>(rhi::Destroy(device, mComputeLayout));
    static_cast<void>(rhi::Destroy(device, mKernel));
    mComputeStatus = Status::NotReady;
    mHasPipeline = false;
    if (mHasMotionLayout == true)
    {
        static_cast<void>(rhi::Destroy(device, mMotionLayout));
        mMotionLayout = {};
        mHasMotionLayout = false;
    }
}
void SkinPoseTable::dropIfUnused(rhi::DeviceHandle device, usize slot) noexcept
{
    Record& record = mRecords[slot];
    if (record.IsOwned == true || record.References != 0)
    {
        return;
    }
    if (record.VertexBytes != 0)
    {
        if (record.IsEncoded == false)
        {
            static_cast<void>(rhi::DiscardOrderedGraph(device, record.Graph));
        }
        static_cast<void>(rhi::Destroy(device, record.ComputeBindings));
        static_cast<void>(rhi::Destroy(device, record.Output));
    }
    static_cast<void>(rhi::Destroy(device, record.MotionBindings));
    static_cast<void>(rhi::Destroy(device, record.PreviousPalette));
    static_cast<void>(rhi::Destroy(device, record.Palette));
    const uint64 generation = record.Generation + 1;
    record = {};
    record.Generation = generation;
}
} // namespace ludus::graphics::renderer::internal
