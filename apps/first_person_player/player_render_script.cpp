#include "player_render_script.h"

#if defined(LUDUS_PLAYER_RENDER_SCRIPTS)
#    include <ludus/runtime/render_scripts/host.hpp>
#endif

#include <new>

namespace ludus::first_person
{
using namespace foundation;
namespace callbacks = runtime::render_callbacks;

#if defined(LUDUS_PLAYER_RENDER_SCRIPTS)
namespace scripts = runtime::render_scripts;
namespace variables = runtime::variables;
namespace
{
/// The player's only view.
constexpr uint32 PLAYER_VIEW = 1;

template <typename Scalar>
[[nodiscard]] bool ReadScalar(callbacks::ValueReader& inoutReader, float64& outValue) noexcept
{
    Scalar value{};
    if (inoutReader.Transfer(value) == false)
    {
        return false;
    }
    outValue = static_cast<float64>(value);
    return true;
}

/// Widen one scalar exactly. The cook admits no 64-bit integer to a script.
[[nodiscard]] bool
ReadInput(callbacks::ValueReader& inoutReader, callbacks::LayoutKind kind, float64& outValue) noexcept
{
    switch (kind)
    {
        case callbacks::LayoutKind::Boolean:
            return ReadScalar<bool>(inoutReader, outValue);
        case callbacks::LayoutKind::Int8:
            return ReadScalar<int8>(inoutReader, outValue);
        case callbacks::LayoutKind::Int16:
            return ReadScalar<int16>(inoutReader, outValue);
        case callbacks::LayoutKind::Int32:
            return ReadScalar<int32>(inoutReader, outValue);
        case callbacks::LayoutKind::UInt8:
            return ReadScalar<uint8>(inoutReader, outValue);
        case callbacks::LayoutKind::UInt16:
            return ReadScalar<uint16>(inoutReader, outValue);
        case callbacks::LayoutKind::UInt32:
            return ReadScalar<uint32>(inoutReader, outValue);
        case callbacks::LayoutKind::Float32:
            return ReadScalar<float32>(inoutReader, outValue);
        case callbacks::LayoutKind::Float64:
            return ReadScalar<float64>(inoutReader, outValue);
        default:
            return false;
    }
}

[[nodiscard]] callbacks::Status DescribeFailure(scripts::Status status) noexcept
{
    switch (status)
    {
        case scripts::Status::InvalidValue:
            return callbacks::Fail(callbacks::Outcome::Failed, "The script used a nonfinite or mistyped value.");
        case scripts::Status::Denied:
            return callbacks::Fail(callbacks::Outcome::Failed,
                                   "The script wrote an undeclared output or wrote one twice.");
        case scripts::Status::Capacity:
            return callbacks::Fail(callbacks::Outcome::Failed, "The script sent too many messages. Report fewer.");
        case scripts::Status::Instructions:
            return callbacks::Fail(callbacks::Outcome::Failed, "The script ran too long. Reduce its work.");
        case scripts::Status::Memory:
            return callbacks::Fail(callbacks::Outcome::Failed, "The script used too much memory. Keep less state.");
        case scripts::Status::Fault:
            return callbacks::Fail(callbacks::Outcome::Failed, "The script stopped with an error.");
        default:
            return callbacks::Fail(callbacks::Outcome::Failed, "The script event was not accepted.");
    }
}
} // namespace

struct PlayerRenderScript::State final
{
    struct Port final
    {
        scripts::Kind Type = scripts::Kind::Float32;
        /// Position and first byte in the packed outputs.
        uint32 Output = 0;
        usize Offset = 0;
    };

    [[nodiscard]] scripts::Status Apply(BorrowedView<const float64> inputs, scripts::Batch& outBatch) noexcept
    {
        Owner.Generation = ++Generation;
        const scripts::Program program
        {
            .Trigger = Trigger,
            .Ports = {Kinds.GetData(), Kinds.GetSize()},
            .Bytecode = Bytecode,
        };
        return Host.Apply(Owner, {&program, 1}, {}, outBatch, inputs);
    }

