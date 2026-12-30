// Supervised Play traces of hosted World presentation (docs/decisions/0028-hosted-world-presentation.md,
// "Reload acceptance trace" and "Capacity and pacing acceptance").
//
// The test is the Editor: it spawns the real GameHost executable as Play does, with a control socket on an
// inherited descriptor and the hosted window's channel in LUDUS_HOSTED_WINDOW, drives it over the
// supervisor protocol, and owns the hosted endpoint and a Metal consumer. It decides when each frame is
// composed (PresentFrame) and returned (ReleaseFrame), reads the composed pixels, and reads the session's
// World presentation identities and occupancy from Status. The fixture modules are
// tests/world_trace_fixture.cpp: generation A lights the orange wall white, generation B lights it blue.

#include "internal/protocol_codec.h"
#include "test_socket.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/graphics/rhi/hosted_surface.h>
#include <ludus/graphics/rhi/native_interop.h>
#include <ludus/platform/hosted_window.h>
#include <ludus/runtime/game_host/protocol.h>

#import <Foundation/Foundation.h>
#import <Metal/MTLBlitCommandEncoder.h>
#import <Metal/MTLBuffer.h>
#import <Metal/MTLCommandBuffer.h>
#import <Metal/MTLCommandQueue.h>
#import <Metal/MTLDevice.h>
#import <Metal/MTLTexture.h>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <string>
#include <string_view>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace
{
using namespace ludus::foundation;
using namespace ludus::runtime::game_host;
using namespace ludus::runtime::game_host::tests;
using protocol::FrameReader;
using protocol::Message;
namespace platform = ludus::platform;
namespace rhi = ludus::graphics::rhi;
namespace timing = ludus::foundation::time;

constexpr std::string_view HOST_PATH = LUDUS_GAME_HOST_PATH;
constexpr std::string_view TRACE_B_REJECTED_PATH = LUDUS_WORLD_TRACE_B_REJECTED_PATH;
constexpr std::string_view TRACE_A_PATH = LUDUS_WORLD_TRACE_A_PATH;
constexpr std::string_view TRACE_B_OVER_BOUND_PATH = LUDUS_WORLD_TRACE_B_OVER_BOUND_PATH;
constexpr std::string_view TRACE_B_UNRESOLVED_PATH = LUDUS_WORLD_TRACE_B_UNRESOLVED_PATH;
constexpr std::string_view FIXTURE_DIRECTORY = LUDUS_WORLD_FIXTURE_DIRECTORY;

/// The host reads its control channel from this inherited descriptor.
constexpr int32 CONTROL_DESCRIPTOR = 3;
constexpr uint32 TARGET_WIDTH = 64;
constexpr uint32 TARGET_HEIGHT = 48;
constexpr usize BYTES_PER_PIXEL = 4;
constexpr usize ROW_ALIGNMENT = 256;
constexpr usize RED = 0;
constexpr usize GREEN = 1;
constexpr usize BLUE = 2;
/// The first frame compiles Engine Raster's pipelines; the renderer's own cold budget is a minute.
constexpr uint64 FIRST_FRAME_SECONDS = 120;
constexpr uint64 EVENT_SECONDS = 30;
/// How long a held handoff is observed to stay held.
constexpr uint64 HOLD_MILLISECONDS = 300;
constexpr uint64 POLL_MICROSECONDS = 200;
constexpr usize READ_CHUNK_BYTES = 4096;
/// Most frames skipped while waiting for a particular frame before the trace fails.
constexpr usize MAX_STALE_FRAMES = 64;
/// Every RenderFrame slot of a session.
constexpr uint64 SLOT_COUNT = 3;

/// The World presentation record of one Status reply.
struct WorldStatus final
{
    uint64 ActiveGeneration = 0;
    uint64 Slots = 0;
    uint64 PeakSlots = 0;
    uint64 LeaseSets = 0;
    uint64 PayloadBytes = 0;
    uint64 Deferrals = 0;
    std::string Deferral;
    uint64 Accepted = 0;
    uint64 Rejected = 0;
    uint64 Submitted = 0;
    uint64 Presented = 0;
    uint64 Returned = 0;
    uint64 Late = 0;
    uint64 AcceptedGeneration = 0;
    uint64 AcceptedSequence = 0;
    uint64 PresentedGeneration = 0;
    uint64 PresentedSequence = 0;
    std::string Rejection;
    uint64 RejectionGeneration = 0;
    uint64 RejectionRequested = 0;
    uint64 RejectionAllowed = 0;
    uint64 RejectionKey = 0;
};

/// The Editor's own Metal device, on which the consumer imports the game's images.
struct ConsumerDevice final
{
    id<MTLDevice> Device = MTLCreateSystemDefaultDevice();
    id<MTLCommandQueue> Queue = [Device newCommandQueue];

    [[nodiscard]] rhi::NativeDeviceIdentity GetIdentity() const
    {
        rhi::NativeDeviceIdentity identity;
        identity.Api = rhi::Backend::Metal;
        identity.Device = rhi::NativeLogicalDevice((__bridge void*)Device);
        identity.CommandQueue = rhi::NativeCommandQueue((__bridge void*)Queue);
        return identity;
    }
};

/// The composed pixel at the centre of a held frame, sampled to completion before it returns.
StaticArray<uint8, BYTES_PER_PIXEL> ReadCenterPixel(const ConsumerDevice& consumer, const rhi::HostedFrame& frame)
{
    id<MTLTexture> texture = (__bridge id<MTLTexture>)frame.MetalTexture.GetObject();
    REQUIRE(texture != nil);
    const usize pitch = ((frame.Width * BYTES_PER_PIXEL) + ROW_ALIGNMENT - 1) / ROW_ALIGNMENT * ROW_ALIGNMENT;
    id<MTLBuffer> buffer = [consumer.Device newBufferWithLength:pitch * frame.Height
                                                        options:MTLResourceStorageModeShared];
    id<MTLCommandBuffer> command = [consumer.Queue commandBuffer];
    id<MTLBlitCommandEncoder> encoder = [command blitCommandEncoder];
    [encoder copyFromTexture:texture
                     sourceSlice:0
                     sourceLevel:0
                    sourceOrigin:MTLOrigin{0, 0, 0}
                      sourceSize:MTLSize{frame.Width, frame.Height, 1}
                        toBuffer:buffer
               destinationOffset:0
          destinationBytesPerRow:pitch
        destinationBytesPerImage:pitch * frame.Height];
    [encoder endEncoding];
    [command commit];
    [command waitUntilCompleted];
    REQUIRE(command.status == MTLCommandBufferStatusCompleted);
    const uint8* bytes = static_cast<const uint8*>(buffer.contents);
    const usize offset = (frame.Height / 2 * pitch) + (frame.Width / 2 * BYTES_PER_PIXEL);
    StaticArray<uint8, BYTES_PER_PIXEL> pixel{};
    for (usize i = 0; i < BYTES_PER_PIXEL; ++i)
    {
        pixel[i] = bytes[offset + i];
    }
    return pixel;
}

/// Generation A's white light leaves the orange wall red; generation B's blue light turns it blue.
bool IsGenerationA(const StaticArray<uint8, BYTES_PER_PIXEL>& pixel) noexcept
{
    return pixel[RED] > pixel[BLUE];
}
bool IsGenerationB(const StaticArray<uint8, BYTES_PER_PIXEL>& pixel) noexcept
{
    return pixel[BLUE] > pixel[RED];
}

/// The GameHost child process of one Play session.
class HostProcess final
{
public:
    HostProcess() = default;
    ~HostProcess()
    {
        if (mProcessId > 0)
        {
            static_cast<void>(::kill(mProcessId, SIGKILL));
            int32 status = 0;
            static_cast<void>(::waitpid(mProcessId, &status, 0));
        }
    }
    HostProcess(const HostProcess&) = delete;
    HostProcess& operator=(const HostProcess&) = delete;

    void Spawn(std::string_view module, int32 controlSocket, std::string_view hostedAddress)
    {
        const std::string host(HOST_PATH);
        const std::string modulePath(module);
        const std::string world = std::string(FIXTURE_DIRECTORY) + "/world.luplay";
        const std::string descriptor = std::to_string(CONTROL_DESCRIPTOR);
        const std::string hosted =
            std::string(platform::HOSTED_WINDOW_ENVIRONMENT_VARIABLE) + "=" + std::string(hostedAddress);
        const std::array<const char*, 10> arguments = {
            host.c_str(),
            "--module",
            modulePath.c_str(),
            "--control-fd",
            descriptor.c_str(),
            "--prepared-world",
            world.c_str(),
            "--generation",
            "1",
            nullptr,
        };
        Array<char*> environment;
        for (char** entry = environ; *entry != nullptr; ++entry)
        {
            if (std::strncmp(*entry, hosted.c_str(), std::strlen(platform::HOSTED_WINDOW_ENVIRONMENT_VARIABLE)) != 0)
            {
                REQUIRE(environment.TryAdd(*entry) == true);
            }
        }
        REQUIRE(environment.TryAdd(const_cast<char*>(hosted.c_str())) == true);
        REQUIRE(environment.TryAdd(nullptr) == true);
        posix_spawn_file_actions_t actions{};
        REQUIRE(::posix_spawn_file_actions_init(&actions) == 0);
        REQUIRE(::posix_spawn_file_actions_adddup2(&actions, controlSocket, CONTROL_DESCRIPTOR) == 0);
        pid_t processId = 0;
        const int32 result = ::posix_spawn(&processId,
                                           host.c_str(),
                                           &actions,
                                           nullptr,
                                           const_cast<char* const*>(arguments.data()),
                                           environment.GetData());
        static_cast<void>(::posix_spawn_file_actions_destroy(&actions));
        REQUIRE(result == 0);
        mProcessId = processId;
    }

    /// Whether the process exited; outExitCode receives its exit code, or -1 after a signal.
    [[nodiscard]] bool HasExited(int32& outExitCode)
    {
        if (mProcessId <= 0)
        {
            outExitCode = mExitCode;
            return true;
        }
        int32 status = 0;
        if (::waitpid(mProcessId, &status, WNOHANG) != mProcessId)
        {
            return false;
        }
        mProcessId = -1;
        mExitCode = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        outExitCode = mExitCode;
        return true;
    }

private:
    pid_t mProcessId = -1;
    int32 mExitCode = -1;
};

/// One supervised Play session: the Editor's endpoint, consumer and control channel around a host child.
class PlaySession final
{
public:
    explicit PlaySession(std::string_view module)
    {
        platform::HostedWindowEndpoint::StartInfo info;
        info.ParentDirectory = "/tmp";
        info.Width = TARGET_WIDTH;
        info.Height = TARGET_HEIGHT;
        REQUIRE(mEndpoint.Start(info) == platform::HostedEndpointStatus::Ok);
        REQUIRE(mConsumer.Start(mEndpoint, mDevice.GetIdentity()) == rhi::HostedConsumerStatus::Ok);
        int32 sockets[2] = {-1, -1};
        REQUIRE(MakeSocketPair(sockets));
        mControl = sockets[0];
        REQUIRE(::fcntl(sockets[0], F_SETFD, FD_CLOEXEC) == 0);
        REQUIRE(::fcntl(sockets[1], F_SETFD, FD_CLOEXEC) == 0);
        mHost.Spawn(module, sockets[1], mEndpoint.GetChannelAddress());
        CloseSocket(sockets[1]);
        REQUIRE(PumpUntil([this] { return mSession != 0; }, EVENT_SECONDS));
    }
    ~PlaySession()
    {
        for (const rhi::HostedFrame& frame : mHeld)
        {
            static_cast<void>(mConsumer.ReleaseFrame(frame));
        }
        mConsumer.Stop();
        mEndpoint.Stop();
        if (mControl >= 0)
        {
            CloseSocket(mControl);
        }
    }
    PlaySession(const PlaySession&) = delete;
    PlaySession& operator=(const PlaySession&) = delete;

    /// Pump the endpoint, the consumer and the control channel until predicate holds.
    template <typename Predicate>
    [[nodiscard]] bool PumpUntil(const Predicate& predicate, uint64 seconds)
    {
        timing::Deadline deadline;
        REQUIRE(deadline.Arm(timing::Now(), timing::Seconds(seconds)) == timing::TimeStatus::Ok);
        while (predicate() == false)
        {
            if (deadline.IsExpired(timing::Now()) == true)
            {
                return false;
            }
            Pump();
            static_cast<void>(::usleep(POLL_MICROSECONDS));
        }
        return true;
    }

    /// Keep pumping for the given time, as the Editor does while it withholds a handoff.
    void PumpFor(uint64 milliseconds)
    {
        timing::Deadline deadline;
        REQUIRE(deadline.Arm(timing::Now(), timing::Milliseconds(milliseconds)) == timing::TimeStatus::Ok);
        while (deadline.IsExpired(timing::Now()) == false)
        {
            Pump();
            static_cast<void>(::usleep(POLL_MICROSECONDS));
        }
    }

    /// Acquire the newest frame the game has completed, waiting for one newer than every held frame.
    [[nodiscard]] rhi::HostedFrame AcquireNext(uint64 seconds = EVENT_SECONDS)
    {
        rhi::HostedFrame frame;
        REQUIRE(PumpUntil([&] { return mConsumer.AcquireFrame(frame) == rhi::HostedConsumerStatus::Ok; }, seconds));
        REQUIRE(mHeld.TryAdd(frame) == true);
        record("acquired", frame);
        return frame;
    }
    /// Report the frame's compositor submission, as the viewport does after the paint that shows it.
    void Present(const rhi::HostedFrame& frame)
    {
        REQUIRE(mConsumer.PresentFrame(frame) == rhi::HostedConsumerStatus::Ok);
        record("presented", frame);
    }
    /// Return a held frame after its last sampling.
    void Release(const rhi::HostedFrame& frame)
    {
        REQUIRE(mConsumer.ReleaseFrame(frame) == rhi::HostedConsumerStatus::Ok);
        for (usize i = 0; i < mHeld.GetSize(); ++i)
        {
            if (mHeld[i].Sequence == frame.Sequence)
            {
                mHeld.RemoveAt(i);
                break;
            }
        }
        record("released", frame);
    }
    [[nodiscard]] StaticArray<uint8, BYTES_PER_PIXEL> ReadPixel(const rhi::HostedFrame& frame) const
    {
        return ReadCenterPixel(mDevice, frame);
    }
    [[nodiscard]] platform::HostedWindowEndpoint& GetEndpoint() noexcept
    {
        return mEndpoint;
    }

    /// Send one supervisor command and wait for its result.
    [[nodiscard]] Message Command(Message command, uint64 seconds = EVENT_SECONDS)
    {
        const uint64 request = ++mRequest;
        command.SetUint("protocol", protocol::kProtocolVersion);
        command.SetHexId("session", mSession);
        command.SetHexId("epoch", 1);
        command.SetHexId("request", request);
        Array<uint8> frame;
        REQUIRE(protocol::EncodeFrame(command.Serialize(), frame));
        usize written = 0;
        while (written < frame.GetSize())
        {
            const isize count = WriteSocket(mControl, frame.GetData() + written, frame.GetSize() - written);
            REQUIRE(count > 0);
            written += static_cast<usize>(count);
        }
        Message result;
        REQUIRE(PumpUntil([&] { return takeResult(request, result); }, seconds));
        return result;
    }

    [[nodiscard]] WorldStatus ReadStatus()
    {
        Message command;
        command.SetString("command", "Status");
        const Message result = Command(command);
        WorldStatus status;
        REQUIRE(result.GetHexId("generation", status.ActiveGeneration));
        Array<Message> records;
        REQUIRE(result.GetRecords("world", records));
        REQUIRE(records.GetSize() == 1);
        const Message& world = records[0];
        REQUIRE(world.GetUint("slots", status.Slots));
        REQUIRE(world.GetUint("peak_slots", status.PeakSlots));
        REQUIRE(world.GetUint("lease_sets", status.LeaseSets));
        REQUIRE(world.GetUint("payload_bytes", status.PayloadBytes));
        REQUIRE(world.GetUint("deferrals", status.Deferrals));
        REQUIRE(world.GetString("deferral", status.Deferral));
        REQUIRE(world.GetUint("accepted", status.Accepted));
        REQUIRE(world.GetUint("rejected", status.Rejected));
        REQUIRE(world.GetUint("submitted", status.Submitted));
        REQUIRE(world.GetUint("presented", status.Presented));
        REQUIRE(world.GetUint("returned", status.Returned));
        REQUIRE(world.GetUint("late", status.Late));
        REQUIRE(world.GetHexId("accepted_generation", status.AcceptedGeneration));
        REQUIRE(world.GetUint("accepted_sequence", status.AcceptedSequence));
        REQUIRE(world.GetHexId("presented_generation", status.PresentedGeneration));
        REQUIRE(world.GetUint("presented_sequence", status.PresentedSequence));
        REQUIRE(world.GetString("rejection", status.Rejection));
        REQUIRE(world.GetHexId("rejection_generation", status.RejectionGeneration));
        REQUIRE(world.GetUint("rejection_requested", status.RejectionRequested));
        REQUIRE(world.GetUint("rejection_allowed", status.RejectionAllowed));
        REQUIRE(world.GetUint("rejection_key", status.RejectionKey));
        mTrace += "status gen " + std::to_string(status.ActiveGeneration) + " accepted " +
                  std::to_string(status.AcceptedGeneration) + "/" + std::to_string(status.AcceptedSequence) +
                  " presented " + std::to_string(status.PresentedGeneration) + "/" +
                  std::to_string(status.PresentedSequence) + " slots " + std::to_string(status.Slots) + " rejected " +
                  std::to_string(status.Rejected) + " " + status.Rejection + "\n";
        return status;
    }

    /// Poll Status until predicate holds for it.
    template <typename Predicate>
    [[nodiscard]] WorldStatus AwaitStatus(const Predicate& predicate, uint64 seconds = EVENT_SECONDS)
    {
        timing::Deadline deadline;
        REQUIRE(deadline.Arm(timing::Now(), timing::Seconds(seconds)) == timing::TimeStatus::Ok);
        WorldStatus status = ReadStatus();
        while (predicate(status) == false)
        {
            INFO(mTrace);
            REQUIRE(deadline.IsExpired(timing::Now()) == false);
            PumpFor(1);
            status = ReadStatus();
        }
        return status;
    }

    /// Reload to the module at path as the given generation; returns the result status name.
    [[nodiscard]] std::string Reload(std::string_view path, uint64 generation, uint64 expectedGeneration)
    {
        Message command;
        command.SetString("command", "Reload");
        command.SetString("module_path", path);
        command.SetHexId("generation", generation);
        command.SetHexId("expected_generation", expectedGeneration);
        const Message result = Command(command);
        std::string status;
        REQUIRE(result.GetString("status", status));
        mTrace += "reload to " + std::to_string(generation) + ": " + status + "\n";
        return status;
    }

    /// Stop as the Editor does: release every read, stop the consumer and close the endpoint, then wait for exit.
    [[nodiscard]] int32 Stop()
    {
        Message command;
        command.SetString("command", "Stop");
        const uint64 request = ++mRequest;
        command.SetUint("protocol", protocol::kProtocolVersion);
        command.SetHexId("session", mSession);
        command.SetHexId("epoch", 1);
        command.SetHexId("request", request);
        Array<uint8> frame;
        REQUIRE(protocol::EncodeFrame(command.Serialize(), frame));
        REQUIRE(WriteSocket(mControl, frame.GetData(), frame.GetSize()) == static_cast<isize>(frame.GetSize()));
        for (const rhi::HostedFrame& held : mHeld)
        {
            static_cast<void>(mConsumer.ReleaseFrame(held));
        }
        mHeld.Clear();
        mConsumer.Stop();
        mEndpoint.Stop();
        int32 exitCode = -1;
        REQUIRE(PumpUntil([&] { return mHost.HasExited(exitCode); }, EVENT_SECONDS));
        return exitCode;
    }

    [[nodiscard]] const std::string& GetTrace() const noexcept
    {
        return mTrace;
    }
    [[nodiscard]] bool HasEvent(std::string_view name) const noexcept
    {
        return mTrace.find(name) != std::string::npos;
    }

private:
    void Pump()
    {
        if (mEndpoint.GetState() != platform::HostedConnectionState::Stopped)
        {
            static_cast<void>(mEndpoint.Pump());
            static_cast<void>(mConsumer.Pump());
        }
        while (mControl >= 0 && WaitReadable(mControl, 0) == true)
        {
            StaticArray<uint8, READ_CHUNK_BYTES> buffer{};
            const isize count = ReadSocket(mControl, buffer.GetData(), buffer.GetSize());
            if (count <= 0)
            {
                CloseSocket(mControl);
                mControl = -1;
                return;
            }
            mReader.Append(buffer.GetData(), static_cast<usize>(count));
            std::string payload;
            while (mReader.Next(payload))
            {
                Message event;
                REQUIRE(Message::Parse(payload, event));
                static_cast<void>(event.GetHexId("session", mSession));
                std::string name;
                if (event.GetString("event", name) == true && name != "CommandResult")
                {
                    std::string phase;
                    static_cast<void>(event.GetString("phase", phase));
                    mTrace.append("event ").append(name).append(" ").append(phase).append("\n");
                }
                REQUIRE(mEvents.TryAdd(event) == true);
            }
        }
    }

    [[nodiscard]] bool takeResult(uint64 request, Message& outResult)
    {
        for (usize i = 0; i < mEvents.GetSize(); ++i)
        {
            uint64 id = 0;
            if (mEvents[i].GetHexId("request", id) == true && id == request && mEvents[i].Has("status") == true)
            {
                outResult = mEvents[i];
                mEvents.RemoveAt(i);
                return true;
            }
        }
        return false;
    }

    void record(std::string_view what, const rhi::HostedFrame& frame)
    {
        mTrace += std::string(what) + " image " + std::to_string(frame.Generation) + "/" + std::to_string(frame.Image) +
                  " sequence " + std::to_string(frame.Sequence) + "\n";
    }

    ConsumerDevice mDevice;
    platform::HostedWindowEndpoint mEndpoint;
    rhi::HostedSurfaceConsumer mConsumer;
    HostProcess mHost;
    int32 mControl = -1;
    FrameReader mReader;
    Array<Message> mEvents;
    Array<rhi::HostedFrame> mHeld;
    uint64 mSession = 0;
    uint64 mRequest = 0;
    std::string mTrace;
};

/// Show generation A's first frame and wait until the host has accepted a newer A snapshot.
rhi::HostedFrame ShowFirstFrame(PlaySession& inoutSession)
{
    const rhi::HostedFrame first = inoutSession.AcquireNext(FIRST_FRAME_SECONDS);
    CHECK(IsGenerationA(inoutSession.ReadPixel(first)));
    inoutSession.Present(first);
    static_cast<void>(inoutSession.AwaitStatus([](const WorldStatus& status) { return status.Presented >= 1; }));
    return first;
}

/// Run the reload trace with a B module whose first extraction is rejected for the expected reason.
/// One B module of the reload trace and the rejection its first candidate must report.
struct ReloadTraceCase final
{
    std::string_view ModuleB;
    std::string_view Rejection;
};

void RunReloadTrace(const ReloadTraceCase& traceCase)
{
    const std::string_view moduleB = traceCase.ModuleB;
    const std::string_view expectedRejection = traceCase.Rejection;
    PlaySession session(TRACE_A_PATH);
    // A0 is composed; A1 arrives and stays queued while the Editor still shows A0.
    const rhi::HostedFrame a0 = ShowFirstFrame(session);
    const rhi::HostedFrame a1 = session.AcquireNext();
    CHECK(IsGenerationA(session.ReadPixel(a1)));
    WorldStatus status = session.ReadStatus();
    CHECK(status.AcceptedGeneration == 1);
    CHECK(status.PresentedGeneration == 1);
    const uint64 presentedA0 = status.PresentedSequence;

    // A1's image is composed. A0's final return frees its slot; A1 stays displayed.
    session.Present(a1);
    status = session.AwaitStatus([&](const WorldStatus& next) { return next.PresentedSequence > presentedA0; });
    const uint64 presentedA1 = status.PresentedSequence;
    session.Release(a0);

    // Reload commits B. Its first candidate is rejected; the Editor still shows A1. The corrected retry follows
    // on the next extraction, so the accepted generation may already be B.
    REQUIRE(session.Reload(moduleB, 2, 1) == "Ok");
    CHECK(session.HasEvent("event ReloadPhase Commit"));
    status = session.AwaitStatus([](const WorldStatus& next) { return next.Rejected >= 1; });
    CHECK(status.ActiveGeneration == 2);
    CHECK(status.PresentedGeneration == 1);
    CHECK(status.PresentedSequence == presentedA1);
    CHECK(status.RejectionGeneration == 2);
    CHECK(status.Rejection == expectedRejection);
    CHECK(IsGenerationA(session.ReadPixel(a1)));

    // The corrected B snapshot is accepted. Frames A submitted before the reload still finish their
    // handoff: the Editor returns them unshown until B's first image arrives.
    status = session.AwaitStatus([](const WorldStatus& next) { return next.AcceptedGeneration == 2; });
    CHECK(status.PresentedGeneration == 1);
    rhi::HostedFrame b2 = session.AcquireNext();
    StaticArray<uint8, BYTES_PER_PIXEL> pixel = session.ReadPixel(b2);
    for (usize i = 0; i < MAX_STALE_FRAMES && IsGenerationB(pixel) == false; ++i)
    {
        session.Release(b2);
        b2 = session.AcquireNext();
        pixel = session.ReadPixel(b2);
    }
    INFO("B pixel " << int32(pixel[RED]) << " " << int32(pixel[GREEN]) << " " << int32(pixel[BLUE]));
    REQUIRE(IsGenerationB(pixel));
    // Submission alone leaves A1 displayed.
    status = session.ReadStatus();
    CHECK(status.PresentedGeneration == 1);
    CHECK(status.PresentedSequence == presentedA1);

    // B2 is composed: A1 stops being displayed, but its slot stays occupied while its read is outstanding.
    session.Present(b2);
    status = session.AwaitStatus([](const WorldStatus& next) { return next.PresentedGeneration == 2; });
    const uint64 presentedB2 = status.PresentedSequence;
    const uint64 returnedBefore = status.Returned;
    session.PumpFor(HOLD_MILLISECONDS);
    status = session.ReadStatus();
    CHECK(status.Slots >= 2);
    CHECK(IsGenerationA(session.ReadPixel(a1)));

    // A1's late return retires only A1's slot and leases. B2 stays the presented frame.
    session.Release(a1);
    status = session.AwaitStatus([&](const WorldStatus& next) { return next.Returned > returnedBefore; });
    CHECK(status.PresentedGeneration == 2);
    CHECK(status.PresentedSequence == presentedB2);
    CHECK(IsGenerationB(session.ReadPixel(b2)));

    // A duplicate release of A1 after its slot and image were reused returns nothing. Hold a frame on A1's
    // image so the duplicate names an image that has a new occupant.
    rhi::HostedFrame reuse = session.AcquireNext();
    for (usize i = 0; i < MAX_STALE_FRAMES && (reuse.Image != a1.Image || reuse.Generation != a1.Generation); ++i)
    {
        session.Release(reuse);
        reuse = session.AcquireNext();
    }
    REQUIRE(reuse.Image == a1.Image);
    session.Present(reuse);
    status = session.AwaitStatus([&](const WorldStatus& next) { return next.PresentedSequence > presentedB2; });
    const uint64 returnedAfterReuse = status.Returned;
    const uint64 lateAfterReuse = status.Late;
    REQUIRE(session.GetEndpoint().SendRelease(a1.Generation, a1.Image, a1.Sequence) ==
            platform::HostedEndpointStatus::Ok);
    session.PumpFor(HOLD_MILLISECONDS);
    status = session.ReadStatus();
    CHECK(status.Returned == returnedAfterReuse);
    CHECK(status.Late == lateAfterReuse);
    CHECK(status.Slots >= 1);
    CHECK(IsGenerationB(session.ReadPixel(reuse)));
    CHECK(session.Stop() == 0);
}
} // namespace

