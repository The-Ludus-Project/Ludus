// Script suspension and World extraction (docs/architecture/engine-loop.md, "Script suspension and World
// extraction"): a World whose Update suspended partway is never offered for extraction.
//
// The real host loop runs a static ABI 1.2 provider that advertises ScriptDebug and WorldFrame. The presenter's
// window poll opens every loop iteration, so it dispatches the scripted commands at the control boundary and
// records what the previous iterations left behind. One thread runs everything, without timing assumptions.

#include "internal/frame_presenter.h"
#include "internal/host_session.h"
#include "internal/protocol_codec.h"
#include "internal/render_frame_pool.h"
#include "internal/world_presentation.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/platform/base/window.h>
#include <ludus/runtime/game_api/render_frame.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <new>
#include <string_view>

namespace ludus::runtime::game_host::tests
{
using namespace foundation;

struct HostedFrameTraceAccess
{
    static void AttachWindow(FramePresenter& inoutPresenter, core::UniquePtr<platform::Window> window) noexcept
    {
        inoutPresenter.mWindow = core::Move(window);
        inoutPresenter.attachKeyboardSink();
    }

    /// Complete the envelope and dispatch one command where the loop would read it from the control channel.
    static void Dispatch(HostSession& inoutSession, protocol::CommandKind kind, protocol::Message command) noexcept
    {
        command.SetString("command", protocol::CommandKindName(kind));
        command.SetUint("protocol", protocol::kProtocolVersion);
        command.SetHexId("session", inoutSession.mSessionId);
        command.SetHexId("epoch", inoutSession.mProjectEpoch);
        inoutSession.dispatch(command);
    }

    static uint64 GetTimedFrames(const HostSession& session) noexcept
    {
        return session.mTiming.GetReport().Frames;
    }

    /// Extract the current World and submit it as the given World frame, already shown by the viewport.
    [[nodiscard]] static bool SubmitShownFrame(HostSession& inoutSession, uint64 frame) noexcept
    {
        WorldPresentation& world = inoutSession.mWorld;
        RenderFrameView ready;
        if (world.Extract(inoutSession.mActive.Table(),
                          *inoutSession.mInstanceOrNull,
                          inoutSession.mActiveGeneration) != WorldExtraction::Accepted ||
            world.mPool.GetReady(ready) == false ||
            world.mPool.MarkSubmitted(ready.Ticket, { .SurfaceGeneration = 1, .FrameSequence = frame }) == false)
        {
            return false;
        }
        world.mSubmitted[static_cast<usize>(frame - 1)] = { .Ticket = ready.Ticket, .Frame = frame };
        ++world.mCounters.Submitted;
        world.applyNotice({ .Kind = WorldFrameNoticeKind::Presented, .Frame = frame });
        return true;
    }

    /// Deliver the producer completion and the viewport's return of one submitted World frame.
    static void ReturnFrame(HostSession& inoutSession, uint64 frame) noexcept
    {
        inoutSession.mWorld.applyNotice({ .Kind = WorldFrameNoticeKind::ProducerComplete, .Frame = frame });
        inoutSession.mWorld.applyNotice({ .Kind = WorldFrameNoticeKind::Returned, .Frame = frame });
    }
};
} // namespace ludus::runtime::game_host::tests

namespace ludus::runtime::game_api
{
/// A World of one value written before and after the script safepoint of each tick.
struct GameInstance final
{
    foundation::uint64 Head = 0; // Written before the safepoint.
    foundation::uint64 Tail = 0; // Written after it; differs from Head only in a partial World.
    foundation::uint64 SuspendTick = 0;
    foundation::uint64 Extractions = 0;
    foundation::uint64 PartialExtractions = 0;
    foundation::uint64 ExtractedTick = 0;
    foundation::uint64 PausedPendingTickUpdates = 0;
    foundation::uint64 Destroys = 0;
    bool IsSuspended = false;
    bool HasPendingTick = false; // The debugger finished the tick; the next Update accounts for it.
};
} // namespace ludus::runtime::game_api

