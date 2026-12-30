#include "internal/graph_transfer.hpp"
#include <ludus/graphics/renderer/graph_frame.hpp>

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/rhi/compute_workload.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>

#include <cstring>
#include <new>

namespace ludus::graphics::renderer
{
using namespace foundation;
namespace
{
using Status = GraphFrameStatus;
using DeviceResult = rhi::RasterStatus;

bool IsPending(DeviceResult result) noexcept
{
    return result == DeviceResult::Pending || result == DeviceResult::NotReady;
}

Status RecordError(DeviceResult result, GraphFrameReport& inoutReport) noexcept
{
    inoutReport.DeviceStatus = result;
    if (result == DeviceResult::DeviceLost)
    {
        return Status::DeviceLost;
    }
    if (result == DeviceResult::OutOfMemory || result == DeviceResult::CapacityExceeded)
    {
        return Status::Capacity;
    }
    return Status::Failed;
}

bool MatchesHistory(const GraphPublishedCopy& previous,
                    const GraphResidentCopy& input,
                    const GraphTransferBinding& binding,
                    rhi::DeviceHandle device) noexcept
{
    const GraphResidentCopy& version = previous.Version;
    return version.IsHistory == true && input.Resource == version.Resource && input.Revision == version.Revision &&
           input.Generation == version.Generation && input.Owner == version.Owner && device == previous.Device &&
           input.Format == version.Format && input.Width == version.Width && input.Height == version.Height &&
           input.ElementBytes == version.ElementBytes && input.RowPitch == version.RowPitch &&
           binding.Host.GetDataOrNull() == previous.Binding.Host.GetDataOrNull() &&
           binding.Buffer == previous.Binding.Buffer && binding.Texture == previous.Binding.Texture;
}

bool IsSeed(const GraphResidentCopy& copy) noexcept
{
    return copy.IsHistory == true && copy.IsPriorHistory == false && copy.Version == 0;
}

// Only metadata is retained here. A prepared GPU binding set would hold a lease on a
// destination before its incoming upload, so materialize that set after the transfer.
struct Operation final
{
    GraphFrameProgram Program{};
    Array<GraphFrameSlot> Slots;
    Array<rhi::ComputeWorkloadBuffer> Buffers;
    Array<rhi::ComputeWorkloadBinding> Bindings;
    rhi::ComputeWorkloadKernel Kernel{};
    usize Bytes = 0;

    [[nodiscard]] rhi::ComputeWorkloadDescription Describe() const noexcept
    {
        return {{Buffers.GetData(), Buffers.GetSize()}, {&Kernel, 1}, Bytes};
    }

    bool
    AddSlot(const GraphResidentCopy& copy, uint32 index, const GraphTransferBinding& binding, bool isWritable) noexcept
    {
        GraphFrameSlot slot
        {
            .Copy = index,
            .Resource = copy.Resource,
            .RowPitch = copy.RowPitch,
            .IsWritable = isWritable,
            .Buffer = binding.Buffer,
            .Texture = binding.Texture,
        };
        if (isWritable == true)
        {
            slot.Write = binding.Host;
        }
        else
        {
            slot.Read = binding.Host;
        }
        return Slots.TryAdd(slot);
    }

    DeviceResult PrepareCompute(rhi::DeviceHandle device) noexcept
    {
        const rhi::RasterShaderDescription& shader = *Program.ComputeOrNull;
        if (shader.Bindings.IsValid() == false || shader.Bindings.GetSize() != Slots.GetSize())
        {
            return DeviceResult::InvalidDescription;
        }
        for (uint32 index = 0; index < Slots.GetSize(); ++index)
        {
            const GraphFrameSlot& slot = Slots[index];
            rhi::BufferDescription buffer;
            const DeviceResult status = rhi::GetBufferDescription(device, slot.Buffer, buffer);
            if (status != DeviceResult::Ready)
            {
                return status;
            }
            const rhi::RasterBinding& reflected = shader.Bindings[index];
            if (buffer.Role != rhi::BufferRole::Storage || buffer.Size < reflected.MinSize)
            {
                return DeviceResult::InvalidDescription;
            }
            if (TryAdd(Bytes, buffer.Size, Bytes) == false ||
                Buffers.TryAdd(
                {
                    .Size = buffer.Size,
                    .InitialBytes = {},
                    .IsReadOnly = slot.IsWritable == false,
                    .External = slot.Buffer,
                }) == false ||
                Bindings.TryAdd(
                {
                    .Slot = reflected.Binding,
                    .Buffer = index,
                    .Size = buffer.Size,
                    .IsWritable = slot.IsWritable,
                }) == false)
            {
                return DeviceResult::OutOfMemory;
            }
        }
        Kernel.NameOrNull = "Graph frame";
        Kernel.Shader = shader;
        Kernel.Bindings = {Bindings.GetData(), Bindings.GetSize()};
        Kernel.GroupsX = Program.Groups[0];
        Kernel.GroupsY = Program.Groups[1];
        Kernel.GroupsZ = Program.Groups[2];
        return rhi::ValidateComputeWorkload(device, Describe());
    }