TEST_CASE("rejecting a staged checkpoint keeps the same hosted World renderer drawing A", "[world][trace][reload][gpu]")
{
    PlaySession session(TRACE_A_PATH);
    rhi::HostedFrame shown = ShowFirstFrame(session);
    REQUIRE(session.Reload(TRACE_B_REJECTED_PATH, 2, 1) == "ReloadRejected");
    CHECK(session.HasEvent("event ReloadPhase Stage"));
    CHECK(session.HasEvent("event ReloadPhase Rejected"));
    CHECK(session.HasEvent("event ReloadPhase Commit") == false);

    // A frame already queued at rejection cannot prove that A resumed. Show a snapshot
    // extracted after the reply, retaining the same consumer and shared image generation.
    const WorldStatus after = session.ReadStatus();
    REQUIRE(after.ActiveGeneration == 1);
    CHECK(IsGenerationA(session.ReadPixel(shown)));
    WorldStatus current = after;
    for (usize i = 0; i < MAX_STALE_FRAMES && current.PresentedSequence <= after.AcceptedSequence; ++i)
    {
        const rhi::HostedFrame next = session.AcquireNext();
        CHECK(next.Generation == shown.Generation);
        CHECK(IsGenerationA(session.ReadPixel(next)));
        session.Present(next);
        session.Release(shown);
        shown = next;
        current = session.ReadStatus();
    }
    CHECK(current.PresentedSequence > after.AcceptedSequence);
    CHECK(current.PresentedGeneration == 1);
    CHECK(current.ActiveGeneration == 1);
    CHECK(session.Stop() == 0);
}