    /// Deliver the events that lead to the operation's own phase, each with its real identity.
    [[nodiscard]] scripts::Status Dispatch(const callbacks::Event& context,
                                           const RenderLogicTiming& timing,
                                           const scripts::Event& inputs,
                                           const RenderLogicResult* resultOrNull,
                                           scripts::Batch& outBatch) noexcept
    {
        scripts::Event event = inputs;
        event.Owner = Owner;
        event.Trigger = Trigger;
        if (Trigger == scripts::Phase::InputsChanged)
        {
            event.Revision = ++Revision;
            return Host.Dispatch(event, outBatch);
        }
        event.Frame = static_cast<uint32>(context.Frame);
        event.Delta = timing.PresentationSeconds;
        event.SimulationDelta = timing.SimulationSeconds;
        event.Trigger = scripts::Phase::HostFrame;
        scripts::Status status = Host.Dispatch(event, outBatch);
        if (Trigger == scripts::Phase::HostFrame || status != scripts::Status::Committed)
        {
            return status;
        }
        event.Trigger = scripts::Phase::BeforeRender;
        event.View = PLAYER_VIEW;
        event.Render = static_cast<uint32>(context.Render);
        event.Epoch = timing.Epoch;
        status = Host.Dispatch(event, outBatch);
        if (Trigger == scripts::Phase::BeforeRender || status != scripts::Status::Committed)
        {
            return status;
        }
        event.Trigger = scripts::Phase::Submitted;
        event.Request = ++Request;
        status = Host.Dispatch(event, outBatch);
        if (status != scripts::Status::Committed)
        {
            return status;
        }
        event.Trigger = scripts::Phase::ResultsReady;
        if (resultOrNull != nullptr)
        {
            event.Results = {resultOrNull->Values.GetData(), resultOrNull->Count};
        }
        return Host.Dispatch(event, outBatch);
    }

