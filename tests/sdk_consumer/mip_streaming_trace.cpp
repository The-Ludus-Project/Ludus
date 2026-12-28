#include "mip_streaming_trace.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/lifetime.h>

#include <cinttypes>
#include <cstdio>

namespace
{
using namespace ludus::foundation;
namespace rhi = ludus::graphics::rhi;
using rhi::RasterStatus;

constexpr uint32 REPRESENTATIVE_TEXTURE_EXTENT = 256;
constexpr uint32 REPRESENTATIVE_MIP_FULL = 0;
constexpr uint32 REPRESENTATIVE_MIP_FINE = 1;
constexpr uint32 REPRESENTATIVE_MIP_COARSE = 2;
constexpr uint32 REPRESENTATIVE_MIP_PADDING_PROBE = 3;
constexpr uint32 REPRESENTATIVE_ALLOCATED_MIPS = 5;
constexpr uint32 TARGET_EXTENT = 4;
constexpr uint32 RGBA_CHANNELS = 4;
constexpr uint32 CAMERA_COMPONENTS = 4;
constexpr uint8 FULL_CHANNEL = 255;
constexpr uint8 FULL_MIP_RED = 64;
constexpr uint8 FULL_MIP_GREEN = 128;
constexpr uint32 REPRESENTATIVE_TRANSFER_SLICES = 4;
constexpr usize REPRESENTATIVE_TRANSFER_BYTES = usize{256} * 1024;
constexpr uint64 REPRESENTATIVE_RESOURCE_BYTES = uint64{4} * 1024 * 1024;
constexpr uint64 WAIT_NANOSECONDS = time::Seconds(10).Nanoseconds;

constexpr uint32 MESH_GRID_CELLS = 64;
constexpr uint32 MESH_GRID_SIDE = MESH_GRID_CELLS + 1;
constexpr usize MESH_VERTEX_COUNT = static_cast<usize>(MESH_GRID_SIDE) * static_cast<usize>(MESH_GRID_SIDE);
constexpr usize MESH_INDICES_PER_CELL = 6;
constexpr usize MESH_INDEX_COUNT =
    static_cast<usize>(MESH_GRID_CELLS) * static_cast<usize>(MESH_GRID_CELLS) * MESH_INDICES_PER_CELL;

constexpr uint32 FULL_MASK =
    (1U << REPRESENTATIVE_MIP_COARSE) | (1U << REPRESENTATIVE_MIP_FINE) | (1U << REPRESENTATIVE_MIP_FULL);
constexpr uint32 REFINED_MASK = (1U << REPRESENTATIVE_MIP_COARSE) | (1U << REPRESENTATIVE_MIP_FINE);
constexpr uint32 COARSE_MASK = 1U << REPRESENTATIVE_MIP_COARSE;

constexpr float32 CAMERA_SCALE = 1.0F;
constexpr float32 COARSE_PROBE_LOD = 2.0F;
constexpr float32 FINE_PROBE_LOD = 1.0F;
constexpr float32 FULL_PROBE_LOD = 0.0F;
constexpr usize TIMED_FRAME_COUNT = 12;
constexpr usize P95_NUMERATOR = 95;
constexpr usize P95_DENOMINATOR = 100;
constexpr uint32 FULL_MIP_VIEW_COUNT = 3;

struct PlaneVertex final
{
    float32 PositionMesh[2];
    float32 Uv[2];
};

struct TimingSummary final
{
    uint64 Count = 0;
    uint64 TotalNanoseconds = 0;
    uint64 MaxNanoseconds = 0;

