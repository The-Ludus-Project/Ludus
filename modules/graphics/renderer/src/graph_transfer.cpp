#include "internal/graph_transfer.hpp"

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/rhi/lifetime.h>

#include <cstring>
#include <new>

namespace ludus::graphics::renderer
{
using namespace foundation;
namespace
{
using Status = GraphTransferStatus;
using DeviceResult = rhi::RasterStatus;
constexpr usize WORD_BYTES = sizeof(uint32);
constexpr usize ROW_ALIGNMENT = rhi::STAGING_ROW_ALIGNMENT_BYTES;

bool CanAdvance(Status status) noexcept
{
    return status == Status::Ready || status == Status::Pending || status == Status::Busy;
}

enum class Phase : uint8
{
    Read,
    Write,
    Delivered,
};

struct Slice final
{
    usize Offset = 0;
    usize Bytes = 0;
    usize NativeBytes = 0;
    usize Pitch = 0;
    rhi::TextureRegion Region{};
};

// A job owns at most one RHI ticket. Only the packed payload crosses the owner boundary.
struct Job final
{
    uint32 Copy = GRAPH_ABSENT;
    usize Start = 0;
    usize Cursor = 0;
    Phase Step = Phase::Read;
    uint64 SourceOrdinal = 0;
    Slice Active{};
    rhi::DeviceHandle Device{};
    rhi::ReadbackTicket Readback{};
    rhi::TransferTicket Upload{};

