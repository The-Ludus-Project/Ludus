#include <ludus/graphics/terrain/terrain_static_renderer.h>

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include "internal/terrain_device_status.h"

// Grouped draw preparation for the static terrain renderer (docs/modules/graphics/terrain.md#group-draws-by-page-and-
// palette). Patches of one page and palette share every binding, so only their index range and first vertex differ.
// Devices with indirect draw offsets keep those two numbers in a command buffer and draw a group as consecutive
// commands. The others, WebGL 2 today, copy the group's index lists into one page-relative list.
namespace ludus::graphics::terrain
{
using namespace foundation;
using internal::GetBytes;
using internal::IsAccepted;
using internal::ToTerrainStatus;
namespace
{
constexpr usize INDICES_PER_TRIANGLE = 3;
/// Densest patch, in indices, that merges into its group. On the calibration host, copying, uploading and validating
/// one index costs about 5 ns and one more draw about 1.5 us, so the two break even near 300 indices. Every separate
/// draw covers more indices than this, which bounds the draws of a cut by its groups and triangles, not its patches.
constexpr uint32 MAX_MERGED_PATCH_INDICES = 256;

/// Give the scratch at least @p size elements. Keeping a larger one avoids refilling it for every view.
template <typename ElementType>
[[nodiscard]] bool TryReserve(Array<ElementType>& inoutScratch, usize size) noexcept
{
    return inoutScratch.GetSize() >= size || inoutScratch.TryResize(size) == true;
}

/// Clear the per-group counters.
[[nodiscard]] bool TryResetCounters(Array<usize>& inoutNext, usize groups) noexcept
{
    if (TryReserve(inoutNext, groups) == false)
    {
        return false;
    }
    for (usize group = 0; group < groups; ++group)
    {
        inoutNext[group] = 0;
    }
    return true;
}
} // namespace

usize TerrainStaticRenderer::getCutSize(const Revision& revision) noexcept
{
    return revision.Detail.GetIndices().IsEmpty() == false ? revision.Detail.GetDraws().GetSize()
                                                           : revision.Draws.GetSize();
}

TerrainLodDraw TerrainStaticRenderer::getCutPatch(const Revision& revision, usize index) noexcept
{
    if (revision.Detail.GetIndices().IsEmpty() == false)
    {
        return revision.Detail.GetDraws()[index];
    }
    return { .Patch = index, .FirstIndex = 0, .IndexCount = revision.IndexCount };
}

void TerrainStaticRenderer::destroyCut(rhi::DeviceHandle device, DrawCut& inoutCut) noexcept
{
    internal::DestroyHandle(device, inoutCut.Buffer);
    // Keep the packet storage for the next view.
    inoutCut.Packets.Clear();
    inoutCut.Bytes = 0;
    inoutCut.Patches = 0;
    inoutCut.Triangles = 0;
}

TerrainRenderStatus TerrainStaticRenderer::buildCut(rhi::DeviceHandle device,
                                                    const Revision& revision,
                                                    uint32 maximumCommands,
                                                    DrawScratch& inoutScratch,
                                                    DrawCut& inoutCut) noexcept
{
    destroyCut(device, inoutCut);
    const bool hasCommands = maximumCommands != 0;
    const TerrainRenderStatus built = hasCommands == true
                                          ? buildCommands(revision, maximumCommands, inoutScratch, inoutCut)
                                          : buildMergedIndices(revision, inoutScratch, inoutCut);
    if (built != TerrainRenderStatus::Success)
    {
        destroyCut(device, inoutCut);
        return built;
    }
    inoutCut.Patches = getCutSize(revision);
    if (inoutCut.Bytes == 0)
    {
        return TerrainRenderStatus::Success;
    }
    const void* source = hasCommands == true ? static_cast<const void*>(inoutScratch.Commands.GetData())
                                             : static_cast<const void*>(inoutScratch.Indices.GetData());
    const rhi::RasterStatus status = rhi::CreateBuffer(
        device,
        {hasCommands == true ? rhi::BufferRole::StorageIndirect : rhi::BufferRole::Index32, inoutCut.Bytes},
        GetBytes(source, inoutCut.Bytes),
        inoutCut.Buffer);
    if (IsAccepted(status) == false)
    {
        destroyCut(device, inoutCut);
        return ToTerrainStatus(status);
    }
    return TerrainRenderStatus::Success;
}

TerrainRenderStatus TerrainStaticRenderer::buildCommands(const Revision& revision,
                                                         uint32 maximumCommands,
                                                         DrawScratch& inoutScratch,
                                                         DrawCut& inoutCut) noexcept
{
    const usize patches = getCutSize(revision);
    const usize groups = revision.Groups.GetSize();
    if (TryResetCounters(inoutScratch.Next, groups) == false || TryReserve(inoutScratch.Commands, patches) == false)
    {
        return TerrainRenderStatus::AllocationFailed;
    }
    for (usize index = 0; index < patches; ++index)
    {
        ++inoutScratch.Next[revision.Draws[getCutPatch(revision, index).Patch].Group];
    }
    // Lay the groups out one after another and split each at the device's command limit.
    usize first = 0;
    for (usize group = 0; group < groups; ++group)
    {
        const usize count = inoutScratch.Next[group];
        inoutScratch.Next[group] = first;
        for (usize offset = 0; offset < count; offset += maximumCommands)
        {
            const DrawPacket packet
            {
                .Group = static_cast<uint32>(group),
                .VertexCount = revision.PageVertexCount,
                .IndexCount = revision.PatternIndexCount,
                .CommandOffset = (first + offset) * sizeof(rhi::IndexedIndirectArguments),
                .CommandCount = static_cast<uint32>(math::Min(count - offset, static_cast<usize>(maximumCommands))),
            };
            if (inoutCut.Packets.TryAdd(packet) == false)
            {
                return TerrainRenderStatus::AllocationFailed;
            }
        }
        first += count;
    }
    for (usize index = 0; index < patches; ++index)
    {
        const TerrainLodDraw selected = getCutPatch(revision, index);
        const PatchDraw& patch = revision.Draws[selected.Patch];
        usize& next = inoutScratch.Next[patch.Group];
        inoutScratch.Commands[next] =
        {
            .IndexCount = selected.IndexCount,
            .InstanceCount = 1,
            .FirstIndex = static_cast<uint32>(selected.FirstIndex),
            .BaseVertex = static_cast<int32>(patch.FirstVertex),
            .FirstInstance = 0,
        };
        ++next;
        inoutCut.Triangles += selected.IndexCount / INDICES_PER_TRIANGLE;
    }
    inoutCut.Bytes = patches * sizeof(rhi::IndexedIndirectArguments);
    return TerrainRenderStatus::Success;
}

TerrainRenderStatus TerrainStaticRenderer::buildMergedIndices(const Revision& revision,
                                                              DrawScratch& inoutScratch,
                                                              DrawCut& inoutCut) noexcept
{
    const usize patches = getCutSize(revision);
    const usize groups = revision.Groups.GetSize();
    if (TryResetCounters(inoutScratch.Next, groups) == false)
    {
        return TerrainRenderStatus::AllocationFailed;
    }
    for (usize index = 0; index < patches; ++index)
    {
        const TerrainLodDraw selected = getCutPatch(revision, index);
        const PatchDraw& patch = revision.Draws[selected.Patch];
        inoutCut.Triangles += selected.IndexCount / INDICES_PER_TRIANGLE;
        if (selected.IndexCount <= MAX_MERGED_PATCH_INDICES)
        {
            inoutScratch.Next[patch.Group] += selected.IndexCount;
            continue;
        }
        const DrawPacket packet
        {
            .Group = patch.Group,
            .FirstVertex = patch.FirstVertex,
            .VertexCount = revision.VertexCount,
            .IndexOffset = selected.FirstIndex * sizeof(uint16),
            .IndexCount = selected.IndexCount,
        };
        if (inoutCut.Packets.TryAdd(packet) == false)
        {
            return TerrainRenderStatus::AllocationFailed;
        }
    }
    usize first = 0;
    for (usize group = 0; group < groups; ++group)
    {
        const usize count = inoutScratch.Next[group];
        inoutScratch.Next[group] = first;
        if (count == 0)
        {
            continue;
        }
        const DrawPacket packet
        {
            .Group = static_cast<uint32>(group),
            .VertexCount = revision.PageVertexCount,
            .IndexOffset = first * sizeof(uint32),
            .IndexCount = static_cast<uint32>(count),
            .IsMerged = true,
        };
        if (count > ~uint32{0} || inoutCut.Packets.TryAdd(packet) == false)
        {
            return count > ~uint32{0} ? TerrainRenderStatus::CapacityExceeded : TerrainRenderStatus::AllocationFailed;
        }
        first += count;
    }
    if (TryReserve(inoutScratch.Indices, first) == false)
    {
        return TerrainRenderStatus::AllocationFailed;
    }
    const BorrowedView<const uint16> patterns =
        revision.Detail.GetIndices().IsEmpty() == false ? revision.Detail.GetIndices() : revision.FixedIndices.AsView();
    for (usize index = 0; index < patches; ++index)
    {
        const TerrainLodDraw selected = getCutPatch(revision, index);
        if (selected.IndexCount > MAX_MERGED_PATCH_INDICES)
        {
            continue;
        }
        const PatchDraw& patch = revision.Draws[selected.Patch];
        const uint16* source = patterns.GetDataOrNull() + selected.FirstIndex;
        uint32* destination = inoutScratch.Indices.GetData() + inoutScratch.Next[patch.Group];
        for (usize i = 0; i < selected.IndexCount; ++i)
        {
            destination[i] = patch.FirstVertex + source[i];
        }
        inoutScratch.Next[patch.Group] += selected.IndexCount;
    }
    inoutCut.Bytes = first * sizeof(uint32);
    return TerrainRenderStatus::Success;
}
} // namespace ludus::graphics::terrain
