#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/measurement.h>

#include <cstring>

namespace
{
using namespace ludus::foundation;
namespace rhi = ludus::graphics::rhi;
using rhi::RasterStatus;
LUDUS_DEFINE_LOG_CATEGORY(LOG_UPLOAD_RING, "UploadRingSdk");

constexpr usize SLICE_BYTES = 256;
constexpr uint32 SLICE_COUNT = 2;
constexpr usize CAPACITY_BYTES = SLICE_BYTES * SLICE_COUNT;
constexpr usize BUFFER_BYTES = 16;
constexpr usize ROW_ALIGNMENT = 256;
constexpr usize TEXEL_BYTES = 4;
constexpr uint32 TEXEL_COUNT = 3;
constexpr usize TEXTURE_BYTES = TEXEL_COUNT * TEXEL_BYTES;
constexpr uint64 WAIT_NANOSECONDS = time::Seconds(5).Nanoseconds;
constexpr int SKIPPED = 77;
constexpr StaticArray<uint8, BUFFER_BYTES> BUFFER_PAYLOAD{1, 2, 3, 4};
constexpr StaticArray<uint8, BUFFER_BYTES> REUSED_PAYLOAD{4, 3, 2, 1};
constexpr StaticArray<uint8, TEXTURE_BYTES> TEXTURE_PAYLOAD{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};

template <typename Ticket>
bool WaitFor(rhi::DeviceHandle device, Ticket ticket) noexcept
{
    const uint64 started = time::NowTicks();
    do
    {
        const RasterStatus status = rhi::GetStatus(device, ticket);
        if (status != RasterStatus::Pending)
        {
            return status == RasterStatus::Ready;
        }
        threading::YieldThread();
    } while (time::NowTicks() - started < WAIT_NANOSECONDS);
    return false;
}

bool Observe(rhi::DeviceHandle device, rhi::UploadRingUsage& outSample) noexcept
{
    return rhi::GetUploadRingUsage(device, outSample) == RasterStatus::Ready && outSample.Owner == device &&
           outSample.Observation == rhi::UploadRingObservation::Complete && outSample.CapacityBytes == CAPACITY_BYTES &&
           outSample.UnavailableBytes == 0 && outSample.OccupiedBytes + outSample.ReusableBytes == CAPACITY_BYTES;
}

bool CheckBacking(rhi::DeviceHandle device, rhi::Backend backend, const rhi::UploadRingUsage& sample) noexcept
{
    rhi::AllocationTelemetry allocation;
    if (rhi::GetAllocationTelemetry(device, allocation) != RasterStatus::Ready ||
        allocation.PhysicalBytesAvailable == true)
    {
        return false;
    }
    if (backend == rhi::Backend::Vulkan)
    {
        return sample.BackingScope == rhi::UploadRingBackingScope::AllocatorBlocks &&
               allocation.AllocatorBlockBytesAvailable == true && allocation.AllocatorBlockBytes >= sample.BackingBytes;
    }
    return sample.BackingScope == rhi::UploadRingBackingScope::SeparateApiAllocations;
}

bool CheckReadback(rhi::DeviceHandle device,
                   rhi::ReadbackTicket& inoutTicket,
                   const uint8* expected,
                   usize bytes) noexcept
{
    StaticArray<uint8, BUFFER_BYTES> result{};
    return WaitFor(device, inoutTicket) == true &&
           rhi::CopyReadback(device, inoutTicket, result.GetData(), result.GetSize()) == RasterStatus::Ready &&
           std::memcmp(result.GetData(), expected, bytes) == 0 &&
           rhi::Release(device, inoutTicket) == RasterStatus::Ready;
}

bool CheckOverlap(rhi::DeviceHandle device, rhi::Backend backend) noexcept
{
    rhi::UploadRingUsage sample;
    if (Observe(device, sample) == false || sample.ReusableBytes != CAPACITY_BYTES || sample.BackingBytes != 0)
    {
        return false;
    }
    rhi::UploadTicket first;
    {
        StaticArray<uint8, BUFFER_BYTES> source = BUFFER_PAYLOAD;
        if (rhi::RequestBufferUpload(device,
                                     {rhi::BufferRole::Uniform, source.GetSize()},
                                     source.GetData(),
                                     source.GetSize(),
                                     first) != RasterStatus::Pending)
        {
            return false;
        }
        source = {};
    }
    rhi::UploadTicket second;
    if (rhi::RequestBufferUpload(device,
                                 {rhi::BufferRole::Uniform, BUFFER_BYTES},
                                 BUFFER_PAYLOAD.GetData(),
                                 BUFFER_BYTES,
                                 second) != RasterStatus::Pending ||
        Observe(device, sample) == false || sample.LivePayloadBytes != 2 * BUFFER_BYTES ||
        sample.OccupiedBytes != CAPACITY_BYTES || sample.PeakOccupiedBytes != CAPACITY_BYTES ||
        sample.AlignmentPaddingBytes != 0 || sample.BackingBytes < 2 * BUFFER_BYTES ||
        CheckBacking(device, backend, sample) == false)
    {
        return false;
    }
    const uint64 peakBacking = sample.BackingBytes;
    const rhi::UploadTicket stale = second;
    if (rhi::Release(device, second) != RasterStatus::Ready ||
        rhi::GetStatus(device, stale) != RasterStatus::InvalidHandle || Observe(device, sample) == false ||
        sample.LivePayloadBytes != BUFFER_BYTES)
    {
        return false;
    }
    // Release polls the real fence. A fast device may retire the second slice in that call.
    if (sample.CancelledRetainedPayloadBytes != 0
            ? sample.CancelledRetainedPayloadBytes != BUFFER_BYTES || sample.CancelledOccupiedBytes != SLICE_BYTES
            : sample.CancelledOccupiedBytes != 0 || sample.ReusableBytes != SLICE_BYTES)
    {
        return false;
    }
    LUDUS_LOG_INFO(LOG_UPLOAD_RING,
                   "After cancellation: live payload {}, cancelled payload {}, reusable {}",
                   sample.LivePayloadBytes,
                   sample.CancelledRetainedPayloadBytes,
                   sample.ReusableBytes);
    const uint64 started = time::NowTicks();
    while (sample.ReusableBytes == 0)
    {
        if (time::NowTicks() - started >= WAIT_NANOSECONDS || rhi::PollLifetime(device) != RasterStatus::Ready ||
            Observe(device, sample) == false)
        {
            return false;
        }
        threading::YieldThread();
    }
    rhi::UploadTicket reused;
    if (sample.ReusableBytes != SLICE_BYTES || sample.CancelledRetainedPayloadBytes != 0 ||
        sample.CancelledOccupiedBytes != 0 ||
        rhi::RequestBufferUpload(device,
                                 {rhi::BufferRole::Uniform, BUFFER_BYTES},
                                 REUSED_PAYLOAD.GetData(),
                                 BUFFER_BYTES,
                                 reused) != RasterStatus::Pending)
    {
        return false;
    }
    rhi::BufferHandle result;
    rhi::BufferHandle reusedResult;
    rhi::ReadbackTicket readback;
    return WaitFor(device, first) == true && WaitFor(device, reused) == true &&
           rhi::TakeUploadedBuffer(device, first, result) == RasterStatus::Ready &&
           rhi::TakeUploadedBuffer(device, reused, reusedResult) == RasterStatus::Ready &&
           Observe(device, sample) == true && sample.ReusableBytes == CAPACITY_BYTES && sample.LivePayloadBytes == 0 &&
           sample.PeakOccupiedBytes == CAPACITY_BYTES &&
           sample.BackingBytes == (backend == rhi::Backend::Direct3D12 ? 0 : peakBacking) &&
           rhi::RequestBufferReadback(device, result, 0, BUFFER_BYTES, readback) == RasterStatus::Pending &&
           CheckReadback(device, readback, BUFFER_PAYLOAD.GetData(), BUFFER_BYTES) == true &&
           rhi::RequestBufferReadback(device, reusedResult, 0, BUFFER_BYTES, readback) == RasterStatus::Pending &&
           CheckReadback(device, readback, REUSED_PAYLOAD.GetData(), BUFFER_BYTES) == true &&
           rhi::Destroy(device, result) == RasterStatus::Ready &&
           rhi::Destroy(device, reusedResult) == RasterStatus::Ready;
}

bool CheckGranularity(rhi::DeviceHandle device, rhi::Backend backend, usize uploadCount) noexcept
{
    StaticArray<rhi::TextureHandle, SLICE_COUNT> textures;
    StaticArray<rhi::TextureRegion, SLICE_COUNT> regions;
    StaticArray<rhi::TransferTicket, SLICE_COUNT> uploads;
    for (usize i = 0; i < uploadCount; ++i)
    {
        const uint32 width = uploadCount == 1 ? TEXEL_COUNT : static_cast<uint32>(i) + 1;
        regions[i] = {0, 0, 0, width, 1};
        const rhi::TextureDescription description
        {
            .Width = width,
            .Height = 1,
            .DeferredInitialization = true,
        };
        const RasterStatus created = rhi::CreateTexture(device, description, {}, textures[i]);
        if (created == RasterStatus::Pending ? WaitFor(device, textures[i]) == false : created != RasterStatus::Ready)
        {
            LUDUS_LOG_ERROR(LOG_UPLOAD_RING, "Texture {} creation returned {}", i, static_cast<uint32>(created));
            return false;
        }
    }
    rhi::AllocationTelemetry baseline;
    rhi::UploadRingUsage initial;
    if (rhi::GetAllocationTelemetry(device, baseline) != RasterStatus::Ready || Observe(device, initial) == false ||
        initial.ReusableBytes != CAPACITY_BYTES)
    {
        LUDUS_LOG_ERROR(LOG_UPLOAD_RING,
                        "Baseline query reported {} reusable bytes for {} updates",
                        initial.ReusableBytes,
                        uploadCount);
        return false;
    }
    usize offset = 0;
    usize padding = 0;
    for (usize i = 0; i < uploadCount; ++i)
    {
        const usize rowBytes = regions[i].Width * TEXEL_BYTES;
        const RasterStatus update = rhi::RequestTextureUpdate(device,
                                                              textures[i],
                                                              regions[i],
                                                              TEXTURE_PAYLOAD.GetData() + offset,
                                                              rowBytes,
                                                              rowBytes,
                                                              uploads[i]);
        if (update != RasterStatus::Pending)
        {
            LUDUS_LOG_ERROR(LOG_UPLOAD_RING, "Texture {} update returned {}", i, static_cast<uint32>(update));
            return false;
        }
        offset += rowBytes;
        padding += ((rowBytes + ROW_ALIGNMENT - 1) / ROW_ALIGNMENT) * ROW_ALIGNMENT - rowBytes;
    }
    rhi::UploadRingUsage sample;
    rhi::AllocationTelemetry during;
    if (Observe(device, sample) == false || sample.LivePayloadBytes != TEXTURE_BYTES ||
        sample.AlignmentPaddingBytes != padding || sample.OccupiedBytes != SLICE_BYTES * uploadCount ||
        sample.PeakOccupiedBytes != CAPACITY_BYTES || CheckBacking(device, backend, sample) == false ||
        rhi::GetAllocationTelemetry(device, during) != RasterStatus::Ready ||
        during.LogicalBytes != baseline.LogicalBytes || during.ApiBytes != baseline.ApiBytes ||
        during.AllocatorBlockBytes != baseline.AllocatorBlockBytes ||
        (backend == rhi::Backend::Direct3D12 ? sample.BackingBytes < SLICE_BYTES * uploadCount
                                             : sample.BackingBytes != initial.BackingBytes))
    {
        LUDUS_LOG_ERROR(
            LOG_UPLOAD_RING,
            "Ring with {} updates reported payload {}, padding {}, occupied {}, peak {}, backing {} (initial {})",
            uploadCount,
            sample.LivePayloadBytes,
            sample.AlignmentPaddingBytes,
            sample.OccupiedBytes,
            sample.PeakOccupiedBytes,
            sample.BackingBytes,
            initial.BackingBytes);
        LUDUS_LOG_ERROR(LOG_UPLOAD_RING,
                        "Allocation telemetry logical {} to {}, API {} to {}, allocator {} to {}",
                        baseline.LogicalBytes,
                        during.LogicalBytes,
                        baseline.ApiBytes,
                        during.ApiBytes,
                        baseline.AllocatorBlockBytes,
                        during.AllocatorBlockBytes);
        return false;
    }

    LUDUS_LOG_INFO(LOG_UPLOAD_RING,
                   "{} updates: payload {}, padding {}, occupied {}, backing {}, allocator blocks {}",
                   uploadCount,
                   sample.LivePayloadBytes,
                   sample.AlignmentPaddingBytes,
                   sample.OccupiedBytes,
                   sample.BackingBytes,
                   during.AllocatorBlockBytes);
    offset = 0;
    for (usize i = 0; i < uploadCount; ++i)
    {
        const usize rowBytes = regions[i].Width * TEXEL_BYTES;
        rhi::ReadbackTicket readback;
        if (WaitFor(device, uploads[i]) == false || rhi::Release(device, uploads[i]) != RasterStatus::Ready ||
            rhi::RequestTextureReadback(device, textures[i], regions[i], rowBytes, readback) != RasterStatus::Pending ||
            CheckReadback(device, readback, TEXTURE_PAYLOAD.GetData() + offset, rowBytes) == false ||
            rhi::Destroy(device, textures[i]) != RasterStatus::Ready)
        {
            LUDUS_LOG_ERROR(LOG_UPLOAD_RING, "Texture {} completion or readback failed", i);
            return false;
        }
        offset += rowBytes;
    }
    if (Observe(device, sample) == false || sample.LivePayloadBytes != 0 || sample.AlignmentPaddingBytes != 0 ||
        sample.ReusableBytes != CAPACITY_BYTES || sample.BackingBytes != initial.BackingBytes ||
        sample.PeakOccupiedBytes != CAPACITY_BYTES)
    {
        LUDUS_LOG_ERROR(LOG_UPLOAD_RING,
                        "Retired {} updates: payload {}, padding {}, reusable {}, backing {} (initial {})",
                        uploadCount,
                        sample.LivePayloadBytes,
                        sample.AlignmentPaddingBytes,
                        sample.ReusableBytes,
                        sample.BackingBytes,
                        initial.BackingBytes);
        return false;
    }
    return true;
}
} // namespace

