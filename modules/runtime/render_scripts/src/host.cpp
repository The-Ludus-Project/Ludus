#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/runtime/render_scripts/host.hpp>

#include <new>

#include "internal/luau.h"

namespace ludus::runtime::render_scripts
{
namespace
{
constexpr usize MAX_PROGRAMS = 64;
constexpr usize MAX_VIEWS = 8;
constexpr float64 MAX_DELTA_SECONDS = 0.25;
constexpr float64 MAX_BINARY32 = 0x1.fffffep127;
using States = StaticArray<float64, MAX_PROGRAMS>;

struct Binding
{
    Phase Trigger;
    FixedArray<Kind, MAX_COMMANDS> Ports;
    Callback NativeOrNull = nullptr;
    UniquePtr<Interpreter> Machine;
};

struct View
{
    Event Prepared;
    Batch Frozen;
    States Local{};
    bool IsSubmitted = false;
    uint32 LastEpoch = 0;
    uint32 LastRequest = 0;
    Event Pending;
};

struct Guard
{
    bool& IsBusy;
    ~Guard() noexcept
    {
        IsBusy = false;
    }
};

bool AreInputsValid(const Event& event) noexcept
{
    if (event.InputCount > MAX_EVENT_INPUTS)
    {
        return false;
    }
    for (uint32 i = 0; i < event.InputCount; ++i)
    {
        if (math::IsFinite(event.Inputs[i]) == false)
        {
            return false;
        }
    }
    return true;
}

void CopyInputs(const Event& source, Event& outEvent) noexcept
{
    outEvent.Inputs = source.Inputs;
    outEvent.InputCount = source.InputCount;
}

bool IsSameRender(const Event& left, const Event& right) noexcept
{
    return left.Frame == right.Frame && left.Render == right.Render && left.View == right.View;
}
} // namespace

Commands::Commands(Batch& inoutBatch,
                   BorrowedView<const Kind> ports,
                   usize attachment,
                   Limits limits,
                   float64 state) noexcept
    : mBatch(inoutBatch), mPorts(ports), mAttachment(attachment), mLimit(limits.Messages), mState(state)
{
}

Status Commands::Write(uint32 port, Kind type, float64 value) noexcept
{
    if (mStatus != Status::Committed)
    {
        return mStatus;
    }
    if (type == Kind::Message ? port != 0 : (port == 0 || port > mPorts.GetSize() || mPorts[port - 1] != type))
    {
        return mStatus = Status::Denied;
    }
    if (math::IsFinite(value) == false || (type == Kind::Float32 && (value < -MAX_BINARY32 || value > MAX_BINARY32)) ||
        (type == Kind::UInt32 && (value < 0 || value > ~uint32{0} || static_cast<uint32>(value) != value)))
    {
        return mStatus = Status::InvalidValue;
    }
    usize position = mBatch.GetSize();
    if (type != Kind::Message)
    {
        for (usize index = 0; index < mBatch.GetSize(); ++index)
        {
            const Command& command = mBatch[index];
            if (command.Attachment != mAttachment || command.Port == 0)
            {
                continue;
            }
            if (command.Port > port)
            {
                position = index;
                break;
            }
            if (command.Port == port)
            {
                return mStatus = Status::Denied;
            }
        }
    }
    const float64 stored = type == Kind::Float32 ? static_cast<float64>(static_cast<float32>(value)) : value;
    if (mBatch.GetSize() >= mLimit || mBatch.TryInsertAt(position, {mAttachment, port, type, stored}) == nullptr)
    {
        return mStatus = Status::Capacity;
    }
    return Status::Committed;
}

Status Commands::Report(float64 value) noexcept
{
    return Write(0, Kind::Message, value);
}

Status Commands::SetState(float64 value) noexcept
{
    if (mStatus != Status::Committed)
    {
        return mStatus;
    }
    if (math::IsFinite(value) == false)
    {
        return mStatus = Status::InvalidValue;
    }
    mState = value;
    return mStatus;
}

struct Generation
{
    Instance Owner;
    Limits Budget;
    FixedArray<Binding, MAX_PROGRAMS> Bindings;
    States Shared{};
    Event Frame;
    uint32 Revision = 0;
    FixedArray<View, MAX_VIEWS> Views;

