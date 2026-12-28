// Editor Pause and script breakpoints (docs/development/project-live-reload.md, "Hosted Update timing"): a Step
// that stops at a script breakpoint is finished by the script debugger, counted once, and leaves Play paused.
// A tick interrupted while Running is also counted once when Pause or Reload arrives with the debugger's continue.
//
// The loop, loader and control stream are real. A scripted Update and script debugger replace the fixture
// module's. The window poll records what the previous iterations left behind and queues that iteration's
// commands, so one thread runs everything without timing assumptions.

#include "hosted_frame_trace.h"
#include "internal/frame_presenter.h"
#include "internal/host_session.h"
#include "internal/protocol_codec.h"
#include "test_socket.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/platform/base/window.h>
#include <ludus/runtime/game_api/api.h>
#include <ludus/runtime/game_host/host.h>
#include <ludus/runtime/game_host/protocol.h>

#include <catch2/catch_test_macros.hpp>

#include <new>
#include <string>
#include <string_view>

namespace ludus::runtime::game_host::tests
{
using namespace foundation;
using game_api::Status;
using protocol::CommandKind;

namespace
{
/// Loop iterations one trace may record. Every trace stops itself earlier.
constexpr usize MAX_TRACE_POLLS = 16;
constexpr uint64 SCRIPT_DEBUG_EXTENSION = 1;
constexpr uint64 FIRST_GENERATION = 1;
constexpr uint64 RELOADED_GENERATION = FIRST_GENERATION + 1;
constexpr int32 REPLY_TIMEOUT_MILLISECONDS = 5000;
constexpr usize REPLY_READ_BYTES = 4096;

/// Poll that pauses Play, after one completed tick.
constexpr usize PAUSE_POLL = 1;
/// Poll that steps into the breakpoint of the second tick.
constexpr usize STEP_POLL = 2;
constexpr usize SUSPENDED_POLL = STEP_POLL + 1;
/// First poll that finds the second tick suspended when Play was never paused.
constexpr usize RUNNING_SUSPENDED_POLL = 2;
constexpr uint64 COMPLETED_TICKS = 1;
constexpr uint64 BREAKPOINT_TICK = COMPLETED_TICKS + 1;

constexpr std::string_view SCRIPT_CONTINUE = "continue";
constexpr std::string_view SCRIPT_INTO = "into";

/// A module whose script stops partway through one tick.
struct ScriptedGame final
{
    uint64 BreakpointTick = 0;
    bool ShouldBreakPausedUpdate = false; // Stop in the first render-only Update instead of in a tick.
    bool ShouldBreakFinishedTick = false; // Stop once more in the Update that accounts for the finished tick.
    bool ShouldFailFinishedTick = false;  // Fail that Update instead.
    uint64 Ticks = 0;                     // Ticks begun, including a suspended one.
    uint64 AccountedAdvancing = 0;        // Finished invocations accounted by an Update with Paused == 0.
    uint64 AccountedPaused = 0;           // Finished invocations accounted by an Update with Paused == 1.
    uint64 DebugRequests = 0;
    bool IsSuspended = false;
    bool IsFinishedInvocationPending = false; // The debugger finished it; the next Update accounts for it.
    uint64 Quiesces = 0;
    bool HasQuiescedWithPendingInvocation = false;
    QuiesceCallback OriginalQuiesceOrNull = nullptr;
};

ScriptedGame gGame;

Status QuiesceGame(game_api::GameInstance* instance) noexcept
{
    ++gGame.Quiesces;
    if (gGame.IsFinishedInvocationPending == true)
    {
        gGame.HasQuiescedWithPendingInvocation = true;
    }
    return gGame.OriginalQuiesceOrNull(instance);
}

Status SuspendGame() noexcept
{
    gGame.IsSuspended = true;
    return Status::ScriptPaused;
}

Status
UpdateGame(game_api::GameInstance*, const game_api::FrameInput* input, game_api::RenderParams* outRender) noexcept
{
    *outRender = {};
    if (gGame.IsSuspended == true)
    {
        return Status::Internal; // The host must not call Update on a suspended invocation.
    }
    if (gGame.IsFinishedInvocationPending == true)
    {
        gGame.IsFinishedInvocationPending = false;
        if (gGame.ShouldFailFinishedTick == true)
        {
            return Status::Internal;
        }
        if (gGame.ShouldBreakFinishedTick == true)
        {
            gGame.ShouldBreakFinishedTick = false;
            return SuspendGame();
        }
        ++(input->Paused == 0 ? gGame.AccountedAdvancing : gGame.AccountedPaused);
        return Status::Ok;
    }
    if (input->Paused != 0)
    {
        if (gGame.ShouldBreakPausedUpdate == true)
        {
            gGame.ShouldBreakPausedUpdate = false;
            return SuspendGame();
        }
        return Status::Ok;
    }
    ++gGame.Ticks;
    return gGame.Ticks == gGame.BreakpointTick ? SuspendGame() : Status::Ok;
}

/// "continue" finishes the invocation; any other request leaves the stop in place.
Status DebugGame(game_api::GameInstance*,
                 game_api::ByteView request,
                 game_api::ByteSpan,
                 usize* outBytesWritten,
                 uint32* outPaused) noexcept
{
    ++gGame.DebugRequests;
    const std::string_view action{reinterpret_cast<const char*>(request.Data), request.Size};
    if (gGame.IsSuspended == true && action == SCRIPT_CONTINUE)
    {
        gGame.IsSuspended = false;
        gGame.IsFinishedInvocationPending = true;
    }
    *outBytesWritten = 0;
    *outPaused = static_cast<uint32>(gGame.IsSuspended);
    return Status::Ok;
}

/// State at the start of one loop iteration: what the iterations before it left behind.
struct Observation final
{
    ScriptedGame Game;
    uint64 SimulationTicks = 0;
    PlayState State = PlayState::Stopped;
};

class TraceWindow final : public platform::WindowBase
{
public:
    using Step = void (*)(TraceWindow& inoutTrace, usize poll);

