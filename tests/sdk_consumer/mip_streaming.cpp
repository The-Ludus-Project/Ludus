#include <ludus/content/content.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/runtime/resources/manager.h>

#include "mip_streaming.h"
#include "mip_streaming_trace.h"

#include <cinttypes>
#include <cstdio>

namespace
{
using namespace ludus::foundation;
namespace rhi = ludus::graphics::rhi;
using rhi::RasterStatus;

constexpr uint32 TEXTURE_EXTENT = 8;
constexpr uint32 COARSE_MIP = 2;
constexpr uint32 FINE_MIP = 1;
constexpr uint32 ALLOCATED_MIPS = COARSE_MIP + 1;
constexpr uint32 TARGET_EXTENT = 4;
constexpr uint32 RGBA_CHANNELS = 4;
constexpr uint32 CAMERA_COMPONENTS = 4;
constexpr uint8 FULL_CHANNEL = 255;
constexpr usize TRANSFER_BUDGET_BYTES = 1024;
constexpr uint64 RESOURCE_BUDGET_BYTES = 2048;
constexpr uint32 OVER_BUDGET_TEXTURE_EXTENT = 32;
constexpr uint64 WAIT_NANOSECONDS = time::Seconds(5).Nanoseconds;
constexpr uint32 COARSE_MASK = 1U << COARSE_MIP;
constexpr uint32 REFINED_MASK = COARSE_MASK | (1U << FINE_MIP);
constexpr uint32 INDEX_COUNT = 6;
constexpr uint32 VERTEX_COUNT = 4;

struct PlaneVertex
{
    float32 PositionMesh[2];
    float32 Uv[2];
};

struct Probe
{
    float32 Scale;
    float32 OriginalLod;
    uint8 RefinedRed;
    uint8 RefinedGreen;
};

// Thanks to Lance Williams, Pyramidal Parametrics (SIGGRAPH '83), "Parametric
// Interpolation", for the between-level interpolation tested here. This fixture
// uses explicitly initialized constant colors to isolate mip selection from UV filtering.
// https://www.cs.cmu.edu/afs/cs/academic/class/15869-f11/www/readings/williams83_mipmap.pdf
// The same fixed dolly positions and original texture LODs are used for
// coarse, pending and refined draws. LOD is log2(allocation width / projected
// width), with clip scale rounded for the tiny fixture. Probe zero straddles
// both resident mips.
constexpr Probe PROBES[]{
    {0.84F, 1.25F, 64, 191},
    {0.71F, 1.5F, 128, 128},
    {0.42F, 2.25F, FULL_CHANNEL, 0},
};
constexpr usize PROBE_COUNT = sizeof(PROBES) / sizeof(Probe);

struct Binding
{
    rhi::TextureHandle Texture;
    rhi::TextureViewHandle View;
    rhi::BufferHandle Cameras[PROBE_COUNT];
    rhi::BindingSetHandle Sets[PROBE_COUNT];
    uint32 BaseMip = 0;
    uint32 MipCount = 0;
};

template <typename Value, usize Count>
BorrowedView<const uint8> GetBytes(const Value (&values)[Count]) noexcept
{
    return {reinterpret_cast<const uint8*>(values), sizeof(values)};
}

bool Check(RasterStatus status, RasterStatus expected, const char* operation) noexcept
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

class StreamingFixture final
{
public:
    bool Initialize() noexcept;
    bool Run(const char* workload, uint64 started) noexcept;
    bool RunSharedRequesterSchedules() noexcept;
    bool Shutdown() noexcept;

private:
    bool runSharedSchedule(const char* scheduleName, bool shouldCancelSecond) const noexcept;
    template <typename Ticket>
    bool wait(Ticket ticket, const char* operation) const noexcept
    {
        const uint64 started = time::NowTicks();
        RasterStatus status = rhi::GetStatus(mDevice, ticket);
        while (status == RasterStatus::Pending && time::NowTicks() - started < WAIT_NANOSECONDS)
        {
            threading::YieldThread();
            status = rhi::GetStatus(mDevice, ticket);
        }
        return Check(status, RasterStatus::Ready, operation);
    }

    bool allocate(Binding& outBinding) const noexcept;
    template <uint32 Mip>
    bool requestMip(rhi::TextureHandle texture, RasterStatus expected, rhi::TransferTicket& outTicket) const noexcept;
    bool finishMip(rhi::TransferTicket& inoutTicket) const noexcept;
    bool checkResidency(rhi::TextureHandle texture, uint32 mask, uint64 bytes) const noexcept;
    bool bind(Binding& inoutBinding, uint32 baseMip, uint32 mipCount) const noexcept;
    bool retire(Binding& inoutBinding) const noexcept;
    bool submit(const Binding& binding,
                usize index,
                rhi::TextureHandle target,
                rhi::SubmissionToken& outCompletion) const noexcept;
    bool verify(rhi::SubmissionToken completion,
                rhi::TextureHandle target,
                const Binding& binding,
                usize index,
                const char* phase) const noexcept;
    bool sweep(const Binding& binding, const char* phase) const noexcept;
    void trace(const char* event, uint32 mask = 0, uint64 payloadBytes = 0) const noexcept;