namespace
{
using namespace ludus::foundation;
using namespace ludus::runtime::game_host;
namespace game_api = ludus::runtime::game_api;
namespace platform = ludus::platform;
using game_api::GameInstance;
using game_api::Status;
using protocol::CommandKind;
using tests::HostedFrameTraceAccess;

/// Loop iterations one trace may record. Every trace stops itself earlier.
constexpr usize MAX_TRACE_POLLS = 16;
constexpr uint64 SCRIPT_DEBUG_EXTENSION = 1;
constexpr uint64 FIRST_GENERATION = 1;

GameInstance gGame;
uint64 gSuspendTick = 0;

Status Query(game_api::GameMetadata* outMetadata) noexcept
{
    outMetadata->StructSize = sizeof(game_api::GameMetadata);
    outMetadata->AbiMajor = game_api::kAbiMajor;
    outMetadata->AbiMinor = game_api::kAbiMinor;
    outMetadata->Capabilities =
        static_cast<uint32>(game_api::Capability::ScriptDebug) | static_cast<uint32>(game_api::Capability::WorldFrame);
    return Status::Ok;
}

Status Create(const game_api::CreateInfo*, GameInstance** outInstance) noexcept
{
    gGame = {};
    gGame.SuspendTick = gSuspendTick;
    *outInstance = &gGame;
    return Status::Ok;
}

void Destroy(GameInstance* instance) noexcept
{
    ++instance->Destroys;
}

Status Update(GameInstance* instance, const game_api::FrameInput* input, game_api::RenderParams* outRender) noexcept
{
    *outRender = {};
    if (instance->IsSuspended == true)
    {
        return Status::Internal; // The host must not advance a suspended tick.
    }
    if (instance->HasPendingTick == true)
    {
        instance->HasPendingTick = false;
        instance->PausedPendingTickUpdates += static_cast<uint64>(input->Paused != 0);
        return Status::Ok;
    }
    if (input->Paused != 0)
    {
        return Status::Ok;
    }
    ++instance->Head;
    if (instance->Head == instance->SuspendTick)
    {
        instance->IsSuspended = true;
        return Status::ScriptPaused;
    }
    instance->Tail = instance->Head;
    return Status::Ok;
}

/// Any request resumes the script: it finishes the pending tick, as a debugger's continue does.
Status ProcessScriptDebug(GameInstance* instance,
                          game_api::ByteView,
                          game_api::ByteSpan,
                          usize* outBytesWritten,
                          uint32* outPaused) noexcept
{
    *outBytesWritten = 0;
    *outPaused = 0;
    if (instance->IsSuspended == true)
    {
        instance->Tail = instance->Head;
        instance->IsSuspended = false;
        instance->HasPendingTick = true;
    }
    return Status::Ok;
}

Status ExtractRenderFrame(GameInstance* instance, const game_api::RenderFrameWriter* writer) noexcept
{
    ++instance->Extractions;
    instance->PartialExtractions += static_cast<uint64>(instance->Head != instance->Tail);
    instance->ExtractedTick = instance->Head;
    game_api::RenderFrameCamera camera;
    for (usize i = 0; i < game_api::RENDER_FRAME_MATRIX_ELEMENTS; i += game_api::RENDER_FRAME_VECTOR_ELEMENTS + 2)
    {
        camera.WorldToClip[i] = 1;
    }
    camera.ForwardWorld[2] = -1;
    camera.Depth = static_cast<uint32>(game_api::RenderFrameDepth::ReverseZ);
    return writer->SetCamera(writer->SinkOrNull, writer->Token, &camera, sizeof(camera));
}

Status GetApi(uint32, uint32, game_api::GameApiTable* outTable) noexcept
{
    outTable->Query = Query;
    outTable->Create = Create;
    outTable->Destroy = Destroy;
    outTable->Update = Update;
    outTable->ProcessScriptDebug = ProcessScriptDebug;
    outTable->ExtractRenderFrame = ExtractRenderFrame;
    return Status::Ok;
}

/// State at the start of one loop iteration: what the iterations before it left behind.
struct Observation final
{
    GameInstance Game;
    WorldPresentationCounters Counters;
    RenderFrameOccupancy Occupancy;
    uint64 AcceptedSequence = 0;
    uint64 PresentedSequence = 0;
    uint64 Deferrals = 0;
    uint64 Leases = 0;
    uint64 SimulationTicks = 0;
    uint64 TimedFrames = 0;
    PlayState State = PlayState::Stopped;
};

/// Records every iteration and performs the scripted step scheduled for it.
class TraceWindow final : public platform::WindowBase
{
public:
    using Step = void (*)(TraceWindow& inoutTrace, usize poll);