    DeviceResult Prepare(const GraphSchedule& schedule, uint32 pass) noexcept
    {
        const GraphScheduledPass& scheduled = schedule.Passes[pass];
        const GraphExecutor& executor = schedule.Inventory.Executors[scheduled.Owner];
        const bool hasKernel = Program.RunOrNull != nullptr;
        const bool hasEncoder = Program.EncodeOrNull != nullptr;
        const bool hasCompute = Program.ComputeOrNull != nullptr;
        const GraphOperation kind = schedule.Inventory.Operations[pass];
        const bool shouldPresent = hasEncoder == true && Program.Target.ShouldPresentToSurface == true;
        if ((kind == GraphOperation::Present) != shouldPresent ||
            (hasCompute == true && (kind != GraphOperation::Compute || Program.Target.ShouldPresentToSurface == true)))
        {
            return DeviceResult::InvalidDescription;
        }
        if (hasKernel == false && hasEncoder == false && hasCompute == false)
        {
            return kind == GraphOperation::BuiltIn && scheduled.IsOutput == true && Slots.IsEmpty() == false &&
                           Program.Surface == rhi::SurfaceHandle{}
                       ? DeviceResult::Ready
                       : DeviceResult::InvalidDescription;
        }
        if (executor.IsCpu == true)
        {
            return hasKernel == true && hasEncoder == false && hasCompute == false ? DeviceResult::Ready
                                                                                   : DeviceResult::InvalidDescription;
        }
        if (hasKernel == true || hasEncoder == hasCompute || Program.Target.Width == 0 || Program.Target.Height == 0 ||
            (Program.Target.ShouldPresentToSurface == true &&
             (scheduled.IsOutput == false || schedule.Order[schedule.Order.GetSize() - 1] != pass ||
              Program.Surface != schedule.Inventory.Presentation || executor.HasPresentation == false)))
        {
            return DeviceResult::InvalidDescription;
        }
        rhi::SurfaceInfo info;
        if (rhi::GetSurfaceInfo(executor.Device, Program.Surface, info) != rhi::DeviceStatus::Ready)
        {
            return DeviceResult::InvalidHandle;
        }
        return hasCompute == true ? PrepareCompute(executor.Device) : DeviceResult::Ready;
    }
};

struct Submission final
{
    rhi::DeviceHandle Device{};
    rhi::ComputeWorkload Workload;
    rhi::OrderedGraph Graph{};
    rhi::SubmissionToken Token{};
    bool HasGraph = false;
    bool HasWorkload = false;

    Submission() noexcept = default;
    Submission(const Submission&) = delete;
    Submission& operator=(const Submission&) = delete;
    ~Submission() noexcept
    {
        if (HasGraph == true)
        {
            static_cast<void>(rhi::DiscardOrderedGraph(Device, Graph));
        }
    }