    Status Load(const Program& program) noexcept
    {
        const bool hasNative = program.NativeOrNull != nullptr;
        const bool hasBytecode = program.Bytecode.IsEmpty() == false;
        if (program.Trigger > Phase::Observe || program.Ports.IsValid() == false ||
            program.Bytecode.IsValid() == false || hasNative == hasBytecode ||
            (program.Ports.IsEmpty() == false && program.Trigger != Phase::Activated &&
             program.Trigger != Phase::InputsChanged && program.Trigger != Phase::HostFrame &&
             program.Trigger != Phase::BeforeRender && program.Trigger != Phase::ResultsReady))
        {
            return Status::InvalidPlan;
        }
        Binding* bindingOrNull = Bindings.TryAddInPlace();
        if (bindingOrNull == nullptr)
        {
            return Status::Capacity;
        }
        Binding& binding = *bindingOrNull;
        binding.Trigger = program.Trigger;
        binding.NativeOrNull = program.NativeOrNull;
        if (binding.Ports.TryAddRange(program.Ports) == false)
        {
            return Status::Capacity;
        }
        for (Kind type : binding.Ports)
        {
            if (type != Kind::Float32 && type != Kind::UInt32)
            {
                return Status::InvalidPlan;
            }
        }
        if (binding.NativeOrNull != nullptr)
        {
            return Status::Committed;
        }
        binding.Machine.Reset(new (std::nothrow) Interpreter);
        return binding.Machine.Get() == nullptr ? Status::Memory : binding.Machine->Load(program.Bytecode, Budget);
    }

    Status Deliver(Event event, States& inoutStates, Batch& outBatch) noexcept
    {
        Batch staged;
        States next = inoutStates;
        for (usize i = 0; i < Bindings.GetSize(); ++i)
        {
            Binding& binding = Bindings[i];
            if (binding.Trigger != Phase::Observe && binding.Trigger != event.Trigger)
            {
                continue;
            }
            event.State = next[i];
            Commands commands(staged, binding.Ports, i, Budget, event.State);
            const Status status = binding.NativeOrNull != nullptr ? binding.NativeOrNull(event, commands)
                                                                  : binding.Machine->Invoke(event, commands);
            if (commands.mStatus != Status::Committed)
            {
                return commands.mStatus;
            }
            if (status != Status::Committed)
            {
                // Only the host can return a cached batch.
                return status == Status::Reused ? Status::Fault : status;
            }
            next[i] = commands.mState;
        }
        inoutStates = next;
        outBatch = Move(staged);
        return Status::Committed;
    }

    Status Prepare(const Event& input, View& inoutView, Batch& outBatch) noexcept
    {
        // A later presentation can skip this view while its previous bands are still encoding.
        if (input.Render != 0 && IsSameRender(input, inoutView.Prepared) == true)
        {
            if (input.Epoch != inoutView.Prepared.Epoch || input.Sample != inoutView.Prepared.Sample)
            {
                return Status::Stale;
            }
            outBatch = inoutView.Frozen;
            return Status::Reused;
        }
        if (input.Frame == 0 || input.Frame != Frame.Frame || input.Render <= inoutView.Prepared.Render)
        {
            return Status::Stale;
        }
        Event event = Frame;
        event.Trigger = Phase::BeforeRender;
        event.View = input.View;
        event.Render = input.Render;
        event.Sample = input.Sample;
        event.Epoch = input.Epoch;
        CopyInputs(input, event);
        const Status status = Deliver(event, inoutView.Local, outBatch);
        if (status == Status::Committed)
        {
            // Inputs belong to this evaluation only. Later events of the render carry their own.
            event.InputCount = 0;
            inoutView.Prepared = event;
            inoutView.Frozen = outBatch;
            inoutView.IsSubmitted = false;
        }
        return status;
    }