    DeviceResult Release() noexcept
    {
        if (Active.Bytes == 0)
        {
            return DeviceResult::Ready;
        }
        Active = {};
        return Step == Phase::Read ? rhi::Release(Device, Readback) : rhi::Release(Device, Upload);
    }
};

usize GetRowBytes(const GraphResidentCopy& copy) noexcept
{
    return static_cast<usize>(copy.LogicalBytes / copy.Height);
}

usize AlignRow(usize bytes) noexcept
{
    return (bytes + ROW_ALIGNMENT - 1) & ~(ROW_ALIGNMENT - 1);
}

Status TranslateFailure(DeviceResult result) noexcept
{
    switch (result)
    {
        case DeviceResult::InvalidDescription:
        case DeviceResult::InvalidState:
        case DeviceResult::InvalidHandle:
            return Status::Invalid;
        case DeviceResult::Unsupported:
            return Status::Unsupported;
        case DeviceResult::DeviceLost:
            return Status::DeviceLost;
        case DeviceResult::OutOfMemory:
        case DeviceResult::IdentityExhausted:
        case DeviceResult::CapacityExceeded:
            return Status::Capacity;
        default:
            return Status::Failed;
    }
}

} // namespace

bool internal::HasSameBacking(const GraphTransferBinding& first, const GraphTransferBinding& second) noexcept
{
    if (first.Host.IsEmpty() == false && second.Host.IsEmpty() == false)
    {
        const uintptr a = reinterpret_cast<uintptr>(first.Host.GetDataOrNull());
        const uintptr b = reinterpret_cast<uintptr>(second.Host.GetDataOrNull());
        return a <= b ? b - a < first.Host.GetSize() : a - b < second.Host.GetSize();
    }
    return (first.Buffer != rhi::BufferHandle{} && first.Buffer == second.Buffer) ||
           (first.Texture != rhi::TextureHandle{} && first.Texture == second.Texture);
}

DeviceResult internal::CheckBinding(const GraphExecutor& executor,
                                    const GraphResidentCopy& copy,
                                    const GraphTransferBinding& binding) noexcept
{
    const bool isTransfer = copy.Source != GRAPH_ABSENT || copy.RemoteReaders.IsNoneSet() == false;
    if (isTransfer == true && copy.Format == GraphStorage::Opaque)
    {
        return DeviceResult::Unsupported;
    }
    usize backingBytes = 0;
    if (binding.Generation != copy.Generation || binding.Host.IsValid() == false ||
        TryIntegerCast(copy.Bytes, backingBytes) == false || copy.Height == 0 || copy.LogicalBytes == 0 ||
        copy.LogicalBytes > copy.Bytes)
    {
        return DeviceResult::InvalidDescription;
    }
    const bool hasBuffer = binding.Buffer != rhi::BufferHandle{};
    const bool hasTexture = binding.Texture != rhi::TextureHandle{};
    if (executor.IsCpu == true)
    {
        return hasBuffer == false && hasTexture == false && binding.Host.GetSize() == backingBytes
                   ? DeviceResult::Ready
                   : DeviceResult::InvalidDescription;
    }
    if (binding.Host.IsEmpty() == false || hasBuffer == hasTexture)
    {
        return DeviceResult::InvalidDescription;
    }
    const usize row = GetRowBytes(copy);
    const usize limit = executor.Profile.Storage.TransferBytes;
    if (hasBuffer == true)
    {
        if (isTransfer == true && (row % WORD_BYTES != 0 || copy.RowPitch % WORD_BYTES != 0 || limit < WORD_BYTES))
        {
            return DeviceResult::Unsupported;
        }
        rhi::BufferDescription description;
        const DeviceResult result = rhi::GetBufferDescription(executor.Device, binding.Buffer, description);
        if (result != DeviceResult::Ready)
        {
            return result;
        }
        return description.Size == backingBytes ? DeviceResult::Ready : DeviceResult::InvalidDescription;
    }
    if (copy.Format != GraphStorage::Rgba8 || limit < ROW_ALIGNMENT)
    {
        return DeviceResult::Unsupported;
    }
    rhi::TextureDescription description;
    DeviceResult result = rhi::GetTextureDescription(executor.Device, binding.Texture, description);
    if (result != DeviceResult::Ready)
    {
        return result;
    }
    if (description.Format != rhi::RasterFormat::Rgba8Unorm || description.Dimension != rhi::TextureDimension::D2 ||
        description.Width != copy.Width || description.Height != copy.Height || description.SampleCount != 1 ||
        description.MipLevels != 1 || (copy.Source != GRAPH_ABSENT && description.RetainCpuContent == true))
    {
        return DeviceResult::InvalidDescription;
    }
    // A partial update cannot initialize an undefined mip. A producer may still define a source.
    if (copy.Source != GRAPH_ABSENT || copy.Producer == GRAPH_ABSENT)
    {
        rhi::TextureResidency residency;
        result = rhi::GetTextureResidency(executor.Device, binding.Texture, residency);
        if (result != DeviceResult::Ready)
        {
            return result;
        }
        if ((residency.InitializedMips & 1U) == 0 &&
            (copy.Source == GRAPH_ABSENT || copy.Height > limit / AlignRow(row)))
        {
            return DeviceResult::InvalidState;
        }
    }
    return DeviceResult::Ready;
}

namespace
{
// Cursor addresses the packed host snapshot. Neither GPU's physical row pitch
// is used for the other GPU. Split even a single row that exceeds a ring slice.
Slice MakeSlice(const GraphResidentCopy& copy,
                const GraphTransferBinding& binding,
                usize cursor,
                const rhi::StorageLimits& limits) noexcept
{
    const usize row = GetRowBytes(copy);
    const usize y = cursor / row;
    const usize x = cursor % row;
    const usize remaining = static_cast<usize>(copy.LogicalBytes) - cursor;
    Slice slice;
    if (binding.Buffer != rhi::BufferHandle{})
    {
        const usize contiguous = copy.RowPitch == row ? remaining : row - x;
        const usize limit = limits.TransferBytes - limits.TransferBytes % WORD_BYTES;
        slice.Offset = y * static_cast<usize>(copy.RowPitch) + x;
        slice.Bytes = contiguous < limit ? contiguous : limit;
        slice.NativeBytes = slice.Bytes;
        return slice;
    }
    const usize limit = limits.TransferBytes - limits.TransferBytes % ROW_ALIGNMENT;
    slice.Pitch = row - x < limit ? row - x : limit;
    const usize aligned = AlignRow(slice.Pitch);
    const usize available = slice.Pitch == row ? remaining / row : 1;
    const usize rows = available < limit / aligned ? available : limit / aligned;
    slice.Bytes = rows * slice.Pitch;
    slice.NativeBytes = rows * aligned;
    slice.Region =
    {
        .X = static_cast<uint32>(x / WORD_BYTES),
        .Y = static_cast<uint32>(y),
        .Width = static_cast<uint32>(slice.Pitch / WORD_BYTES),
        .Height = static_cast<uint32>(rows),
    };
    return slice;
}

void CopyHostRows(const GraphResidentCopy& copy,
                  const GraphTransferBinding& binding,
                  Phase step,
                  BorrowedView<uint8> packed) noexcept
{
    const usize bytes = GetRowBytes(copy);
    const usize pitch = static_cast<usize>(copy.RowPitch);
    for (usize y = 0; y < copy.Height; ++y)
    {
        uint8* host = &binding.Host[y * pitch];
        uint8* snapshot = &packed[y * bytes];
        if (step == Phase::Read)
        {
            std::memcpy(snapshot, host, bytes);
        }
        else
        {
            std::memcpy(host, snapshot, bytes);
            std::memset(host + bytes, 0, pitch - bytes);
        }
    }
}
} // namespace

struct GraphTransferQueue::State final
{
    const GraphSchedule& Schedule;
    GraphResidency Residency;
    StaticArray<uint64, MAX_GRAPH_EXECUTORS> Ordinals{};
    usize Completed = 0;
    Array<GraphTransferBinding> Bindings;
    Array<Job> Jobs;
    Array<uint8> Snapshot;