    rhi::DeviceHandle mDevice;
    rhi::SurfaceHandle mSurface;
    rhi::TextureHandle mTarget;
    rhi::TextureHandle mRetainedTarget;
    rhi::BufferHandle mVertices;
    rhi::BufferHandle mIndices;
    rhi::SamplerHandle mSampler;
    rhi::RasterShaderHandle mVertexShader;
    rhi::RasterShaderHandle mFragmentShader;
    rhi::BindingLayoutHandle mLayout;
    rhi::RasterPipelineHandle mPipeline;
    const char* mWorkload = "setup";
    uint64 mStarted = 0;
};

bool StreamingFixture::Initialize() noexcept
{
    rhi::DeviceDescription device;
    device.Required.PortableRaster = true;
    device.RequiredProfile.FormatCount = 1;
    rhi::FormatRequirement& format = device.RequiredProfile.Formats[0];
    format.Uses.Sampled = true;
    format.Uses.Filterable = true;
    format.Uses.CopySource = true;
    format.Uses.CopyDestination = true;
    format.PartialViews = true;
    format.MinMipLevels = ALLOCATED_MIPS;
    device.Storage.TransferSlices = 2;
    device.Storage.TransferBytes = TRANSFER_BUDGET_BYTES;
    device.Storage.ResourceBytes = RESOURCE_BUDGET_BYTES;
    rhi::StartupInfo startup;
    const rhi::DeviceStatus created =
        rhi::CreateDevice({}, { .Width = TARGET_EXTENT, .Height = TARGET_EXTENT }, device, mDevice, mSurface, &startup);
    if (created != rhi::DeviceStatus::Ready)
    {
        std::fprintf(stderr,
                     "Native streaming device creation returned %u (error=%u, profile=%u)\n",
                     static_cast<unsigned>(created),
                     static_cast<unsigned>(startup.Error),
                     static_cast<unsigned>(startup.ProfileFailure.Requirement));
        return false;
    }

    constexpr PlaneVertex VERTICES[VERTEX_COUNT]{
        {{-1, 1}, {0, 0}},
        {{-1, -1}, {0, 1}},
        {{1, 1}, {1, 0}},
        {{1, -1}, {1, 1}},
    };
    constexpr uint16 INDICES[INDEX_COUNT]{0, 1, 2, 2, 1, 3};
    constexpr rhi::TextureDescription TARGET{ .Width = TARGET_EXTENT, .Height = TARGET_EXTENT, .Attachment = true };
    const rhi::RasterShaderDescription vertexCode = ludus::shaders::mip_streaming::Vertex();
    const rhi::RasterShaderDescription fragmentCode = ludus::shaders::mip_streaming::Fragment();
    // CameraSettings is referenced by both stages. Use the fixture's union layout.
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
    if (Check(rhi::CreateBuffer(mDevice, {rhi::BufferRole::Vertex, sizeof(VERTICES)}, GetBytes(VERTICES), mVertices),
              RasterStatus::Ready,
              "create plane vertices") == false ||
        Check(rhi::CreateBuffer(mDevice, {rhi::BufferRole::Index16, sizeof(INDICES)}, GetBytes(INDICES), mIndices),
              RasterStatus::Ready,
              "create plane indices") == false ||
        Check(rhi::CreateTexture(mDevice, TARGET, {}, mTarget), RasterStatus::Ready, "create sweep target") == false ||
        Check(rhi::CreateTexture(mDevice, TARGET, {}, mRetainedTarget),
              RasterStatus::Ready,
              "create retained target") == false ||
        Check(rhi::CreateSampler(mDevice,
                                 { .Filter = rhi::RasterFilter::Linear, .MipFilter = rhi::RasterMipFilter::Linear },
                                 mSampler),
              RasterStatus::Ready,
              "create trilinear sampler") == false ||
        Check(rhi::CreateRasterShader(mDevice, vertexCode, mVertexShader),
              RasterStatus::Ready,
              "create streaming vertex shader") == false ||
        Check(rhi::CreateRasterShader(mDevice, fragmentCode, mFragmentShader),
              RasterStatus::Ready,
              "create streaming fragment shader") == false ||
        Check(rhi::CreateBindingLayout(mDevice, BINDINGS, mLayout), RasterStatus::Ready, "create streaming layout") ==
            false)
    {
        return false;
    }

    constexpr uint32 UV_OFFSET = sizeof(PlaneVertex::PositionMesh);
    constexpr rhi::RasterVertexStream STREAMS[]{{sizeof(PlaneVertex), false}};
    constexpr rhi::RasterVertexAttribute ATTRIBUTES[]{
        {0, 0, 0, rhi::RasterVertexFormat::Float2},
        {1, 0, UV_OFFSET, rhi::RasterVertexFormat::Float2},
    };
    return Check(rhi::CreateRasterPipeline(mDevice,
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
                 "create streaming pipeline");
}

bool StreamingFixture::allocate(Binding& outBinding) const noexcept
{
    return Check(rhi::CreateTexture(mDevice,
                                    {
                                        .Width = TEXTURE_EXTENT,
                                        .Height = TEXTURE_EXTENT,
                                        .MipLevels = ALLOCATED_MIPS,
                                        .DeferredInitialization = true,
                                    },
                                    {},
                                    outBinding.Texture),
                 RasterStatus::Ready,
                 "allocate deferred texture");
}

template <uint32 Mip>
bool StreamingFixture::requestMip(rhi::TextureHandle texture,
                                  RasterStatus expected,
                                  rhi::TransferTicket& outTicket) const noexcept
{
    constexpr uint32 EXTENT = TEXTURE_EXTENT >> Mip;
    constexpr usize ROW_BYTES = EXTENT * RGBA_CHANNELS;
    uint8 pixels[EXTENT * ROW_BYTES]{};
    for (usize offset = 0; offset < sizeof(pixels); offset += RGBA_CHANNELS)
    {
        pixels[offset] = Mip == COARSE_MIP ? FULL_CHANNEL : 0;
        pixels[offset + 1] = Mip == FINE_MIP ? FULL_CHANNEL : 0;
        pixels[offset + RGBA_CHANNELS - 1] = FULL_CHANNEL;
    }
    return Check(rhi::RequestTextureUpdate(mDevice,
                                           texture,
                                           {Mip, 0, 0, EXTENT, EXTENT},
                                           pixels,
                                           sizeof(pixels),
                                           ROW_BYTES,
                                           outTicket),
                 expected,
                 "request mip transfer");
}

bool StreamingFixture::finishMip(rhi::TransferTicket& inoutTicket) const noexcept
{
    return wait(inoutTicket, "complete mip transfer") == true &&
           Check(rhi::Release(mDevice, inoutTicket), RasterStatus::Ready, "release completed mip transfer");
}

bool StreamingFixture::checkResidency(rhi::TextureHandle texture, uint32 mask, uint64 bytes) const noexcept
{
    rhi::TextureResidency residency;
    if (Check(rhi::GetTextureResidency(mDevice, texture, residency), RasterStatus::Ready, "read mip residency") ==
        false)
    {
        return false;
    }
    if (residency.MipLevels == ALLOCATED_MIPS && residency.InitializedMips == mask &&
        residency.InitializedBytes == bytes)
    {
        return true;
    }
    std::fprintf(stderr,
                 "Residency mismatch, mask=%u bytes=%" PRIu64 " levels=%u\n",
                 residency.InitializedMips,
                 residency.InitializedBytes,
                 residency.MipLevels);
    return false;
}

bool StreamingFixture::bind(Binding& inoutBinding, uint32 baseMip, uint32 mipCount) const noexcept
{
    if (Check(rhi::CreateTextureView(mDevice,
                                     inoutBinding.Texture,
                                     { .BaseMip = baseMip, .MipCount = mipCount },
                                     inoutBinding.View),
              RasterStatus::Ready,
              "create resident mip view") == false)
    {
        return false;
    }
    inoutBinding.BaseMip = baseMip;
    inoutBinding.MipCount = mipCount;
    for (usize index = 0; index < PROBE_COUNT; ++index)
    {
        const float32 camera[CAMERA_COMPONENTS]{PROBES[index].Scale,
                                                PROBES[index].OriginalLod,
                                                static_cast<float32>(baseMip),
                                                0};
        if (Check(rhi::CreateBuffer(mDevice,
                                    {rhi::BufferRole::Uniform, sizeof(camera)},
                                    GetBytes(camera),
                                    inoutBinding.Cameras[index]),
                  RasterStatus::Ready,
                  "create camera buffer") == false)
        {
            return false;
        }
        const rhi::RasterBindingResource resources[]{
            { .Buffer = inoutBinding.Cameras[index], .Size = sizeof(camera) },
            { .Binding = 1, .Texture = inoutBinding.View },
            { .Binding = 2, .Sampler = mSampler },
        };
        if (Check(rhi::CreateBindingSet(mDevice, mLayout, resources, inoutBinding.Sets[index]),
                  RasterStatus::Ready,
                  "create immutable mip binding") == false)
        {
            return false;
        }
    }
    return true;
}

bool StreamingFixture::retire(Binding& inoutBinding) const noexcept
{
    for (usize index = 0; index < PROBE_COUNT; ++index)
    {
        if (Check(rhi::Destroy(mDevice, inoutBinding.Cameras[index]), RasterStatus::Ready, "retire camera buffer") ==
                false ||
            Check(rhi::Destroy(mDevice, inoutBinding.Sets[index]), RasterStatus::Ready, "retire mip binding") == false)
        {
            return false;
        }
    }
    return true;
}

bool StreamingFixture::submit(const Binding& binding,
                              usize index,
                              rhi::TextureHandle target,
                              rhi::SubmissionToken& outCompletion) const noexcept
{
    if (rhi::BeginFrame(mDevice, mSurface) != rhi::DeviceStatus::Ready)
    {
        std::fputs("Could not begin native streaming frame\n", stderr);
        return false;
    }
    constexpr usize VERTEX_BYTES = VERTEX_COUNT * sizeof(PlaneVertex);
    const rhi::RasterVertexSlice slices[]{{mVertices, 0, VERTEX_BYTES}};
    const rhi::RasterDraw draw{mPipeline, binding.Sets[index], slices, mIndices, 0, INDEX_COUNT, VERTEX_COUNT};
    return Check(rhi::BeginRasterPass(mDevice,
                                      {
                                          .Color = target,
                                      }),
                 RasterStatus::Ready,
                 "begin streamed raster pass") == true &&
           Check(rhi::DrawIndexed(mDevice, draw), RasterStatus::Ready, "draw streamed plane") == true &&
           Check(rhi::EndFrame(mDevice, outCompletion), RasterStatus::Ready, "submit streamed frame");
}

bool StreamingFixture::verify(rhi::SubmissionToken completion,
                              rhi::TextureHandle target,
                              const Binding& binding,
                              usize index,
                              const char* phase) const noexcept
{
    uint8 pixel[RGBA_CHANNELS]{};
    rhi::ReadbackTicket readback;
    constexpr rhi::TextureRegion CENTER_PIXEL{0, TARGET_EXTENT / 2, TARGET_EXTENT / 2, 1, 1};
    if (Check(rhi::RequestTextureReadback(mDevice, target, CENTER_PIXEL, RGBA_CHANNELS, readback),
              RasterStatus::Pending,
              "read streamed pixel") == false ||
        wait(completion, "complete streamed frame") == false ||
        wait(readback, "complete streamed pixel readback") == false ||
        Check(rhi::CopyReadback(mDevice, readback, pixel, sizeof(pixel)), RasterStatus::Ready, "copy pixel") == false ||
        Check(rhi::Release(mDevice, readback), RasterStatus::Ready, "release pixel readback") == false)
    {
        return false;
    }
    const bool hasFine = binding.BaseMip == FINE_MIP;
    const uint8 expectedRed = hasFine == true ? PROBES[index].RefinedRed : FULL_CHANNEL;
    const uint8 expectedGreen = hasFine == true ? PROBES[index].RefinedGreen : 0;
    const int32 redError = static_cast<int32>(pixel[0]) - expectedRed;
    const int32 greenError = static_cast<int32>(pixel[1]) - expectedGreen;
    std::printf("%s,%s,%" PRIu64 ",lod=%.2f,base=%u,count=%u,rgba=%u/%u/%u/%u\n",
                mWorkload,
                phase,
                time::NowTicks() - mStarted,
                static_cast<double>(PROBES[index].OriginalLod),
                binding.BaseMip,
                binding.MipCount,
                unsigned{pixel[0]},
                unsigned{pixel[1]},
                unsigned{pixel[2]},
                unsigned{pixel[RGBA_CHANNELS - 1]});
    // Round-to-nearest UNORM8 ties and native filtering precision can differ by one code.
    const int32 tolerance = hasFine == true && expectedGreen != 0 ? 1 : 0;
    if (redError < -tolerance || redError > tolerance || greenError < -tolerance || greenError > tolerance ||
        pixel[2] != binding.MipCount || pixel[RGBA_CHANNELS - 1] != FULL_CHANNEL)
    {
        std::fprintf(stderr,
                     "Unexpected scene-linear sample at %s probe %zu (expected R=%u G=%u)\n",
                     phase,
                     index,
                     unsigned{expectedRed},
                     unsigned{expectedGreen});
        return false;
    }
    return true;
}

bool StreamingFixture::sweep(const Binding& binding, const char* phase) const noexcept
{
    for (usize index = 0; index < PROBE_COUNT; ++index)
    {
        rhi::SubmissionToken completion;
        if (submit(binding, index, mTarget, completion) == false ||
            verify(completion, mTarget, binding, index, phase) == false)
        {
            return false;
        }
    }
    return true;
}

void StreamingFixture::trace(const char* event, uint32 mask, uint64 payloadBytes) const noexcept
{
    rhi::StorageUsage usage;
    if (rhi::GetStorageUsage(mDevice, usage) == RasterStatus::Ready)
    {
        std::printf("%s,%s,%" PRIu64 ",mask=%u,payload_bytes=%" PRIu64 ",logical_resource_bytes=%" PRIu64
                    ",detached_records=%" PRIu64 "\n",
                    mWorkload,
                    event,
                    time::NowTicks() - mStarted,
                    mask,
                    payloadBytes,
                    usage.ResourceBytes,
                    usage.DetachedRecords);
    }
}

bool StreamingFixture::Run(const char* workload, uint64 started) noexcept
{
    constexpr uint64 COARSE_BYTES = (TEXTURE_EXTENT >> COARSE_MIP) * (TEXTURE_EXTENT >> COARSE_MIP) * RGBA_CHANNELS;
    constexpr uint64 FINE_BYTES = (TEXTURE_EXTENT >> FINE_MIP) * (TEXTURE_EXTENT >> FINE_MIP) * RGBA_CHANNELS;
    mWorkload = workload;
    mStarted = started;
    rhi::StorageUsage baseline;
    if (Check(rhi::GetStorageUsage(mDevice, baseline), RasterStatus::Ready, "read baseline storage") == false)
    {
        return false;
    }
    trace("start");
    Binding coarse;
    Binding replacement;
    rhi::TransferTicket transfer;
    if (allocate(coarse) == false || requestMip<0>(coarse.Texture, RasterStatus::CapacityExceeded, transfer) == false ||
        checkResidency(coarse.Texture, 0, 0) == false)
    {
        return false;
    }
    trace("over_budget_mip_rejected");
    if (requestMip<COARSE_MIP>(coarse.Texture, RasterStatus::Pending, transfer) == false ||
        finishMip(transfer) == false || checkResidency(coarse.Texture, COARSE_MASK, COARSE_BYTES) == false ||
        bind(coarse, COARSE_MIP, 1) == false)
    {
        return false;
    }
    trace("coarse_published", COARSE_MASK, COARSE_BYTES);
    constexpr rhi::TextureDescription OVERSIZED
    {
        .Width = OVER_BUDGET_TEXTURE_EXTENT,
        .Height = OVER_BUDGET_TEXTURE_EXTENT,
        .DeferredInitialization = true,
    };
    rhi::TextureHandle rejected;
    if (Check(rhi::CreateTexture(mDevice, OVERSIZED, {}, rejected),
              RasterStatus::CapacityExceeded,
              "reject over-budget replacement allocation") == false ||
        rhi::IsNull(rejected) == false)
    {
        return false;
    }
    trace("over_budget_allocation_rejected", COARSE_MASK);
    if (sweep(coarse, "coarse_sample") == false || allocate(replacement) == false ||
        requestMip<COARSE_MIP>(replacement.Texture, RasterStatus::Pending, transfer) == false ||
        finishMip(transfer) == false)
    {
        return false;
    }

    // Cancel one generation after its real GPU transfer was admitted. Keep the
    // published binding while the obsolete allocation and upload retire.
    if (requestMip<FINE_MIP>(replacement.Texture, RasterStatus::Pending, transfer) == false)
    {
        return false;
    }
    const rhi::TransferTicket stale = transfer;
    const rhi::TextureHandle staleTexture = replacement.Texture;
    if (Check(rhi::Release(mDevice, transfer), RasterStatus::Ready, "cancel obsolete refinement") == false ||
        Check(rhi::Destroy(mDevice, replacement.Texture), RasterStatus::Ready, "retire obsolete texture") == false ||
        allocate(replacement) == false ||
        requestMip<COARSE_MIP>(replacement.Texture, RasterStatus::Pending, transfer) == false ||
        Check(rhi::GetStatus(mDevice, stale), RasterStatus::InvalidHandle, "reject stale ticket") == false ||
        Check(rhi::GetStatus(mDevice, staleTexture), RasterStatus::InvalidHandle, "reject obsolete texture") == false ||
        finishMip(transfer) == false)
    {
        return false;
    }
    trace("cancelled_generation_rejected", COARSE_MASK, FINE_BYTES);
    if (requestMip<FINE_MIP>(replacement.Texture, RasterStatus::Pending, transfer) == false ||
        checkResidency(replacement.Texture, COARSE_MASK, COARSE_BYTES) == false)
    {
        return false;
    }
    trace("fine_requested", COARSE_MASK, FINE_BYTES);
    if (sweep(coarse, "pending_publication_sample") == false || finishMip(transfer) == false ||
        checkResidency(replacement.Texture, REFINED_MASK, COARSE_BYTES + FINE_BYTES) == false)
    {
        return false;
    }

    trace("fine_ready", REFINED_MASK, FINE_BYTES);
    if (bind(replacement, FINE_MIP, 2) == false)
    {
        return false;
    }

    // The published sets retain the original view and backing allocation even
    // after the public texture and view handles have been destroyed.
    rhi::SubmissionToken retained;
    constexpr usize RETAINED_PROBE = 0;
    if (Check(rhi::Destroy(mDevice, coarse.Texture), RasterStatus::Ready, "detach old texture") == false ||
        Check(rhi::Destroy(mDevice, coarse.View), RasterStatus::Ready, "detach old view") == false ||
        submit(coarse, RETAINED_PROBE, mRetainedTarget, retained) == false)
    {
        return false;
    }
    if (retire(coarse) == false)
    {
        return false;
    }
    const RasterStatus oldFrame = rhi::GetStatus(mDevice, retained);
    if (oldFrame != RasterStatus::Ready && oldFrame != RasterStatus::Pending)
    {
        return Check(oldFrame, RasterStatus::Ready, "query previous frame after binding release");
    }
    rhi::StorageUsage afterRelease;
    if (Check(rhi::GetStorageUsage(mDevice, afterRelease), RasterStatus::Ready, "read in-flight storage") == false ||
        (oldFrame == RasterStatus::Pending && afterRelease.DetachedRecords <= baseline.DetachedRecords))
    {
        std::fputs("Pending frame did not retain detached resources\n", stderr);
        return false;
    }
    trace(oldFrame == RasterStatus::Pending ? "old_binding_released_in_flight" : "old_frame_completed_during_release");
    trace("refined_published", REFINED_MASK, COARSE_BYTES + FINE_BYTES);
    if (sweep(replacement, "refined_sample") == false ||
        verify(retained, mRetainedTarget, coarse, RETAINED_PROBE, "retained_old_sample") == false ||
        retire(replacement) == false ||
        Check(rhi::Destroy(mDevice, replacement.View), RasterStatus::Ready, "release refined view") == false ||
        Check(rhi::Destroy(mDevice, replacement.Texture), RasterStatus::Ready, "release refined texture") == false)
    {
        return false;
    }
    rhi::StorageUsage finalUsage;
    if (Check(rhi::GetStorageUsage(mDevice, finalUsage), RasterStatus::Ready, "read retired storage") == false ||
        finalUsage.ResourceBytes != baseline.ResourceBytes || finalUsage.DetachedRecords != baseline.DetachedRecords)
    {
        std::fputs("Streamed resource storage did not return to baseline\n", stderr);
        return false;
    }
    trace("complete");
    return true;
}

// Thanks to Mangala Gowri Nanda, Christian Grothoff and Satish Chandra,
// "Deriving Object Typestates in the Presence of Inter-Object References"
// (OOPSLA '05, Section 1 and Figure 1), for modeling how distinct requester
// states interact with one shared upload and its resident binding.
// https://grothoff.org/christian/percolator.pdf
namespace shared_mip
{
namespace resources = ludus::resources;
namespace content = ludus::content;

constexpr uint64 COARSE_BYTES = (TEXTURE_EXTENT >> COARSE_MIP) * (TEXTURE_EXTENT >> COARSE_MIP) * RGBA_CHANNELS;
constexpr uint64 FINE_BYTES = (TEXTURE_EXTENT >> FINE_MIP) * (TEXTURE_EXTENT >> FINE_MIP) * RGBA_CHANNELS;
constexpr uint64 PREPARATION_RESERVATION_BYTES = FINE_BYTES;
constexpr uint64 RESIDENT_RESERVATION_BYTES = COARSE_BYTES + FINE_BYTES;
constexpr uint32 SERVICE_WORK_ITEMS = 16;
constexpr uint32 MAX_SERVICE_POLLS = 64;
constexpr content::Kind STREAMED_KIND = content::Kind::Level;

enum class JobStage : uint8
{
    Idle,
    UploadingCoarse,
    UploadingFine,
    Ready,
};

struct Job final
{
    rhi::TextureHandle Texture;
    rhi::TransferTicket CoarseTicket;
    rhi::TransferTicket FineTicket;
    JobStage Stage = JobStage::Idle;
    bool IsUsed = false;
    bool IsCancelled = false;
};

struct AdapterContext final
{
    rhi::DeviceHandle Device;
    Job Slot;
    uint64 Epoch = 1;
    uint32 AdmittedUploads = 0;
    uint32 CancelCalls = 0;
    uint32 RetireCalls = 0;
    bool ShouldHoldCompletion = true;
};

template <uint32 Mip>
RasterStatus
SubmitMipTransfer(rhi::DeviceHandle device, rhi::TextureHandle texture, rhi::TransferTicket& outTicket) noexcept
{
    constexpr uint32 EXTENT = TEXTURE_EXTENT >> Mip;
    constexpr usize ROW_BYTES = EXTENT * RGBA_CHANNELS;
    uint8 pixels[EXTENT * ROW_BYTES]{};
    for (usize offset = 0; offset < sizeof(pixels); offset += RGBA_CHANNELS)
    {
        pixels[offset] = Mip == COARSE_MIP ? FULL_CHANNEL : 0;
        pixels[offset + 1] = Mip == FINE_MIP ? FULL_CHANNEL : 0;
        pixels[offset + RGBA_CHANNELS - 1] = FULL_CHANNEL;
    }
    return rhi::RequestTextureUpdate(device,
                                     texture,
                                     {Mip, 0, 0, EXTENT, EXTENT},
                                     pixels,
                                     sizeof(pixels),
                                     ROW_BYTES,
                                     outTicket);
}

uint64 GetAdapterEpoch(void* contextPointer) noexcept
{
    return static_cast<AdapterContext*>(contextPointer)->Epoch;
}

resources::Status BeginSharedJob(void* contextPointer, const content::Resource&, void*& outCandidate) noexcept
{
    AdapterContext& context = *static_cast<AdapterContext*>(contextPointer);
    if (context.Slot.IsUsed == true)
    {
        return resources::Status::QueueFull;
    }
    rhi::TextureHandle texture;
    if (rhi::CreateTexture(context.Device,
                           {
                               .Width = TEXTURE_EXTENT,
                               .Height = TEXTURE_EXTENT,
                               .MipLevels = ALLOCATED_MIPS,
                               .DeferredInitialization = true,
                           },
                           {},
                           texture) != RasterStatus::Ready)
    {
        return resources::Status::Failed;
    }
    rhi::TransferTicket coarseTicket;
    if (SubmitMipTransfer<COARSE_MIP>(context.Device, texture, coarseTicket) != RasterStatus::Pending)
    {
        (void)rhi::Destroy(context.Device, texture);
        return resources::Status::Failed;
    }
    context.Slot = {};
    context.Slot.Texture = texture;
    context.Slot.CoarseTicket = coarseTicket;
    context.Slot.Stage = JobStage::UploadingCoarse;
    context.Slot.IsUsed = true;
    outCandidate = &context.Slot;
    return resources::Status::Pending;
}

resources::Status PollSharedJob(void* contextPointer, void* candidatePointer, const void*& outPayload) noexcept
{
    AdapterContext& context = *static_cast<AdapterContext*>(contextPointer);
    Job& job = *static_cast<Job*>(candidatePointer);
    if (job.Stage == JobStage::UploadingCoarse)
    {
        const RasterStatus coarseStatus = rhi::GetStatus(context.Device, job.CoarseTicket);
        if (coarseStatus == RasterStatus::Pending)
        {
            return resources::Status::Pending;
        }
        if (coarseStatus != RasterStatus::Ready ||
            rhi::Release(context.Device, job.CoarseTicket) != RasterStatus::Ready)
        {
            return resources::Status::Failed;
        }
        if (SubmitMipTransfer<FINE_MIP>(context.Device, job.Texture, job.FineTicket) != RasterStatus::Pending)
        {
            return resources::Status::Failed;
        }
        ++context.AdmittedUploads;
        job.Stage = JobStage::UploadingFine;
        return resources::Status::Pending;
    }
    if (job.Stage == JobStage::UploadingFine)
    {
        if (context.ShouldHoldCompletion == true)
        {
            return resources::Status::Pending;
        }
        const RasterStatus fineStatus = rhi::GetStatus(context.Device, job.FineTicket);
        if (fineStatus == RasterStatus::Pending)
        {
            return resources::Status::Pending;
        }
        if (fineStatus != RasterStatus::Ready || rhi::Release(context.Device, job.FineTicket) != RasterStatus::Ready)
        {
            return resources::Status::Failed;
        }
        job.Stage = JobStage::Ready;
        outPayload = &job.Texture;
        return resources::Status::Ok;
    }
    if (job.Stage == JobStage::Ready)
    {
        outPayload = &job.Texture;
        return resources::Status::Ok;
    }
    return resources::Status::Failed;
}

void CancelSharedJob(void* contextPointer, void* candidatePointer) noexcept
{
    AdapterContext& context = *static_cast<AdapterContext*>(contextPointer);
    Job& job = *static_cast<Job*>(candidatePointer);
    job.IsCancelled = true;
    ++context.CancelCalls;
}

resources::Status RetireSharedJob(void* contextPointer, void* candidatePointer) noexcept
{
    AdapterContext& context = *static_cast<AdapterContext*>(contextPointer);
    Job& job = *static_cast<Job*>(candidatePointer);
    if (job.Stage == JobStage::UploadingCoarse)
    {
        const RasterStatus coarseStatus = rhi::GetStatus(context.Device, job.CoarseTicket);
        if (coarseStatus == RasterStatus::Pending)
        {
            return resources::Status::Pending;
        }
        if (coarseStatus != RasterStatus::InvalidHandle &&
            rhi::Release(context.Device, job.CoarseTicket) != RasterStatus::Ready)
        {
            return resources::Status::Failed;
        }
    }
    else if (job.Stage == JobStage::UploadingFine)
    {
        if (context.ShouldHoldCompletion == true)
        {
            return resources::Status::Pending;
        }
        const RasterStatus fineStatus = rhi::GetStatus(context.Device, job.FineTicket);
        if (fineStatus == RasterStatus::Pending)
        {
            return resources::Status::Pending;
        }
        if (fineStatus != RasterStatus::InvalidHandle &&
            rhi::Release(context.Device, job.FineTicket) != RasterStatus::Ready)
        {
            return resources::Status::Failed;
        }
    }
    if (rhi::IsNull(job.Texture) == false && rhi::Destroy(context.Device, job.Texture) != RasterStatus::Ready)
    {
        return resources::Status::Failed;
    }
    job = {};
    ++context.RetireCalls;
    return resources::Status::Ok;
}

resources::Status ValidateSharedJob(void*, const void* payloadPointer) noexcept
{
    if (payloadPointer == nullptr)
    {
        return resources::Status::InvalidState;
    }
    const rhi::TextureHandle& texture = *static_cast<const rhi::TextureHandle*>(payloadPointer);
    return rhi::IsNull(texture) == false ? resources::Status::Ok : resources::Status::InvalidState;
}

const char* FormatRequestState(resources::RequestState state) noexcept
{
    switch (state)
    {
        case resources::RequestState::Queued:
            return "Queued";
        case resources::RequestState::Working:
            return "Working";
        case resources::RequestState::Ready:
            return "Ready";
        case resources::RequestState::Failed:
            return "Failed";
        case resources::RequestState::Cancelled:
            return "Cancelled";
    }
    return "Unknown";
}
} // namespace shared_mip

bool StreamingFixture::runSharedSchedule(const char* scheduleName, bool shouldCancelSecond) const noexcept
{
    namespace resources = shared_mip::resources;
    namespace content = shared_mip::content;

    rhi::StorageUsage baseline;
    if (Check(rhi::GetStorageUsage(mDevice, baseline), RasterStatus::Ready, "read shared schedule baseline") == false)
    {
        return false;
    }

    Binding coarse;
    rhi::TransferTicket coarseTicket;
    if (allocate(coarse) == false ||
        requestMip<COARSE_MIP>(coarse.Texture, RasterStatus::Pending, coarseTicket) == false ||
        finishMip(coarseTicket) == false ||
        checkResidency(coarse.Texture, COARSE_MASK, shared_mip::COARSE_BYTES) == false ||
        bind(coarse, COARSE_MIP, 1) == false)
    {
        return false;
    }

    content::Resource entry;
    if (entry.Id.Set("texture/shared-fine") == false || entry.Path.Set("shared-fine.bin") == false)
    {
        std::fputs("Failed to populate shared fine mip catalog entry\n", stderr);
        return false;
    }
    entry.Type = shared_mip::STREAMED_KIND;
    content::Catalog catalog;
    if (catalog.Put(entry) != content::Status::Ok)
    {
        std::fputs("Failed to insert shared fine mip catalog entry\n", stderr);
        return false;
    }

    shared_mip::AdapterContext context;
    context.Device = mDevice;
    context.ShouldHoldCompletion = true;
    resources::Adapter adapter;
    adapter.Type = shared_mip::STREAMED_KIND;
    adapter.Context = &context;
    adapter.Peak = {shared_mip::PREPARATION_RESERVATION_BYTES, shared_mip::RESIDENT_RESERVATION_BYTES};
    adapter.Epoch = &shared_mip::GetAdapterEpoch;
    adapter.Begin = &shared_mip::BeginSharedJob;
    adapter.Poll = &shared_mip::PollSharedJob;
    adapter.Cancel = &shared_mip::CancelSharedJob;
    adapter.Retire = &shared_mip::RetireSharedJob;
    adapter.Validate = &shared_mip::ValidateSharedJob;
    adapter.MaxCandidates = 1;

    resources::Manager manager;
    resources::AssetHandle asset;
    resources::ScopeHandle scopeFirst;
    resources::ScopeHandle scopeSecond;
    content::ResourceId scopeFirstName;
    content::ResourceId scopeSecondName;
    if (scopeFirstName.Set("scope/requester-a") == false || scopeSecondName.Set("scope/requester-b") == false ||
        manager.Initialize(catalog, &adapter, 1) != resources::Status::Ok ||
        manager.Resolve(entry.Id, shared_mip::STREAMED_KIND, asset) != resources::Status::Ok ||
        manager.OpenScope(scopeFirstName, scopeFirst) != resources::Status::Ok ||
        manager.OpenScope(scopeSecondName, scopeSecond) != resources::Status::Ok)
    {
        std::fputs("Failed to initialize coordinator for shared fine mip schedule\n", stderr);
        return false;
    }

    resources::RequestHandle requestFirst;
    if (manager.BeginAcquire(scopeFirst, asset, requestFirst) != resources::Status::Ok)
    {
        std::fputs("Requester A acquisition failed\n", stderr);
        return false;
    }
    const uint64 admitStarted = time::NowTicks();
    while (context.Slot.Stage != shared_mip::JobStage::UploadingFine &&
           time::NowTicks() - admitStarted < WAIT_NANOSECONDS)
    {
        manager.Service(shared_mip::SERVICE_WORK_ITEMS);
        threading::YieldThread();
    }
    if (context.Slot.Stage != shared_mip::JobStage::UploadingFine || context.AdmittedUploads != 1 ||
        checkResidency(context.Slot.Texture, COARSE_MASK, shared_mip::COARSE_BYTES) == false)
    {
        std::fputs("Shared fine mip upload was not admitted in held pending state\n", stderr);
        return false;
    }

    resources::RequestHandle requestSecond;
    if (manager.BeginAcquire(scopeSecond, asset, requestSecond) != resources::Status::Ok)
    {
        std::fputs("Requester B join failed\n", stderr);
        return false;
    }
    manager.Service(shared_mip::SERVICE_WORK_ITEMS);
    const resources::Snapshot sharedSnapshot = manager.Inspect();
    if (context.AdmittedUploads != 1 || sharedSnapshot.Operations != 1 ||
        sharedSnapshot.PreparationBytes != shared_mip::PREPARATION_RESERVATION_BYTES ||
        sharedSnapshot.ResidentBytes != shared_mip::RESIDENT_RESERVATION_BYTES)
    {
        std::fputs("Coordinator did not deduplicate shared fine mip upload and reservations\n", stderr);
        return false;
    }

    if (manager.Cancel(requestFirst) != resources::Status::Ok)
    {
        std::fputs("Cancelling requester A failed\n", stderr);
        return false;
    }
    resources::RequestInfo firstInfo;
    if (manager.GetRequest(requestFirst, firstInfo) != resources::Status::Ok ||
        firstInfo.State != resources::RequestState::Cancelled || context.CancelCalls != 0)
    {
        std::fputs("Cancelling requester A unexpectedly affected shared upload\n", stderr);
        return false;
    }

    const bool isCoarsePendingOk = sweep(coarse, scheduleName);
    if (isCoarsePendingOk == false)
    {
        return false;
    }

    rhi::SubmissionToken retainedCoarse;
    if (shouldCancelSecond == true)
    {
        if (manager.Cancel(requestSecond) != resources::Status::Ok || context.CancelCalls != 1)
        {
            std::fputs("Cancelling final requester B did not signal shared upload cancellation\n", stderr);
            return false;
        }
        constexpr usize RETAINED_PROBE = 0;
        if (submit(coarse, RETAINED_PROBE, mRetainedTarget, retainedCoarse) == false)
        {
            return false;
        }
    }

    context.ShouldHoldCompletion = false;
    const uint64 completeStarted = time::NowTicks();
    resources::RequestInfo secondInfo;
    if (shouldCancelSecond == false)
    {
        while (time::NowTicks() - completeStarted < WAIT_NANOSECONDS)
        {
            manager.Service(shared_mip::SERVICE_WORK_ITEMS);
            if (manager.GetRequest(requestSecond, secondInfo) == resources::Status::Ok &&
                secondInfo.State != resources::RequestState::Queued &&
                secondInfo.State != resources::RequestState::Working)
            {
                break;
            }
            threading::YieldThread();
        }
        if (manager.GetRequest(requestFirst, firstInfo) != resources::Status::Ok ||
            firstInfo.State != resources::RequestState::Cancelled ||
            secondInfo.State != resources::RequestState::Ready || context.AdmittedUploads != 1 ||
            context.CancelCalls != 0)
        {
            std::fputs("Unexpected shared requester outcomes when cancelling A only\n", stderr);
            return false;
        }
    }
    else
    {
        while (manager.Inspect().Versions != 0 && time::NowTicks() - completeStarted < WAIT_NANOSECONDS)
        {
            manager.Service(shared_mip::SERVICE_WORK_ITEMS);
            threading::YieldThread();
        }
        if (manager.GetRequest(requestFirst, firstInfo) != resources::Status::Ok ||
            manager.GetRequest(requestSecond, secondInfo) != resources::Status::Ok ||
            firstInfo.State != resources::RequestState::Cancelled ||
            secondInfo.State != resources::RequestState::Cancelled || context.AdmittedUploads != 1 ||
            context.CancelCalls != 1 || manager.Inspect().Versions != 0 || context.RetireCalls != 1)
        {
            std::fputs("Unexpected shared requester outcomes when cancelling both A and B\n", stderr);
            return false;
        }
    }

    bool isFineVerified = false;
    uint32 publishedMask = COARSE_MASK;
    if (shouldCancelSecond == false)
    {
        resources::Lease lease;
        const void* payloadOrNull = nullptr;
        if (manager.TakeLease(requestSecond, lease) != resources::Status::Ok ||
            manager.Borrow(lease.Token(), shared_mip::STREAMED_KIND, payloadOrNull) != resources::Status::Ok ||
            payloadOrNull == nullptr)
        {
            std::fputs("Could not claim or borrow ready lease for requester B\n", stderr);
            return false;
        }
        Binding replacement;
        replacement.Texture = *static_cast<const rhi::TextureHandle*>(payloadOrNull);
        if (checkResidency(replacement.Texture, REFINED_MASK, shared_mip::RESIDENT_RESERVATION_BYTES) == false ||
            bind(replacement, FINE_MIP, 2) == false || sweep(replacement, "shared_fine_ready") == false ||
            retire(replacement) == false ||
            Check(rhi::Destroy(mDevice, replacement.View), RasterStatus::Ready, "destroy shared replacement view") ==
                false)
        {
            return false;
        }
        publishedMask = REFINED_MASK;
        isFineVerified = true;
        if (lease.Release() != resources::Status::Ok)
        {
            std::fputs("Failed to release requester B lease\n", stderr);
            return false;
        }
    }
    else
    {
        if (checkResidency(coarse.Texture, COARSE_MASK, shared_mip::COARSE_BYTES) == false ||
            verify(retainedCoarse, mRetainedTarget, coarse, 0, "shared_cancelled_coarse") == false)
        {
            return false;
        }
    }

    if (manager.EndRequest(requestFirst) != resources::Status::Ok ||
        (shouldCancelSecond == true && manager.EndRequest(requestSecond) != resources::Status::Ok) ||
        manager.CloseScope(scopeFirst) != resources::Status::Ok ||
        manager.CloseScope(scopeSecond) != resources::Status::Ok)
    {
        std::fputs("Failed to close shared requester scopes\n", stderr);
        return false;
    }

    for (uint32 pollIndex = 0; pollIndex < shared_mip::MAX_SERVICE_POLLS; ++pollIndex)
    {
        manager.Service(shared_mip::SERVICE_WORK_ITEMS);
        if (manager.Shutdown() == resources::Status::Ok)
        {
            break;
        }
        threading::YieldThread();
    }
    if (manager.Inspect().Versions != 0 || context.RetireCalls != 1)
    {
        std::fputs("Coordinator did not drain shared fine mip version cleanly\n", stderr);
        return false;
    }

    if (retire(coarse) == false ||
        Check(rhi::Destroy(mDevice, coarse.View), RasterStatus::Ready, "destroy shared coarse view") == false ||
        Check(rhi::Destroy(mDevice, coarse.Texture), RasterStatus::Ready, "destroy shared coarse texture") == false)
    {
        return false;
    }
    rhi::StorageUsage finalUsage;
    const bool isBaselineOk =
        Check(rhi::GetStorageUsage(mDevice, finalUsage), RasterStatus::Ready, "read shared final storage") == true &&
        finalUsage.ResourceBytes == baseline.ResourceBytes && finalUsage.DetachedRecords == baseline.DetachedRecords;
    std::printf(
        "%s,summary,0,uploads=%u,cancels=%u,retires=%u,outcome_a=%s,outcome_b=%s,published_mask=%u,coarse_ok=%u,"
        "fine_ok=%u,baseline_ok=%u\n",
        scheduleName,
        context.AdmittedUploads,
        context.CancelCalls,
        context.RetireCalls,
        shared_mip::FormatRequestState(firstInfo.State),
        shared_mip::FormatRequestState(secondInfo.State),
        publishedMask,
        isCoarsePendingOk == true ? 1U : 0U,
        isFineVerified == true ? 1U : 0U,
        isBaselineOk == true ? 1U : 0U);
    if (isBaselineOk == false)
    {
        std::fputs("Shared fine mip schedule did not return storage to baseline\n", stderr);
        return false;
    }
    return true;
}

bool StreamingFixture::RunSharedRequesterSchedules() noexcept
{
    return runSharedSchedule("shared_cancel_one", false) == true &&
           runSharedSchedule("shared_cancel_both", true) == true;
}

bool StreamingFixture::Shutdown() noexcept
{
    const bool isOk =
        Check(rhi::Destroy(mDevice, mPipeline), RasterStatus::Ready, "destroy streaming pipeline") == true &&
        Check(rhi::Destroy(mDevice, mLayout), RasterStatus::Ready, "destroy streaming layout") == true &&
        Check(rhi::Destroy(mDevice, mVertexShader), RasterStatus::Ready, "destroy streaming vertex shader") == true &&
        Check(rhi::Destroy(mDevice, mFragmentShader), RasterStatus::Ready, "destroy streaming fragment shader") ==
            true &&
        Check(rhi::Destroy(mDevice, mSampler), RasterStatus::Ready, "destroy streaming sampler") == true &&
        Check(rhi::Destroy(mDevice, mRetainedTarget), RasterStatus::Ready, "destroy retained target") == true &&
        Check(rhi::Destroy(mDevice, mTarget), RasterStatus::Ready, "destroy sweep target") == true &&
        Check(rhi::Destroy(mDevice, mIndices), RasterStatus::Ready, "destroy plane indices") == true &&
        Check(rhi::Destroy(mDevice, mVertices), RasterStatus::Ready, "destroy plane vertices") == true;
    const rhi::DeviceStatus destroyed = rhi::DestroyDevice(mDevice);
    if (destroyed != rhi::DeviceStatus::Ready)
    {
        std::fprintf(stderr, "DestroyDevice for streaming fixture returned %u\n", static_cast<unsigned>(destroyed));
        return false;
    }
    return isOk;
}
} // namespace

int main()
{
    const uint64 started = time::NowTicks();
    StreamingFixture fixture;
    std::puts("workload,event,elapsed_ns,measurements");
    const bool hasPassed =
        fixture.Initialize() == true && fixture.Run("cold", started) == true &&
        fixture.Run("warm", time::NowTicks()) == true && fixture.RunSharedRequesterSchedules() == true &&
        fixture.Shutdown() == true &&
        ludus::tests::mip_streaming::RunRepresentativeWorkload(ludus::shaders::mip_streaming::Vertex(),
                                                               ludus::shaders::mip_streaming::Fragment()) == true;
    rhi::Shutdown();
    return hasPassed == true ? 0 : 1;
}