    Status Service(const Event& input, View& inoutView, Batch& outBatch) noexcept
    {
        Event event = inoutView.Prepared;
        if (input.Trigger == Phase::BeforeRender)
        {
            return Prepare(input, inoutView, outBatch);
        }
        if (input.Trigger == Phase::ResultsReady)
        {
            event = inoutView.Pending;
            if (input.Request == 0 || input.Request != event.Request || IsSameRender(input, event) == false)
            {
                return Status::Stale;
            }
            // Deliver at most once: the request is released whatever the callback does.
            inoutView.Pending = {};
            if (input.Results.IsValid() == false || input.Results.GetSize() > MAX_RESULTS)
            {
                return Status::InvalidValue;
            }
            for (const float64 value : input.Results)
            {
                if (math::IsFinite(value) == false)
                {
                    return Status::InvalidValue;
                }
            }
            event.Result = input.Results.IsEmpty() == true ? input.Result : input.Results[0];
            if (math::IsFinite(event.Result) == false)
            {
                return Status::InvalidValue;
            }
            event.Results = input.Results;
            CopyInputs(input, event);
            if (Owner.Capture == 0 && event.Revision != Revision)
            {
                // Compare against the captured inputs only; never write it into live state.
                event.Trigger = input.Trigger;
                States discarded = inoutView.Local;
                const Status status = Deliver(event, discarded, outBatch);
                return status == Status::Committed ? Status::Previous : status;
            }
        }
        else if (input.Trigger == Phase::Submitted && IsSameRender(input, event) == true)
        {
            if (inoutView.IsSubmitted == true)
            {
                return Status::Ignored;
            }
            if (input.Request != 0)
            {
                if (input.Request <= inoutView.LastRequest)
                {
                    return Status::Stale;
                }
                if (inoutView.Pending.Request != 0)
                {
                    return Status::Capacity;
                }
                event.Request = input.Request;
                inoutView.Pending = event;
                inoutView.LastRequest = input.Request;
            }
            inoutView.IsSubmitted = true;
        }
        else if (input.Trigger == Phase::AccumulationComplete && IsSameRender(input, event) == true &&
                 inoutView.IsSubmitted == true && event.Epoch != 0 && event.Epoch == input.Epoch)
        {
            if (event.Epoch <= inoutView.LastEpoch)
            {
                return Status::Ignored;
            }
            inoutView.LastEpoch = event.Epoch;
        }
        else
        {
            return Status::Stale;
        }
        event.Trigger = input.Trigger;
        return Deliver(event, inoutView.Local, outBatch);
    }

    Status Cancel(const Event& request) noexcept
    {
        for (View& view : Views)
        {
            if (view.Prepared.View == request.View && request.Request != 0 && view.Pending.Request == request.Request &&
                IsSameRender(request, view.Pending) == true)
            {
                view.Pending = {};
                return Status::Committed;
            }
        }
        return Status::Stale;
    }