    TraceWindow(HostSession& inoutSession, Array<Observation>& inoutObservations, Step step) noexcept
        : WindowBase(CreateInfo{}), mSession(inoutSession), mObservations(inoutObservations), mStep(step)
    {
        constexpr uint32 WINDOW_WIDTH = 64;
        constexpr uint32 WINDOW_HEIGHT = 48;
        mNativeWindowInfo.Width = WINDOW_WIDTH;
        mNativeWindowInfo.Height = WINDOW_HEIGHT;
    }

    bool HandleEvent(const Event&) noexcept override
    {
        const usize poll = mObservations.GetSize();
        if (poll == MAX_TRACE_POLLS || mObservations.TryAdd(observe()) == false)
        {
            return false;
        }
        mStep(*this, poll);
        return true;
    }

    void Send(CommandKind kind, protocol::Message command = {}) noexcept
    {
        command.SetHexId("request", ++mRequest);
        if (kind != CommandKind::Stop)
        {
            command.SetHexId("expected_generation", FIRST_GENERATION);
        }
        HostedFrameTraceAccess::Dispatch(mSession, kind, command);
    }

    void ResumeScript() noexcept
    {
        protocol::Message command;
        command.SetUint("extension", SCRIPT_DEBUG_EXTENSION);
        command.SetString("payload", "{}");
        Send(CommandKind::ScriptDebug, command);
    }

    void ReturnFrame(uint64 frame) noexcept
    {
        HostedFrameTraceAccess::ReturnFrame(mSession, frame);
    }

private:
    [[nodiscard]] Observation observe() const noexcept
    {
        const WorldPresentation& world = mSession.GetWorld();
        const PreparedWorldContent* contentOrNull =
            world.GetCatalog().FindOrNull(world.GetCatalog().GetCurrentGeneration());
        const RenderFramePresented& presented = world.GetPool().GetLastPresented();
        return
        {
            .Game = gGame,
            .Counters = world.GetCounters(),
            .Occupancy = world.GetPool().GetOccupancy(),
            .AcceptedSequence = world.GetPool().GetLastAccepted().Sequence,
            .PresentedSequence = presented.IsValid == true ? presented.Snapshot.Sequence : 0,
            .Deferrals = world.GetPool().GetDeferredCount(),
            .Leases = contentOrNull == nullptr ? 0 : contentOrNull->Leases,
            .SimulationTicks = mSession.SimTicks(),
            .TimedFrames = HostedFrameTraceAccess::GetTimedFrames(mSession),
            .State = mSession.State(),
        };
    }