    scripts::Host Host;
    scripts::Instance Owner{ .Session = 1, .Target = 1, .Graph = 1 };
    scripts::Phase Trigger = scripts::Phase::InputsChanged;
    BorrowedView<const uint8> Bytecode;
    FixedArray<callbacks::LayoutKind, scripts::MAX_EVENT_INPUTS> InputKinds;
    FixedArray<scripts::Kind, scripts::MAX_COMMANDS> Kinds;
    FixedArray<Port, scripts::MAX_COMMANDS> Ports;
    std::string_view Id;
    uint32 Generation = 0;
    uint32 Revision = 0;
    uint32 Request = 0;
};

std::string_view GetBuiltScriptProfile() noexcept
{
    return LUDUS_PLAYER_SCRIPT_PROFILE;
}

PlayerRenderScript::PlayerRenderScript() noexcept = default;
PlayerRenderScript::~PlayerRenderScript() noexcept = default;

RenderLogicStatus PlayerRenderScript::Load(const RenderLogicPayload& payload,
                                           uint32 position,
                                           const RenderLogicIdentity& identity) noexcept
{
    mState.Reset(new (std::nothrow) State);
    if (mState.Get() == nullptr)
    {
        return RenderLogicStatus::Capacity;
    }
    State& state = *mState;
    const callbacks::SessionPlan plan = payload.GetPlan();
    const callbacks::OperationPlan& operation = plan.Operations[position];
    const RenderLogicOperation& source = payload.GetOperations()[position];
    state.Bytecode = source.Bytecode;
    state.Id = source.Id;
    state.Owner.Target = identity.Generation;
    state.Owner.Capture = identity.Capture;
    switch (plan.Schedule.Operations[position].When)
    {
        case variables::Trigger::Activated:
            state.Trigger = scripts::Phase::Activated;
            break;
        case variables::Trigger::InputsChanged:
        case variables::Trigger::RunOnce:
            state.Trigger = scripts::Phase::InputsChanged;
            break;
        case variables::Trigger::HostFrame:
            state.Trigger = scripts::Phase::HostFrame;
            break;
        case variables::Trigger::BeforeRender:
            state.Trigger = scripts::Phase::BeforeRender;
            break;
        case variables::Trigger::Completion:
            state.Trigger = scripts::Phase::ResultsReady;
            break;
    }
    const uint32 inputs = operation.InputCount + operation.PreviousCount;
    for (uint32 index = 0; index < inputs; ++index)
    {
        const callbacks::SlotPlan& slot = plan.Slots[plan.SlotReferences[operation.FirstSlot + index]];
        if (slot.NodeCount != 1 || state.InputKinds.TryAdd(plan.Nodes[slot.FirstNode].Kind) == false)
        {
            return RenderLogicStatus::Damaged;
        }
    }
    // Packed outputs hold the variables, then the graph inputs. Script ordinals start with the graph inputs.
    const uint32 writes = static_cast<uint32>(source.Writes.GetSize());
    const uint32 values = operation.OutputCount - writes;
    for (uint32 ordinal = 0; ordinal < operation.OutputCount; ++ordinal)
    {
        const uint32 output = ordinal < writes ? values + ordinal : ordinal - writes;
        State::Port port{ .Output = output };
        for (uint32 index = 0; index < output; ++index)
        {
            port.Offset += plan.Slots[plan.SlotReferences[operation.FirstSlot + inputs + index]].Bytes;
        }
        const callbacks::SlotPlan& slot = plan.Slots[plan.SlotReferences[operation.FirstSlot + inputs + output]];
        const callbacks::LayoutKind kind = plan.Nodes[slot.FirstNode].Kind;
        if (slot.NodeCount != 1 || (kind != callbacks::LayoutKind::Float32 && kind != callbacks::LayoutKind::UInt32))
        {
            return RenderLogicStatus::Damaged;
        }
        port.Type = kind == callbacks::LayoutKind::Float32 ? scripts::Kind::Float32 : scripts::Kind::UInt32;
        if (state.Ports.TryAdd(port) == false || state.Kinds.TryAdd(port.Type) == false)
        {
            return RenderLogicStatus::Damaged;
        }
    }
    if (state.Trigger == scripts::Phase::Activated)
    {
        // Its first evaluation loads it together with its inputs.
        return RenderLogicStatus::Ready;
    }
    scripts::Batch discarded;
    const scripts::Status loaded = state.Apply({}, discarded);
    return loaded == scripts::Status::Committed ? RenderLogicStatus::Ready
           : loaded == scripts::Status::Memory  ? RenderLogicStatus::Capacity
                                                : RenderLogicStatus::StaleProvider;
}

callbacks::Status PlayerRenderScript::Evaluate(const callbacks::Request& request,
                                               const RenderLogicTiming& timing,
                                               const RenderLogicResult* resultOrNull,
                                               BorrowedView<uint8> inoutOutputs,
                                               uint64& outWritten,
                                               RenderLogicText* textOrNull) noexcept
{
    State& state = *mState;
    scripts::Event inputs;
    callbacks::ValueReader reader(request.Inputs);
    for (const callbacks::LayoutKind kind : state.InputKinds)
    {
        if (ReadInput(reader, kind, inputs.Inputs[inputs.InputCount]) == false)
        {
            return callbacks::Fail(callbacks::Outcome::InvalidInput, "A script input could not be read.");
        }
        ++inputs.InputCount;
    }
    scripts::Batch batch;
    const scripts::Status status = state.Trigger == scripts::Phase::Activated
                                       ? state.Apply({inputs.Inputs.GetData(), inputs.InputCount}, batch)
                                       : state.Dispatch(request.Context, timing, inputs, resultOrNull, batch);
    if (status != scripts::Status::Committed)
    {
        return DescribeFailure(status);
    }
    outWritten = 0;
    uint32 reports = 0;
    for (const scripts::Command& command : batch)
    {
        if (command.Port == 0)
        {
            if (textOrNull != nullptr)
            {
                textOrNull->Write(state.Id, {}, reports, &command.Value);
            }
            ++reports;
            continue;
        }
        const State::Port& port = state.Ports[command.Port - 1];
        callbacks::ValueWriter writer({inoutOutputs.GetDataOrNull() + port.Offset, sizeof(uint32)});
        const bool isWritten = port.Type == scripts::Kind::Float32
                                   ? writer.Transfer(static_cast<float32>(command.Value))
                                   : writer.Transfer(static_cast<uint32>(command.Value));
        if (isWritten == false)
        {
            return callbacks::Fail(callbacks::Outcome::Failed, "A script output could not be stored.");
        }
        outWritten |= uint64{1} << port.Output;
    }
    return callbacks::Succeed();
}
#else
struct PlayerRenderScript::State final
{
};

std::string_view GetBuiltScriptProfile() noexcept
{
    return {};
}

PlayerRenderScript::PlayerRenderScript() noexcept = default;
PlayerRenderScript::~PlayerRenderScript() noexcept = default;

RenderLogicStatus PlayerRenderScript::Load(const RenderLogicPayload&, uint32, const RenderLogicIdentity&) noexcept
{
    return RenderLogicStatus::MissingProvider;
}

callbacks::Status PlayerRenderScript::Evaluate(const callbacks::Request&,
                                               const RenderLogicTiming&,
                                               const RenderLogicResult*,
                                               BorrowedView<uint8>,
                                               uint64&,
                                               RenderLogicText*) noexcept
{
    return callbacks::Fail(callbacks::Outcome::Failed, "This player has no script provider.");
}
#endif
} // namespace ludus::first_person
