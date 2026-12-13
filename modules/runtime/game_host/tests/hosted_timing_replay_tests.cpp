// Replay the ABI 1 timing decision through the native loader, frame loop, input
// reducer and Play protocol. Replay window observations and supervisor commands
// exercise the normal loop. The trace forwards to the admitted Update callback.
#include "internal/frame_presenter.h"
#include "internal/host_session.h"
#include "internal/protocol_codec.h"
#include "test_socket.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/input/key.h>
#include <ludus/input/keyboard_event.h>
#include <ludus/platform/base/window.h>
#include <ludus/platform/frame_pacing.h>
#include <ludus/platform/keyboard_sink.h>
#include <ludus/runtime/game_api/api.h>
#include <ludus/runtime/game_host/host.h>
#include <ludus/runtime/game_host/protocol.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <new>

namespace ludus::runtime::game_host::tests
{
using namespace foundation;
using protocol::CommandKind;
using UpdateCallback = decltype(game_api::GameApiTable::Update);
namespace time = foundation::time;

struct HostedFrameTraceAccess
{
    static void AttachWindow(FramePresenter& inoutPresenter, core::UniquePtr<platform::Window> window) noexcept
    {
        inoutPresenter.mWindow = core::Move(window);
        inoutPresenter.attachKeyboardSink();
    }

    static uint32 GetAbiMinor(const HostSession& session) noexcept
    {
        return session.mActive.Table().AbiMinor;
    }

    static UpdateCallback ReplaceUpdate(HostSession& inoutSession, UpdateCallback callback) noexcept
    {
        game_api::GameApiTable& table = inoutSession.mActive.Table_;
        const UpdateCallback original = table.Update;
        table.Update = callback;
        return original;
    }
    static uint64 GetSessionId(const HostSession& session) noexcept
    {
        return session.mSessionId;
    }
    static TimingReport GetTiming(const HostSession& session) noexcept
    {
        return session.mTiming.GetReport();
    }
};

namespace
{
constexpr uint64 VISIBLE_INTERVAL_NS = 16'666'667;
constexpr uint64 HIDDEN_INTERVAL_NS = 100'000'000;
constexpr uint64 STALL_MILLISECONDS = 300;
constexpr uint32 SPACE_ACTION_MASK = 4;
constexpr uint32 WINDOW_WIDTH = 960;
constexpr uint32 WINDOW_HEIGHT = 540;
constexpr usize WINDOW_POLLS = 14;
constexpr usize CALLBACKS = 15;
constexpr usize PRESS_POLL = 4;
constexpr usize HIDE_POLL = 5;
constexpr usize RESTORE_POLL = 8;
constexpr usize PAUSE_POLL = 11;
constexpr usize STEP_POLL = 12;

Array<uint8> MakeCommand(CommandKind kind, uint64 sessionId)
{
    protocol::Message message;
    message.SetString("command", protocol::CommandKindName(kind));
    message.SetUint("protocol", protocol::kProtocolVersion);
    message.SetHexId("session", sessionId);
    message.SetHexId("epoch", 1);
    message.SetHexId("expected_generation", 1);
    message.SetHexId("request", kind == CommandKind::Pause ? 1 : 2);
    Array<uint8> bytes;
    REQUIRE(protocol::EncodeFrame(message.Serialize(), bytes));
    return bytes;
}

struct ReplayCommands
{
    Array<uint8> Pause;
    Array<uint8> Step;
};

class ReplayWindow final : public platform::WindowBase
{
public:
    ReplayWindow(int32 editorSocket, const ReplayCommands& commands) noexcept
        : WindowBase(CreateInfo{}), mEditorSocket(editorSocket), mCommands(commands)
    {
        mNativeWindowInfo.Width = WINDOW_WIDTH;
        mNativeWindowInfo.Height = WINDOW_HEIGHT;
    }