    TraceWindow(const HostSession& session,
                int32 editorSocket,
                Array<Observation>& inoutObservations,
                Step step) noexcept
        : WindowBase(CreateInfo{}), mSession(session), mEditorSocket(editorSocket), mObservations(inoutObservations),
          mStep(step)
    {
        constexpr uint32 WINDOW_WIDTH = 64;
        constexpr uint32 WINDOW_HEIGHT = 48;
        mNativeWindowInfo.Width = WINDOW_WIDTH;
        mNativeWindowInfo.Height = WINDOW_HEIGHT;
    }

    bool HandleEvent(const Event&) noexcept override
    {
        const usize poll = mObservations.GetSize();
        const Observation observation
        {
            .Game = gGame,
            .SimulationTicks = mSession.SimTicks(),
            .State = mSession.State(),
        };
        if (poll == MAX_TRACE_POLLS || mObservations.TryAdd(observation) == false)
        {
            return false;
        }
        mStep(*this, poll);
        return mHasFailed == false;
    }

    /// Queue one command for this iteration's control pump. Request identifiers count up from one.
    void Send(CommandKind kind, protocol::Message command = {}) noexcept
    {
        command.SetString("command", protocol::CommandKindName(kind));
        command.SetUint("protocol", protocol::kProtocolVersion);
        command.SetHexId("session", HostedFrameTraceAccess::GetSessionId(mSession));
        command.SetHexId("epoch", 1);
        command.SetHexId("request", ++mRequest);
        if (kind != CommandKind::Stop)
        {
            command.SetHexId("expected_generation", FIRST_GENERATION);
        }
        Array<uint8> bytes;
        if (protocol::EncodeFrame(command.Serialize(), bytes) == false ||
            WriteSocket(mEditorSocket, bytes.GetData(), bytes.GetSize()) != static_cast<isize>(bytes.GetSize()))
        {
            mHasFailed = true;
        }
    }

    void DebugScript(std::string_view action) noexcept
    {
        protocol::Message command;
        command.SetUint("extension", SCRIPT_DEBUG_EXTENSION);
        command.SetString("payload", action);
        Send(CommandKind::ScriptDebug, command);
    }