    DeviceResult Build(const Operation& operation, const GraphFramePass& pass) noexcept
    {
        Device = pass.Device;
        DeviceResult status = DeviceResult::Ready;
        if (operation.Program.ComputeOrNull != nullptr)
        {
            if (HasWorkload == false)
            {
                status = Workload.Initialize(Device, operation.Describe());
                HasWorkload = status == DeviceResult::Ready || status == DeviceResult::Pending;
            }
            else
            {
                status = rhi::PollLifetime(Device);
                if (status == DeviceResult::Ready)
                {
                    status = Workload.Poll();
                }
            }
            if (status != DeviceResult::Ready)
            {
                return status;
            }
            status = Workload.BuildGraph(Graph);
            HasGraph = status == DeviceResult::Ready;
            Workload.Reset();
            HasWorkload = false;
        }
        else
        {
            status = rhi::CreateOrderedGraph(Device, Graph);
            HasGraph = status == DeviceResult::Ready;
            if (HasGraph == true)
            {
                status = operation.Program.EncodeOrNull(pass, Graph);
                if (IsPending(status) == true)
                {
                    return DeviceResult::InvalidState;
                }
            }
        }
        if (status != DeviceResult::Ready)
        {
            return status;
        }
        rhi::GraphReport report;
        status = rhi::CompileOrderedGraph(Device, Graph, report);
        if (status == DeviceResult::Ready && report.LivePasses == 0)
        {
            return DeviceResult::InvalidDescription;
        }
        return IsPending(status) == true ? DeviceResult::InvalidState : status;
    }

    DeviceResult Advance(const Operation& operation, const GraphFramePass& pass, GraphFrameReport& inoutReport) noexcept
    {
        if (Token.IsNull() == false)
        {
            const DeviceResult result = rhi::GetStatus(Device, Token);
            if (result == DeviceResult::Ready)
            {
                Token = {};
            }
            return result;
        }
        if (HasGraph == false)
        {
            const DeviceResult result = Build(operation, pass);
            if (result != DeviceResult::Ready)
            {
                return result;
            }
        }
        if (inoutReport.Status == Status::Draining)
        {
            return DeviceResult::Pending;
        }
        const GraphFrameProgram& program = operation.Program;
        if (rhi::SetFrameTarget(Device, program.Surface, program.Target) != rhi::DeviceStatus::Ready)
        {
            return DeviceResult::InvalidState;
        }
        const DeviceResult status = rhi::ExecuteOrderedGraph(Device, program.Surface, Graph, Token);
        if (Token.IsNull() == false)
        {
            HasGraph = false;
            ++inoutReport.Submissions;
        }
        if (status != DeviceResult::Ready)
        {
            return status;
        }
        return Token.IsNull() == true ? DeviceResult::InvalidState : DeviceResult::Pending;
    }
};
} // namespace

struct GraphFrameRunner::Attempt final
{
    const GraphSchedule& Plan;
    Array<Operation> Operations;
    Array<GraphPublishedCopy> Publication;
    Array<GraphTransferBinding> Bindings;
    GraphTransferQueue Transfers;
    Submission Active;
    Status Failure = Status::Idle;
    bool IsAdvancing = false;
    usize SeedIndex = 0;
    usize SeedOffset = 0;
    usize SeedBytes = 0;
    rhi::TransferTicket Clear{};

    explicit Attempt(const GraphSchedule& plan) noexcept : Plan(plan) {}
    Attempt(const Attempt&) = delete;
    Attempt& operator=(const Attempt&) = delete;
    ~Attempt() noexcept
    {
        if (SeedBytes != 0)
        {
            static_cast<void>(rhi::Release(Active.Device, Clear));
        }
    }