    explicit State(const GraphSchedule& schedule) noexcept : Schedule(schedule) {}
    State(const State&) = delete;
    State& operator=(const State&) = delete;
    ~State() noexcept
    {
        for (Job& job : Jobs)
        {
            static_cast<void>(job.Release());
        }
    }

    Status Prepare(BorrowedView<const GraphTransferBinding> bindings, GraphTransferReport& inoutReport) noexcept
    {
        const usize count = Schedule.Copies.GetSize();
        const bool hasTransfers = Schedule.Peak.Staging != 0;
        if (Schedule.Digest == Sha256Digest{} || bindings.IsValid() == false ||
            ((hasTransfers == true || bindings.IsEmpty() == false) && bindings.GetSize() != count))
        {
            return Status::Invalid;
        }
        if (IsGraphInventoryCurrent(Schedule.Inventory, Schedule.Inventory.Identity) == false)
        {
            return Status::DeviceLost;
        }
        if (Residency.Begin(Schedule) == false)
        {
            return Status::Capacity;
        }
        if (hasTransfers == false)
        {
            return Status::Ready;
        }
        if (Bindings.TryResize(count) == false)
        {
            return Status::Capacity;
        }

        // Concurrent jobs all have separate ranges. The serial pump reuses its arena
        // only after the previous slot's consumers have retired.
        StaticArray<usize, MAX_GRAPH_OPERATIONS> offsets{};
        usize peak = 0;
        for (uint32 index = 0; index < count; ++index)
        {
            const GraphResidentCopy& copy = Schedule.Copies[index];
            if (copy.Source == GRAPH_ABSENT && copy.RemoteReaders.IsNoneSet() == true)
            {
                continue;
            }
            inoutReport.Copy = index;
            const GraphTransferBinding& binding = bindings[index];
            const GraphExecutor& executor = Schedule.Inventory.Executors[copy.Owner];
            inoutReport.DeviceStatus = internal::CheckBinding(executor, copy, binding);
            if (inoutReport.DeviceStatus != DeviceResult::Ready)
            {
                return TranslateFailure(inoutReport.DeviceStatus);
            }
            for (usize prior = 0; prior < index; ++prior)
            {
                const GraphResidentCopy& other = Schedule.Copies[prior];
                if (other.Owner == copy.Owner && internal::HasSameBacking(Bindings[prior], binding) == true &&
                    (copy.Alias == 0 || other.Alias != copy.Alias))
                {
                    return Status::Invalid;
                }
            }
            Bindings[index] = binding;
            if (copy.Source == GRAPH_ABSENT)
            {
                continue;
            }
            const uint32 slot = Schedule.CanOverlap == true ? 0 : copy.First;
            usize& offset = offsets[slot];
            Job job;
            job.Copy = index;
            job.Start = offset;
            if (TryAdd(offset, static_cast<usize>(copy.LogicalBytes), offset) == false ||
                offset > Schedule.Peak.Staging || Jobs.TryAdd(job) == false)
            {
                return Status::Capacity;
            }
            if (offset > peak)
            {
                peak = offset;
            }
        }
        inoutReport.Copy = GRAPH_ABSENT;
        return Snapshot.TryResize(peak) == true ? Status::Pending : Status::Capacity;
    }