    void Reload() noexcept
    {
        protocol::Message command;
        command.SetString("module_path", LUDUS_FIXTURE_NEXT_PATH);
        command.SetHexId("generation", RELOADED_GENERATION);
        Send(CommandKind::Reload, command);
    }

private:
    const HostSession& mSession;
    int32 mEditorSocket;
    Array<Observation>& mObservations;
    Step mStep;
    uint64 mRequest = 0;
    bool mHasFailed = false;
};

/// Pause Play and step into the breakpoint, which leaves the session suspended from SUSPENDED_POLL on.
void SendUntilSuspended(TraceWindow& inoutTrace, usize poll) noexcept
{
    if (poll == PAUSE_POLL)
    {
        inoutTrace.Send(CommandKind::Pause);
    }
    else if (poll == STEP_POLL)
    {
        inoutTrace.Send(CommandKind::Step);
    }
}

/// Finish the tick that was interrupted while Running and queue Followers behind the debugger's continue, so one
/// control pump handles them all. Stop on the next poll.
template <CommandKind... Followers>
void ContinueRunningThen(TraceWindow& inoutTrace, usize poll) noexcept
{
    if (poll == RUNNING_SUSPENDED_POLL)
    {
        inoutTrace.DebugScript(SCRIPT_CONTINUE);
        ((Followers == CommandKind::Reload ? inoutTrace.Reload() : inoutTrace.Send(Followers)), ...);
    }
    else if (poll == RUNNING_SUSPENDED_POLL + 1)
    {
        inoutTrace.Send(CommandKind::Stop);
    }
}

struct SocketPair final
{
    SocketPair()
    {
        REQUIRE(MakeSocketPair(Sockets) == true);
    }
    ~SocketPair()
    {
        CloseSocket(Sockets[0]);
        CloseSocket(Sockets[1]);
    }
    SocketPair(const SocketPair&) = delete;
    SocketPair& operator=(const SocketPair&) = delete;

    int32 Sockets[2] = {-1, -1}; // MakeSocketPair takes the native array.
};

/// The fields of one command result that these cases check.
struct Reply final
{
    std::string Status;
    std::string State;
    std::string Message;
};

struct ExpectedReply final
{
    std::string_view Status;
    std::string_view State;
    std::string_view Message = ""; // Text that the reply's message contains; empty matches any.
};

/// One headless Play session over the real control stream.
class TraceSession final
{
public:
    TraceSession()
    {
        gGame = { .BreakpointTick = BREAKPOINT_TICK };
        REQUIRE(mPresenter.Start(Presentation::Headless) == RunResult::Ok);
        REQUIRE(mSession.LoadInitial(LUDUS_FIXTURE_B_PATH, FIRST_GENERATION) == true);
        static_cast<void>(HostedFrameTraceAccess::ReplaceUpdate(mSession, UpdateGame));
        HostedFrameTraceAccess::InstallScriptDebug(mSession, DebugGame);
        gGame.OriginalQuiesceOrNull = HostedFrameTraceAccess::ReplaceQuiesce(mSession, QuiesceGame);
        REQUIRE(gGame.OriginalQuiesceOrNull != nullptr);
        REQUIRE(Observations.TryEnsureCapacity(MAX_TRACE_POLLS) == true);
    }

    /// Run the loop until the trace stops it, then collect every command result.
    void Run(TraceWindow::Step step, RunResult expected = RunResult::Ok)
    {
        platform::Window* windowOrNull =
            new (std::nothrow) TraceWindow(mSession, mControl.Sockets[0], Observations, step);
        REQUIRE(windowOrNull != nullptr);
        HostedFrameTraceAccess::AttachWindow(mPresenter, core::UniquePtr<platform::Window>(windowOrNull));
        REQUIRE(mSession.RunLoop(0, &mPresenter) == expected);
        REQUIRE(Observations.GetSize() < MAX_TRACE_POLLS);
        CHECK(mSession.State() == (expected == RunResult::Ok ? PlayState::Stopped : PlayState::Failed));
        readReplies();
    }