    void Add(uint64 durationNanoseconds) noexcept
    {
        ++Count;
        TotalNanoseconds += durationNanoseconds;
        if (durationNanoseconds > MaxNanoseconds)
        {
            MaxNanoseconds = durationNanoseconds;
        }
    }
};

struct FrameSampleSet final
{
    StaticArray<uint64, TIMED_FRAME_COUNT> FrameNanoseconds{};
    TimingSummary CreateCalls;
    TimingSummary UploadCalls;
    TimingSummary DestroyCalls;
    uint64 UploadedBytes = 0;
    uint64 PeakResourceBytes = 0;
    uint64 PeakUploadOccupiedBytes = 0;
    uint64 PeakUploadPaddingBytes = 0;
};

struct StreamedTexture final
{
    rhi::TextureHandle Texture;
    rhi::TextureViewHandle View;
    rhi::BufferHandle Camera;
    rhi::BindingSetHandle Set;
    uint32 BaseMip = 0;
    uint32 MipCount = 0;
};

template <typename Value, usize Count>
BorrowedView<const uint8> GetArrayBytes(const Value (&values)[Count]) noexcept
{
    return {reinterpret_cast<const uint8*>(values), sizeof(values)};
}

bool CheckStatus(RasterStatus status, RasterStatus expected, const char* operation) noexcept
{
    if (status == expected)
    {
        return true;
    }
    std::fprintf(stderr,
                 "%s returned %u, expected %u\n",
                 operation,
                 static_cast<unsigned>(status),
                 static_cast<unsigned>(expected));
    return false;
}

uint64 ComputeMipBytes(uint32 mip) noexcept
{
    const uint32 extent = REPRESENTATIVE_TEXTURE_EXTENT >> mip;
    return static_cast<uint64>(extent) * static_cast<uint64>(extent) * static_cast<uint64>(RGBA_CHANNELS);
}

bool FillMipPixels(uint32 mip, Array<uint8>& outPixels, usize& outRowBytes) noexcept
{
    const uint32 extent = REPRESENTATIVE_TEXTURE_EXTENT >> mip;
    const usize rowBytes = static_cast<usize>(extent) * static_cast<usize>(RGBA_CHANNELS);
    const usize totalBytes = static_cast<usize>(extent) * rowBytes;
    if (outPixels.TryResize(totalBytes) == false)
    {
        std::fputs("Failed to allocate representative mip pixel buffer\n", stderr);
        return false;
    }
    uint8* data = outPixels.GetData();
    const uint8 red = mip == REPRESENTATIVE_MIP_COARSE ? FULL_CHANNEL
                      : mip == REPRESENTATIVE_MIP_FULL ? FULL_MIP_RED
                                                       : 0;
    const uint8 green = mip == REPRESENTATIVE_MIP_FINE   ? FULL_CHANNEL
                        : mip == REPRESENTATIVE_MIP_FULL ? FULL_MIP_GREEN
                                                         : 0;
    for (usize offset = 0; offset < totalBytes; offset += RGBA_CHANNELS)
    {
        data[offset] = red;
        data[offset + 1] = green;
        data[offset + 2] = 0;
        data[offset + RGBA_CHANNELS - 1] = FULL_CHANNEL;
    }
    outRowBytes = rowBytes;
    return true;
}

bool BuildMeshChunk(Array<PlaneVertex>& outVertices, Array<uint16>& outIndices) noexcept
{
    if (outVertices.TryResize(MESH_VERTEX_COUNT) == false || outIndices.TryResize(MESH_INDEX_COUNT) == false)
    {
        std::fputs("Failed to allocate representative mesh chunk arrays\n", stderr);
        return false;
    }
    PlaneVertex* vertices = outVertices.GetData();
    for (uint32 row = 0; row < MESH_GRID_SIDE; ++row)
    {
        const float32 v = static_cast<float32>(row) / static_cast<float32>(MESH_GRID_CELLS);
        const float32 positionY = 1.0F - (2.0F * v);
        for (uint32 column = 0; column < MESH_GRID_SIDE; ++column)
        {
            const float32 u = static_cast<float32>(column) / static_cast<float32>(MESH_GRID_CELLS);
            const float32 positionX = (2.0F * u) - 1.0F;
            const usize vertexIndex = static_cast<usize>(row) * static_cast<usize>(MESH_GRID_SIDE) + column;
            vertices[vertexIndex] = {{positionX, positionY}, {u, v}};
        }
    }
    uint16* indices = outIndices.GetData();
    usize writeOffset = 0;
    for (uint32 row = 0; row < MESH_GRID_CELLS; ++row)
    {
        for (uint32 column = 0; column < MESH_GRID_CELLS; ++column)
        {
            const uint16 topLeft = static_cast<uint16>(row * MESH_GRID_SIDE + column);
            const uint16 bottomLeft = static_cast<uint16>((row + 1) * MESH_GRID_SIDE + column);
            const uint16 topRight = static_cast<uint16>(topLeft + 1);
            const uint16 bottomRight = static_cast<uint16>(bottomLeft + 1);
            indices[writeOffset] = topLeft;
            indices[writeOffset + 1] = bottomLeft;
            indices[writeOffset + 2] = topRight;
            indices[writeOffset + 3] = topRight;
            indices[writeOffset + 4] = bottomLeft;
            indices[writeOffset + 5] = bottomRight;
            writeOffset += MESH_INDICES_PER_CELL;
        }
    }
    return true;
}

void SortSamples(StaticArray<uint64, TIMED_FRAME_COUNT>& inoutSamples) noexcept
{
    for (usize index = 1; index < TIMED_FRAME_COUNT; ++index)
    {
        const uint64 value = inoutSamples[index];
        usize insertIndex = index;
        while (insertIndex > 0 && inoutSamples[insertIndex - 1] > value)
        {
            inoutSamples[insertIndex] = inoutSamples[insertIndex - 1];
            --insertIndex;
        }
        inoutSamples[insertIndex] = value;
    }
}

uint64 ComputePercentile95(StaticArray<uint64, TIMED_FRAME_COUNT>& inoutSamples) noexcept
{
    SortSamples(inoutSamples);
    const usize rank = (TIMED_FRAME_COUNT * P95_NUMERATOR + P95_DENOMINATOR - 1) / P95_DENOMINATOR;
    const usize clampedIndex = rank > 0 ? rank - 1 : 0;
    return inoutSamples[clampedIndex < TIMED_FRAME_COUNT ? clampedIndex : TIMED_FRAME_COUNT - 1];
}

// Thanks to Johan Andersson, DirectX 11 Rendering in Battlefield 3 (GDC 2011),
// slides 35-36, for measuring owner-thread resource creation, upload request and
// destruction stalls before introducing worker-side device creation queues.
// https://www.ea.com/frostbite/news/directx-11-rendering-in-battlefield-3
class RepresentativeFixture final
{
public:
    bool Initialize(const rhi::RasterShaderDescription& vertexCode,
                    const rhi::RasterShaderDescription& fragmentCode) noexcept;
    bool RunPass(const char* label) noexcept;
    bool RunOwnerThreadComparison() noexcept;
    bool Shutdown() noexcept;

private:
    template <typename Ticket>
    bool waitForReady(Ticket ticket, const char* operation) const noexcept
    {
        const uint64 started = time::NowTicks();
        RasterStatus status = rhi::GetStatus(mDevice, ticket);
        while (status == RasterStatus::Pending && time::NowTicks() - started < WAIT_NANOSECONDS)
        {
            threading::YieldThread();
            status = rhi::GetStatus(mDevice, ticket);
        }
        return CheckStatus(status, RasterStatus::Ready, operation);
    }

    void observeUsage(uint64& inoutPeakResourceBytes,
                      uint64& inoutPeakUploadOccupiedBytes,
                      uint64& inoutPeakUploadPaddingBytes) const noexcept;
    bool allocateTexture(rhi::TextureHandle& outTexture, TimingSummary* timingOrNull) const noexcept;
    bool uploadMip(rhi::TextureHandle texture,
                   uint32 mip,
                   rhi::TransferTicket& outTicket,
                   uint64& outBytes,
                   TimingSummary* timingOrNull) const noexcept;
    bool finishTransfer(rhi::TransferTicket& inoutTicket, const char* operation) const noexcept;
    bool bindTexture(StreamedTexture& inoutBinding, uint32 baseMip, uint32 mipCount, float32 probeLod) const noexcept;
    bool releaseBinding(StreamedTexture& inoutBinding, TimingSummary* timingOrNull) const noexcept;
    bool uploadMeshChunk(rhi::BufferHandle& outVertices,
                         rhi::BufferHandle& outIndices,
                         uint64& outBytes,
                         TimingSummary* createTimingOrNull,
                         TimingSummary* uploadTimingOrNull,
                         uint64& inoutPeakResourceBytes,
                         uint64& inoutPeakUploadOccupiedBytes,
                         uint64& inoutPeakUploadPaddingBytes) const noexcept;
    bool drawAndVerify(const StreamedTexture& binding,
                       rhi::BufferHandle vertices,
                       rhi::BufferHandle indices,
                       uint8 expectedRed,
                       uint8 expectedGreen,
                       const char* label,
                       const char* phase) const noexcept;
    bool submitOnly(const StreamedTexture& binding,
                    rhi::BufferHandle vertices,
                    rhi::BufferHandle indices,
                    rhi::SubmissionToken& outCompletion) const noexcept;
    void printFrameSummary(const char* label, FrameSampleSet& inoutSamples) const noexcept;