    Status Submit(Job& inoutJob, uint32 endpoint, GraphTransferReport& inoutReport) noexcept
    {
        const GraphResidentCopy& copy = Schedule.Copies[endpoint];
        const GraphTransferBinding& binding = Bindings[endpoint];
        const GraphExecutor& executor = Schedule.Inventory.Executors[copy.Owner];
        const Slice slice = MakeSlice(copy, binding, inoutJob.Cursor, executor.Profile.Storage);
        const bool isRead = inoutJob.Step == Phase::Read;
        const rhi::DeviceHandle device = executor.Device;
        const uint8* data = &Snapshot[inoutJob.Start + inoutJob.Cursor];
        DeviceResult result = DeviceResult::Failed;
        if (binding.Buffer != rhi::BufferHandle{})
        {
            // Pending must mean this call published a ticket, not that the resource
            // itself is still pending validation or mutation.
            result = rhi::GetStatus(device, binding.Buffer);
            if (result == DeviceResult::Pending || result == DeviceResult::NotReady)
            {
                return Status::Pending;
            }
            if (result == DeviceResult::Ready)
            {
                result = isRead == true ? rhi::RequestBufferReadback(device,
                                                                     binding.Buffer,
                                                                     slice.Offset,
                                                                     slice.Bytes,
                                                                     inoutJob.Readback)
                                        : rhi::RequestBufferUpdate(device,
                                                                   binding.Buffer,
                                                                   slice.Offset,
                                                                   data,
                                                                   slice.Bytes,
                                                                   inoutJob.Upload);
            }
        }
        else
        {
            result =
                isRead == true
                    ? rhi::RequestTextureReadback(device, binding.Texture, slice.Region, slice.Pitch, inoutJob.Readback)
                    : rhi::RequestTextureUpdate(device,
                                                binding.Texture,
                                                slice.Region,
                                                data,
                                                slice.Bytes,
                                                slice.Pitch,
                                                inoutJob.Upload);
        }
        if (result != DeviceResult::Pending)
        {
            if (result == DeviceResult::NotReady)
            {
                return Status::Pending;
            }
            inoutReport.DeviceStatus = result;
            return result == DeviceResult::CapacityExceeded ? Status::Busy : TranslateFailure(result);
        }
        inoutJob.Device = device;
        inoutJob.Active = slice;
        if (TryAdd(inoutReport.StagedBytes, static_cast<uint64>(slice.NativeBytes), inoutReport.StagedBytes) == false)
        {
            return Status::Capacity;
        }
        if (isRead == true)
        {
            ++inoutReport.Readbacks;
        }
        else
        {
            ++inoutReport.Uploads;
        }
        return Status::Pending;
    }

    Status Retire(Job& inoutJob, GraphTransferReport& inoutReport) noexcept
    {
        const bool isRead = inoutJob.Step == Phase::Read;
        DeviceResult result = isRead == true ? rhi::GetStatus(inoutJob.Device, inoutJob.Readback)
                                             : rhi::GetStatus(inoutJob.Device, inoutJob.Upload);
        if (result == DeviceResult::Pending || result == DeviceResult::NotReady)
        {
            return Status::Pending;
        }
        const usize bytes = inoutJob.Active.Bytes;
        if (result == DeviceResult::Ready && isRead == true)
        {
            result = rhi::CopyReadback(inoutJob.Device,
                                       inoutJob.Readback,
                                       &Snapshot[inoutJob.Start + inoutJob.Cursor],
                                       bytes);
        }
        const DeviceResult released = inoutJob.Release();
        if (released != DeviceResult::Ready || result != DeviceResult::Ready)
        {
            inoutReport.DeviceStatus = result != DeviceResult::Ready ? result : released;
            return TranslateFailure(inoutReport.DeviceStatus);
        }
        inoutJob.Cursor += bytes;
        return Status::Ready;
    }

