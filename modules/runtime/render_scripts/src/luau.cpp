// Thanks to the Luau authors at Roblox, VM/src/lvmexecute.cpp (luau_skipstep and
// VM_DISPATCH), https://github.com/luau-lang/luau/tree/1eca9fda3e4753a1592000f6cfdf659aaa778b7d.
// Count interpreter steps in addition to S1 safepoints. PREPVARARGS and BREAK are skipped.
// Only trivial locals cross the protected call's longjmp boundary.
#include <ludus/runtime/render_scripts/host.hpp>

#include <lua.h>

#include "internal/luau.h"

namespace ludus::runtime::render_scripts
{
namespace
{
struct Call
{
    uint32 Remaining;
    const Event* EventOrNull = nullptr;
    Commands* CommandsOrNull = nullptr;
};

Call& GetCall(lua_State* state) noexcept
{
    return *static_cast<Call*>(scripting::GetCallContext(state).User);
}

void CountStep(lua_State* state, lua_Debug*) noexcept
{
    Call& call = GetCall(state);
    if (call.Remaining == 0)
    {
        scripting::GetCallContext(state).Interrupted = true;
        scripting::Reject(state, 1, "Reduce the render callback instruction count.");
    }
    --call.Remaining;
}

int32 Install(lua_State* state) noexcept
{
    lua_callbacks(state)->debugstep = CountStep;
    lua_singlestep(state, 1);
    return 0;
}

float64 ReadNumber(lua_State* state, int32 index) noexcept
{
    if (lua_type(state, index) != LUA_TNUMBER)
    {
        scripting::Reject(state, 1, "Use a numeric render argument.");
    }
    return lua_tonumber(state, index);
}

Commands& GetCommands(lua_State* state, int32 count) noexcept
{
    Commands* commandsOrNull = GetCall(state).CommandsOrNull;
    if (commandsOrNull == nullptr || lua_gettop(state) != count)
    {
        scripting::Reject(state, 1, "Use the declared render callback signature.");
    }
    return *commandsOrNull;
}

int32 Write(lua_State* state, Kind type) noexcept
{
    Commands& commands = GetCommands(state, 2);
    const float64 port = ReadNumber(state, 1);
    if (port >= 1 && port <= MAX_COMMANDS && static_cast<uint32>(port) == port)
    {
        (void)commands.Write(static_cast<uint32>(port), type, ReadNumber(state, 2));
    }
    else
    {
        (void)commands.Write(0, type, 0);
    }
    return 0;
}

int32 WriteFloat(lua_State* state) noexcept
{
    return Write(state, Kind::Float32);
}

int32 WriteUnsigned(lua_State* state) noexcept
{
    return Write(state, Kind::UInt32);
}

int32 Report(lua_State* state) noexcept
{
    (void)GetCommands(state, 1).Report(ReadNumber(state, 1));
    return 0;
}

int32 SetState(lua_State* state) noexcept
{
    (void)GetCommands(state, 1).SetState(ReadNumber(state, 1));
    return 0;
}

void PushField(lua_State* state, const char* name, float64 value) noexcept
{
    lua_pushnumber(state, value);
    lua_setfield(state, -2, name);
}

int32 PushArguments(lua_State* state) noexcept
{
    const Event& event = *GetCall(state).EventOrNull;
    lua_newtable(state);
    PushField(state, "Phase", static_cast<uint8>(event.Trigger));
    PushField(state, "Session", event.Owner.Session);
    PushField(state, "Target", event.Owner.Target);
    PushField(state, "Graph", event.Owner.Graph);
    PushField(state, "Generation", event.Owner.Generation);
    PushField(state, "Capture", event.Owner.Capture);
    PushField(state, "Revision", event.Revision);
    PushField(state, "Frame", event.Frame);
    PushField(state, "Delta", event.Delta);
    PushField(state, "SimulationDelta", event.SimulationDelta);
    PushField(state, "View", event.View);
    PushField(state, "Render", event.Render);
    PushField(state, "Sample", event.Sample);
    PushField(state, "Epoch", event.Epoch);
    PushField(state, "Request", event.Request);
    PushField(state, "State", event.State);
    if (event.Trigger == Phase::ResultsReady)
    {
        PushField(state, "Result", event.Result);
        lua_createtable(state, static_cast<int32>(event.Results.GetSize()), 0);
        for (usize i = 0; i < event.Results.GetSize(); ++i)
        {
            lua_pushnumber(state, event.Results[i]);
            lua_rawseti(state, -2, static_cast<int32>(i + 1));
        }
        lua_setreadonly(state, -1, 1);
        lua_setfield(state, -2, "Results");
    }
    lua_createtable(state, static_cast<int32>(event.InputCount), 0);
    for (uint32 i = 0; i < event.InputCount; ++i)
    {
        lua_pushnumber(state, event.Inputs[i]);
        lua_rawseti(state, -2, static_cast<int32>(i + 1));
    }
    lua_setreadonly(state, -1, 1);
    lua_setfield(state, -2, "Inputs");
    lua_setreadonly(state, -1, 1);
    lua_newtable(state);
    lua_pushcfunction(state, WriteFloat, "WriteFloat32");
    lua_setfield(state, -2, "WriteFloat32");
    lua_pushcfunction(state, WriteUnsigned, "WriteUInt32");
    lua_setfield(state, -2, "WriteUInt32");
    lua_pushcfunction(state, Report, "Report");
    lua_setfield(state, -2, "Report");
    lua_pushcfunction(state, SetState, "SetState");
    lua_setfield(state, -2, "SetState");
    lua_setreadonly(state, -1, 1);
    return 2;
}

Status Translate(scripting::Status status) noexcept
{
    switch (status)
    {
        case scripting::Status::Completed:
            return Status::Committed;
        case scripting::Status::AllocationFailure:
            return Status::Memory;
        case scripting::Status::Interrupted:
            return Status::Instructions;
        case scripting::Status::NativeRejected:
            return Status::InvalidValue;
        default:
            return Status::Fault;
    }
}
} // namespace

Status Interpreter::Load(BorrowedView<const uint8> code, Limits limits) noexcept
{
    if (code.GetSize() > limits.HeapBytes || Code.TryAddRange(code) == false)
    {
        return Status::Memory;
    }
    StepLimit = limits.Instructions;
    Runtime.SetHeapLimit(limits.HeapBytes);
    Runtime.SetSafepointLimit(StepLimit);
    Call call{StepLimit};
    const scripting::Program program{ .Code = Code.GetData(), .Bytes = Code.GetSize(), .Source = "@render.luau" };
    return Translate(Runtime.LoadPrograms(&program, 1, Install, &call));
}

Status Interpreter::Invoke(const Event& event, Commands& inoutCommands) noexcept
{
    Call call{StepLimit, &event, &inoutCommands};
    scripting::Diagnostic diagnostic;
    return Translate(Runtime.Invoke({}, &call, PushArguments, diagnostic));
}
} // namespace ludus::runtime::render_scripts