    HostSession& mSession;
    Array<Observation>& mObservations;
    Step mStep;
    uint64 mRequest = 0;
};

Array<uint8> ReadPreparedWorld()
{
    constexpr std::string_view FIXTURE_DIRECTORY = LUDUS_WORLD_FIXTURE_DIRECTORY;
    filesystem::Directory directory;
    filesystem::File file;
    REQUIRE(directory.Open(FIXTURE_DIRECTORY).Succeeded() == true);
    REQUIRE(directory.OpenRead("world.luplay", file).Succeeded() == true);
    Array<uint8> bytes;
    REQUIRE(bytes.TryResize(static_cast<usize>(file.Size())) == true);
    const filesystem::ReadResult read = file.ReadAt(0, {bytes.GetData(), bytes.GetSize()});
    REQUIRE(read.Outcome.Succeeded() == true);
    REQUIRE(read.BytesRead == bytes.GetSize());
    return bytes;
}

/// One headless session over the prepared World, or without one for the clear-only path.
class TraceSession final
{
public:
    explicit TraceSession(uint64 suspendTick, bool hasWorld = true) : Session(1, 1, -1)
    {
        gSuspendTick = suspendTick;
        REQUIRE(mPresenter.Start(Presentation::Headless, hasWorld) == RunResult::Ok);
        if (hasWorld == true)
        {
            mWorld = ReadPreparedWorld();
        }
        REQUIRE(Session.StartWorld({mWorld.GetData(), mWorld.GetSize()}) == RunResult::Ok);
        REQUIRE(Session.LoadStatic(GetApi, FIRST_GENERATION, {}) == true);
        REQUIRE(Observations.TryEnsureCapacity(MAX_TRACE_POLLS) == true);
    }

    /// Run the loop until the trace stops it.
    void Run(TraceWindow::Step step)
    {
        platform::Window* windowOrNull = new (std::nothrow) TraceWindow(Session, Observations, step);
        REQUIRE(windowOrNull != nullptr);
        HostedFrameTraceAccess::AttachWindow(mPresenter, core::UniquePtr<platform::Window>(windowOrNull));
        REQUIRE(Session.RunLoop(0, &mPresenter) == RunResult::Ok);
        REQUIRE(Observations.GetSize() < MAX_TRACE_POLLS);
        // Stop retired the one instance, and never showed the host a partial World on the way.
        CHECK(gGame.Destroys == 1);
        CHECK(gGame.PartialExtractions == 0);
        CHECK(gGame.PausedPendingTickUpdates == 0);
        CHECK(Session.State() == PlayState::Stopped);
        CHECK(Session.GetWorld().GetPool().IsDrained() == true);
    }

    HostSession Session;
    Array<Observation> Observations;

private:
    Array<uint8> mWorld;
    FramePresenter mPresenter;
};

/// Poll that resumes the script, after several iterations of suspension in every trace.
constexpr usize RESUME_POLL = 7;
constexpr usize RESUMED_POLL = RESUME_POLL + 1;
} // namespace

TEST_CASE("a script-suspended World is not extracted until its tick completes", "[world][session][script-suspension]")
{
    // Suspended in the first Update, no World ever completed; in the third, two did.
    const uint64 suspendTick = GENERATE(uint64{1}, uint64{3});
    const uint64 completedTicks = suspendTick - 1;
    CAPTURE(suspendTick);
    TraceSession trace(suspendTick);
    trace.Run([](TraceWindow& inoutTrace, usize poll) {
        if (poll == RESUME_POLL)
        {
            inoutTrace.ResumeScript();
        }
        else if (poll == RESUMED_POLL)
        {
            inoutTrace.Send(CommandKind::Stop);
        }
    });
    REQUIRE(trace.Observations.GetSize() == RESUMED_POLL + 1);
    // From the end of the interrupted iteration on, the loop turns while nothing about the World advances.
    for (usize poll = static_cast<usize>(suspendTick); poll <= RESUME_POLL; ++poll)
    {
        CAPTURE(poll);
        const Observation& suspended = trace.Observations[poll];
        CHECK(suspended.Game.IsSuspended == true);
        CHECK(suspended.Game.Head == suspended.Game.Tail + 1);
        CHECK(suspended.Game.Extractions == completedTicks);
        CHECK(suspended.Game.ExtractedTick == completedTicks);
        CHECK(suspended.Counters.Attempts == completedTicks);
        CHECK(suspended.AcceptedSequence == completedTicks);
        CHECK(suspended.SimulationTicks == completedTicks);
        CHECK(suspended.TimedFrames == poll + 1);
    }
    // The next successful Update accounts for the interrupted tick, and its World is extracted once.
    const Observation& resumed = trace.Observations[RESUMED_POLL];
    CHECK(resumed.SimulationTicks == suspendTick);
    CHECK(resumed.Counters.Accepted == suspendTick);
    CHECK(resumed.AcceptedSequence == suspendTick);
    CHECK(resumed.Game.ExtractedTick == suspendTick);
}