    Status Advance(Job& inoutJob, GraphTransferReport& inoutReport) noexcept
    {
        const GraphResidentCopy& target = Schedule.Copies[inoutJob.Copy];
        if (Residency.GetProgress(Schedule, target.Source).Completion == 0)
        {
            return Status::Pending;
        }
        const bool isRead = inoutJob.Step == Phase::Read;
        const uint32 endpoint = isRead == true ? target.Source : inoutJob.Copy;
        const GraphResidentCopy& copy = Schedule.Copies[endpoint];
        const usize total = static_cast<usize>(target.LogicalBytes);
        if (Ordinals[copy.Owner] == ~uint64{0})
        {
            return Status::Capacity;
        }
        if (Schedule.Inventory.Executors[copy.Owner].IsCpu == true)
        {
            CopyHostRows(copy, Bindings[endpoint], inoutJob.Step, {&Snapshot[inoutJob.Start], total});
        }
        else
        {
            if (inoutJob.Active.Bytes == 0)
            {
                return Submit(inoutJob, endpoint, inoutReport);
            }
            const Status result = Retire(inoutJob, inoutReport);
            if (result != Status::Ready)
            {
                return result;
            }
            if (inoutJob.Cursor != total)
            {
                return Status::Pending;
            }
        }
        const uint64 observed = ++Ordinals[copy.Owner];
        if (isRead == true)
        {
            inoutJob.SourceOrdinal = observed;
            inoutJob.Step = Phase::Write;
            inoutJob.Cursor = 0;
            return Status::Pending;
        }
        const GraphResidentCopy& source = Schedule.Copies[target.Source];
        const uint64 frame = Schedule.Frame.Frame;
        if (Residency.CompleteTransfer(Schedule,
                                       inoutJob.Copy,
                                       {frame, source.Owner, source.Generation, inoutJob.SourceOrdinal},
                                       {frame, target.Owner, target.Generation, observed}) == false)
        {
            return Status::Invalid;
        }
        inoutJob.Step = Phase::Delivered;
        if (TryAdd(inoutReport.LogicalBytes, target.LogicalBytes, inoutReport.LogicalBytes) == false)
        {
            return Status::Capacity;
        }
        return Status::Ready;
    }