int main()
{
    static_cast<void>(logging::LogSystem::Initialize({ .EnableFile = false, .Directory = {} }));
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.Storage.TransferSlices = SLICE_COUNT;
    description.Storage.TransferBytes = SLICE_BYTES;
    rhi::StartupInfo startup;
    const rhi::DeviceStatus started = rhi::CreateDevice({}, {}, description, device, surface, &startup);
    if (started != rhi::DeviceStatus::Ready)
    {
        // A host without a native driver fails instance creation before any adapter is enumerated.
        if (startup.Error == rhi::StartupError::AdapterUnavailable ||
            startup.Error == rhi::StartupError::InstanceUnavailable)
        {
            LUDUS_LOG_INFO(LOG_UPLOAD_RING,
                           "[capability-unavailable:upload-ring-accounting] Native adapter unavailable");
            return SKIPPED;
        }
        LUDUS_LOG_ERROR(LOG_UPLOAD_RING, "Native device startup failed ({})", static_cast<uint32>(startup.Error));
        return 1;
    }
    rhi::DeviceInfo info;
    rhi::MeasurementAdapter adapter;
    if (rhi::GetDeviceInfo(device, info) != rhi::DeviceStatus::Ready ||
        rhi::GetMeasurementAdapter(device, adapter) != RasterStatus::Ready)
    {
        return 1;
    }
    LUDUS_LOG_INFO(LOG_UPLOAD_RING, "Adapter {} driver {}", adapter.Name, adapter.DriverVersion);
    const rhi::Backend backend = info.Startup.SelectedBackend;
    if (CheckOverlap(device, backend) == false)
    {
        LUDUS_LOG_ERROR(LOG_UPLOAD_RING, "Overlapping upload lifetime and readback check failed");
        return 1;
    }
    if (CheckGranularity(device, backend, 1) == false || CheckGranularity(device, backend, SLICE_COUNT) == false)
    {
        LUDUS_LOG_ERROR(LOG_UPLOAD_RING, "Equal-payload upload granularity and readback check failed");
        return 1;
    }
    return rhi::DestroyDevice(device) == rhi::DeviceStatus::Ready ? 0 : 1;
}