TEST_CASE("a suspension inside a fast-forward batch withholds the whole batch", "[world][session][script-suspension]")
{
    constexpr uint64 BATCH = HOST_FAST_FORWARD_TICKS_PER_FRAME;
    constexpr uint64 SUSPEND_TICK = BATCH + 3; // The third update of the second batch.
    TraceSession trace(SUSPEND_TICK);
    trace.Run([](TraceWindow& inoutTrace, usize poll) {
        if (poll == 0)
        {
            protocol::Message speed;
            speed.SetBool("fast_forward", true);
            inoutTrace.Send(CommandKind::SetFastForward, speed);
        }
        else if (poll == RESUME_POLL)
        {
            inoutTrace.ResumeScript();
        }
        else if (poll == RESUMED_POLL)
        {
            inoutTrace.Send(CommandKind::Stop);
        }
    });
    REQUIRE(trace.Observations.GetSize() == RESUMED_POLL + 1);
    CHECK(trace.Observations[1].SimulationTicks == BATCH);
    CHECK(trace.Observations[1].Game.ExtractedTick == BATCH);
    for (usize poll = 2; poll <= RESUME_POLL; ++poll)
    {
        CAPTURE(poll);
        // Two updates of the batch completed, but the instance already holds part of the third.
        const Observation& suspended = trace.Observations[poll];
        CHECK(suspended.SimulationTicks == SUSPEND_TICK - 1);
        CHECK(suspended.Counters.Attempts == 1);
        CHECK(suspended.Game.ExtractedTick == BATCH);
    }
    const Observation& resumed = trace.Observations[RESUMED_POLL];
    CHECK(resumed.SimulationTicks == SUSPEND_TICK - 1 + BATCH);
    CHECK(resumed.Counters.Attempts == 2);
    CHECK(resumed.Game.ExtractedTick == SUSPEND_TICK - 1 + BATCH);
}

TEST_CASE("suspension keeps returning frames from a full pool and Stop drains the rest",
          "[world][session][script-suspension]")
{
    constexpr uint64 SUSPEND_TICK = 2;
    constexpr usize RETURN_POLL = 4;
    constexpr usize STOP_POLL = 7;
    TraceSession trace(SUSPEND_TICK);
    // Every slot holds a shown frame of the initial World, which the viewport still samples.
    for (uint64 frame = 1; frame <= RENDER_FRAME_SLOT_COUNT; ++frame)
    {
        REQUIRE(HostedFrameTraceAccess::SubmitShownFrame(trace.Session, frame) == true);
    }
    trace.Run([](TraceWindow& inoutTrace, usize poll) {
        if (poll == RETURN_POLL)
        {
            // All but the displayed frame return, each notified twice.
            for (uint64 frame = 1; frame < RENDER_FRAME_SLOT_COUNT; ++frame)
            {
                inoutTrace.ReturnFrame(frame);
                inoutTrace.ReturnFrame(frame);
            }
        }
        else if (poll == STOP_POLL)
        {
            inoutTrace.Send(CommandKind::Stop);
        }
        else if (poll > STOP_POLL)
        {
            // Stop keeps polling the window until the displayed frame returns.
            inoutTrace.ReturnFrame(RENDER_FRAME_SLOT_COUNT);
        }
    });
    REQUIRE(trace.Observations.GetSize() == STOP_POLL + 2);
    for (usize poll = SUSPEND_TICK; poll <= STOP_POLL; ++poll)
    {
        CAPTURE(poll);
        const Observation& suspended = trace.Observations[poll];
        const uint64 heldFrames = poll <= RETURN_POLL ? RENDER_FRAME_SLOT_COUNT : 1;
        CHECK(suspended.Game.IsSuspended == true);
        CHECK(suspended.Occupancy.Slots == heldFrames);
        CHECK(suspended.Leases == heldFrames);
        // Only the completed first tick asked for a slot. The freed slots stay free.
        CHECK(suspended.Deferrals == 1);
        CHECK(suspended.Counters.Attempts == RENDER_FRAME_SLOT_COUNT);
        CHECK(suspended.PresentedSequence == RENDER_FRAME_SLOT_COUNT);
    }
    const WorldPresentationCounters& counters = trace.Session.GetWorld().GetCounters();
    CHECK(counters.Completed == RENDER_FRAME_SLOT_COUNT);
    CHECK(counters.Returned == RENDER_FRAME_SLOT_COUNT);
    // Both notices of each repeated return named a frame that had already left the pool.
    constexpr uint64 REPEATED_RETURNS = RENDER_FRAME_SLOT_COUNT - 1;
    CHECK(counters.Late == 2 * REPEATED_RETURNS);
}