    Status Pump(GraphTransferReport& inoutReport) noexcept
    {
        inoutReport.Copy = GRAPH_ABSENT;
        inoutReport.DeviceStatus = DeviceResult::Ready;
        if (IsGraphInventoryCurrent(Schedule.Inventory, Schedule.Inventory.Identity) == false)
        {
            inoutReport.DeviceStatus = DeviceResult::DeviceLost;
            return Status::DeviceLost;
        }
        Status result = Status::Ready;
        for (Job& job : Jobs)
        {
            if (job.Step == Phase::Delivered)
            {
                continue;
            }
            if (Schedule.CanOverlap == false && Schedule.Copies[job.Copy].First != Completed)
            {
                if (result == Status::Ready)
                {
                    result = Status::Pending;
                }
                continue;
            }
            const Status step = Advance(job, inoutReport);
            if (Schedule.CanOverlap == false && (step == Status::Pending || step == Status::Busy))
            {
                inoutReport.Copy = job.Copy;
                return step;
            }
            if (step == Status::Ready)
            {
                continue;
            }
            if (step == Status::Pending)
            {
                if (result == Status::Ready)
                {
                    result = Status::Pending;
                }
                continue;
            }
            inoutReport.Copy = job.Copy;
            if (step != Status::Busy)
            {
                return step;
            }
            result = Status::Busy;
        }
        return result;
    }
};

GraphTransferQueue::GraphTransferQueue() noexcept = default;
GraphTransferQueue::~GraphTransferQueue() noexcept = default;

GraphTransferStatus GraphTransferQueue::Begin(const GraphSchedule& schedule,
                                              BorrowedView<const GraphTransferBinding> bindings) noexcept
{
    if (mState.Get() != nullptr)
    {
        return Status::Invalid;
    }
    mReport = {};
    State* allocationOrNull = new (std::nothrow) State(schedule);
    core::UniquePtr<State> candidate{allocationOrNull};
    mReport.Status = candidate.Get() == nullptr ? Status::Capacity : candidate->Prepare(bindings, mReport);
    if (mReport.Status == Status::Ready || mReport.Status == Status::Pending)
    {
        mState.Swap(candidate);
    }
    return mReport.Status;
}

GraphTransferStatus GraphTransferQueue::Poll() noexcept
{
    if (mState.Get() != nullptr)
    {
        if (CanAdvance(mReport.Status) == false)
        {
            return mReport.Status;
        }
        mReport.Status = mState->Pump(mReport);
        if (CanAdvance(mReport.Status) == false)
        {
            // A sibling route may still have a live ticket. Preserve the failure and
            // keep observing those tickets until the owner finishes draining.
            const Status failure = mReport.Status;
            static_cast<void>(Drain());
            mReport.Status = failure;
        }
    }
    return mReport.Status;
}

bool GraphTransferQueue::IsReady(uint32 pass) const noexcept
{
    return CanAdvance(mReport.Status) == true && mState.Get() != nullptr &&
           mState->Residency.IsReady(mState->Schedule, pass) == true &&
           IsGraphInventoryCurrent(mState->Schedule.Inventory, mState->Schedule.Inventory.Identity) == true;
}

bool GraphTransferQueue::CompletePass(uint32 pass, GraphCompletion completion) noexcept
{
    if (IsReady(pass) == false || completion.Ordinal <= GetLastOrdinal(completion.Owner) ||
        mState->Residency.CompletePass(mState->Schedule, pass, completion) == false)
    {
        return false;
    }
    ++mState->Completed;
    mState->Ordinals[completion.Owner] = completion.Ordinal;
    return true;
}

uint64 GraphTransferQueue::GetLastOrdinal(uint32 owner) const noexcept
{
    return mState.Get() != nullptr && owner < mState->Schedule.Inventory.ExecutorCount ? mState->Ordinals[owner] : 0;
}

GraphCopyProgress GraphTransferQueue::GetProgress(uint32 copy) const noexcept
{
    if (mState.Get() == nullptr)
    {
        return {};
    }
    GraphCopyProgress progress = mState->Residency.GetProgress(mState->Schedule, copy);
    if (progress.Completion == 0)
    {
        for (const Job& job : mState->Jobs)
        {
            if (job.Copy == copy)
            {
                progress.SourceCompletion = job.SourceOrdinal;
                break;
            }
        }
    }
    return progress;
}

bool GraphTransferQueue::CanRelease(uint32 copy) const noexcept
{
    return mState.Get() != nullptr && mState->Residency.CanRelease(mState->Schedule, copy) == true;
}

bool GraphTransferQueue::CanPublish(const GraphFrameIdentity& frame) const noexcept
{
    return mReport.Status == Status::Ready && mState.Get() != nullptr &&
           mState->Residency.CanPublish(mState->Schedule, frame) == true;
}

GraphTransferReport GraphTransferQueue::GetReport() const noexcept
{
    return mReport;
}

bool GraphTransferQueue::Drain() noexcept
{
    if (mState.Get() == nullptr)
    {
        return true;
    }
    mReport.Status = Status::Cancelled;
    bool isDone = true;
    for (Job& job : mState->Jobs)
    {
        if (job.Active.Bytes == 0)
        {
            continue;
        }
        const DeviceResult status =
            job.Step == Phase::Read ? rhi::GetStatus(job.Device, job.Readback) : rhi::GetStatus(job.Device, job.Upload);
        if (status == DeviceResult::Pending || status == DeviceResult::NotReady)
        {
            isDone = false;
            continue;
        }
        static_cast<void>(job.Release());
    }
    if (isDone == true)
    {
        mState.Reset();
    }
    return isDone;
}

void GraphTransferQueue::Cancel() noexcept
{
    if (mState.Get() != nullptr)
    {
        mState.Reset();
        mReport.Status = Status::Cancelled;
    }
}
} // namespace ludus::graphics::renderer