    bool HandleEvent(const Event&) noexcept override
    {
        const usize poll = mPolls++;
        const platform::KeyboardSink& sink = GetKeyboardSink();
        switch (poll)
        {
            case 0:
                sink.OnReset(sink.UserData, input::ResetReason::FocusEntered, { .Focused = true });
                break;
            case PRESS_POLL - 1:
                foundation::threading::SleepFor(time::Milliseconds(STALL_MILLISECONDS));
                break;
            case PRESS_POLL:
                sink.OnRecord(sink.UserData, { .PhysicalKey = input::Key::Space });
                break;
            case HIDE_POLL:
                mVisibility = platform::WindowVisibility::Occluded;
                sink.OnReset(sink.UserData, input::ResetReason::FocusLost, {});
                break;
            case RESTORE_POLL: {
                mVisibility = platform::WindowVisibility::Visible;
                input::FocusBaseline baseline{ .Focused = true };
                baseline.Keys[static_cast<usize>(input::Key::Space)] = true;
                sink.OnReset(sink.UserData, input::ResetReason::FocusEntered, baseline);
                break;
            }
            case PAUSE_POLL:
                return send(mCommands.Pause);
            case STEP_POLL:
                return send(mCommands.Step);
            default:
                break;
        }
        return poll < WINDOW_POLLS;
    }

private:
    [[nodiscard]] bool send(const Array<uint8>& bytes) const noexcept
    {
        return WriteSocket(mEditorSocket, bytes.GetData(), bytes.GetSize()) == static_cast<isize>(bytes.GetSize());
    }

    int32 mEditorSocket;
    const ReplayCommands& mCommands;
    usize mPolls = 0;
};

struct Observation
{
    game_api::FrameInput Input;
    float32 Position = 0;
    uint64 PacingInterval = 0;
    platform::PaceOutcome Pace = platform::PaceOutcome::Disabled;
};

struct Replay
{
    HostSession& Session;
    UpdateCallback Update;
    StaticArray<Observation, CALLBACKS> Observations{};
    usize Count = 0;
};

Replay* gReplayOrNull = nullptr;

game_api::Status RecordUpdate(game_api::GameInstance* instance,
                              const game_api::FrameInput* input,
                              game_api::RenderParams* outRender) noexcept
{
    LUDUS_ASSERT(gReplayOrNull != nullptr);
    Replay& replay = *gReplayOrNull;
    if (replay.Count == replay.Observations.GetSize())
    {
        return game_api::Status::Internal;
    }
    const game_api::Status status = replay.Update(instance, input, outRender);
    const TimingReport timing = HostedFrameTraceAccess::GetTiming(replay.Session);
    replay.Observations[replay.Count++] = {*input,
                                           outRender->Uniform0,
                                           timing.PacingIntervalNanoseconds,
                                           timing.LastOutcome};
    return status;
}

void CheckTrace(const Replay& replay)
{
    constexpr StaticArray<uint64, CALLBACKS> TICKS_AT_START{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 11, 12, 12};
    constexpr float64 FIXED_DELTA = 1.0 / 60.0;
    constexpr float32 POSITION_PER_TICK = 0.01F;
    constexpr float32 POSITION_TOLERANCE = 1e-6F;
    REQUIRE(replay.Count == CALLBACKS);
    uint32 presses = 0;
    uint32 previousActions = 0;
    for (usize i = 0; i < CALLBACKS; ++i)
    {
        CAPTURE(i);
        const Observation& observation = replay.Observations[i];
        const game_api::FrameInput& actual = observation.Input;
        const uint64 tick = TICKS_AT_START[i];
        const bool shouldAdvance = i < PAUSE_POLL || i == STEP_POLL;
        CHECK(actual.FrameIndex == i);
        CHECK(actual.DeltaSeconds == FIXED_DELTA);
        CHECK(actual.ElapsedSeconds == static_cast<float64>(tick) * FIXED_DELTA);
        CHECK(actual.Width == WINDOW_WIDTH);
        CHECK(actual.Height == WINDOW_HEIGHT);
        CHECK(actual.HeldActions == (i == PRESS_POLL ? SPACE_ACTION_MASK : 0));
        CHECK(actual.Paused == static_cast<uint8>(shouldAdvance == false));
        CHECK(observation.Position ==
              Catch::Approx(static_cast<float64>(POSITION_PER_TICK *
                                                 static_cast<float32>(tick + static_cast<uint64>(shouldAdvance))))
                  .margin(POSITION_TOLERANCE));
        CHECK(observation.PacingInterval ==
              (i >= HIDE_POLL && i < RESTORE_POLL ? HIDDEN_INTERVAL_NS : VISIBLE_INTERVAL_NS));
        if (shouldAdvance == true && (actual.HeldActions & ~previousActions) != 0)
        {
            ++presses;
        }
        previousActions = actual.HeldActions;
    }
    CHECK(presses == 1);
    // The first Update sees the frame-start baseline. A visibility change during Poll affects the next start.
    CHECK(replay.Observations[0].Pace == platform::PaceOutcome::Baseline);
    CHECK(replay.Observations[HIDE_POLL].Pace != platform::PaceOutcome::Baseline);
    CHECK(replay.Observations[RESTORE_POLL].Pace != platform::PaceOutcome::Baseline);
    CHECK(replay.Observations[PRESS_POLL].Pace == platform::PaceOutcome::Rescheduled);
    CHECK(replay.Observations[HIDE_POLL + 1].Pace == platform::PaceOutcome::Baseline);
    CHECK(replay.Observations[RESTORE_POLL + 1].Pace == platform::PaceOutcome::Baseline);
}

struct ControlPair
{
    int32 Sockets[2] = {-1, -1};