TEST_CASE("a supervised reload keeps A's image through an over-bound B candidate and its corrected retry",
          "[world][trace][reload][gpu]")
{
    RunReloadTrace({ .ModuleB = TRACE_B_OVER_BOUND_PATH, .Rejection = "draws" });
}

TEST_CASE("a supervised reload keeps A's image through an unresolved B resource and its corrected retry",
          "[world][trace][reload][gpu]")
{
    RunReloadTrace({ .ModuleB = TRACE_B_UNRESOLVED_PATH, .Rejection = "missing resource" });
}

TEST_CASE("a held viewport handoff defers extraction at three slots and recovers when released",
          "[world][trace][capacity][gpu]")
{
    PlaySession session(TRACE_A_PATH);
    const rhi::HostedFrame f0 = ShowFirstFrame(session);
    const StaticArray<uint8, BYTES_PER_PIXEL> f0Pixel = session.ReadPixel(f0);
    // The Editor withholds F1's handoff: F1 stays in flight, F2 Ready, and F3 is deferred before extraction.
    // F2's Ready snapshot names the deferral; all three slots are occupied.
    WorldStatus status = session.AwaitStatus(
        [](const WorldStatus& next) { return next.Slots == SLOT_COUNT && next.Deferral == "ready occupied"; });
    const uint64 deferrals = status.Deferrals;
    const uint64 attemptsAccepted = status.Accepted;
    session.PumpFor(HOLD_MILLISECONDS);
    status = session.ReadStatus();
    CHECK(status.Slots == SLOT_COUNT);
    CHECK(status.PeakSlots == SLOT_COUNT);
    CHECK(status.LeaseSets == SLOT_COUNT);
    CHECK(status.PayloadBytes > 0);
    CHECK(status.Deferrals > deferrals);
    CHECK(status.Accepted == attemptsAccepted);
    CHECK(status.Rejected == 0);
    // F0's pixels are unchanged while stalled.
    const StaticArray<uint8, BYTES_PER_PIXEL> stalledPixel = session.ReadPixel(f0);
    CHECK(stalledPixel[RED] == f0Pixel[RED]);
    CHECK(stalledPixel[BLUE] == f0Pixel[BLUE]);

    // Release F1's handoff. F1 is published once composed; F0 keeps its slot until its matching return.
    const rhi::HostedFrame f1 = session.AcquireNext();
    session.Present(f1);
    status = session.AwaitStatus([](const WorldStatus& next) { return next.Presented >= 2; });
    session.PumpFor(HOLD_MILLISECONDS);
    status = session.ReadStatus();
    CHECK(status.Slots == SLOT_COUNT);
    const uint64 returned = status.Returned;
    session.Release(f0);
    status = session.AwaitStatus([&](const WorldStatus& next) { return next.Returned > returned; });

    // Resume: F2 and fresh extractions appear, and F1's return frees its slot after replacement.
    const rhi::HostedFrame f2 = session.AcquireNext();
    CHECK(f2.Sequence > f1.Sequence);
    CHECK(IsGenerationA(session.ReadPixel(f2)));
    session.Present(f2);
    session.Release(f1);
    status = session.AwaitStatus([](const WorldStatus& next) { return next.Presented >= 3; });
    CHECK(status.Late == 0);
    CHECK(status.PeakSlots == SLOT_COUNT);
    CHECK(session.Stop() == 0);
}