    /// Check a result by its position in the order the trace sent the commands, from zero.
    void CheckReply(usize index, const ExpectedReply& expected) const
    {
        CAPTURE(index);
        REQUIRE(index < mReplies.GetSize());
        const Reply& reply = mReplies[index];
        CAPTURE(reply.Message);
        CHECK(reply.Status == expected.Status);
        CHECK(reply.State == expected.State);
        CHECK(reply.Message.find(expected.Message) != std::string::npos);
    }

    Array<Observation> Observations;

private:
    void readReplies()
    {
        protocol::FrameReader reader;
        bool hasEnded = false;
        while (hasEnded == false)
        {
            StaticArray<uint8, REPLY_READ_BYTES> bytes{};
            REQUIRE(WaitReadable(mControl.Sockets[0], REPLY_TIMEOUT_MILLISECONDS) == true);
            const isize count = ReadSocket(mControl.Sockets[0], bytes.GetData(), bytes.GetSize());
            REQUIRE(count > 0);
            reader.Append(bytes.GetData(), static_cast<usize>(count));
            std::string payload;
            while (reader.Next(payload) == true)
            {
                protocol::Message message;
                REQUIRE(protocol::Message::Parse(payload, message) == true);
                std::string event;
                REQUIRE(message.GetString("event", event) == true);
                hasEnded = event == protocol::EventKindName(protocol::EventKind::SessionEnded);
                if (event == protocol::EventKindName(protocol::EventKind::CommandResult))
                {
                    uint64 request = 0;
                    Reply reply;
                    REQUIRE(message.GetHexId("request", request) == true);
                    REQUIRE(request == mReplies.GetSize() + 1);
                    REQUIRE(message.GetString("status", reply.Status) == true);
                    REQUIRE(message.GetString("state", reply.State) == true);
                    static_cast<void>(message.GetString("message", reply.Message));
                    REQUIRE(mReplies.TryAdd(reply) == true);
                }
            }
        }
    }