    rhi::DeviceHandle mDevice;
    rhi::SurfaceHandle mSurface;
    rhi::TextureHandle mTarget;
    rhi::SamplerHandle mSampler;
    rhi::RasterShaderHandle mVertexShader;
    rhi::RasterShaderHandle mFragmentShader;
    rhi::BindingLayoutHandle mLayout;
    rhi::RasterPipelineHandle mPipeline;
    Array<PlaneVertex> mMeshVertices;
    Array<uint16> mMeshIndices;
    Array<uint8> mZeroVertexBytes;
    Array<uint8> mZeroIndexBytes;
    Array<uint8> mMipPixels;
    uint64 mBaselineResourceBytes = 0;
    bool mHasDevice = false;
};

bool RepresentativeFixture::Initialize(const rhi::RasterShaderDescription& vertexCode,
                                       const rhi::RasterShaderDescription& fragmentCode) noexcept
{
    if (BuildMeshChunk(mMeshVertices, mMeshIndices) == false)
    {
        return false;
    }
    const usize vertexBytes = mMeshVertices.GetSize() * sizeof(PlaneVertex);
    const usize indexBytes = mMeshIndices.GetSize() * sizeof(uint16);
    if (mZeroVertexBytes.TryResize(vertexBytes, 0) == false || mZeroIndexBytes.TryResize(indexBytes, 0) == false)
    {
        std::fputs("Failed to allocate zero-initialized mesh staging buffers\n", stderr);
        return false;
    }

    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.RequiredProfile.FormatCount = 1;
    rhi::FormatRequirement& format = description.RequiredProfile.Formats[0];
    format.Uses.Sampled = true;
    format.Uses.Filterable = true;
    format.Uses.CopySource = true;
    format.Uses.CopyDestination = true;
    format.PartialViews = true;
    format.MinMipLevels = REPRESENTATIVE_ALLOCATED_MIPS;
    description.Storage.TransferSlices = REPRESENTATIVE_TRANSFER_SLICES;
    description.Storage.TransferBytes = REPRESENTATIVE_TRANSFER_BYTES;
    description.Storage.ResourceBytes = REPRESENTATIVE_RESOURCE_BYTES;
    rhi::StartupInfo startup;
    const rhi::DeviceStatus created = rhi::CreateDevice({},
                                                        { .Width = TARGET_EXTENT, .Height = TARGET_EXTENT },
                                                        description,
                                                        mDevice,
                                                        mSurface,
                                                        &startup);
    if (created != rhi::DeviceStatus::Ready)
    {
        std::fprintf(stderr,
                     "Representative streaming device creation returned %u (error=%u, profile=%u)\n",
                     static_cast<unsigned>(created),
                     static_cast<unsigned>(startup.Error),
                     static_cast<unsigned>(startup.ProfileFailure.Requirement));
        return false;
    }
    mHasDevice = true;

    constexpr rhi::TextureDescription TARGET{ .Width = TARGET_EXTENT, .Height = TARGET_EXTENT, .Attachment = true };
    constexpr rhi::RasterBinding BINDINGS[]{
        {
            .Binding = 0,
            .Kind = rhi::RasterBindingKind::UniformBuffer,
            .Visibility = rhi::RasterVisibility::Both,
            .MinSize = sizeof(float32) * CAMERA_COMPONENTS,
        },
        { .Binding = 1, .Kind = rhi::RasterBindingKind::Texture2D, .Visibility = rhi::RasterVisibility::Fragment },
        { .Binding = 2, .Kind = rhi::RasterBindingKind::Sampler, .Visibility = rhi::RasterVisibility::Fragment },
    };
    if (CheckStatus(rhi::CreateTexture(mDevice, TARGET, {}, mTarget),
                    RasterStatus::Ready,
                    "create representative target") == false ||
        CheckStatus(rhi::CreateSampler(mDevice,
                                       {
                                           .Filter = rhi::RasterFilter::Linear,
                                           .MipFilter = rhi::RasterMipFilter::Linear,
                                       },
                                       mSampler),
                    RasterStatus::Ready,
                    "create representative sampler") == false ||
        CheckStatus(rhi::CreateRasterShader(mDevice, vertexCode, mVertexShader),
                    RasterStatus::Ready,
                    "create representative vertex shader") == false ||
        CheckStatus(rhi::CreateRasterShader(mDevice, fragmentCode, mFragmentShader),
                    RasterStatus::Ready,
                    "create representative fragment shader") == false ||
        CheckStatus(rhi::CreateBindingLayout(mDevice, BINDINGS, mLayout),
                    RasterStatus::Ready,
                    "create representative layout") == false)
    {
        return false;
    }

    constexpr uint32 UV_OFFSET = sizeof(PlaneVertex::PositionMesh);
    constexpr rhi::RasterVertexStream STREAMS[]{{sizeof(PlaneVertex), false}};
    constexpr rhi::RasterVertexAttribute ATTRIBUTES[]{
        {0, 0, 0, rhi::RasterVertexFormat::Float2},
        {1, 0, UV_OFFSET, rhi::RasterVertexFormat::Float2},
    };
    if (CheckStatus(rhi::CreateRasterPipeline(mDevice,
                                              {
                                                  .Vertex = mVertexShader,
                                                  .Fragment = mFragmentShader,
                                                  .Layout = mLayout,
                                                  .Streams = STREAMS,
                                                  .Attributes = ATTRIBUTES,
                                                  .Target = rhi::RasterTarget::Rgba8Unorm,
                                              },
                                              mPipeline),
                    RasterStatus::Ready,
                    "create representative pipeline") == false)
    {
        return false;
    }

    rhi::StorageUsage baseline;
    if (CheckStatus(rhi::GetStorageUsage(mDevice, baseline),
                    RasterStatus::Ready,
                    "read representative baseline storage") == false)
    {
        return false;
    }
    mBaselineResourceBytes = baseline.ResourceBytes;
    return true;
}

void RepresentativeFixture::observeUsage(uint64& inoutPeakResourceBytes,
                                         uint64& inoutPeakUploadOccupiedBytes,
                                         uint64& inoutPeakUploadPaddingBytes) const noexcept
{
    rhi::StorageUsage storage;
    if (rhi::GetStorageUsage(mDevice, storage) == RasterStatus::Ready && storage.ResourceBytes > inoutPeakResourceBytes)
    {
        inoutPeakResourceBytes = storage.ResourceBytes;
    }
    rhi::UploadRingUsage ring;
    if (rhi::GetUploadRingUsage(mDevice, ring) == RasterStatus::Ready)
    {
        if (ring.OccupiedBytes > inoutPeakUploadOccupiedBytes)
        {
            inoutPeakUploadOccupiedBytes = ring.OccupiedBytes;
        }
        if (ring.AlignmentPaddingBytes > inoutPeakUploadPaddingBytes)
        {
            inoutPeakUploadPaddingBytes = ring.AlignmentPaddingBytes;
        }
    }
}

bool RepresentativeFixture::allocateTexture(rhi::TextureHandle& outTexture, TimingSummary* timingOrNull) const noexcept
{
    const uint64 started = time::NowTicks();
    const RasterStatus status = rhi::CreateTexture(mDevice,
                                                   {
                                                       .Width = REPRESENTATIVE_TEXTURE_EXTENT,
                                                       .Height = REPRESENTATIVE_TEXTURE_EXTENT,
                                                       .MipLevels = REPRESENTATIVE_ALLOCATED_MIPS,
                                                       .DeferredInitialization = true,
                                                   },
                                                   {},
                                                   outTexture);
    const uint64 elapsed = time::NowTicks() - started;
    if (timingOrNull != nullptr)
    {
        timingOrNull->Add(elapsed);
    }
    return CheckStatus(status, RasterStatus::Ready, "allocate representative texture");
}

bool RepresentativeFixture::uploadMip(rhi::TextureHandle texture,
                                      uint32 mip,
                                      rhi::TransferTicket& outTicket,
                                      uint64& outBytes,
                                      TimingSummary* timingOrNull) const noexcept
{
    // Reuse a heap buffer across mip uploads to keep stack usage small on every platform.
    Array<uint8>& pixels = const_cast<Array<uint8>&>(mMipPixels);
    usize rowBytes = 0;
    if (FillMipPixels(mip, pixels, rowBytes) == false)
    {
        return false;
    }
    const uint32 extent = REPRESENTATIVE_TEXTURE_EXTENT >> mip;
    const uint64 started = time::NowTicks();
    const RasterStatus status = rhi::RequestTextureUpdate(mDevice,
                                                          texture,
                                                          {mip, 0, 0, extent, extent},
                                                          pixels.GetData(),
                                                          pixels.GetSize(),
                                                          rowBytes,
                                                          outTicket);
    const uint64 elapsed = time::NowTicks() - started;
    if (timingOrNull != nullptr)
    {
        timingOrNull->Add(elapsed);
    }
    outBytes = pixels.GetSize();
    return CheckStatus(status, RasterStatus::Pending, "upload representative mip");
}

bool RepresentativeFixture::finishTransfer(rhi::TransferTicket& inoutTicket, const char* operation) const noexcept
{
    return waitForReady(inoutTicket, operation) == true &&
           CheckStatus(rhi::Release(mDevice, inoutTicket), RasterStatus::Ready, "release representative transfer");
}

bool RepresentativeFixture::bindTexture(StreamedTexture& inoutBinding,
                                        uint32 baseMip,
                                        uint32 mipCount,
                                        float32 probeLod) const noexcept
{
    if (CheckStatus(rhi::CreateTextureView(mDevice,
                                           inoutBinding.Texture,
                                           { .BaseMip = baseMip, .MipCount = mipCount },
                                           inoutBinding.View),
                    RasterStatus::Ready,
                    "create representative view") == false)
    {
        return false;
    }
    inoutBinding.BaseMip = baseMip;
    inoutBinding.MipCount = mipCount;
    const float32 camera[CAMERA_COMPONENTS]{CAMERA_SCALE, probeLod, static_cast<float32>(baseMip), 0.0F};
    if (CheckStatus(rhi::CreateBuffer(mDevice,
                                      {rhi::BufferRole::Uniform, sizeof(camera)},
                                      GetArrayBytes(camera),
                                      inoutBinding.Camera),
                    RasterStatus::Ready,
                    "create representative camera") == false)
    {
        return false;
    }
    const rhi::RasterBindingResource resources[]{
        { .Buffer = inoutBinding.Camera, .Size = sizeof(camera) },
        { .Binding = 1, .Texture = inoutBinding.View },
        { .Binding = 2, .Sampler = mSampler },
    };
    return CheckStatus(rhi::CreateBindingSet(mDevice, mLayout, resources, inoutBinding.Set),
                       RasterStatus::Ready,
                       "create representative binding set");
}

bool RepresentativeFixture::releaseBinding(StreamedTexture& inoutBinding, TimingSummary* timingOrNull) const noexcept
{
    const uint64 started = time::NowTicks();
    const bool isOk =
        CheckStatus(rhi::Destroy(mDevice, inoutBinding.Set), RasterStatus::Ready, "destroy representative set") ==
            true &&
        CheckStatus(rhi::Destroy(mDevice, inoutBinding.Camera), RasterStatus::Ready, "destroy representative camera") ==
            true &&
        CheckStatus(rhi::Destroy(mDevice, inoutBinding.View), RasterStatus::Ready, "destroy representative view") ==
            true &&
        CheckStatus(rhi::Destroy(mDevice, inoutBinding.Texture),
                    RasterStatus::Ready,
                    "destroy representative texture") == true;
    const uint64 elapsed = time::NowTicks() - started;
    if (timingOrNull != nullptr)
    {
        timingOrNull->Add(elapsed);
    }
    return isOk;
}

bool RepresentativeFixture::uploadMeshChunk(rhi::BufferHandle& outVertices,
                                            rhi::BufferHandle& outIndices,
                                            uint64& outBytes,
                                            TimingSummary* createTimingOrNull,
                                            TimingSummary* uploadTimingOrNull,
                                            uint64& inoutPeakResourceBytes,
                                            uint64& inoutPeakUploadOccupiedBytes,
                                            uint64& inoutPeakUploadPaddingBytes) const noexcept
{
    const usize vertexBytes = mMeshVertices.GetSize() * sizeof(PlaneVertex);
    const usize indexBytes = mMeshIndices.GetSize() * sizeof(uint16);
    const uint64 createVerticesStart = time::NowTicks();
    const RasterStatus vertexCreate = rhi::CreateBuffer(mDevice,
                                                        {rhi::BufferRole::Vertex, vertexBytes},
                                                        {mZeroVertexBytes.GetData(), mZeroVertexBytes.GetSize()},
                                                        outVertices);
    const uint64 createVerticesElapsed = time::NowTicks() - createVerticesStart;
    if (createTimingOrNull != nullptr)
    {
        createTimingOrNull->Add(createVerticesElapsed);
    }
    const uint64 createIndicesStart = time::NowTicks();
    const RasterStatus indexCreate = rhi::CreateBuffer(mDevice,
                                                       {rhi::BufferRole::Index16, indexBytes},
                                                       {mZeroIndexBytes.GetData(), mZeroIndexBytes.GetSize()},
                                                       outIndices);
    const uint64 createIndicesElapsed = time::NowTicks() - createIndicesStart;
    if (createTimingOrNull != nullptr)
    {
        createTimingOrNull->Add(createIndicesElapsed);
    }
    if (CheckStatus(vertexCreate, RasterStatus::Ready, "create mesh chunk vertex buffer") == false ||
        CheckStatus(indexCreate, RasterStatus::Ready, "create mesh chunk index buffer") == false)
    {
        return false;
    }

    rhi::TransferTicket vertexTransfer;
    rhi::TransferTicket indexTransfer;
    const uint64 uploadVerticesStart = time::NowTicks();
    const RasterStatus vertexUpload = rhi::RequestBufferUpdate(mDevice,
                                                               outVertices,
                                                               0,
                                                               reinterpret_cast<const uint8*>(mMeshVertices.GetData()),
                                                               vertexBytes,
                                                               vertexTransfer);
    const uint64 uploadVerticesElapsed = time::NowTicks() - uploadVerticesStart;
    if (uploadTimingOrNull != nullptr)
    {
        uploadTimingOrNull->Add(uploadVerticesElapsed);
    }
    const uint64 uploadIndicesStart = time::NowTicks();
    const RasterStatus indexUpload = rhi::RequestBufferUpdate(mDevice,
                                                              outIndices,
                                                              0,
                                                              reinterpret_cast<const uint8*>(mMeshIndices.GetData()),
                                                              indexBytes,
                                                              indexTransfer);
    const uint64 uploadIndicesElapsed = time::NowTicks() - uploadIndicesStart;
    if (uploadTimingOrNull != nullptr)
    {
        uploadTimingOrNull->Add(uploadIndicesElapsed);
    }
    if (CheckStatus(vertexUpload, RasterStatus::Pending, "upload mesh chunk vertices") == false ||
        CheckStatus(indexUpload, RasterStatus::Pending, "upload mesh chunk indices") == false)
    {
        return false;
    }
    observeUsage(inoutPeakResourceBytes, inoutPeakUploadOccupiedBytes, inoutPeakUploadPaddingBytes);
    outBytes = vertexBytes + indexBytes;
    return finishTransfer(vertexTransfer, "complete mesh chunk vertices") == true &&
           finishTransfer(indexTransfer, "complete mesh chunk indices") == true;
}

bool RepresentativeFixture::submitOnly(const StreamedTexture& binding,
                                       rhi::BufferHandle vertices,
                                       rhi::BufferHandle indices,
                                       rhi::SubmissionToken& outCompletion) const noexcept
{
    if (rhi::BeginFrame(mDevice, mSurface) != rhi::DeviceStatus::Ready)
    {
        std::fputs("Could not begin representative streaming frame\n", stderr);
        return false;
    }
    const usize vertexBytes = mMeshVertices.GetSize() * sizeof(PlaneVertex);
    const rhi::RasterVertexSlice slices[]{{vertices, 0, vertexBytes}};
    const rhi::RasterDraw draw{mPipeline,
                               binding.Set,
                               slices,
                               indices,
                               0,
                               static_cast<uint32>(MESH_INDEX_COUNT),
                               static_cast<uint32>(MESH_VERTEX_COUNT)};
    return CheckStatus(rhi::BeginRasterPass(mDevice, { .Color = mTarget }),
                       RasterStatus::Ready,
                       "begin representative raster pass") == true &&
           CheckStatus(rhi::DrawIndexed(mDevice, draw), RasterStatus::Ready, "draw representative mesh chunk") ==
               true &&
           CheckStatus(rhi::EndFrame(mDevice, outCompletion), RasterStatus::Ready, "end representative frame");
}

bool RepresentativeFixture::drawAndVerify(const StreamedTexture& binding,
                                          rhi::BufferHandle vertices,
                                          rhi::BufferHandle indices,
                                          uint8 expectedRed,
                                          uint8 expectedGreen,
                                          const char* label,
                                          const char* phase) const noexcept
{
    rhi::SubmissionToken completion;
    uint8 pixel[RGBA_CHANNELS]{};
    rhi::ReadbackTicket readback;
    constexpr rhi::TextureRegion CENTER_PIXEL{0, TARGET_EXTENT / 2, TARGET_EXTENT / 2, 1, 1};
    if (submitOnly(binding, vertices, indices, completion) == false ||
        CheckStatus(rhi::RequestTextureReadback(mDevice, mTarget, CENTER_PIXEL, RGBA_CHANNELS, readback),
                    RasterStatus::Pending,
                    "read representative center pixel") == false ||
        waitForReady(completion, "complete representative draw") == false ||
        waitForReady(readback, "complete representative readback") == false ||
        CheckStatus(rhi::CopyReadback(mDevice, readback, pixel, sizeof(pixel)),
                    RasterStatus::Ready,
                    "copy representative pixel") == false ||
        CheckStatus(rhi::Release(mDevice, readback), RasterStatus::Ready, "release representative readback") == false)
    {
        return false;
    }
    if (pixel[0] != expectedRed || pixel[1] != expectedGreen || pixel[2] != binding.MipCount ||
        pixel[RGBA_CHANNELS - 1] != FULL_CHANNEL)
    {
        std::fprintf(stderr,
                     "Representative sample mismatch at %s/%s: got %u/%u/%u/%u expected %u/%u/%u/%u\n",
                     label,
                     phase,
                     unsigned{pixel[0]},
                     unsigned{pixel[1]},
                     unsigned{pixel[2]},
                     unsigned{pixel[RGBA_CHANNELS - 1]},
                     unsigned{expectedRed},
                     unsigned{expectedGreen},
                     binding.MipCount,
                     unsigned{FULL_CHANNEL});
        return false;
    }
    return true;
}

bool RepresentativeFixture::RunPass(const char* label) noexcept
{
    uint64 peakResourceBytes = mBaselineResourceBytes;
    uint64 peakUploadOccupiedBytes = 0;
    uint64 peakUploadPaddingBytes = 0;

    rhi::BufferHandle meshVertices;
    rhi::BufferHandle meshIndices;
    uint64 meshBytes = 0;
    const uint64 meshStarted = time::NowTicks();
    if (uploadMeshChunk(meshVertices,
                        meshIndices,
                        meshBytes,
                        nullptr,
                        nullptr,
                        peakResourceBytes,
                        peakUploadOccupiedBytes,
                        peakUploadPaddingBytes) == false)
    {
        return false;
    }
    const uint64 meshReadyNanoseconds = time::NowTicks() - meshStarted;

    // Coarse mip 2 (64x64, exact 256-byte row alignment).
    StreamedTexture coarse;
    rhi::TransferTicket transfer;
    uint64 coarseBytes = 0;
    const uint64 coarseStarted = time::NowTicks();
    if (allocateTexture(coarse.Texture, nullptr) == false ||
        uploadMip(coarse.Texture, REPRESENTATIVE_MIP_COARSE, transfer, coarseBytes, nullptr) == false)
    {
        return false;
    }
    observeUsage(peakResourceBytes, peakUploadOccupiedBytes, peakUploadPaddingBytes);
    if (finishTransfer(transfer, "complete representative coarse mip") == false ||
        bindTexture(coarse, REPRESENTATIVE_MIP_COARSE, 1, COARSE_PROBE_LOD) == false)
    {
        return false;
    }
    const uint64 coarseReadyNanoseconds = time::NowTicks() - coarseStarted;
    rhi::TextureResidency coarseResidency;
    if (CheckStatus(rhi::GetTextureResidency(mDevice, coarse.Texture, coarseResidency),
                    RasterStatus::Ready,
                    "read representative coarse residency") == false ||
        coarseResidency.InitializedMips != COARSE_MASK ||
        drawAndVerify(coarse, meshVertices, meshIndices, FULL_CHANNEL, 0, label, "coarse") == false)
    {
        return false;
    }

    // Refined mips 1 and 2 (128x128 + 64x64 on a replacement backing).
    StreamedTexture refined;
    uint64 refinedPartBytes = 0;
    uint64 refinedExtraBytes = 0;
    const uint64 refinedStarted = time::NowTicks();
    if (allocateTexture(refined.Texture, nullptr) == false ||
        uploadMip(refined.Texture, REPRESENTATIVE_MIP_COARSE, transfer, refinedPartBytes, nullptr) == false)
    {
        return false;
    }
    observeUsage(peakResourceBytes, peakUploadOccupiedBytes, peakUploadPaddingBytes);
    if (finishTransfer(transfer, "complete replacement coarse mip") == false ||
        uploadMip(refined.Texture, REPRESENTATIVE_MIP_FINE, transfer, refinedExtraBytes, nullptr) == false)
    {
        return false;
    }
    observeUsage(peakResourceBytes, peakUploadOccupiedBytes, peakUploadPaddingBytes);
    if (finishTransfer(transfer, "complete replacement fine mip") == false ||
        bindTexture(refined, REPRESENTATIVE_MIP_FINE, 2, FINE_PROBE_LOD) == false)
    {
        return false;
    }
    const uint64 refinedReadyNanoseconds = time::NowTicks() - refinedStarted;
    rhi::TextureResidency refinedResidency;
    if (CheckStatus(rhi::GetTextureResidency(mDevice, refined.Texture, refinedResidency),
                    RasterStatus::Ready,
                    "read representative refined residency") == false ||
        refinedResidency.InitializedMips != REFINED_MASK ||
        drawAndVerify(refined, meshVertices, meshIndices, 0, FULL_CHANNEL, label, "fine") == false)
    {
        return false;
    }

    // Full mip chain including mip 0 (256x256, 256 KiB exact staging slice) and mip 3 padding probe (32x32).
    StreamedTexture full;
    uint64 fullCoarseBytes = 0;
    uint64 fullFineBytes = 0;
    uint64 fullTopBytes = 0;
    uint64 paddingProbeBytes = 0;
    const uint64 fullStarted = time::NowTicks();
    if (allocateTexture(full.Texture, nullptr) == false ||
        uploadMip(full.Texture, REPRESENTATIVE_MIP_COARSE, transfer, fullCoarseBytes, nullptr) == false)
    {
        return false;
    }
    observeUsage(peakResourceBytes, peakUploadOccupiedBytes, peakUploadPaddingBytes);
    if (finishTransfer(transfer, "complete full coarse mip") == false ||
        uploadMip(full.Texture, REPRESENTATIVE_MIP_FINE, transfer, fullFineBytes, nullptr) == false)
    {
        return false;
    }
    observeUsage(peakResourceBytes, peakUploadOccupiedBytes, peakUploadPaddingBytes);
    if (finishTransfer(transfer, "complete full fine mip") == false ||
        uploadMip(full.Texture, REPRESENTATIVE_MIP_FULL, transfer, fullTopBytes, nullptr) == false)
    {
        return false;
    }
    observeUsage(peakResourceBytes, peakUploadOccupiedBytes, peakUploadPaddingBytes);
    if (finishTransfer(transfer, "complete full top mip") == false)
    {
        return false;
    }

    // Upload mip 3 (32x32, 128-byte rows padded to 256 bytes in staging) before
    // binding the texture view so alignment padding is measured explicitly.
    uint64 paddingBefore = 0;
    rhi::UploadRingUsage ringBefore;
    if (rhi::GetUploadRingUsage(mDevice, ringBefore) == RasterStatus::Ready)
    {
        paddingBefore = ringBefore.AlignmentPaddingBytes;
    }
    if (uploadMip(full.Texture, REPRESENTATIVE_MIP_PADDING_PROBE, transfer, paddingProbeBytes, nullptr) == false)
    {
        return false;
    }
    uint64 mip3PaddingBytes = 0;
    rhi::UploadRingUsage ringDuring;
    if (rhi::GetUploadRingUsage(mDevice, ringDuring) == RasterStatus::Ready)
    {
        mip3PaddingBytes = ringDuring.AlignmentPaddingBytes >= paddingBefore
                               ? ringDuring.AlignmentPaddingBytes - paddingBefore
                               : ringDuring.AlignmentPaddingBytes;
    }
    observeUsage(peakResourceBytes, peakUploadOccupiedBytes, peakUploadPaddingBytes);
    if (finishTransfer(transfer, "complete padding probe mip") == false ||
        bindTexture(full, REPRESENTATIVE_MIP_FULL, FULL_MIP_VIEW_COUNT, FULL_PROBE_LOD) == false)
    {
        return false;
    }
    const uint64 fullReadyNanoseconds = time::NowTicks() - fullStarted;
    constexpr uint32 FULL_WITH_PROBE_MASK = FULL_MASK | (1U << REPRESENTATIVE_MIP_PADDING_PROBE);
    rhi::TextureResidency fullResidency;
    if (CheckStatus(rhi::GetTextureResidency(mDevice, full.Texture, fullResidency),
                    RasterStatus::Ready,
                    "read representative full residency") == false ||
        fullResidency.InitializedMips != FULL_WITH_PROBE_MASK ||
        drawAndVerify(full, meshVertices, meshIndices, FULL_MIP_RED, FULL_MIP_GREEN, label, "full") == false)
    {
        return false;
    }

    const uint64 fullChainBytes = fullCoarseBytes + fullFineBytes + fullTopBytes;
    std::printf("%s,summary,%" PRIu64 ",coarse_ready_ns=%" PRIu64 ",fine_ready_ns=%" PRIu64 ",full_ready_ns=%" PRIu64
                ",mesh_ready_ns=%" PRIu64 ",mip2_bytes=%" PRIu64 ",mip1_bytes=%" PRIu64 ",mip0_bytes=%" PRIu64
                ",mip3_bytes=%" PRIu64 ",mip3_padding_bytes=%" PRIu64 ",texture_chain_bytes=%" PRIu64
                ",mesh_chunk_bytes=%" PRIu64 ",peak_resource_bytes=%" PRIu64 ",peak_upload_occupied_bytes=%" PRIu64
                ",peak_upload_padding_bytes=%" PRIu64 ",expected_mip0_bytes=%" PRIu64 "\n",
                label,
                fullReadyNanoseconds,
                coarseReadyNanoseconds,
                refinedReadyNanoseconds,
                fullReadyNanoseconds,
                meshReadyNanoseconds,
                coarseBytes,
                refinedExtraBytes,
                fullTopBytes,
                paddingProbeBytes,
                mip3PaddingBytes,
                fullChainBytes,
                meshBytes,
                peakResourceBytes,
                peakUploadOccupiedBytes,
                peakUploadPaddingBytes,
                ComputeMipBytes(REPRESENTATIVE_MIP_FULL));

    return releaseBinding(coarse, nullptr) == true && releaseBinding(refined, nullptr) == true &&
           releaseBinding(full, nullptr) == true &&
           CheckStatus(rhi::Destroy(mDevice, meshVertices), RasterStatus::Ready, "destroy mesh chunk vertices") ==
               true &&
           CheckStatus(rhi::Destroy(mDevice, meshIndices), RasterStatus::Ready, "destroy mesh chunk indices") == true;
}

void RepresentativeFixture::printFrameSummary(const char* label, FrameSampleSet& inoutSamples) const noexcept
{
    const uint64 p95Nanoseconds = ComputePercentile95(inoutSamples.FrameNanoseconds);
    const uint64 maxNanoseconds = inoutSamples.FrameNanoseconds[TIMED_FRAME_COUNT - 1];
    std::printf("%s,summary,%" PRIu64 ",frames=%zu,frame_p95_ns=%" PRIu64 ",frame_max_ns=%" PRIu64
                ",create_count=%" PRIu64 ",create_total_ns=%" PRIu64 ",create_max_ns=%" PRIu64 ",upload_count=%" PRIu64
                ",upload_total_ns=%" PRIu64 ",upload_max_ns=%" PRIu64 ",destroy_count=%" PRIu64
                ",destroy_total_ns=%" PRIu64 ",destroy_max_ns=%" PRIu64 ",uploaded_bytes=%" PRIu64
                ",peak_resource_bytes=%" PRIu64 ",peak_upload_occupied_bytes=%" PRIu64
                ",peak_upload_padding_bytes=%" PRIu64 "\n",
                label,
                p95Nanoseconds,
                TIMED_FRAME_COUNT,
                p95Nanoseconds,
                maxNanoseconds,
                inoutSamples.CreateCalls.Count,
                inoutSamples.CreateCalls.TotalNanoseconds,
                inoutSamples.CreateCalls.MaxNanoseconds,
                inoutSamples.UploadCalls.Count,
                inoutSamples.UploadCalls.TotalNanoseconds,
                inoutSamples.UploadCalls.MaxNanoseconds,
                inoutSamples.DestroyCalls.Count,
                inoutSamples.DestroyCalls.TotalNanoseconds,
                inoutSamples.DestroyCalls.MaxNanoseconds,
                inoutSamples.UploadedBytes,
                inoutSamples.PeakResourceBytes,
                inoutSamples.PeakUploadOccupiedBytes,
                inoutSamples.PeakUploadPaddingBytes);
}

bool RepresentativeFixture::RunOwnerThreadComparison() noexcept
{
    StreamedTexture resident;
    rhi::BufferHandle residentVertices;
    rhi::BufferHandle residentIndices;
    rhi::TransferTicket transfer;
    uint64 unusedBytes = 0;
    uint64 unusedPeakResource = mBaselineResourceBytes;
    uint64 unusedPeakOccupied = 0;
    uint64 unusedPeakPadding = 0;
    if (allocateTexture(resident.Texture, nullptr) == false ||
        uploadMip(resident.Texture, REPRESENTATIVE_MIP_COARSE, transfer, unusedBytes, nullptr) == false ||
        finishTransfer(transfer, "prepare resident coarse mip") == false ||
        bindTexture(resident, REPRESENTATIVE_MIP_COARSE, 1, COARSE_PROBE_LOD) == false ||
        uploadMeshChunk(residentVertices,
                        residentIndices,
                        unusedBytes,
                        nullptr,
                        nullptr,
                        unusedPeakResource,
                        unusedPeakOccupied,
                        unusedPeakPadding) == false)
    {
        return false;
    }

    FrameSampleSet inactiveSamples;
    inactiveSamples.PeakResourceBytes = mBaselineResourceBytes;
    for (usize frameIndex = 0; frameIndex < TIMED_FRAME_COUNT; ++frameIndex)
    {
        const uint64 frameStarted = time::NowTicks();
        rhi::SubmissionToken completion;
        if (submitOnly(resident, residentVertices, residentIndices, completion) == false ||
            waitForReady(completion, "complete inactive frame") == false)
        {
            return false;
        }
        inactiveSamples.FrameNanoseconds[frameIndex] = time::NowTicks() - frameStarted;
        observeUsage(inactiveSamples.PeakResourceBytes,
                     inactiveSamples.PeakUploadOccupiedBytes,
                     inactiveSamples.PeakUploadPaddingBytes);
    }

    FrameSampleSet activeSamples;
    activeSamples.PeakResourceBytes = mBaselineResourceBytes;
    for (usize frameIndex = 0; frameIndex < TIMED_FRAME_COUNT; ++frameIndex)
    {
        const uint64 frameStarted = time::NowTicks();
        rhi::TextureHandle streamedTexture;
        rhi::BufferHandle streamedVertices;
        rhi::BufferHandle streamedIndices;
        rhi::TransferTicket coarseTicket;
        rhi::TransferTicket fineTicket;
        uint64 coarseBytes = 0;
        uint64 fineBytes = 0;
        uint64 meshBytes = 0;
        if (allocateTexture(streamedTexture, &activeSamples.CreateCalls) == false ||
            uploadMip(streamedTexture,
                      REPRESENTATIVE_MIP_COARSE,
                      coarseTicket,
                      coarseBytes,
                      &activeSamples.UploadCalls) == false)
        {
            return false;
        }
        observeUsage(activeSamples.PeakResourceBytes,
                     activeSamples.PeakUploadOccupiedBytes,
                     activeSamples.PeakUploadPaddingBytes);
        if (finishTransfer(coarseTicket, "complete active frame coarse mip") == false ||
            uploadMip(streamedTexture, REPRESENTATIVE_MIP_FINE, fineTicket, fineBytes, &activeSamples.UploadCalls) ==
                false)
        {
            return false;
        }
        observeUsage(activeSamples.PeakResourceBytes,
                     activeSamples.PeakUploadOccupiedBytes,
                     activeSamples.PeakUploadPaddingBytes);
        if (finishTransfer(fineTicket, "complete active frame fine mip") == false ||
            uploadMeshChunk(streamedVertices,
                            streamedIndices,
                            meshBytes,
                            &activeSamples.CreateCalls,
                            &activeSamples.UploadCalls,
                            activeSamples.PeakResourceBytes,
                            activeSamples.PeakUploadOccupiedBytes,
                            activeSamples.PeakUploadPaddingBytes) == false)
        {
            return false;
        }

        rhi::SubmissionToken completion;
        if (submitOnly(resident, residentVertices, residentIndices, completion) == false ||
            waitForReady(completion, "complete active frame") == false)
        {
            return false;
        }

        const uint64 destroyTextureStart = time::NowTicks();
        const RasterStatus textureDestroy = rhi::Destroy(mDevice, streamedTexture);
        activeSamples.DestroyCalls.Add(time::NowTicks() - destroyTextureStart);

        const uint64 destroyVerticesStart = time::NowTicks();
        const RasterStatus verticesDestroy = rhi::Destroy(mDevice, streamedVertices);
        activeSamples.DestroyCalls.Add(time::NowTicks() - destroyVerticesStart);

        const uint64 destroyIndicesStart = time::NowTicks();
        const RasterStatus indicesDestroy = rhi::Destroy(mDevice, streamedIndices);
        activeSamples.DestroyCalls.Add(time::NowTicks() - destroyIndicesStart);

        if (CheckStatus(textureDestroy, RasterStatus::Ready, "destroy active streamed texture") == false ||
            CheckStatus(verticesDestroy, RasterStatus::Ready, "destroy active streamed vertices") == false ||
            CheckStatus(indicesDestroy, RasterStatus::Ready, "destroy active streamed indices") == false)
        {
            return false;
        }
        activeSamples.UploadedBytes += coarseBytes + fineBytes + meshBytes;
        activeSamples.FrameNanoseconds[frameIndex] = time::NowTicks() - frameStarted;
    }

    printFrameSummary("gdc11_inactive", inactiveSamples);
    printFrameSummary("gdc11_active", activeSamples);

    return releaseBinding(resident, nullptr) == true &&
           CheckStatus(rhi::Destroy(mDevice, residentVertices), RasterStatus::Ready, "destroy resident vertices") ==
               true &&
           CheckStatus(rhi::Destroy(mDevice, residentIndices), RasterStatus::Ready, "destroy resident indices") == true;
}

bool RepresentativeFixture::Shutdown() noexcept
{
    if (mHasDevice == false)
    {
        return true;
    }
    auto destroyIfLive = [](RasterStatus status, const char* operation) noexcept -> bool {
        if (status == RasterStatus::Ready || status == RasterStatus::InvalidHandle)
        {
            return true;
        }
        return CheckStatus(status, RasterStatus::Ready, operation);
    };
    const bool isOk =
        destroyIfLive(rhi::Destroy(mDevice, mPipeline), "destroy representative pipeline") == true &&
        destroyIfLive(rhi::Destroy(mDevice, mLayout), "destroy representative layout") == true &&
        destroyIfLive(rhi::Destroy(mDevice, mVertexShader), "destroy representative vertex") == true &&
        destroyIfLive(rhi::Destroy(mDevice, mFragmentShader), "destroy representative fragment") == true &&
        destroyIfLive(rhi::Destroy(mDevice, mSampler), "destroy representative sampler") == true &&
        destroyIfLive(rhi::Destroy(mDevice, mTarget), "destroy representative target") == true;
    const rhi::DeviceStatus destroyed = rhi::DestroyDevice(mDevice);
    mHasDevice = false;
    if (destroyed != rhi::DeviceStatus::Ready)
    {
        std::fprintf(stderr,
                     "DestroyDevice for representative fixture returned %u\n",
                     static_cast<unsigned>(destroyed));
        return false;
    }
    return isOk;
}
} // namespace

namespace ludus::tests::mip_streaming
{
bool RunRepresentativeWorkload(const rhi::RasterShaderDescription& vertexCode,
                               const rhi::RasterShaderDescription& fragmentCode) noexcept
{
    RepresentativeFixture fixture;
    const bool hasPassed = fixture.Initialize(vertexCode, fragmentCode) == true &&
                           fixture.RunPass("rep_cold") == true && fixture.RunPass("rep_warm") == true &&
                           fixture.RunOwnerThreadComparison() == true;
    const bool hasShutdown = fixture.Shutdown() == true;
    return hasPassed == true && hasShutdown == true;
}
} // namespace ludus::tests::mip_streaming