    Status CheckCopies(const GraphFrameRunner& runner, GraphFrameReport& inoutReport) noexcept
    {
        usize priorCount = 0;
        for (uint32 index = 0; index < Plan.Copies.GetSize(); ++index)
        {
            const GraphResidentCopy& copy = Plan.Copies[index];
            const GraphTransferBinding& binding = Bindings[index];
            const GraphExecutor& executor = Plan.Inventory.Executors[copy.Owner];
            const DeviceResult valid = internal::CheckBinding(executor, copy, binding);
            if (valid != DeviceResult::Ready)
            {
                inoutReport.DeviceStatus = valid;
                return valid == DeviceResult::DeviceLost ? Status::DeviceLost : Status::Invalid;
            }
            if (IsSeed(copy) == true && executor.IsCpu == false &&
                (binding.Buffer == rhi::BufferHandle{} || copy.Bytes % sizeof(uint32) != 0))
            {
                return Status::Invalid;
            }
            bool hasHistory = false;
            for (const GraphPublishedCopy& previous : runner.mPublished)
            {
                if (copy.IsPriorHistory == true && MatchesHistory(previous, copy, binding, executor.Device) == true)
                {
                    hasHistory = true;
                }
                // An alias in a new schedule never authorizes overwriting a committed lease.
                if ((copy.Producer != GRAPH_ABSENT || copy.Source != GRAPH_ABSENT || IsSeed(copy) == true) &&
                    internal::HasSameBacking(previous.Binding, binding) == true)
                {
                    return Status::Invalid;
                }
            }
            if (copy.IsPriorHistory == true)
            {
                if (hasHistory == false)
                {
                    return Status::Stale;
                }
                ++priorCount;
            }
            for (usize earlier = 0; earlier < index; ++earlier)
            {
                const GraphResidentCopy& other = Plan.Copies[earlier];
                if (other.Owner == copy.Owner && internal::HasSameBacking(Bindings[earlier], binding) == true &&
                    (copy.Alias == 0 || copy.Alias != other.Alias))
                {
                    return Status::Invalid;
                }
            }
            if (copy.IsPublished == true && Publication.TryAdd({copy, binding, executor.Device}) == false)
            {
                return Status::Capacity;
            }
        }
        if (Plan.Frame.ShouldResetHistory == false)
        {
            usize expected = 0;
            for (const GraphPublishedCopy& previous : runner.mPublished)
            {
                if (previous.Version.IsHistory == true)
                {
                    ++expected;
                }
            }
            if (priorCount != expected || (expected != 0 && Plan.Inventory.Identity != runner.mIdentity))
            {
                return Status::Stale;
            }
        }
        return Status::Pending;
    }

    Status Prepare(const GraphFrameRunner& runner,
                   BorrowedView<const GraphFrameProgram> programs,
                   BorrowedView<const GraphTransferBinding> bindings,
                   GraphFrameReport& inoutReport) noexcept
    {
        if (Plan.CanOverlap == true || Plan.Digest == Sha256Digest{} || Plan.Order.IsEmpty() == true ||
            programs.IsValid() == false || programs.GetSize() != Plan.Passes.GetSize() || bindings.IsValid() == false ||
            bindings.GetSize() != Plan.Copies.GetSize())
        {
            return Status::Invalid;
        }
        if (Plan.Frame.Frame <= runner.mLastAttempt)
        {
            return Status::Stale;
        }
        if (IsGraphInventoryCurrent(Plan.Inventory, Plan.Inventory.Identity) == false)
        {
            return Status::DeviceLost;
        }
        if (Bindings.TryAddRange(bindings) == false || Operations.TryResize(programs.GetSize()) == false)
        {
            return Status::Capacity;
        }
        const Status checked = CheckCopies(runner, inoutReport);
        if (checked != Status::Pending)
        {
            return checked;
        }
        for (const GraphScheduledUse& use : Plan.Uses)
        {
            Operation& operation = Operations[use.Pass];
            if ((use.Input != GRAPH_ABSENT &&
                 operation.AddSlot(Plan.Copies[use.Input], use.Input, Bindings[use.Input], false) == false) ||
                (use.Output != GRAPH_ABSENT &&
                 operation.AddSlot(Plan.Copies[use.Output], use.Output, Bindings[use.Output], true) == false))
            {
                return Status::Capacity;
            }
        }
        for (uint32 index : Plan.Order)
        {
            Operation& operation = Operations[index];
            operation.Program = programs[index];
            const DeviceResult result = operation.Prepare(Plan, index);
            if (result != DeviceResult::Ready)
            {
                inoutReport.Pass = index;
                inoutReport.DeviceStatus = result;
                return result == DeviceResult::OutOfMemory ? Status::Capacity : Status::Invalid;
            }
        }
        const GraphTransferStatus started = Transfers.Begin(Plan, bindings);
        inoutReport.Transfers = Transfers.GetReport();
        if (started == GraphTransferStatus::Ready || started == GraphTransferStatus::Pending)
        {
            return Status::Pending;
        }
        return started == GraphTransferStatus::Capacity ? Status::Capacity : Status::Invalid;
    }