    SocketPair mControl; // Outlives the session that reads it.
    HostSession mSession{1, 1, mControl.Sockets[1]};
    FramePresenter mPresenter;
    Array<Reply> mReplies;
};

void CheckPausedWith(const Observation& observation, uint64 simulationTicks, bool isSuspended)
{
    CHECK(observation.State == PlayState::Paused);
    CHECK(observation.SimulationTicks == simulationTicks);
    CHECK(observation.Game.IsSuspended == isSuspended);
}

/// Check the state after ContinueRunningThen: the module accounted for the interrupted tick in one advancing Update.
void CheckInterruptedTickCounted(const TraceSession& trace, PlayState state, uint64 simulationTicks)
{
    REQUIRE(trace.Observations.GetSize() == RUNNING_SUSPENDED_POLL + 2);
    const Observation& suspended = trace.Observations[RUNNING_SUSPENDED_POLL];
    CHECK(suspended.State == PlayState::Running);
    CHECK(suspended.SimulationTicks == COMPLETED_TICKS);
    CHECK(suspended.Game.IsSuspended == true);
    const Observation& followed = trace.Observations[RUNNING_SUSPENDED_POLL + 1];
    CHECK(followed.State == state);
    CHECK(followed.SimulationTicks == simulationTicks);
    CHECK(followed.Game.AccountedAdvancing == 1);
    CHECK(followed.Game.AccountedPaused == 0);
    CHECK(followed.Game.HasQuiescedWithPendingInvocation == false);
}
} // namespace

TEST_CASE("the debugger finishes an Editor Step that stopped at a breakpoint", "[session][scripting][paused-step]")
{
    constexpr usize INTO_POLL = SUSPENDED_POLL + 1;
    constexpr usize CONTINUE_POLL = INTO_POLL + 1;
    constexpr usize FINISHED_POLL = CONTINUE_POLL + 1;
    constexpr usize SECOND_STEP_POLL = FINISHED_POLL + 1;
    constexpr usize EDITOR_RESUME_POLL = SECOND_STEP_POLL + 1;
    constexpr usize STOP_POLL = EDITOR_RESUME_POLL + 1;
    TraceSession trace;
    trace.Run([](TraceWindow& inoutTrace, usize poll) {
        switch (poll)
        {
            case PAUSE_POLL:
                inoutTrace.Send(CommandKind::Pause);
                break;
            case STEP_POLL:
                inoutTrace.Send(CommandKind::Step);
                break;
            case SUSPENDED_POLL:
                // Everything but the debugger waits for the partial tick.
                inoutTrace.Send(CommandKind::Resume);
                inoutTrace.Send(CommandKind::Step);
                inoutTrace.Send(CommandKind::ReadProperties);
                break;
            case INTO_POLL:
                inoutTrace.DebugScript(SCRIPT_INTO);
                break;
            case CONTINUE_POLL:
                inoutTrace.DebugScript(SCRIPT_CONTINUE);
                break;
            case FINISHED_POLL:
                // With nothing suspended, Editor Pause closes the debugger again.
                inoutTrace.DebugScript(SCRIPT_INTO);
                break;
            case SECOND_STEP_POLL:
                inoutTrace.Send(CommandKind::Step);
                break;
            case EDITOR_RESUME_POLL:
                inoutTrace.Send(CommandKind::Resume);
                break;
            case STOP_POLL:
                inoutTrace.Send(CommandKind::Stop);
                break;
            default:
                break;
        }
    });
    REQUIRE(trace.Observations.GetSize() == STOP_POLL + 1);
    CheckPausedWith(trace.Observations[STEP_POLL], COMPLETED_TICKS, false);
    for (usize poll = SUSPENDED_POLL; poll <= CONTINUE_POLL; ++poll)
    {
        CAPTURE(poll);
        CheckPausedWith(trace.Observations[poll], COMPLETED_TICKS, true);
    }
    for (usize poll = FINISHED_POLL; poll <= SECOND_STEP_POLL; ++poll)
    {
        CAPTURE(poll);
        const Observation& finished = trace.Observations[poll];
        CheckPausedWith(finished, BREAKPOINT_TICK, false);
        CHECK(finished.Game.Ticks == BREAKPOINT_TICK);
        CHECK(finished.Game.AccountedAdvancing == 1);
        CHECK(finished.Game.AccountedPaused == 0);
        CHECK(finished.Game.DebugRequests == 2); // The rejected request never reached the module.
    }
    CheckPausedWith(trace.Observations[EDITOR_RESUME_POLL], BREAKPOINT_TICK + 1, false);
    CHECK(trace.Observations[STOP_POLL].State == PlayState::Running);
    CHECK(trace.Observations[STOP_POLL].SimulationTicks == BREAKPOINT_TICK + 2);
    CHECK(gGame.AccountedAdvancing == 1);

    usize reply = 0;
    trace.CheckReply(reply++, { .Status = "Ok", .State = "Paused" });
    trace.CheckReply(reply++, { .Status = "Busy", .State = "Paused", .Message = "script breakpoint" });
    trace.CheckReply(reply++, { .Status = "Busy", .State = "Paused", .Message = "partial script tick" });
    trace.CheckReply(reply++, { .Status = "Busy", .State = "Paused", .Message = "partial script tick" });
    trace.CheckReply(reply++, { .Status = "Busy", .State = "Paused", .Message = "partial script tick" });
    trace.CheckReply(reply++, { .Status = "Ok", .State = "Paused" });
    trace.CheckReply(reply++, { .Status = "Ok", .State = "Paused" });
    trace.CheckReply(reply++, { .Status = "InvalidRequest", .State = "Paused" });
    trace.CheckReply(reply++, { .Status = "Ok", .State = "Paused", .Message = "stepped" });
    trace.CheckReply(reply++, { .Status = "Ok", .State = "Running" });
    trace.CheckReply(reply++, { .Status = "Ok", .State = "Stopping" });
}

TEST_CASE("commands sent with the debugger's continue follow the finished tick", "[session][scripting][paused-step]")
{
    constexpr usize STOP_POLL = SUSPENDED_POLL + 1;
    TraceSession trace;
    PlayState expectedState = PlayState::Paused;
    std::string_view expectedReply = "Paused";
    SECTION("a second Step advances its own tick")
    {
        trace.Run([](TraceWindow& inoutTrace, usize poll) {
            SendUntilSuspended(inoutTrace, poll);
            if (poll == SUSPENDED_POLL)
            {
                inoutTrace.DebugScript(SCRIPT_CONTINUE);
                inoutTrace.Send(CommandKind::Step);
            }
            else if (poll == STOP_POLL)
            {
                inoutTrace.Send(CommandKind::Stop);
            }
        });
    }
    SECTION("Editor Resume runs from the next tick")
    {
        expectedState = PlayState::Running;
        expectedReply = "Running";
        trace.Run([](TraceWindow& inoutTrace, usize poll) {
            SendUntilSuspended(inoutTrace, poll);
            if (poll == SUSPENDED_POLL)
            {
                inoutTrace.DebugScript(SCRIPT_CONTINUE);
                inoutTrace.Send(CommandKind::Resume);
            }
            else if (poll == STOP_POLL)
            {
                inoutTrace.Send(CommandKind::Stop);
            }
        });
    }
    REQUIRE(trace.Observations.GetSize() == STOP_POLL + 1);
    const Observation& followed = trace.Observations[STOP_POLL];
    CHECK(followed.State == expectedState);
    CHECK(followed.SimulationTicks == BREAKPOINT_TICK + 1);
    CHECK(followed.Game.Ticks == BREAKPOINT_TICK + 1);
    CHECK(followed.Game.AccountedAdvancing == 1);
    CHECK(followed.Game.AccountedPaused == 0);
    trace.CheckReply(2, { .Status = "Ok", .State = "Paused" });
    trace.CheckReply(3, { .Status = "Ok", .State = expectedReply });
}

TEST_CASE("a render-only Update suspended under Editor Pause adds no tick", "[session][scripting][paused-step]")
{
    constexpr usize STOP_POLL = SUSPENDED_POLL + 1;
    TraceSession trace;
    gGame.ShouldBreakPausedUpdate = true;
    trace.Run([](TraceWindow& inoutTrace, usize poll) {
        if (poll == PAUSE_POLL)
        {
            inoutTrace.Send(CommandKind::Pause);
        }
        else if (poll == SUSPENDED_POLL)
        {
            inoutTrace.DebugScript(SCRIPT_CONTINUE);
        }
        else if (poll == STOP_POLL)
        {
            inoutTrace.Send(CommandKind::Stop);
        }
    });
    REQUIRE(trace.Observations.GetSize() == STOP_POLL + 1);
    CheckPausedWith(trace.Observations[SUSPENDED_POLL], COMPLETED_TICKS, true);
    CheckPausedWith(trace.Observations[STOP_POLL], COMPLETED_TICKS, false);
    CHECK(gGame.AccountedAdvancing == 0);
    CHECK(gGame.AccountedPaused == 1);
}

TEST_CASE("commands behind a resumed render-only Update start from the next tick", "[session][scripting][paused-step]")
{
    constexpr usize STOP_POLL = SUSPENDED_POLL + 1;
    TraceSession trace;
    gGame.ShouldBreakPausedUpdate = true;
    PlayState expectedState = PlayState::Paused;
    SECTION("Step")
    {
        trace.Run([](TraceWindow& inoutTrace, usize poll) {
            if (poll == PAUSE_POLL)
            {
                inoutTrace.Send(CommandKind::Pause);
            }
            else if (poll == SUSPENDED_POLL)
            {
                inoutTrace.DebugScript(SCRIPT_CONTINUE);
                inoutTrace.Send(CommandKind::Step);
            }
            else if (poll == STOP_POLL)
            {
                inoutTrace.Send(CommandKind::Stop);
            }
        });
    }
    SECTION("Editor Resume")
    {
        expectedState = PlayState::Running;
        trace.Run([](TraceWindow& inoutTrace, usize poll) {
            if (poll == PAUSE_POLL)
            {
                inoutTrace.Send(CommandKind::Pause);
            }
            else if (poll == SUSPENDED_POLL)
            {
                inoutTrace.DebugScript(SCRIPT_CONTINUE);
                inoutTrace.Send(CommandKind::Resume);
            }
            else if (poll == STOP_POLL)
            {
                inoutTrace.Send(CommandKind::Stop);
            }
        });
    }
    REQUIRE(trace.Observations.GetSize() == STOP_POLL + 1);
    CheckPausedWith(trace.Observations[SUSPENDED_POLL], COMPLETED_TICKS, true);
    const Observation& followed = trace.Observations[STOP_POLL];
    CHECK(followed.State == expectedState);
    // The module's second tick is the scripted breakpoint, so the command's own tick begins and suspends there.
    CHECK(followed.Game.Ticks == BREAKPOINT_TICK);
    CHECK(followed.Game.IsSuspended == true);
    CHECK(followed.SimulationTicks == COMPLETED_TICKS);
    CHECK(followed.Game.AccountedAdvancing == 0);
    CHECK(followed.Game.AccountedPaused == 1);
}

TEST_CASE("Stop ends Play while an Editor Step is suspended", "[session][scripting][paused-step]")
{
    constexpr usize STOP_POLL = SUSPENDED_POLL + 2;
    TraceSession trace;
    trace.Run([](TraceWindow& inoutTrace, usize poll) {
        SendUntilSuspended(inoutTrace, poll);
        if (poll == STOP_POLL)
        {
            inoutTrace.Send(CommandKind::Stop);
        }
    });
    REQUIRE(trace.Observations.GetSize() == STOP_POLL + 1);
    CheckPausedWith(trace.Observations[STOP_POLL], COMPLETED_TICKS, true);
    CHECK(gGame.IsSuspended == true);
    CHECK(gGame.AccountedAdvancing == 0);
    trace.CheckReply(2, { .Status = "Ok", .State = "Stopping", .Message = "stopping" });
}

TEST_CASE("Pause counts a Running tick that the debugger just finished", "[session][scripting][paused-step]")
{
    TraceSession trace;
    SECTION("Pause alone holds the finished tick")
    {
        trace.Run(ContinueRunningThen<CommandKind::Pause>);
        CheckInterruptedTickCounted(trace, PlayState::Paused, BREAKPOINT_TICK);
        CHECK(trace.Observations[RUNNING_SUSPENDED_POLL + 1].Game.Ticks == BREAKPOINT_TICK);
        CHECK(trace.Observations[RUNNING_SUSPENDED_POLL + 1].Game.Quiesces == 1);
    }
    SECTION("a Step behind the Pause advances its own tick")
    {
        trace.Run(ContinueRunningThen<CommandKind::Pause, CommandKind::Step>);
        CheckInterruptedTickCounted(trace, PlayState::Paused, BREAKPOINT_TICK + 1);
        CHECK(trace.Observations[RUNNING_SUSPENDED_POLL + 1].Game.Ticks == BREAKPOINT_TICK + 1);
        trace.CheckReply(2, { .Status = "Ok", .State = "Paused", .Message = "stepped" });
    }
    SECTION("Editor Resume behind the Pause runs from the next tick")
    {
        trace.Run(ContinueRunningThen<CommandKind::Pause, CommandKind::Resume>);
        CheckInterruptedTickCounted(trace, PlayState::Running, BREAKPOINT_TICK + 1);
        CHECK(trace.Observations[RUNNING_SUSPENDED_POLL + 1].Game.Ticks == BREAKPOINT_TICK + 1);
        trace.CheckReply(2, { .Status = "Ok", .State = "Running" });
    }
    SECTION("a Reload behind the Pause replaces a module without a pending tick")
    {
        trace.Run(ContinueRunningThen<CommandKind::Pause, CommandKind::Reload>);
        CheckInterruptedTickCounted(trace, PlayState::Paused, BREAKPOINT_TICK);
        trace.CheckReply(2, { .Status = "Ok", .State = "Paused" });
    }
    trace.CheckReply(0, { .Status = "Ok", .State = "Running" });
    trace.CheckReply(1, { .Status = "Ok", .State = "Paused" });
}

TEST_CASE("Reload counts a Running tick that the debugger just finished", "[session][scripting][paused-step]")
{
    TraceSession trace;
    trace.Run(ContinueRunningThen<CommandKind::Reload>);
    // The replacement module then advances its own tick in the same iteration.
    CheckInterruptedTickCounted(trace, PlayState::Running, BREAKPOINT_TICK + 1);
    CHECK(gGame.Ticks == BREAKPOINT_TICK);
    trace.CheckReply(1, { .Status = "Ok", .State = "Running" });
}

TEST_CASE("a debugger resume while Running adds no extra tick", "[session][scripting][paused-step]")
{
    TraceSession trace;
    trace.Run(ContinueRunningThen<>);
    CheckInterruptedTickCounted(trace, PlayState::Running, BREAKPOINT_TICK);
    CHECK(trace.Observations[RUNNING_SUSPENDED_POLL + 1].Game.Ticks == BREAKPOINT_TICK);
}

TEST_CASE("Pause and Reload wait when the finished tick suspends again", "[session][scripting][paused-step]")
{
    constexpr usize SECOND_CONTINUE_POLL = RUNNING_SUSPENDED_POLL + 1;
    constexpr usize STOP_POLL = SECOND_CONTINUE_POLL + 1;
    constexpr usize SECOND_PAUSE_REPLY = 3;
    TraceSession trace;
    gGame.ShouldBreakFinishedTick = true;
    SECTION("Pause")
    {
        trace.Run([](TraceWindow& inoutTrace, usize poll) {
            if (poll == RUNNING_SUSPENDED_POLL || poll == SECOND_CONTINUE_POLL)
            {
                inoutTrace.DebugScript(SCRIPT_CONTINUE);
                inoutTrace.Send(CommandKind::Pause);
            }
            else if (poll == STOP_POLL)
            {
                inoutTrace.Send(CommandKind::Stop);
            }
        });
        trace.CheckReply(1, { .Status = "Busy", .State = "Running", .Message = "another script breakpoint" });
    }
    SECTION("Reload")
    {
        trace.Run([](TraceWindow& inoutTrace, usize poll) {
            if (poll == RUNNING_SUSPENDED_POLL)
            {
                inoutTrace.DebugScript(SCRIPT_CONTINUE);
                inoutTrace.Reload();
            }
            else if (poll == SECOND_CONTINUE_POLL)
            {
                inoutTrace.DebugScript(SCRIPT_CONTINUE);
                inoutTrace.Send(CommandKind::Pause);
            }
            else if (poll == STOP_POLL)
            {
                inoutTrace.Send(CommandKind::Stop);
            }
        });
        trace.CheckReply(1, { .Status = "Busy", .State = "Running" });
    }
    REQUIRE(trace.Observations.GetSize() == STOP_POLL + 1);
    const Observation& suspended = trace.Observations[SECOND_CONTINUE_POLL];
    CHECK(suspended.State == PlayState::Running);
    CHECK(suspended.SimulationTicks == COMPLETED_TICKS);
    CHECK(suspended.Game.IsSuspended == true);
    CHECK(suspended.Game.Quiesces == 0);
    CheckPausedWith(trace.Observations[STOP_POLL], BREAKPOINT_TICK, false);
    CHECK(trace.Observations[STOP_POLL].Game.Ticks == BREAKPOINT_TICK);
    CHECK(trace.Observations[STOP_POLL].Game.AccountedAdvancing == 1);
    CHECK(trace.Observations[STOP_POLL].Game.AccountedPaused == 0);
    trace.CheckReply(SECOND_PAUSE_REPLY, { .Status = "Ok", .State = "Paused" });
}

TEST_CASE("Pause and Reload report a finished tick whose Update fails", "[session][scripting][paused-step]")
{
    TraceSession trace;
    gGame.ShouldFailFinishedTick = true;
    SECTION("Pause")
    {
        trace.Run(ContinueRunningThen<CommandKind::Pause>, RunResult::Internal);
        trace.CheckReply(1, { .Status = "InvalidRequest", .State = "Failed", .Message = "update failed" });
    }
    SECTION("Reload")
    {
        trace.Run(ContinueRunningThen<CommandKind::Reload>, RunResult::Internal);
        trace.CheckReply(1, { .Status = "InvalidRequest", .State = "Failed" });
    }
    CHECK(trace.Observations.GetSize() == RUNNING_SUSPENDED_POLL + 1);
}
} // namespace ludus::runtime::game_host::tests