TEST_CASE("ordinary completion presents and returns every frame without a stall", "[world][trace][capacity][gpu]")
{
    PlaySession session(TRACE_A_PATH);
    rhi::HostedFrame shown = ShowFirstFrame(session);
    constexpr usize FRAMES = 8;
    for (usize i = 0; i < FRAMES; ++i)
    {
        const rhi::HostedFrame next = session.AcquireNext();
        CHECK(IsGenerationA(session.ReadPixel(next)));
        session.Present(next);
        session.Release(shown);
        shown = next;
    }
    const WorldStatus status = session.ReadStatus();
    CHECK(status.Presented >= FRAMES);
    CHECK(status.Rejected == 0);
    CHECK(status.Late == 0);
    CHECK(session.Stop() == 0);
}

TEST_CASE("Stop during a held viewport handoff ends the session promptly", "[world][trace][capacity][gpu]")
{
    PlaySession session(TRACE_A_PATH);
    static_cast<void>(ShowFirstFrame(session));
    static_cast<void>(session.AwaitStatus([](const WorldStatus& next) { return next.Slots == SLOT_COUNT; }));
    const timing::Timestamp start = timing::Now();
    CHECK(session.Stop() == 0);
    // The Editor's Stop ends its reads first, so the host returns every frame without its drain deadline.
    constexpr uint64 STOP_BUDGET_NANOSECONDS = 4'000'000'000;
    CHECK(timing::Now().Nanoseconds - start.Nanoseconds < STOP_BUDGET_NANOSECONDS);
}