    // The planner supplies distinct reset seeds. Initialize only those versions, never
    // the retained previous history. GPU seeds use a bounded zero page and one ticket.
    DeviceResult ClearHistory() noexcept
    {
        static constexpr StaticArray<uint8, rhi::STAGING_ROW_ALIGNMENT_BYTES> ZEROS{};
        while (SeedIndex < Plan.Copies.GetSize())
        {
            const GraphResidentCopy& copy = Plan.Copies[SeedIndex];
            const GraphTransferBinding& binding = Bindings[SeedIndex];
            if (IsSeed(copy) == false)
            {
                ++SeedIndex;
                continue;
            }
            if (binding.Host.IsEmpty() == false)
            {
                std::memset(binding.Host.GetDataOrNull(), 0, binding.Host.GetSize());
                ++SeedIndex;
                continue;
            }
            Active.Device = Plan.Inventory.Executors[copy.Owner].Device;
            if (SeedBytes != 0)
            {
                const DeviceResult result = rhi::GetStatus(Active.Device, Clear);
                if (result != DeviceResult::Ready)
                {
                    return result;
                }
                const DeviceResult released = rhi::Release(Active.Device, Clear);
                SeedOffset += SeedBytes;
                SeedBytes = 0;
                if (released != DeviceResult::Ready)
                {
                    return released;
                }
            }
            const usize remaining = static_cast<usize>(copy.Bytes) - SeedOffset;
            if (remaining == 0)
            {
                ++SeedIndex;
                SeedOffset = 0;
                continue;
            }
            const usize count = remaining < ZEROS.GetSize() ? remaining : ZEROS.GetSize();
            const DeviceResult started =
                rhi::RequestBufferUpdate(Active.Device, binding.Buffer, SeedOffset, ZEROS.GetData(), count, Clear);
            if (started == DeviceResult::Pending)
            {
                SeedBytes = count;
            }
            return started == DeviceResult::CapacityExceeded ? DeviceResult::NotReady : started;
        }
        return DeviceResult::Ready;
    }

    bool Drain() noexcept
    {
        if (Active.Token.IsNull() == false && IsPending(rhi::GetStatus(Active.Device, Active.Token)) == true)
        {
            return false;
        }
        if (SeedBytes != 0 && IsPending(rhi::GetStatus(Active.Device, Clear)) == true)
        {
            return false;
        }
        return Transfers.Drain();
    }

