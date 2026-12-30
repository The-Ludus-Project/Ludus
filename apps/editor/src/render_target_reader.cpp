#include "internal/render_target_reader.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/profiling/profiling.hpp>
#include <ludus/graphics/rhi/graph.h>

#include "editor_texture_depth_pack.h"
#include "editor_texture_depth_pack_slots.h"

#include <cstring>

namespace ludus::editor
{
using namespace foundation;
namespace rhi = graphics::rhi;
namespace shaders = ludus::shaders;
namespace
{
/// One fullscreen triangle: clip positions (-1,-1), (3,-1) and (-1,3) cover the attachment.
constexpr usize VERTEX_COUNT = 3;
constexpr usize STREAM_COUNT = 1;
constexpr usize ATTRIBUTE_COUNT = 1;
constexpr float32 FULLSCREEN_EXTENT = 3.0F;
constexpr usize PACKED_TEXEL_BYTES = 4;
/// Uses of the packing pass: its vertices, indices, sampled source and written snapshot.
constexpr usize PACKING_USE_COUNT = 4;
/// The LUSL compiler assigns the pack shader's slot and input location in declaration order
/// (apps/editor/shaders/texture_depth_pack.lusl); the host binds by the generated names.
namespace depth_pack = shaders::editor_texture_depth_pack;

/// Destroying a never-created (default) handle is a rejected no-op, so release needs no tracking.
template <typename Handle>
void DestroyHandle(rhi::DeviceHandle device, Handle& inoutHandle) noexcept
{
    static_cast<void>(rhi::Destroy(device, inoutHandle));
    inoutHandle = {};
}
} // namespace

RenderTargetReader::~RenderTargetReader()
{
    Release();
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters) — width and height of one subresource.
RenderTargetReadStatus RenderTargetReader::Begin(rhi::DeviceHandle device,
                                                 rhi::SurfaceHandle surface,
                                                 rhi::TextureHandle texture,
                                                 rhi::TextureAspect aspect,
                                                 uint32 width,
                                                 uint32 height,
                                                 bool shouldSnapshotSource,
                                                 rhi::TextureRegion region)
{
    Cancel();
    mDevice = device;
    mHasDevice = true;
    mPendingPolls = 0;
    rhi::RasterTextureState state;
    if (width == 0 || height == 0 || rhi::GetTextureState(device, texture, state) != rhi::RasterStatus::Ready)
    {
        return RenderTargetReadStatus::Failed;
    }
    const bool isDepth = aspect == rhi::TextureAspect::Depth;
    if ((isDepth == true ? state.DepthDefined : state.ColorDefined) == false)
    {
        return RenderTargetReadStatus::Undefined;
    }
    mEncoding = isDepth == true ? TexelEncoding::Depth32Float : TexelEncoding::Rgba8Unorm;
    if (region.Width == 0 && region.Height == 0)
    {
        region = { .Width = width, .Height = height };
    }
    if (region.Mip != 0 || region.Width == 0 || region.Height == 0 || region.X >= width || region.Y >= height ||
        region.Width > width - region.X || region.Height > height - region.Y)
    {
        return RenderTargetReadStatus::Failed;
    }
    mRegion = region;

    if (isDepth == true)
    {
        if (preparePacking(width, height) == false || buildPackingGraph(texture) == false)
        {
            Cancel();
            return RenderTargetReadStatus::Failed;
        }
        mSurface = surface;
        const rhi::RasterStatus submitted = submitPacking();
        if (submitted != rhi::RasterStatus::Ready && submitted != rhi::RasterStatus::Pending)
        {
            Cancel();
            return RenderTargetReadStatus::Failed;
        }
    }
    else if (shouldSnapshotSource == true)
    {
        rhi::TextureDescription description;
        description.Width = width;
        description.Height = height;
        description.DeferredInitialization = true;
        const rhi::TextureRegion full{ .Width = width, .Height = height };
        if (rhi::CreateTexture(device, description, {}, mSnapshot) != rhi::RasterStatus::Ready ||
            rhi::RequestTextureCopy(device, texture, full, mSnapshot, full, mSnapshotCopy) !=
                rhi::RasterStatus::Pending)
        {
            Cancel();
            return RenderTargetReadStatus::Failed;
        }
    }
    else
    {
        if (mReader.BeginRegion(device, texture, mRegion) == false)
        {
            return RenderTargetReadStatus::Failed;
        }
        mIsBorrowingSource = true;
    }
    mIsSnapshotPending = isDepth == true || shouldSnapshotSource == true;
    mIsBusy = true;
    mIsComplete = false;
    return RenderTargetReadStatus::Pending;
}

RenderTargetReadStatus RenderTargetReader::Poll(bool shouldRequestBands) noexcept
{
    if (mIsBusy == false)
    {
        return RenderTargetReadStatus::Idle;
    }
    if (mIsComplete == true)
    {
        return RenderTargetReadStatus::Complete;
    }
    if (mIsSnapshotPending == true)
    {
        const rhi::RasterStatus captured =
            mEncoding == TexelEncoding::Depth32Float ? pollPacking() : rhi::GetStatus(mDevice, mSnapshotCopy);
        if (captured == rhi::RasterStatus::Pending)
        {
            ++mPendingPolls;
            return RenderTargetReadStatus::Pending;
        }
        if (mEncoding != TexelEncoding::Depth32Float)
        {
            static_cast<void>(rhi::Release(mDevice, mSnapshotCopy));
        }
        mIsSnapshotPending = false;
        if (captured != rhi::RasterStatus::Ready || mReader.BeginRegion(mDevice, mSnapshot, mRegion) == false)
        {
            Cancel();
            return RenderTargetReadStatus::Failed;
        }
    }
    const OffscreenReadStatus status = mReader.Poll(shouldRequestBands);
    if (status == OffscreenReadStatus::Pending)
    {
        ++mPendingPolls;
        return RenderTargetReadStatus::Pending;
    }
    if (status != OffscreenReadStatus::Complete)
    {
        Cancel();
        return RenderTargetReadStatus::Failed;
    }
    LUDUS_PROFILE_SCOPE(EditorReadbackCopyTextureBytes);
    const QImage image = mReader.TakeImage();
    InspectedTexture texture;
    texture.Encoding = mEncoding;
    texture.Width = mRegion.Width;
    texture.Height = mRegion.Height;
    // Packed depth bytes are already the little-endian binary32 words InspectedTexture stores.
    const usize rowBytes = static_cast<usize>(mRegion.Width) * PACKED_TEXEL_BYTES;
    const usize textureBytes = rowBytes * mRegion.Height;
    texture.Bytes.resize(static_cast<qsizetype>(textureBytes));
    for (uint32 y = 0; y < mRegion.Height; ++y)
    {
        std::memcpy(texture.Bytes.data() + static_cast<qsizetype>(rowBytes * y),
                    image.constScanLine(static_cast<int32>(y)),
                    rowBytes);
    }
    mTexture = Move(texture);
    mIsComplete = true;
    return RenderTargetReadStatus::Complete;
}

InspectedTexture RenderTargetReader::TakeTexture() noexcept
{
    InspectedTexture texture;
    if (mIsComplete == true)
    {
        texture = mTexture;
        mTexture = {};
    }
    mIsBusy = false;
    mIsComplete = false;
    return texture;
}

void RenderTargetReader::Cancel() noexcept
{
    mReader.Cancel();
    if (mHasDevice == true)
    {
        static_cast<void>(rhi::Release(mDevice, mSnapshotCopy));
        mSnapshotCopy = {};
        releasePackingInputs();
        DestroyHandle(mDevice, mSnapshot);
    }
    mPackingProducer = {};
    mIsPackingSubmitted = false;
    mIsSnapshotPending = false;
    mIsBorrowingSource = false;
    mSnapshotWidth = 0;
    mSnapshotHeight = 0;
    mTexture = {};
    mIsBusy = false;
    mIsComplete = false;
}

void RenderTargetReader::Release() noexcept
{
    Cancel();
    if (mHasDevice == false)
    {
        return;
    }
    DestroyHandle(mDevice, mPipeline);
    DestroyHandle(mDevice, mLayout);
    DestroyHandle(mDevice, mFragment);
    DestroyHandle(mDevice, mVertex);
    DestroyHandle(mDevice, mVertices);
    DestroyHandle(mDevice, mIndices);
    mSnapshotWidth = 0;
    mSnapshotHeight = 0;
    mIsPackingReady = false;
    mHasDevice = false;
    mDevice = {};
}

bool RenderTargetReader::preparePacking(uint32 width, uint32 height) noexcept
{
    if (mIsPackingReady == false)
    {
        const rhi::RasterShaderDescription vertex = depth_pack::Vertex();
        const rhi::RasterShaderDescription fragment = depth_pack::Fragment();
        if (rhi::CreateRasterShader(mDevice, vertex, mVertex) != rhi::RasterStatus::Ready ||
            rhi::CreateRasterShader(mDevice, fragment, mFragment) != rhi::RasterStatus::Ready ||
            rhi::CreateBindingLayout(mDevice, fragment.Bindings, mLayout) != rhi::RasterStatus::Ready)
        {
            return false;
        }
        const StaticArray<rhi::RasterVertexStream, STREAM_COUNT> streams{{{sizeof(math::Vector4), false}}};
        const StaticArray<rhi::RasterVertexAttribute, ATTRIBUTE_COUNT> attributes{
            {{depth_pack::locations::INPUT_POSITION_CLIP, 0, 0, rhi::RasterVertexFormat::Float4}}};
        rhi::RasterPipelineDescription description;
        description.Vertex = mVertex;
        description.Fragment = mFragment;
        description.Layout = mLayout;
        description.Streams = {streams.GetData(), streams.GetSize()};
        description.Attributes = {attributes.GetData(), attributes.GetSize()};
        // Linear RGBA8 offscreen attachment, no depth test: every texel is written once.
        description.Target = rhi::RasterTarget::Rgba8Unorm;
        const StaticArray<math::Vector4, VERTEX_COUNT> positions{
            {{-1, -1, 0, 1}, {FULLSCREEN_EXTENT, -1, 0, 1}, {-1, FULLSCREEN_EXTENT, 0, 1}}};
        const StaticArray<uint32, VERTEX_COUNT> indices{{0, 1, 2}};
        if (rhi::CreateRasterPipeline(mDevice, description, mPipeline) != rhi::RasterStatus::Ready ||
            rhi::CreateBuffer(mDevice,
                              {rhi::BufferRole::Vertex, sizeof(positions)},
                              {reinterpret_cast<const uint8*>(positions.GetData()), sizeof(positions)},
                              mVertices) != rhi::RasterStatus::Ready ||
            rhi::CreateBuffer(mDevice,
                              {rhi::BufferRole::Index32, sizeof(indices)},
                              {reinterpret_cast<const uint8*>(indices.GetData()), sizeof(indices)},
                              mIndices) != rhi::RasterStatus::Ready)
        {
            return false;
        }
        mIsPackingReady = true;
    }
    if (mSnapshotWidth != width || mSnapshotHeight != height)
    {
        DestroyHandle(mDevice, mSnapshot);
        mSnapshotWidth = 0;
        mSnapshotHeight = 0;
        rhi::TextureDescription description;
        description.Width = width;
        description.Height = height;
        description.Attachment = true;
        if (rhi::CreateTexture(mDevice, description, {}, mSnapshot) != rhi::RasterStatus::Ready)
        {
            return false;
        }
        mSnapshotWidth = width;
        mSnapshotHeight = height;
    }
    return true;
}

bool RenderTargetReader::buildPackingGraph(rhi::TextureHandle texture) noexcept
{
    if (rhi::CreateTextureView(mDevice, texture, { .Aspect = rhi::TextureAspect::Depth }, mPackingSource) !=
        rhi::RasterStatus::Ready)
    {
        return false;
    }
    const rhi::RasterBindingResource resource{ .Binding = depth_pack::slots::DEPTH_IMAGE, .Texture = mPackingSource };
    if (rhi::CreateBindingSet(mDevice, mLayout, {&resource, 1}, mPackingBinding) != rhi::RasterStatus::Ready)
    {
        return false;
    }
    rhi::RasterTextureState sourceState;
    rhi::RasterTextureState snapshotState;
    rhi::GraphVersion vertices;
    rhi::GraphVersion indices;
    rhi::GraphVersion source;
    rhi::GraphVersion snapshot;
    rhi::GraphVersion packed;
    if (rhi::GetTextureState(mDevice, texture, sourceState) != rhi::RasterStatus::Ready ||
        rhi::GetTextureState(mDevice, mSnapshot, snapshotState) != rhi::RasterStatus::Ready ||
        rhi::CreateOrderedGraph(mDevice, mPackingGraph) != rhi::RasterStatus::Ready ||
        rhi::ImportGraphBuffer(mDevice, mPackingGraph, mVertices, vertices) != rhi::RasterStatus::Ready ||
        rhi::ImportGraphBuffer(mDevice, mPackingGraph, mIndices, indices) != rhi::RasterStatus::Ready ||
        rhi::ImportGraphTexture(mDevice,
                                mPackingGraph,
                                texture,
                                sourceState,
                                rhi::RasterTextureUse::SampledFragment,
                                source) != rhi::RasterStatus::Ready ||
        rhi::ImportGraphTexture(mDevice,
                                mPackingGraph,
                                mSnapshot,
                                snapshotState,
                                rhi::RasterTextureUse::SampledFragment,
                                snapshot) != rhi::RasterStatus::Ready ||
        rhi::NextGraphVersion(mDevice, mPackingGraph, snapshot, packed) != rhi::RasterStatus::Ready)
    {
        return false;
    }
    const rhi::RasterVertexSlice slice{mVertices, 0, sizeof(math::Vector4) * VERTEX_COUNT};
    rhi::RasterDraw drawing;
    drawing.Pipeline = mPipeline;
    drawing.Bindings = mPackingBinding;
    drawing.Vertices = {&slice, 1};
    drawing.Indices = mIndices;
    drawing.IndexCount = VERTEX_COUNT;
    drawing.VertexCount = VERTEX_COUNT;
    const StaticArray<rhi::GraphUse, PACKING_USE_COUNT> uses{{
        { .Resource = vertices, .Access = rhi::GraphAccessMode::Vertex, .Size = sizeof(math::Vector4) * VERTEX_COUNT },
        { .Resource = indices, .Access = rhi::GraphAccessMode::Index, .Size = sizeof(uint32) * VERTEX_COUNT },
        { .Resource = source, .Access = rhi::GraphAccessMode::Sampled, .Visibility = rhi::RasterVisibility::Fragment },
        { .Resource = packed, .Access = rhi::GraphAccessMode::ColorWrite },
    }};
    const rhi::GraphPassDescription pass
    {
        .Name = "Editor depth readback pack",
        .Attachment = { .Color = mSnapshot },
        .Uses = uses.GetData(),
        .UseCount = uses.GetSize(),
        .Draws = &drawing,
        .DrawCount = 1,
    };
    rhi::GraphReport report;
    return rhi::AddGraphPass(mDevice, mPackingGraph, pass) == rhi::RasterStatus::Ready &&
           rhi::AddGraphRoot(mDevice, mPackingGraph, packed, rhi::GraphRoot::Readback) == rhi::RasterStatus::Ready &&
           rhi::CompileOrderedGraph(mDevice, mPackingGraph, report) == rhi::RasterStatus::Ready;
}

rhi::RasterStatus RenderTargetReader::submitPacking() noexcept
{
    // Ordered execution reserves the submission before it opens a frame, so a refusal leaves no open frame on the
    // shared device. The compiled graph is kept and a later poll submits it.
    const rhi::RasterStatus submitted = rhi::ExecuteOrderedGraph(mDevice, mSurface, mPackingGraph, mPackingProducer);
    if (submitted == rhi::RasterStatus::NotReady || submitted == rhi::RasterStatus::CapacityExceeded)
    {
        return rhi::RasterStatus::Pending;
    }
    if (submitted == rhi::RasterStatus::Ready)
    {
        mIsPackingSubmitted = true;
        // Submitted frames retain their bindings until GPU completion.
        releasePackingInputs();
    }
    return submitted;
}

rhi::RasterStatus RenderTargetReader::pollPacking() noexcept
{
    if (mIsPackingSubmitted == false)
    {
        const rhi::RasterStatus submitted = submitPacking();
        if (submitted != rhi::RasterStatus::Ready)
        {
            return submitted;
        }
    }
    return rhi::GetStatus(mDevice, mPackingProducer);
}

void RenderTargetReader::releasePackingInputs() noexcept
{
    static_cast<void>(rhi::DiscardOrderedGraph(mDevice, mPackingGraph));
    mPackingGraph = {};
    DestroyHandle(mDevice, mPackingBinding);
    DestroyHandle(mDevice, mPackingSource);
}
} // namespace ludus::editor