    ~ControlPair()
    {
        for (int32 socket : Sockets)
        {
            if (socket >= 0)
            {
                CloseSocket(socket);
            }
        }
    }
};
} // namespace

TEST_CASE("the native host replays delayed, hidden and paused frames for ABI 1 modules", "[session][timing][abi]")
{
    const char* path = LUDUS_FIXTURE_B_PATH;
    uint32 expectedMinor = game_api::kAbiMinor;
    SECTION("current module") {}
    SECTION("legacy module")
    {
        const char* archivedOrNull = std::getenv("LUDUS_HOSTED_TIMING_ARCHIVE");
        path = archivedOrNull == nullptr ? LUDUS_FIXTURE_LEGACY_PATH : archivedOrNull;
        expectedMinor = 0;
    }

    ControlPair control;
    REQUIRE(MakeSocketPair(control.Sockets));
    FramePresenter presenter;
    REQUIRE(presenter.Start(Presentation::Headless) == RunResult::Ok);
    HostSession session(1, 1, control.Sockets[1]);
    REQUIRE(session.LoadInitial(path));
    REQUIRE(HostedFrameTraceAccess::GetAbiMinor(session) == expectedMinor);
    const uint64 sessionId = HostedFrameTraceAccess::GetSessionId(session);
    const ReplayCommands commands
    {
        .Pause = MakeCommand(CommandKind::Pause, sessionId),
        .Step = MakeCommand(CommandKind::Step, sessionId),
    };
    platform::Window* windowOrNull = new (std::nothrow) ReplayWindow(control.Sockets[0], commands);
    REQUIRE(windowOrNull != nullptr);
    HostedFrameTraceAccess::AttachWindow(presenter, core::UniquePtr<platform::Window>(windowOrNull));

    Replay replay{ .Session = session, .Update = HostedFrameTraceAccess::ReplaceUpdate(session, RecordUpdate) };
    gReplayOrNull = &replay;
    const RunResult result = session.RunLoop(0, &presenter);
    gReplayOrNull = nullptr;
    REQUIRE(result == RunResult::Ok);
    CHECK(session.SimTicks() == 12);
    CheckTrace(replay);
}
} // namespace ludus::runtime::game_host::tests