    Status Advance(GraphFrameReport& inoutReport) noexcept
    {
        const DeviceResult cleared = ClearHistory();
        if (cleared != DeviceResult::Ready)
        {
            return IsPending(cleared) == true ? Status::Pending : RecordError(cleared, inoutReport);
        }
        const bool isFinished = inoutReport.Completed == Plan.Order.GetSize();
        const uint32 index = isFinished == true ? GRAPH_ABSENT : Plan.Order[inoutReport.Completed];
        inoutReport.Pass = index;
        if (isFinished == true || Transfers.IsReady(index) == false)
        {
            const GraphTransferStatus status = Transfers.Poll();
            inoutReport.Transfers = Transfers.GetReport();
            if (status == GraphTransferStatus::Busy || status == GraphTransferStatus::Pending)
            {
                return Status::Pending;
            }
            if (status != GraphTransferStatus::Ready)
            {
                return RecordError(inoutReport.Transfers.DeviceStatus, inoutReport);
            }
            if (isFinished == true)
            {
                return Transfers.CanPublish(Plan.Frame) == true ? Status::Committed : Status::Failed;
            }
            if (Transfers.IsReady(index) == false)
            {
                return Status::Invalid;
            }
        }
        const uint32 owner = Plan.Passes[index].Owner;
        const GraphExecutor& executor = Plan.Inventory.Executors[owner];
        const Operation& operation = Operations[index];
        const GraphFrameProgram& program = operation.Program;
        const GraphFramePass pass{Plan.Frame,
                                  index,
                                  owner,
                                  executor.Device,
                                  {operation.Slots.GetData(), operation.Slots.GetSize()},
                                  program.ContextOrNull};
        if (program.RunOrNull != nullptr)
        {
            if (program.RunOrNull(pass) == false)
            {
                return Status::Failed;
            }
        }
        else if (program.ComputeOrNull != nullptr || program.EncodeOrNull != nullptr)
        {
            const DeviceResult result = Active.Advance(operation, pass, inoutReport);
            if (IsPending(result) == true)
            {
                return Status::Pending;
            }
            if (result != DeviceResult::Ready)
            {
                return RecordError(result, inoutReport);
            }
        }
        if (inoutReport.Status == Status::Draining)
        {
            return Status::Cancelled;
        }
        const GraphCompletion completion{Plan.Frame.Frame,
                                         owner,
                                         Plan.Generations[owner],
                                         Transfers.GetLastOrdinal(owner) + 1};
        if (Transfers.CompletePass(index, completion) == false)
        {
            return Status::Failed;
        }
        ++inoutReport.Completed;
        return Status::Pending;
    }
};

GraphInputVersion GraphPublishedCopy::DescribeInput() const noexcept
{
    bool isReady = Binding.Host.IsEmpty() == false;
    if (Device != rhi::DeviceHandle{})
    {
        const DeviceResult result = Binding.Buffer == rhi::BufferHandle{} ? rhi::GetStatus(Device, Binding.Texture)
                                                                          : rhi::GetStatus(Device, Binding.Buffer);
        isReady = result == DeviceResult::Ready;
    }
    return {Version.Resource, Version.Owner, Version.Generation, Version.Revision, Version.RowPitch, isReady};
}

GraphFrameRunner::GraphFrameRunner() noexcept = default;
GraphFrameRunner::~GraphFrameRunner() noexcept = default;

GraphFrameStatus GraphFrameRunner::Begin(const GraphSchedule& schedule,
                                         BorrowedView<const GraphFrameProgram> programs,
                                         BorrowedView<const GraphTransferBinding> bindings) noexcept
{
    if (mAttempt.Get() != nullptr)
    {
        return Status::Invalid;
    }
    mReport = {};
    Attempt* allocationOrNull = new (std::nothrow) Attempt(schedule);
    core::UniquePtr<Attempt> candidate{allocationOrNull};
    mReport.Status =
        candidate.Get() == nullptr ? Status::Capacity : candidate->Prepare(*this, programs, bindings, mReport);
    if (mReport.Status == Status::Pending)
    {
        mLastAttempt = schedule.Frame.Frame;
        mAttempt.Swap(candidate);
    }
    return mReport.Status;
}

GraphFrameStatus GraphFrameRunner::stop(Status reason) noexcept
{
    mAttempt->Failure = reason;
    // A host kernel or device encoder may request cancellation while it still borrows the slots.
    if (mAttempt->IsAdvancing == true || mAttempt->Drain() == false)
    {
        mReport.Status = Status::Draining;
        return mReport.Status;
    }
    mReport.Status = reason;
    mAttempt.Reset();
    return reason;
}

GraphFrameStatus GraphFrameRunner::Poll(const GraphFrameIdentity& current) noexcept
{
    if (mAttempt.Get() == nullptr)
    {
        return mReport.Status;
    }
    if (mAttempt->IsAdvancing == true)
    {
        return Status::Invalid;
    }
    if (mReport.Status == Status::Draining)
    {
        return stop(mAttempt->Failure);
    }
    const GraphSchedule& plan = mAttempt->Plan;
    if (current.Frame < plan.Frame.Frame)
    {
        return Status::Stale;
    }
    if (current != plan.Frame)
    {
        return stop(Status::Stale);
    }
    if (IsGraphInventoryCurrent(plan.Inventory, plan.Inventory.Identity) == false)
    {
        return stop(Status::DeviceLost);
    }
    mAttempt->IsAdvancing = true;
    const Status result = mAttempt->Advance(mReport);
    mAttempt->IsAdvancing = false;
    if (mReport.Status == Status::Draining)
    {
        return stop(mAttempt->Failure);
    }
    if (result == Status::Committed)
    {
        mPublished.Swap(mAttempt->Publication);
        mIdentity = plan.Inventory.Identity;
        mCommitted = current;
        mAttempt.Reset();
    }
    else if (result != Status::Pending)
    {
        return stop(result);
    }
    mReport.Status = result;
    return result;
}

GraphFrameStatus GraphFrameRunner::Cancel() noexcept
{
    return mAttempt.Get() == nullptr ? mReport.Status
                                     : stop(mReport.Status == Status::Draining ? mAttempt->Failure : Status::Cancelled);
}

GraphFrameReport GraphFrameRunner::GetReport() const noexcept
{
    return mReport;
}

GraphFrameIdentity GraphFrameRunner::GetCommittedFrame() const noexcept
{
    return mCommitted;
}

BorrowedView<const GraphPublishedCopy> GraphFrameRunner::GetPublished() const noexcept
{
    return {mPublished.GetData(), mPublished.GetSize()};
}
} // namespace ludus::graphics::renderer