TEST_CASE("Editor Pause and Step keep extracting completed Worlds", "[world][session][script-suspension]")
{
    constexpr usize PAUSE_POLL = 2;
    constexpr usize STEP_POLL = 5;
    constexpr uint64 NEVER = 0;
    TraceSession trace(NEVER);
    trace.Run([](TraceWindow& inoutTrace, usize poll) {
        if (poll == PAUSE_POLL)
        {
            inoutTrace.Send(CommandKind::Pause);
        }
        else if (poll == STEP_POLL)
        {
            inoutTrace.Send(CommandKind::Step);
        }
        else if (poll == STEP_POLL + 1)
        {
            inoutTrace.Send(CommandKind::Stop);
        }
    });
    REQUIRE(trace.Observations.GetSize() == STEP_POLL + 2);
    for (usize poll = PAUSE_POLL + 1; poll <= STEP_POLL; ++poll)
    {
        CAPTURE(poll);
        const Observation& paused = trace.Observations[poll];
        CHECK(paused.State == PlayState::Paused);
        CHECK(paused.SimulationTicks == PAUSE_POLL);
        CHECK(paused.Game.ExtractedTick == PAUSE_POLL);
        CHECK(paused.Counters.Accepted == poll);
    }
    const Observation& stepped = trace.Observations[STEP_POLL + 1];
    CHECK(stepped.SimulationTicks == PAUSE_POLL + 1);
    CHECK(stepped.Game.ExtractedTick == PAUSE_POLL + 1);
    CHECK(stepped.Counters.Accepted == STEP_POLL + 1);
}

