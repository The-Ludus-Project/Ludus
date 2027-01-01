#include "internal/render_graph_ordered.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/rhi/device.h>

namespace ludus::graphics::renderer::internal
{
using namespace foundation;
namespace format = content::render_graph_format;
namespace
{
using Status = rhi::RasterStatus;
/// Bytes of one RGBA8 color texel and of one Depth32Float texel, the admitted attachment formats.
constexpr uint64 COLOR_TEXEL_BYTES = 4;
constexpr uint64 DEPTH_TEXEL_BYTES = 4;
/// Longest RHI pass name, rhi::GraphPassDescription::Name, excluding its terminating zero.
constexpr usize MAX_GRAPH_PASS_NAME_BYTES = 63;
/// The attachment write, the sampled source and the quad's vertex and index buffers of an upscale.
constexpr uint32 UPSCALE_USE_COUNT = 4;
/// Distinct imports one lowering can hold: every allocation, and per pass an instance table, a quad or meshes.
constexpr usize MAX_IMPORTS = 256;
/// Uniquely imported buffer of a lowering.
struct BufferImport final
{
    rhi::BufferHandle Buffer{};
    rhi::GraphVersion Version{};
    /// RHI resource index, in import order.
    uint32 Resource = 0;
};
/// One read-only buffer use a raster chain declares in every member.
struct BufferUse final
{
    rhi::BufferHandle Buffer{};
    rhi::GraphAccessMode Access = rhi::GraphAccessMode::Vertex;
    usize Size = 0;
};
/// Whether after loads the color and depth that before, its immediate predecessor, wrote on the same allocation.
bool IsChained(const OrderedPass& before, const OrderedPass& after) noexcept
{
    return before.IsUpscale == false && after.IsUpscale == false && before.Backing == after.Backing &&
           after.Attachment.ColorLoad == rhi::RasterLoad::Load && after.Attachment.DepthLoad == rhi::RasterLoad::Load;
}
/// Whether a store-then-load pair is one the RHI's R5 rule can merge, as far as the cooked actions show.
bool IsMergeCandidate(const OrderedPass& before, const OrderedPass& after) noexcept
{
    return IsChained(before, after) == true && before.Attachment.ColorStore == rhi::RasterStore::Store &&
           before.Attachment.DepthStore == rhi::RasterStore::Store &&
           after.Attachment.ColorStore == rhi::RasterStore::Store;
}
bool AreBuffersEqual(rhi::BufferHandle a, rhi::BufferHandle b) noexcept
{
    return a == b;
}
/// Append a use unless the chain already declares that buffer and access.
bool AddBufferUse(Array<BufferUse>& inoutUses, rhi::BufferHandle buffer, rhi::GraphAccessMode access, usize size)
{
    for (const BufferUse& use : inoutUses)
    {
        if (AreBuffersEqual(use.Buffer, buffer) == true && use.Access == access)
        {
            return true;
        }
    }
    return inoutUses.TryAdd({buffer, access, size});
}
/// Collect the read-only buffer uses of one raster pass's draws, in draw order.
bool CollectRasterUses(const OrderedViewDraws& view, Array<BufferUse>& inoutUses)
{
    if (view.Draws.IsEmpty() == true)
    {
        return true;
    }
    if (AddBufferUse(inoutUses,
                     view.Instances,
                     rhi::GraphAccessMode::Vertex,
                     view.InstanceCount * view.InstanceStride) == false)
    {
        return false;
    }
    for (const VisibilityDraw& draw : view.Draws)
    {
        if (AddBufferUse(inoutUses,
                         draw.Vertices,
                         rhi::GraphAccessMode::Vertex,
                         draw.VertexCount * view.VertexStride) == false ||
            AddBufferUse(inoutUses, draw.Indices, rhi::GraphAccessMode::Index, draw.IndexCount * sizeof(uint32)) ==
                false)
        {
            return false;
        }
    }
    return true;
}
/// First pass of the merge chain each cooked pass belongs to.
using PassChains = StaticArray<usize, format::MAX_PASSES>;
/// First pass of the raster chain each pass belongs to: a pass chained to its predecessor shares its chain.
void FindChains(BorrowedView<const OrderedPass> passes, PassChains& outChains) noexcept
{
    for (usize pass = 0; pass < passes.GetSize(); ++pass)
    {
        outChains[pass] = pass != 0 && IsChained(passes[pass - 1], passes[pass]) == true ? outChains[pass - 1] : pass;
    }
}
/// Read-only buffer uses of the chain starting at first: the union over its members, so that every member
/// declares the same read scope, as rhi::GraphCompileOptions::MergeRasterPasses requires.
bool CollectChainUses(BorrowedView<const OrderedPass> passes,
                      const PassChains& chains,
                      usize first,
                      Array<BufferUse>& outUses)
{
    Array<BufferUse> uses;
    for (usize pass = first; pass < passes.GetSize() && chains[pass] == first; ++pass)
    {
        if (CollectRasterUses(*passes[pass].ViewOrNull, uses) == false)
        {
            return false;
        }
    }
    outUses.Swap(uses);
    return true;
}
/// Count distinct buffers: they are imported once into the graph.
bool CountImports(BorrowedView<const OrderedPass> passes, Array<rhi::BufferHandle>& outBuffers)
{
    Array<rhi::BufferHandle> buffers;
    const auto add = [&buffers](rhi::BufferHandle buffer) noexcept {
        for (const rhi::BufferHandle known : buffers)
        {
            if (AreBuffersEqual(known, buffer) == true)
            {
                return true;
            }
        }
        return buffers.TryAdd(buffer);
    };
    for (const OrderedPass& pass : passes)
    {
        if (pass.IsUpscale == true)
        {
            if (add(pass.Upscale.Vertices) == false || add(pass.Upscale.Indices) == false)
            {
                return false;
            }
            continue;
        }
        const OrderedViewDraws& view = *pass.ViewOrNull;
        if (view.Draws.IsEmpty() == false && add(view.Instances) == false)
        {
            return false;
        }
        for (const VisibilityDraw& draw : view.Draws)
        {
            if (add(draw.Vertices) == false || add(draw.Indices) == false)
            {
                return false;
            }
        }
    }
    outBuffers.Swap(buffers);
    return true;
}
/// Distinct allocations, in order of first use (writes, then upscale sources).
uint32 CountBackings(BorrowedView<const OrderedPass> passes) noexcept
{
    uint32 count = 0;
    for (usize pass = 0; pass < passes.GetSize(); ++pass)
    {
        bool isKnown = false;
        for (usize earlier = 0; earlier < pass; ++earlier)
        {
            isKnown = isKnown == true || passes[earlier].Backing == passes[pass].Backing;
        }
        count += isKnown == true ? 0U : 1U;
    }
    return count;
}
/// Copy a cooked pass name into the RHI's shorter limit, cutting at a UTF-8 boundary.
void CopyGraphName(const char* name, StaticArray<char, MAX_GRAPH_PASS_NAME_BYTES + 1>& outName) noexcept
{
    constexpr uint8 CONTINUATION_MASK = 0xC0;
    constexpr uint8 CONTINUATION = 0x80;
    usize length = 0;
    while (length < MAX_GRAPH_PASS_NAME_BYTES && name[length] != '\0')
    {
        ++length;
    }
    if (name[length] != '\0')
    {
        while (length > 0 && (static_cast<uint8>(name[length]) & CONTINUATION_MASK) == CONTINUATION)
        {
            --length;
        }
    }
    for (usize i = 0; i < length; ++i)
    {
        outName[i] = name[i];
    }
    outName[length] = '\0';
}
/// Logical versions numbered as the plan dump numbers them: zero before the first write, one more per write.
struct VersionTable final
{
    StaticArray<uint32, format::MAX_RESOURCES> Versions{};
    /// Record the writes of a cooked operation.
    void Write(const format::Pass& operation) noexcept
    {
        if (operation.Color != format::ABSENT)
        {
            ++Versions[operation.Color];
        }
        if (operation.Depth != format::ABSENT)
        {
            ++Versions[operation.Depth];
        }
    }
};
} // namespace
void ExplainBoundaries(const OrderedLoweringInputs& inputs,
                       const StaticArray<uint32, format::MAX_PASSES>& groups,
                       RenderGraphExecutionReport& inoutReport) noexcept
{
    const BorrowedView<const OrderedPass> passes = inputs.Passes;
    // A pruned identity still writes a logical version in the cooked plan. Only physical adjacency
    // and the search for the operation that forced a boundary use retained ordinals.
    StaticArray<uint32, format::MAX_PASSES> sampledVersions{};
    StaticArray<uint32, format::MAX_PASSES> writtenVersions{};
    VersionTable table;
    for (usize cooked = 0; cooked < inputs.Plan.GetSize(); ++cooked)
    {
        const format::Pass& operation = inputs.Plan[cooked];
        if (operation.SourceColor != format::ABSENT)
        {
            sampledVersions[cooked] = table.Versions[operation.SourceColor];
        }
        table.Write(operation);
        writtenVersions[cooked] = table.Versions[operation.Color];
    }
    for (usize pass = 0; pass < passes.GetSize(); ++pass)
    {
        const OrderedPass& current = passes[pass];
        const uint32 cooked = current.Cooked;
        inoutReport.BoundaryOperation[cooked] = format::ABSENT;
        inoutReport.BoundaryResource[cooked] = format::ABSENT;
        inoutReport.BoundaryVersion[cooked] = format::ABSENT;
        if (groups[pass] != pass)
        {
            inoutReport.Boundaries[cooked] = RenderGraphPassBoundary::Merged;
            continue;
        }
        if (current.IsUpscale == true || current.Attachment.ColorLoad != rhi::RasterLoad::Load)
        {
            inoutReport.Boundaries[cooked] = RenderGraphPassBoundary::Cleared;
            continue;
        }
        usize writer = pass;
        for (usize earlier = 0; earlier < pass; ++earlier)
        {
            writer = passes[earlier].Backing == current.Backing ? earlier : writer;
        }
        if (writer == pass)
        {
            inoutReport.Boundaries[cooked] = RenderGraphPassBoundary::FirstUse;
            continue;
        }
        const uint32 color = inputs.Plan[cooked].Color;
        if (writer + 1 == pass)
        {
            const bool isCandidate = IsMergeCandidate(passes[writer], current);
            inoutReport.Boundaries[cooked] = isCandidate == true && inputs.ShouldMerge == false
                                                 ? RenderGraphPassBoundary::MergingDisabled
                                                 : RenderGraphPassBoundary::Incompatible;
            inoutReport.BoundaryOperation[cooked] = passes[writer].Cooked;
            inoutReport.BoundaryResource[cooked] = color;
            inoutReport.BoundaryVersion[cooked] = writtenVersions[passes[writer].Cooked];
            continue;
        }
        usize reader = pass;
        for (usize between = writer + 1; between < pass && reader == pass; ++between)
        {
            reader = passes[between].SourceBacking == current.Backing ? between : reader;
        }
        if (reader != pass)
        {
            const uint32 source = inputs.Plan[passes[reader].Cooked].SourceColor;
            inoutReport.Boundaries[cooked] = RenderGraphPassBoundary::InterveningRead;
            inoutReport.BoundaryOperation[cooked] = passes[reader].Cooked;
            inoutReport.BoundaryResource[cooked] = source;
            inoutReport.BoundaryVersion[cooked] = sampledVersions[passes[reader].Cooked];
            continue;
        }
        const usize other = writer + 1;
        const uint32 written = inputs.Plan[passes[other].Cooked].Color;
        inoutReport.Boundaries[cooked] = RenderGraphPassBoundary::InterveningOperation;
        inoutReport.BoundaryOperation[cooked] = passes[other].Cooked;
        inoutReport.BoundaryResource[cooked] = written;
        inoutReport.BoundaryVersion[cooked] = writtenVersions[passes[other].Cooked];
    }
}
namespace
{
/// Physical passes from the RHI raster groups, with their loads, stores, readers and planned traffic.
Status DescribePhysicalPasses(const OrderedLoweringInputs& inputs,
                              const StaticArray<uint32, format::MAX_PASSES>& groups,
                              RenderGraphExecutionReport& inoutReport) noexcept
{
    const BorrowedView<const OrderedPass> passes = inputs.Passes;
    uint32 count = 0;
    for (usize pass = 0; pass < passes.GetSize(); ++pass)
    {
        const OrderedPass& current = passes[pass];
        if (groups[pass] == pass)
        {
            RenderGraphPhysicalPass physical;
            physical.FirstPass = current.Cooked;
            physical.Backing = current.Backing;
            physical.ColorLoad = current.Attachment.ColorLoad;
            physical.DepthLoad = current.Attachment.DepthLoad;
            physical.IsUpscale = current.IsUpscale;
            inoutReport.PhysicalPasses[count++] = physical;
        }
        if (count == 0)
        {
            // The RHI opens a raster group at the first pass.
            return Status::InvalidState;
        }
        RenderGraphPhysicalPass& physical = inoutReport.PhysicalPasses[count - 1];
        physical.LastPass = current.Cooked;
        physical.ColorStore = current.Attachment.ColorStore;
        physical.DepthStore = current.Attachment.DepthStore;
        inoutReport.PhysicalPassOf[current.Cooked] = count - 1;
    }
    for (uint32 index = 0; index < count; ++index)
    {
        RenderGraphPhysicalPass& physical = inoutReport.PhysicalPasses[index];
        usize last = 0;
        for (usize pass = 0; pass < passes.GetSize(); ++pass)
        {
            last = passes[pass].Cooked == physical.LastPass ? pass : last;
        }
        bool isFinal = true;
        for (usize later = last + 1; later < passes.GetSize(); ++later)
        {
            if (passes[later].SourceBacking == physical.Backing && physical.SampledBy == format::ABSENT &&
                isFinal == true)
            {
                physical.SampledBy = passes[later].Cooked;
            }
            isFinal = isFinal == true && passes[later].Backing != physical.Backing;
        }
        bool isExported = false;
        for (usize resource = 0; resource < inputs.Resources.GetSize(); ++resource)
        {
            isExported = isExported == true || (inputs.Resources[resource].Backing == physical.Backing &&
                                                inputs.Resources[resource].IsExported == 1);
        }
        physical.IsExported = isFinal == true && isExported == true;
        rhi::TextureDescription texture;
        const Status described = rhi::GetTextureDescription(inputs.Device, inputs.Textures[physical.Backing], texture);
        if (described != Status::Ready)
        {
            return described;
        }
        const uint64 texels = uint64{texture.Width} * texture.Height;
        const uint64 colorBytes = texels * COLOR_TEXEL_BYTES;
        const uint64 depthBytes = physical.IsUpscale == true ? 0 : texels * DEPTH_TEXEL_BYTES;
        inoutReport.PlannedLoadBytes += (physical.ColorLoad == rhi::RasterLoad::Load ? colorBytes : 0) +
                                        (physical.DepthLoad == rhi::RasterLoad::Load ? depthBytes : 0);
        inoutReport.PlannedStoreBytes += (physical.ColorStore == rhi::RasterStore::Store ? colorBytes : 0) +
                                         (physical.DepthStore == rhi::RasterStore::Store ? depthBytes : 0);
    }
    for (const OrderedPass& pass : passes)
    {
        if (pass.IsUpscale == true)
        {
            rhi::TextureDescription source;
            const Status described =
                rhi::GetTextureDescription(inputs.Device, inputs.Textures[pass.SourceBacking], source);
            if (described != Status::Ready)
            {
                return described;
            }
            inoutReport.PlannedSampledBytes += uint64{source.Width} * source.Height * COLOR_TEXEL_BYTES;
        }
    }
    inoutReport.RasterPasses = count;
    return Status::Ready;
}
/// Graph state of one lowering in setup: imports, current allocation versions and the RHI resource order.
class GraphBuilder final
{
public:
    GraphBuilder(const OrderedLoweringInputs& inputs, rhi::OrderedGraph graph) noexcept : mInputs(inputs), mGraph(graph)
    {
        for (usize i = 0; i < format::MAX_RESOURCES; ++i)
        {
            mBackingResources[i] = format::ABSENT;
        }
    }
    /// Import an allocation at its first use; exports end ready for sampling, others as attachments.
    Status ImportBacking(uint32 backing) noexcept
    {
        if (mBackingResources[backing] != format::ABSENT)
        {
            return Status::Ready;
        }
        bool isExported = false;
        for (usize resource = 0; resource < mInputs.Resources.GetSize(); ++resource)
        {
            isExported = isExported == true || (mInputs.Resources[resource].Backing == backing &&
                                                mInputs.Resources[resource].IsExported == 1);
        }
        rhi::RasterTextureState state;
        Status status = rhi::GetTextureState(mInputs.Device, mInputs.Textures[backing], state);
        if (status == Status::Ready)
        {
            status = rhi::ImportGraphTexture(mInputs.Device,
                                             mGraph,
                                             mInputs.Textures[backing],
                                             state,
                                             isExported == true ? rhi::RasterTextureUse::SampledFragment
                                                                : rhi::RasterTextureUse::ColorAttachment,
                                             mVersions[backing]);
        }
        if (status == Status::Ready)
        {
            mBackingResources[backing] = mResourceCount++;
            mIsExported[backing] = isExported;
        }
        return status;
    }
    /// Version of an imported buffer, importing it on first use.
    Status ImportBuffer(rhi::BufferHandle buffer, rhi::GraphVersion& outVersion) noexcept
    {
        for (const BufferImport& known : mBuffers)
        {
            if (AreBuffersEqual(known.Buffer, buffer) == true)
            {
                outVersion = known.Version;
                return Status::Ready;
            }
        }
        if (mBuffers.GetSize() >= MAX_IMPORTS)
        {
            return Status::CapacityExceeded;
        }
        rhi::GraphVersion version;
        const Status status = rhi::ImportGraphBuffer(mInputs.Device, mGraph, buffer, version);
        if (status != Status::Ready)
        {
            return status;
        }
        if (mBuffers.TryAdd({buffer, version, mResourceCount}) == false)
        {
            return Status::OutOfMemory;
        }
        ++mResourceCount;
        outVersion = version;
        return Status::Ready;
    }
    /// Reserve the next version of an allocation for a pass writing it.
    Status Advance(uint32 backing, rhi::GraphVersion& outWritten) noexcept
    {
        return rhi::NextGraphVersion(mInputs.Device, mGraph, mVersions[backing], outWritten);
    }
    void Commit(uint32 backing, rhi::GraphVersion written) noexcept
    {
        mVersions[backing] = written;
    }
    [[nodiscard]] LUDUS_INLINE rhi::GraphVersion GetVersion(uint32 backing) const noexcept
    {
        return mVersions[backing];
    }
    [[nodiscard]] LUDUS_INLINE uint32 GetResource(uint32 backing) const noexcept
    {
        return mBackingResources[backing];
    }
    /// Export the final version of every exported allocation, once each.
    Status AddRoots() noexcept
    {
        for (usize backing = 0; backing < format::MAX_RESOURCES; ++backing)
        {
            if (mBackingResources[backing] != format::ABSENT && mIsExported[backing] == true)
            {
                const Status status =
                    rhi::AddGraphRoot(mInputs.Device, mGraph, mVersions[backing], rhi::GraphRoot::Export);
                if (status != Status::Ready)
                {
                    return status;
                }
            }
        }
        return Status::Ready;
    }

private:
    const OrderedLoweringInputs& mInputs;
    rhi::OrderedGraph mGraph;
    StaticArray<rhi::GraphVersion, format::MAX_RESOURCES> mVersions{};
    StaticArray<uint32, format::MAX_RESOURCES> mBackingResources{};
    StaticArray<bool, format::MAX_RESOURCES> mIsExported{};
    Array<BufferImport> mBuffers;
    uint32 mResourceCount = 0;
};
/// Add one raster pass declaring its chain's read scope.
Status AddRasterPass(GraphBuilder& inoutBuilder,
                     const OrderedLoweringInputs& inputs,
                     rhi::OrderedGraph graph,
                     const OrderedPass& pass,
                     const Array<BufferUse>& chainUses) noexcept
{
    constexpr usize STREAM_COUNT = 2;
    const OrderedViewDraws& view = *pass.ViewOrNull;
    rhi::TextureDescription texture;
    Status status = rhi::GetTextureDescription(inputs.Device, pass.Texture, texture);
    if (status != Status::Ready)
    {
        return status;
    }
    // The same target admission as Renderer::DrawView: an offscreen RGBA8 attachment.
    if (texture.Attachment == false || texture.Format != rhi::RasterFormat::Rgba8Unorm)
    {
        return Status::Unsupported;
    }
    rhi::GraphVersion written;
    status = inoutBuilder.Advance(pass.Backing, written);
    if (status != Status::Ready)
    {
        return status;
    }
    Array<rhi::GraphUse> uses;
    Array<rhi::RasterDraw> draws;
    Array<StaticArray<rhi::RasterVertexSlice, STREAM_COUNT>> slices;
    if (uses.TryEnsureCapacity(chainUses.GetSize() + 1) == false || draws.TryResize(view.Draws.GetSize()) == false ||
        slices.TryResize(view.Draws.GetSize()) == false)
    {
        return Status::OutOfMemory;
    }
    // A Load attachment adds this pass's draws to the version its predecessor wrote.
    const bool isLoaded = pass.Attachment.ColorLoad == rhi::RasterLoad::Load;
    if (uses.TryAdd(
            {written, isLoaded == true ? rhi::GraphAccessMode::ColorReadWrite : rhi::GraphAccessMode::ColorWrite}) ==
        false)
    {
        return Status::OutOfMemory;
    }
    for (const BufferUse& use : chainUses)
    {
        rhi::GraphVersion version;
        status = inoutBuilder.ImportBuffer(use.Buffer, version);
        if (status != Status::Ready)
        {
            return status;
        }
        if (uses.TryAdd({version, use.Access, 0, use.Size}) == false)
        {
            return Status::OutOfMemory;
        }
    }
    for (usize index = 0; index < view.Draws.GetSize(); ++index)
    {
        const VisibilityDraw& packet = view.Draws[index];
        slices[index][0] = {packet.Vertices, 0, packet.VertexCount * view.VertexStride};
        slices[index][1] = {view.Instances,
                            packet.FirstInstance * view.InstanceStride,
                            packet.InstanceCount * view.InstanceStride};
        draws[index] = {view.Pipeline,
                        view.Bindings,
                        {slices[index].GetData(), slices[index].GetSize()},
                        packet.Indices,
                        0,
                        packet.IndexCount,
                        packet.VertexCount,
                        packet.InstanceCount};
    }
    StaticArray<char, MAX_GRAPH_PASS_NAME_BYTES + 1> name{};
    CopyGraphName(pass.Name, name);
    rhi::GraphPassDescription description;
    description.Name = name.GetData();
    description.Attachment = pass.Attachment;
    description.Attachment.Color = pass.Texture;
    description.Attachment.ClearDepth = view.ClearDepth;
    description.Uses = uses.GetData();
    description.UseCount = uses.GetSize();
    description.Draws = draws.GetData();
    description.DrawCount = draws.GetSize();
    status = rhi::AddGraphPass(inputs.Device, graph, description);
    if (status == Status::Ready)
    {
        inoutBuilder.Commit(pass.Backing, written);
    }
    return status;
}
/// Add one bilinear upscale sampling the current version of its source allocation.
Status AddUpscalePass(GraphBuilder& inoutBuilder,
                      const OrderedLoweringInputs& inputs,
                      rhi::OrderedGraph graph,
                      const OrderedPass& pass) noexcept
{
    rhi::GraphVersion written;
    Status status = inoutBuilder.Advance(pass.Backing, written);
    if (status != Status::Ready)
    {
        return status;
    }
    rhi::GraphVersion vertices;
    rhi::GraphVersion indices;
    status = inoutBuilder.ImportBuffer(pass.Upscale.Vertices, vertices);
    if (status == Status::Ready)
    {
        status = inoutBuilder.ImportBuffer(pass.Upscale.Indices, indices);
    }
    if (status != Status::Ready)
    {
        return status;
    }
    const usize indexBytes = usize{pass.Upscale.IndexCount} * sizeof(uint32);
    const StaticArray<rhi::GraphUse, UPSCALE_USE_COUNT> uses{
        {{written, rhi::GraphAccessMode::ColorWrite},
         {inoutBuilder.GetVersion(pass.SourceBacking),
          rhi::GraphAccessMode::Sampled,
          0,
          0,
          rhi::RasterVisibility::Both},
         {vertices, rhi::GraphAccessMode::Vertex, 0, pass.Upscale.VertexBytes},
         {indices, rhi::GraphAccessMode::Index, 0, indexBytes}}};
    const StaticArray<rhi::RasterVertexSlice, 1> slices{{{pass.Upscale.Vertices, 0, pass.Upscale.VertexBytes}}};
    const rhi::RasterDraw draw{pass.Upscale.Pipeline,
                               pass.Upscale.Bindings,
                               {slices.GetData(), slices.GetSize()},
                               pass.Upscale.Indices,
                               0,
                               pass.Upscale.IndexCount,
                               pass.Upscale.VertexCount,
                               1};
    StaticArray<char, MAX_GRAPH_PASS_NAME_BYTES + 1> name{};
    CopyGraphName(pass.Name, name);
    rhi::GraphPassDescription description;
    description.Name = name.GetData();
    description.Attachment = pass.Attachment;
    description.Attachment.Color = pass.Texture;
    description.Uses = uses.GetData();
    description.UseCount = uses.GetSize();
    description.Draws = &draw;
    description.DrawCount = 1;
    status = rhi::AddGraphPass(inputs.Device, graph, description);
    if (status == Status::Ready)
    {
        inoutBuilder.Commit(pass.Backing, written);
    }
    return status;
}
} // namespace
Status MeasureOrderedGraph(const OrderedLoweringInputs& inputs,
                           RenderGraphExecutionReport& inoutReport,
                           uint32& outUseCount) noexcept
{
    const BorrowedView<const OrderedPass> passes = inputs.Passes;
    PassChains chains{};
    FindChains(passes, chains);
    uint32 draws = 0;
    uint32 uses = 0;
    for (usize pass = 0; pass < passes.GetSize(); ++pass)
    {
        if (passes[pass].IsUpscale == true)
        {
            ++draws;
            uses = uses > UPSCALE_USE_COUNT ? uses : UPSCALE_USE_COUNT;
            continue;
        }
        draws += static_cast<uint32>(passes[pass].ViewOrNull->Draws.GetSize());
        Array<BufferUse> chainUses;
        if (CollectChainUses(passes, chains, chains[pass], chainUses) == false)
        {
            return Status::OutOfMemory;
        }
        const uint32 count = static_cast<uint32>(chainUses.GetSize()) + 1;
        uses = uses > count ? uses : count;
    }
    Array<rhi::BufferHandle> buffers;
    if (CountImports(passes, buffers) == false)
    {
        return Status::OutOfMemory;
    }
    inoutReport.DrawCount = draws;
    inoutReport.ResourceCount = CountBackings(passes) + static_cast<uint32>(buffers.GetSize());
    outUseCount = uses;
    return Status::Ready;
}
Status LowerOrderedGraph(const OrderedLoweringInputs& inputs,
                         RenderGraphExecutionReport& inoutReport,
                         rhi::OrderedGraph& outGraph) noexcept
{
    const BorrowedView<const OrderedPass> passes = inputs.Passes;
    PassChains chains{};
    FindChains(passes, chains);
    rhi::OrderedGraph graph;
    Status status = rhi::CreateOrderedGraph(inputs.Device, graph);
    if (status != Status::Ready)
    {
        return status;
    }
    GraphBuilder builder(inputs, graph);
    usize failed = passes.GetSize();
    for (usize pass = 0; pass < passes.GetSize() && status == Status::Ready; ++pass)
    {
        const OrderedPass& current = passes[pass];
        failed = pass;
        status = builder.ImportBacking(current.Backing);
        if (status == Status::Ready && current.IsUpscale == true)
        {
            status = builder.ImportBacking(current.SourceBacking);
        }
        if (status != Status::Ready)
        {
            break;
        }
        if (current.IsUpscale == true)
        {
            status = AddUpscalePass(builder, inputs, graph, current);
            continue;
        }
        Array<BufferUse> chainUses;
        status =
            CollectChainUses(passes, chains, chains[pass], chainUses) == true ? Status::Ready : Status::OutOfMemory;
        if (status == Status::Ready)
        {
            status = AddRasterPass(builder, inputs, graph, current, chainUses);
        }
    }
    if (status == Status::Ready)
    {
        failed = passes.GetSize();
        status = builder.AddRoots();
    }
    rhi::GraphReport compiled;
    if (status == Status::Ready)
    {
        // Keep unexported writes too: the direct path records every authored pass.
        rhi::GraphCompileOptions options;
        options.CullPasses = false;
        options.MergeRasterPasses = inputs.ShouldMerge;
        status = rhi::CompileOrderedGraph(inputs.Device, graph, compiled, options);
        failed = compiled.ErrorPass < passes.GetSize() ? compiled.ErrorPass : failed;
    }
    // RHI pass ordinals are lowering positions; RasterGroup names the first member's ordinal.
    StaticArray<uint32, format::MAX_PASSES> groups{};
    for (usize pass = 0; pass < passes.GetSize() && status == Status::Ready; ++pass)
    {
        rhi::GraphPassDiagnostic diagnostic;
        status = rhi::GetGraphPassDiagnostic(inputs.Device, graph, static_cast<uint32>(pass), diagnostic);
        groups[pass] = diagnostic.RasterGroup;
    }
    StaticArray<rhi::GraphResourceDiagnostic, format::MAX_RESOURCES> lifetimes{};
    for (usize backing = 0; backing < inputs.Resources.GetSize() && status == Status::Ready; ++backing)
    {
        if (builder.GetResource(static_cast<uint32>(backing)) != format::ABSENT)
        {
            status = rhi::GetGraphResourceDiagnostic(inputs.Device,
                                                     graph,
                                                     builder.GetResource(static_cast<uint32>(backing)),
                                                     lifetimes[backing]);
        }
    }
    if (status == Status::Ready)
    {
        status = DescribePhysicalPasses(inputs, groups, inoutReport);
    }
    if (status != Status::Ready)
    {
        if (failed < passes.GetSize())
        {
            inoutReport.FailedPass = passes[failed].Cooked;
        }
        static_cast<void>(rhi::DiscardOrderedGraph(inputs.Device, graph));
        return status;
    }
    inoutReport.MergedPasses = compiled.MergedPasses;
    inoutReport.DependencyCount = compiled.DependencyCount;
    for (usize pass = 0; pass < passes.GetSize(); ++pass)
    {
        inoutReport.GraphPasses[passes[pass].Cooked] = static_cast<uint32>(pass);
    }
    ExplainBoundaries(inputs, groups, inoutReport);
    // Map RHI pass ordinals of each physical lifetime back to cooked serial operations.
    const auto findCookedPass = [&passes](uint32 ordinal) noexcept {
        return ordinal == rhi::GRAPH_EXTERNAL_INDEX || ordinal >= passes.GetSize() ? format::ABSENT
                                                                                   : passes[ordinal].Cooked;
    };
    for (usize resource = 0; resource < inputs.Resources.GetSize(); ++resource)
    {
        const uint32 backing = inputs.Resources[resource].Backing;
        const uint32 index = builder.GetResource(backing);
        if (inputs.Resources[resource].IsSurface == 0 && index != format::ABSENT)
        {
            inoutReport.GraphResources[resource] = index;
            inoutReport.FirstPass[resource] = findCookedPass(lifetimes[backing].FirstUse);
            inoutReport.LastPass[resource] = findCookedPass(lifetimes[backing].LastUse);
        }
    }
    outGraph = graph;
    return Status::Ready;
}
} // namespace ludus::graphics::renderer::internal
