#include "internal/mesh_changes.h"

#include <ludus/foundation/math/queries.hpp>

#include "internal/mesh_upload.h"

#include <atomic>

namespace ludus::graphics::renderer
{
namespace
{
std::atomic<foundation::uint64> gNextMeshIdentity{1};
} // namespace

foundation::uint64 MakeRenderGraphMeshIdentity() noexcept
{
    return gNextMeshIdentity.fetch_add(1, std::memory_order_relaxed);
}
} // namespace ludus::graphics::renderer

namespace ludus::graphics::renderer::internal
{
bool CanUpdateFrom(const RenderGraphMeshContent& content, uint64 revision) noexcept
{
    return content.Identity != 0 && content.BaseRevision <= revision && revision <= content.Revision &&
           content.Vertices.IsValid() == true && content.Indices.IsValid() == true;
}

bool TryFindChangedRuns(BorrowedView<const RenderGraphMeshRange> ranges,
                        // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a revision, then two lengths.
                        uint64 revision,
                        usize count,
                        usize blockSize,
                        Array<IndexRange>& outRuns) noexcept
{
    Array<bool> isChanged;
    if (isChanged.TryResize((count + blockSize - 1) / blockSize, false) == false)
    {
        return false;
    }
    for (const RenderGraphMeshRange& range : ranges)
    {
        if (range.Revision <= revision || range.Count == 0)
        {
            continue;
        }
        const usize end = usize{range.First} + range.Count;
        // A later change can have removed the end of an earlier one.
        for (usize first = range.First / blockSize * blockSize; first < math::Min(end, count); first += blockSize)
        {
            isChanged[first / blockSize] = true;
        }
    }
    outRuns.Clear();
    for (usize block = 0; block < isChanged.GetSize(); ++block)
    {
        if (isChanged[block] == false)
        {
            continue;
        }
        const uint32 first = static_cast<uint32>(block * blockSize);
        const uint32 end = static_cast<uint32>(math::Min((block + 1) * blockSize, count));
        if (outRuns.IsEmpty() == false && outRuns[outRuns.GetSize() - 1].End == first)
        {
            outRuns[outRuns.GetSize() - 1].End = end;
        }
        else if (outRuns.TryAdd({first, end}) == false)
        {
            return false;
        }
    }
    return true;
}

math::Aabb3
ComputeKeptBounds(const RenderGraphMesh& mesh, const KeptMeshBounds* previousOrNull, KeptMeshBounds& outKept) noexcept
{
    const MeshDescription& geometry = mesh.Geometry;
    const RenderGraphMeshContent& content = mesh.Content;
    const auto isFinite = [&](IndexRange run) noexcept -> bool {
        for (usize vertex = run.First; vertex < run.End; ++vertex)
        {
            if (math::IsFinite(geometry.Positions[vertex]) == false)
            {
                return false;
            }
        }
        return true;
    };
    outKept = {};
    const IndexRange all{0, static_cast<uint32>(geometry.VertexCount)};
    const usize blockCount = (geometry.VertexCount + VERTICES_PER_BLOCK - 1) / VERTICES_PER_BLOCK;
    if (content.Identity == 0 || outKept.Blocks.TryResize(blockCount) == false)
    {
        return isFinite(all) == true ? ComputePositionBounds(geometry.Positions, all) : math::EmptyAabb3();
    }
    Array<IndexRange> runs;
    const bool canUpdate = previousOrNull != nullptr && previousOrNull->Identity == content.Identity &&
                           CanUpdateFrom(content, previousOrNull->Revision) == true &&
                           previousOrNull->Blocks.GetSize() <= blockCount &&
                           TryFindChangedRuns(content.Vertices,
                                              previousOrNull->Revision,
                                              geometry.VertexCount,
                                              VERTICES_PER_BLOCK,
                                              runs) == true;
    if (canUpdate == true)
    {
        for (usize block = 0; block < previousOrNull->Blocks.GetSize(); ++block)
        {
            outKept.Blocks[block] = previousOrNull->Blocks[block];
        }
    }
    const IndexRange* begin = canUpdate == true ? runs.GetData() : &all;
    const usize runCount = canUpdate == true ? runs.GetSize() : 1;
    for (const IndexRange& run : BorrowedView<const IndexRange>{begin, runCount})
    {
        if (isFinite(run) == false)
        {
            outKept = {};
            return math::EmptyAabb3();
        }
        for (uint32 first = run.First; first < run.End; first += VERTICES_PER_BLOCK)
        {
            const uint32 end = math::Min(first + static_cast<uint32>(VERTICES_PER_BLOCK), run.End);
            outKept.Blocks[first / VERTICES_PER_BLOCK] = ComputePositionBounds(geometry.Positions, {first, end});
        }
    }
    math::Aabb3 bounds = math::EmptyAabb3();
    for (const math::Aabb3& block : outKept.Blocks)
    {
        bounds = math::Merge(bounds, block);
    }
    outKept.Identity = content.Identity;
    outKept.Revision = content.Revision;
    return bounds;
}
} // namespace ludus::graphics::renderer::internal