TEST_CASE("an Editor Step suspended at a breakpoint withholds the World until the debugger resumes it",
          "[world][session][script-suspension][paused-step]")
{
    constexpr usize PAUSE_POLL = 2;
    constexpr usize STEP_POLL = 3;
    constexpr usize REFUSED_RESUME_POLL = 5;
    constexpr usize SECOND_STEP_POLL = RESUMED_POLL;
    constexpr usize STOP_POLL = SECOND_STEP_POLL + 1;
    constexpr uint64 COMPLETED_TICKS = PAUSE_POLL;
    constexpr uint64 SUSPEND_TICK = COMPLETED_TICKS + 1;
    constexpr uint64 COMPLETED_EXTRACTIONS = STEP_POLL;
    TraceSession trace(SUSPEND_TICK);
    trace.Run([](TraceWindow& inoutTrace, usize poll) {
        if (poll == PAUSE_POLL)
        {
            inoutTrace.Send(CommandKind::Pause);
        }
        else if (poll == STEP_POLL)
        {
            inoutTrace.Send(CommandKind::Step);
        }
        else if (poll == REFUSED_RESUME_POLL)
        {
            // Editor Resume stays refused while the stepped tick is partial.
            inoutTrace.Send(CommandKind::Resume);
        }
        else if (poll == RESUME_POLL)
        {
            inoutTrace.ResumeScript();
        }
        else if (poll == SECOND_STEP_POLL)
        {
            inoutTrace.Send(CommandKind::Step);
        }
        else if (poll == STOP_POLL)
        {
            inoutTrace.Send(CommandKind::Stop);
        }
    });
    REQUIRE(trace.Observations.GetSize() == STOP_POLL + 1);
    for (usize poll = STEP_POLL + 1; poll <= RESUME_POLL; ++poll)
    {
        CAPTURE(poll);
        const Observation& suspended = trace.Observations[poll];
        CHECK(suspended.State == PlayState::Paused);
        CHECK(suspended.Game.IsSuspended == true);
        CHECK(suspended.Game.Head == SUSPEND_TICK);
        CHECK(suspended.Game.Tail == COMPLETED_TICKS);
        CHECK(suspended.Game.Extractions == COMPLETED_EXTRACTIONS);
        CHECK(suspended.Game.ExtractedTick == COMPLETED_TICKS);
        CHECK(suspended.Counters.Attempts == COMPLETED_EXTRACTIONS);
        CHECK(suspended.AcceptedSequence == COMPLETED_EXTRACTIONS);
        CHECK(suspended.SimulationTicks == COMPLETED_TICKS);
        CHECK(suspended.TimedFrames == poll + 1);
    }
    const Observation& resumed = trace.Observations[RESUMED_POLL];
    CHECK(resumed.State == PlayState::Paused);
    CHECK(resumed.Game.IsSuspended == false);
    CHECK(resumed.Game.Head == SUSPEND_TICK);
    CHECK(resumed.Game.Tail == SUSPEND_TICK);
    CHECK(resumed.Game.Extractions == COMPLETED_EXTRACTIONS + 1);
    CHECK(resumed.Game.ExtractedTick == SUSPEND_TICK);
    CHECK(resumed.Counters.Attempts == COMPLETED_EXTRACTIONS + 1);
    CHECK(resumed.Counters.Accepted == COMPLETED_EXTRACTIONS + 1);
    CHECK(resumed.AcceptedSequence == COMPLETED_EXTRACTIONS + 1);
    CHECK(resumed.SimulationTicks == SUSPEND_TICK);

    const Observation& nextStep = trace.Observations[STOP_POLL];
    CHECK(nextStep.State == PlayState::Paused);
    CHECK(nextStep.Game.IsSuspended == false);
    CHECK(nextStep.Game.Head == SUSPEND_TICK + 1);
    CHECK(nextStep.Game.Tail == SUSPEND_TICK + 1);
    CHECK(nextStep.Game.Extractions == COMPLETED_EXTRACTIONS + 2);
    CHECK(nextStep.Game.ExtractedTick == SUSPEND_TICK + 1);
    CHECK(nextStep.Counters.Attempts == COMPLETED_EXTRACTIONS + 2);
    CHECK(nextStep.Counters.Accepted == COMPLETED_EXTRACTIONS + 2);
    CHECK(nextStep.AcceptedSequence == COMPLETED_EXTRACTIONS + 2);
    CHECK(nextStep.SimulationTicks == SUSPEND_TICK + 1);
}

TEST_CASE("a clear-only session suspends and resumes without extraction", "[session][script-suspension]")
{
    constexpr uint64 SUSPEND_TICK = 2;
    constexpr bool HAS_WORLD = false;
    TraceSession trace(SUSPEND_TICK, HAS_WORLD);
    trace.Run([](TraceWindow& inoutTrace, usize poll) {
        if (poll == RESUME_POLL)
        {
            inoutTrace.ResumeScript();
        }
        else if (poll == RESUMED_POLL)
        {
            inoutTrace.Send(CommandKind::Stop);
        }
    });
    REQUIRE(trace.Observations.GetSize() == RESUMED_POLL + 1);
    CHECK(trace.Observations[RESUME_POLL].Game.IsSuspended == true);
    CHECK(trace.Observations[RESUME_POLL].SimulationTicks == SUSPEND_TICK - 1);
    CHECK(trace.Observations[RESUMED_POLL].SimulationTicks == SUSPEND_TICK);
    CHECK(gGame.Extractions == 0);
}