    Status Dispatch(const Event& input, Batch& outBatch) noexcept
    {
        if (AreInputsValid(input) == false)
        {
            return Status::InvalidValue;
        }
        Event event{ .Owner = Owner, .Trigger = input.Trigger };
        if (input.Trigger == Phase::InputsChanged)
        {
            if (input.Revision <= Revision || (Owner.Capture != 0 && Frame.Frame != 0))
            {
                return Status::Ignored;
            }
            event.Revision = input.Revision;
            CopyInputs(input, event);
            const Status status = Deliver(event, Shared, outBatch);
            if (status == Status::Committed)
            {
                Revision = input.Revision;
            }
            return status;
        }
        if (input.Trigger == Phase::HostFrame)
        {
            if (input.Frame <= Frame.Frame || (Owner.Capture != 0 && Frame.Frame != 0))
            {
                return Status::Ignored;
            }
            if (math::IsFinite(input.Delta) == false || math::IsFinite(input.SimulationDelta) == false)
            {
                return Status::InvalidValue;
            }
            event.Frame = input.Frame;
            event.Revision = Revision;
            event.Delta = math::Clamp(input.Delta, 0.0, MAX_DELTA_SECONDS);
            event.SimulationDelta = Owner.Capture == 0 ? math::Clamp(input.SimulationDelta, 0.0, MAX_DELTA_SECONDS) : 0;
            CopyInputs(input, event);
            const Status status = Deliver(event, Shared, outBatch);
            if (status == Status::Committed)
            {
                event.InputCount = 0;
                Frame = event;
            }
            return status;
        }
        if (input.View == 0)
        {
            return Status::Stale;
        }
        for (View& view : Views)
        {
            if (view.Prepared.View == input.View)
            {
                return Service(input, view, outBatch);
            }
        }
        if (input.Trigger != Phase::BeforeRender)
        {
            return Status::Stale;
        }
        if (Views.GetSize() == MAX_VIEWS)
        {
            return Status::Capacity;
        }
        View view;
        const Status status = Prepare(input, view, outBatch);
        if (status == Status::Committed)
        {
            (void)Views.TryAdd(Move(view));
        }
        return status;
    }
};

Host::Host() noexcept = default;
Host::~Host() noexcept = default;

Status Host::Apply(Instance owner,
                   BorrowedView<const Program> programs,
                   Limits limits,
                   Batch& outBatch,
                   BorrowedView<const float64> inputs) noexcept
{
    if (mIsBusy == true)
    {
        return Status::Busy;
    }
    if (owner.Generation <= mLastGeneration)
    {
        return Status::Stale;
    }
    if (owner.Session == 0 || owner.Target == 0 || owner.Graph == 0 || programs.IsValid() == false ||
        programs.IsEmpty() == true || programs.GetSize() > MAX_PROGRAMS || limits.Messages > MAX_COMMANDS ||
        limits.Instructions == 0)
    {
        return Status::InvalidPlan;
    }
    if (inputs.IsValid() == false || inputs.GetSize() > MAX_EVENT_INPUTS)
    {
        return Status::InvalidValue;
    }
    Event activation{ .Owner = owner, .InputCount = static_cast<uint32>(inputs.GetSize()) };
    for (usize i = 0; i < inputs.GetSize(); ++i)
    {
        activation.Inputs[i] = inputs[i];
    }
    if (AreInputsValid(activation) == false)
    {
        return Status::InvalidValue;
    }
    mIsBusy = true;
    const Guard guard{mIsBusy};
    UniquePtr<Generation> candidate;
    candidate.Reset(new (std::nothrow) Generation);
    if (candidate.Get() == nullptr)
    {
        return Status::Memory;
    }
    candidate->Owner = owner;
    candidate->Budget = limits;
    for (const Program& program : programs)
    {
        const Status status = candidate->Load(program);
        if (status != Status::Committed)
        {
            return status;
        }
    }
    const Status status = candidate->Deliver(activation, candidate->Shared, outBatch);
    if (status == Status::Committed)
    {
        if (mLive.Get() != nullptr)
        {
            Batch discarded;
            (void)mLive->Deliver({ .Owner = mLive->Owner, .Trigger = Phase::Retired }, mLive->Shared, discarded);
        }
        mLastGeneration = owner.Generation;
        mLive = Move(candidate);
    }
    return status;
}

Status Host::Dispatch(const Event& event, Batch& outBatch) noexcept
{
    if (mIsBusy == true)
    {
        return Status::Busy;
    }
    if (mLive.Get() == nullptr)
    {
        return mLastGeneration == 0 ? Status::Ignored : Status::Stale;
    }
    if (event.Owner != mLive->Owner)
    {
        return Status::Stale;
    }
    mIsBusy = true;
    const Guard guard{mIsBusy};
    return mLive->Dispatch(event, outBatch);
}

Status Host::Cancel(const Event& request) noexcept
{
    if (mIsBusy == true)
    {
        return Status::Busy;
    }
    if (mLive.Get() == nullptr || request.Owner != mLive->Owner)
    {
        return Status::Stale;
    }
    return mLive->Cancel(request);
}

Status Host::Retire(Instance owner, Batch& outBatch) noexcept
{
    if (mIsBusy == true)
    {
        return Status::Busy;
    }
    if (mLive.Get() == nullptr || mLive->Owner != owner)
    {
        return Status::Stale;
    }
    mIsBusy = true;
    const Guard guard{mIsBusy};
    const Status status = mLive->Deliver({ .Owner = owner, .Trigger = Phase::Retired }, mLive->Shared, outBatch);
    mLive.Reset();
    return status;
}

usize Host::GetLiveBytes() const noexcept
{
    usize total = 0;
    if (mLive.Get() != nullptr)
    {
        for (const Binding& binding : mLive->Bindings)
        {
            if (binding.Machine.Get() != nullptr)
            {
                total += binding.Machine->Runtime.GetMemory().Live;
            }
        }
    }
    return total;
}
} // namespace ludus::runtime::render_scripts
