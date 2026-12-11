// Host session + protocol end-to-end acceptance (tasks.md L1/L3, design 7/10).
//
// Drives a real HostSession over a socket pair (loopback TCP on Windows, as a Python
// supervisor's socketpair is there): Hello/ready events, Pause/Step/
// Resume/Status, a full reload transaction (Validate..Done phases) that migrates
// A's checkpoint into B preserving simulation state, and Stop ending the session
// with retired instances and zero leaked host allocations. Reload runs on a
// background thread so the test can inject control frames and read events.

#include "fixture_environment.h"
#include "game_checkpoint_fixture.h"
#include "internal/host_session.h"
#include "internal/protocol_codec.h"
#include "internal/timing_telemetry.h"
#include "test_socket.h"

#include <ludus/foundation/base/config.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/runtime/game_api/properties.h>
#include <ludus/runtime/game_host/host.h>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstring>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>

using namespace ludus::runtime::game_host;
using ludus::foundation::Array;
using protocol::CommandKind;
using protocol::EncodeFrame;
using protocol::FrameReader;
using protocol::Message;
using namespace ludus::runtime::game_host::tests;
namespace threading = ludus::foundation::threading;
namespace timing = ludus::foundation::time;

namespace
{
uint64 CurrentSession = 0;
uint64 CurrentGeneration = 1;
class HostWorker
{
public:
    template <typename Function>
    HostWorker(int fd, Function&& function) : Fd_(fd)
    {
        LUDUS_REQUIRE(mThread.Start(std::forward<Function>(function)) == threading::ThreadStatus::Ok);
    }
    ~HostWorker()
    {
        if (mThread.IsJoinable() == true)
        {
            ShutdownSocket(Fd_);
            static_cast<void>(mThread.Join());
        }
    }
    void join()
    {
        LUDUS_REQUIRE(mThread.Join() == threading::ThreadStatus::Ok);
    }

private:
    int Fd_ = -1;
    threading::Thread mThread;
};
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
void SendCommand(int fd, const Message& m)
{
    Array<ludus::foundation::uint8> frame;
    Message command = m;
    command.SetUint("protocol", protocol::kProtocolVersion);
    command.SetHexId("session", CurrentSession);
    command.SetHexId("epoch", 1);
    std::string type;
    (void)command.GetString("command", type);
    if (type == "Pause" || type == "Resume" || type == "Step" || type == "Reload" || type == "ReadProperties" ||
        type == "ApplyEdits" || type == protocol::CommandKindName(CommandKind::SetFastForward))
    {
        if (command.Has("expected_generation") == false)
        {
            command.SetHexId("expected_generation", CurrentGeneration);
        }
    }
    REQUIRE(EncodeFrame(command.Serialize(), frame));
    std::size_t written = 0;
    while (written < frame.GetSize())
    {
        const isize n = WriteSocket(fd, frame.GetData() + written, frame.GetSize() - written);
        REQUIRE(n > 0);
        written += static_cast<std::size_t>(n);
    }
}

// Collect events for a short window using a caller-owned reader so partial
// frames survive across calls. Uses poll with a timeout so a quiet channel
// never blocks the test.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
Array<Message> DrainEvents(int fd, FrameReader& reader, int budgetMs)
{
    Array<Message> events;
    timing::Deadline deadline;
    REQUIRE(deadline.Arm(timing::Now(), timing::Milliseconds(static_cast<uint64>(budgetMs))) == timing::TimeStatus::Ok);
    while (deadline.IsExpired(timing::Now()) == false)
    {
        if (WaitReadable(fd, 5) == true)
        {
            std::array<ludus::foundation::uint8, 4096> buf = {};
            const isize n = ReadSocket(fd, buf.data(), buf.size());
            if (n > 0)
            {
                reader.Append(buf.data(), static_cast<ludus::foundation::usize>(n));
                std::string payload;
                while (reader.Next(payload))
                {
                    Message m;
                    if (Message::Parse(payload, m))
                    {
                        (void)m.GetHexId("session", CurrentSession);
                        std::string event;
                        std::string phase;
                        (void)m.GetString("event", event);
                        (void)m.GetString("phase", phase);
                        if (event == "ModuleReady" || (event == "ReloadPhase" && phase == "Done"))
                        {
                            (void)m.GetHexId("generation", CurrentGeneration);
                        }
                        events.Add(m);
                    }
                }
            }
        }
    }
    return events;
}

bool HasEvent(const Array<Message>& events, const char* event)
{
    for (const Message& m : events)
    {
        std::string e;
        if (m.GetString("event", e) && e == event)
        {
            return true;
        }
    }
    return false;
}

bool HasReloadPhase(const Array<Message>& events, const char* phase)
{
    for (const Message& m : events)
    {
        std::string e;
        std::string p;
        if (m.GetString("event", e) && e == "ReloadPhase" && m.GetString("phase", p) && p == phase)
        {
            return true;
        }
    }
    return false;
}

bool HasStatus(const Array<Message>& events, uint64 request, const char* status)
{
    for (const auto& event : events)
    {
        uint64 id = 0;
        std::string value;
        if (event.GetHexId("request", id) && id == request && event.GetString("status", value) && value == status)
        {
            return true;
        }
    }
    return false;
}
// Replies are asynchronous: wait for their identity rather than assuming a
// host thread is scheduled within a 50 ms observation window on a CI runner.
template <typename Predicate>
Array<Message> AwaitEvents(int fd, FrameReader& reader, const Predicate& complete)
{
    Array<Message> events;
    timing::Deadline deadline;
    REQUIRE(deadline.Arm(timing::Now(), timing::Seconds(2)) == timing::TimeStatus::Ok);
    while (complete(events) == false && deadline.IsExpired(timing::Now()) == false)
    {
        const Array<Message> batch = DrainEvents(fd, reader, 20);
        events.AddRange(batch);
    }
    REQUIRE(complete(events));
    return events;
}

Array<Message> AwaitStatus(int fd, FrameReader& reader, uint64 request)
{
    return AwaitEvents(fd, reader, [request](const Array<Message>& events) {
        for (const auto& event : events)
        {
            uint64 id = 0;
            if (event.GetHexId("request", id) && id == request && event.Has("status"))
            {
                return true;
            }
        }
        return false;
    });
}

Array<Message> AwaitEvent(int fd, FrameReader& reader, const char* event)
{
    return AwaitEvents(fd, reader, [event](const Array<Message>& events) { return HasEvent(events, event); });
}
} // namespace

TEST_CASE("initial gameplay waits for Hello and the selected Load", "[session][startup]")
{
    int sockets[2] = {-1, -1};
    REQUIRE(MakeSocketPair(sockets));
    FrameReader reader;
    HostSession session(0x11, 0x22, sockets[1]);
    REQUIRE(session.PrepareInitialLoad(LUDUS_FIXTURE_A_PATH, 42, {}));
    RunResult result = RunResult::Internal;
    HostWorker worker(sockets[0], [&] { result = session.RunLoop(0); });
    const auto ready = AwaitEvent(sockets[0], reader, "SessionReady");
    REQUIRE(HasEvent(ready, "SessionReady"));
    REQUIRE_FALSE(HasEvent(ready, "ModuleReady"));
    Message load;
    load.SetString("command", "Load");
    load.SetHexId("request", 1);
    load.SetHexId("generation", 42);
    SendCommand(sockets[0], load);
    REQUIRE(HasStatus(AwaitStatus(sockets[0], reader, 1), 1, "InvalidRequest"));
    Message hello;
    hello.SetString("command", "Hello");
    hello.SetHexId("request", 2);
    SendCommand(sockets[0], hello);
    REQUIRE(HasStatus(AwaitStatus(sockets[0], reader, 2), 2, "Ok"));
    load.SetHexId("request", 3);
    load.SetHexId("generation", 43);
    SendCommand(sockets[0], load);
    REQUIRE(HasStatus(AwaitStatus(sockets[0], reader, 3), 3, "InvalidRequest"));
    load.SetHexId("request", 4);
    load.SetHexId("generation", 42);
    SendCommand(sockets[0], load);
    const auto loaded = AwaitStatus(sockets[0], reader, 4);
    REQUIRE(HasEvent(loaded, "ModuleReady"));
    REQUIRE(HasStatus(loaded, 4, "Ok"));
    load.SetHexId("request", 5);
    SendCommand(sockets[0], load);
    REQUIRE(HasStatus(AwaitStatus(sockets[0], reader, 5), 5, "InvalidRequest"));
    Message stop;
    stop.SetString("command", "Stop");
    stop.SetHexId("request", 6);
    SendCommand(sockets[0], stop);
    REQUIRE(HasEvent(AwaitEvent(sockets[0], reader, "SessionEnded"), "SessionEnded"));
    worker.join();
    CHECK(result == RunResult::Ok);
    CHECK(session.ActiveGeneration() == 42);
    CloseSocket(sockets[0]);
    CloseSocket(sockets[1]);
}

TEST_CASE("session performs a full reload transaction over the protocol", "[session]")
{
    int sv[2] = {-1, -1};
    REQUIRE(MakeSocketPair(sv));
    const int editorEnd = sv[0];
    const int hostEnd = sv[1];
    FrameReader reader;

    HostSession session(0x11, 0x22, hostEnd);
    REQUIRE(session.LoadInitial(LUDUS_FIXTURE_A_PATH));

    // Run the frame loop on a background thread; the main thread drives control.
    RunResult result = RunResult::Internal;
    HostWorker hostThread(editorEnd, [&] { result = session.RunLoop(0); });

    // Collect the ready events.
    auto startup = AwaitEvent(editorEnd, reader, "ModuleReady");
    REQUIRE(HasEvent(startup, "SessionReady"));
    REQUIRE(HasEvent(startup, "ModuleReady"));

    // Pause, then reload A -> B (migrates checkpoint). Expect all phases to Done.
    {
        Message pause;
        pause.SetString("command", protocol::CommandKindName(CommandKind::Pause));
        pause.SetHexId("request", 1);
        SendCommand(editorEnd, pause);
    }
    (void)AwaitStatus(editorEnd, reader, 1);
    {
        Message reload;
        reload.SetString("command", protocol::CommandKindName(CommandKind::Reload));
        reload.SetHexId("request", 2);
        reload.SetString("module_path", LUDUS_FIXTURE_B_PATH);
        reload.SetHexId("generation", 2);
        SendCommand(editorEnd, reload);
    }
    auto reloadEvents = AwaitStatus(editorEnd, reader, 2);
    REQUIRE(HasReloadPhase(reloadEvents, "Validate"));
    REQUIRE(HasReloadPhase(reloadEvents, "Quiesce"));
    REQUIRE(HasReloadPhase(reloadEvents, "Snapshot"));
    REQUIRE(HasReloadPhase(reloadEvents, "Stage"));
    REQUIRE(HasReloadPhase(reloadEvents, "Commit"));
    REQUIRE(HasReloadPhase(reloadEvents, "Retire"));
    REQUIRE(HasReloadPhase(reloadEvents, "Done"));

    // Stop ends the session.
    {
        Message stop;
        stop.SetString("command", protocol::CommandKindName(CommandKind::Stop));
        stop.SetHexId("request", 3);
        SendCommand(editorEnd, stop);
    }
    auto ending = AwaitEvent(editorEnd, reader, "SessionEnded");
    REQUIRE(HasEvent(ending, "SessionEnded"));

    hostThread.join();
    REQUIRE(result == RunResult::Ok);

    CloseSocket(editorEnd);
    CloseSocket(hostEnd);
}

TEST_CASE("property batches are conditional, atomic and replayable across reload", "[session][properties]")
{
    int sv[2] = {-1, -1};
    REQUIRE(MakeSocketPair(sv));
    FrameReader reader;
    HostSession session(0x11, 0x22, sv[1]);
    REQUIRE(session.LoadInitial(LUDUS_FIXTURE_A_PATH));
    RunResult result = RunResult::Internal;
    HostWorker worker(sv[0], [&] { result = session.RunLoop(0); });
    (void)AwaitEvent(sv[0], reader, "ModuleReady");
    auto command = [](std::string_view name, uint64 request) {
        Message message;
        message.SetString("command", name);
        message.SetHexId("request", request);
        return message;
    };
    auto expectStatus = [](const Array<Message>& events, uint64 request, std::string_view expected) {
        Message resultMessage;
        for (const Message& event : events)
        {
            uint64 id = 0;
            std::string status;
            if (event.GetHexId("request", id) == true && id == request && event.GetString("status", status) == true)
            {
                REQUIRE(resultMessage.FieldCount() == 0);
                CHECK(status == expected);
                resultMessage = event;
            }
        }
        REQUIRE(resultMessage.FieldCount() != 0);
        return resultMessage;
    };
    SendCommand(sv[0], command("Pause", 1));
    expectStatus(AwaitStatus(sv[0], reader, 1), 1, "Ok");
    auto read = [&](uint64 request) {
        SendCommand(sv[0], command("ReadProperties", request));
        auto events = AwaitStatus(sv[0], reader, request);
        expectStatus(events, request, "Ok");
        Array<Message> properties;
        for (const auto& event : events)
        {
            Array<Message> rows;
            uint64 id = 0;
            if (event.GetHexId("request", id) && id == request && event.GetRecords("properties", rows))
            {
                properties.AddRange(rows);
            }
        }
        REQUIRE(properties.GetSize() == 3);
        return properties;
    };
    const auto before = read(2);
    uint64 revision = 0;
    REQUIRE(before[0].GetHexId("revision", revision));
    Message speed;
    speed.SetHexId("object", 0x1001);
    speed.SetHexId("property", 0x2001);
    speed.SetHexId("revision", revision);
    speed.SetUint("kind", 2);
    speed.SetUint("bits", 0x40000000); // Exactly 2.0f.
    Message label;
    label.SetHexId("object", 0x1001);
    label.SetHexId("property", 0x2003);
    label.SetHexId("revision", revision);
    label.SetUint("kind", 4);
    label.SetString("value", "edited é");
    auto batch = [&](uint64 request, const Array<Message>& edits) {
        auto message = command("ApplyEdits", request);
        message.SetUint("schema_epoch", 0);
        message.SetUint("schema_version", 1);
        message.SetRecords("edits", edits);
        return message;
    };
    Message bad = label;
    bad.SetString("value", std::string(32, 'x')); // Module-specific 31-byte bound.
    SendCommand(sv[0], batch(3, {speed, bad}));
    expectStatus(AwaitStatus(sv[0], reader, 3), 3, "InvalidRequest");
    auto unchanged = read(4);
    for (usize i = 0; i < before.GetSize(); ++i)
    {
        CHECK(unchanged[i].Serialize() == before[i].Serialize());
    }
    auto edit = batch(5, {speed, label});
    SendCommand(sv[0], edit);
    const Message acceptedEdit = expectStatus(AwaitStatus(sv[0], reader, 5), 5, "Ok");
    const auto after = read(6);
    uint64 bits = 0;
    uint64 editedRevision = 0;
    REQUIRE(after[0].GetUint("bits", bits));
    CHECK(bits == 0x40000000);
    REQUIRE(after[0].GetHexId("revision", editedRevision));
    CHECK(editedRevision == revision + 1);
    SendCommand(sv[0], edit); // Lost reply retry must not advance revision twice.
    CHECK(expectStatus(AwaitStatus(sv[0], reader, 5), 5, "Ok").Serialize() == acceptedEdit.Serialize());
    const auto retry = read(7);
    REQUIRE(retry[0].GetHexId("revision", editedRevision));
    CHECK(editedRevision == revision + 1);
    SendCommand(sv[0], batch(8, {speed}));
    expectStatus(AwaitStatus(sv[0], reader, 8), 8, "StaleRevision");
    Message nonfinite = speed;
    nonfinite.SetHexId("revision", editedRevision);
    nonfinite.SetUint("bits", 0x7FC00000);
    SendCommand(sv[0], batch(9, {nonfinite}));
    expectStatus(AwaitStatus(sv[0], reader, 9), 9, "InvalidRequest");
    // Truncating this payload to uint32 would turn it into finite zero; reject it before conversion.
    constexpr uint64 OVERSIZED_REQUEST = 10;
    constexpr uint64 OVERSIZED_FLOAT_BITS = 0x100000000ULL;
    Message oversized = nonfinite;
    oversized.SetUint("bits", OVERSIZED_FLOAT_BITS);
    SendCommand(sv[0], batch(OVERSIZED_REQUEST, {oversized}));
    expectStatus(AwaitStatus(sv[0], reader, OVERSIZED_REQUEST), OVERSIZED_REQUEST, "InvalidRequest");
    Message reload = command("Reload", 11);
    reload.SetString("module_path", LUDUS_FIXTURE_B_PATH);
    reload.SetHexId("generation", 2);
    SendCommand(sv[0], reload);
    expectStatus(AwaitStatus(sv[0], reader, 11), 11, "Ok");
    const Array<Message> acceptedProperties = read(12);
    Message staleSchema = batch(13, {speed});
    SendCommand(sv[0], staleSchema);
    expectStatus(AwaitStatus(sv[0], reader, 13), 13, "SchemaChanged");
    Message oldGeneration = command("Pause", 14);
    oldGeneration.SetHexId("expected_generation", 1);
    SendCommand(sv[0], oldGeneration);
    expectStatus(AwaitStatus(sv[0], reader, 14), 14, "SchemaChanged");
    Message unknownField = command("Resume", 15);
    unknownField.SetHexId("expected_generation", 1); // Field admission precedes the generation check.
    unknownField.SetUint("surprise", 1);
    SendCommand(sv[0], unknownField);
    expectStatus(AwaitStatus(sv[0], reader, 15), 15, "InvalidRequest");
    SendCommand(sv[0], command("resume", 16)); // Wire names are case-sensitive.
    const Message rejection = expectStatus(AwaitStatus(sv[0], reader, 16), 16, "InvalidRequest");
    uint64 acceptedGeneration = 0;
    REQUIRE(rejection.GetHexId("generation", acceptedGeneration));
    CHECK(acceptedGeneration == 2);
    const Array<Message> propertiesAfterRejection = read(17);
    for (usize i = 0; i < acceptedProperties.GetSize(); ++i)
    {
        CHECK(propertiesAfterRejection[i].Serialize() == acceptedProperties[i].Serialize());
    }
    Message status = command("Status", 18);
    status.SetHexId("reconcile", 5);
    SendCommand(sv[0], status);
    Array<Message> events = AwaitStatus(sv[0], reader, 18);
    bool reconciled = false;
    for (const auto& event : events)
    {
        std::string outcome;
        if (event.GetString("reconciled_status", outcome))
        {
            CHECK(outcome == "Ok");
            reconciled = true;
        }
    }
    CHECK(reconciled);
    SendCommand(sv[0], command("Stop", 19));
    (void)AwaitEvent(sv[0], reader, "SessionEnded");
    worker.join();
    CHECK(result == RunResult::Ok);
    CloseSocket(sv[0]);
    CloseSocket(sv[1]);
}

namespace
{
// Pull a uint field out of the newest Status CommandResult in a drained batch.
bool LatestStatusUint(const Array<Message>& events, const char* field, ludus::foundation::uint64& out)
{
    bool found = false;
    for (const Message& m : events)
    {
        std::string e;
        ludus::foundation::uint64 v = 0;
        if (m.GetString("event", e) && e == "CommandResult" && m.GetUint(field, v))
        {
            out = v;
            found = true;
        }
    }
    return found;
}
} // namespace

TEST_CASE("pause then step advances exactly one simulation tick (no catch-up)", "[session][pause]")
{
    int sv[2] = {-1, -1};
    REQUIRE(MakeSocketPair(sv));
    const int editorEnd = sv[0];
    const int hostEnd = sv[1];
    FrameReader reader;

    HostSession session(0x11, 0x22, hostEnd);
    REQUIRE(session.LoadInitial(LUDUS_FIXTURE_A_PATH));
    RunResult result = RunResult::Internal;
    HostWorker hostThread(editorEnd, [&] { result = session.RunLoop(0); });
    (void)AwaitEvent(editorEnd, reader, "ModuleReady");

    // Pause.
    {
        Message pause;
        pause.SetString("command", protocol::CommandKindName(CommandKind::Pause));
        pause.SetHexId("request", 1);
        SendCommand(editorEnd, pause);
    }
    (void)AwaitStatus(editorEnd, reader, 1);

    // Status: record sim ticks while paused.
    {
        Message status;
        status.SetString("command", protocol::CommandKindName(CommandKind::Status));
        status.SetHexId("request", 2);
        SendCommand(editorEnd, status);
    }
    auto s1 = AwaitStatus(editorEnd, reader, 2);
    ludus::foundation::uint64 ticksPaused = 0;
    REQUIRE(LatestStatusUint(s1, "sim_ticks", ticksPaused));

    // Let the loop spin while paused; ticks must NOT advance (no catch-up).
    (void)DrainEvents(editorEnd, reader, 60);
    {
        Message status;
        status.SetString("command", protocol::CommandKindName(CommandKind::Status));
        status.SetHexId("request", 3);
        SendCommand(editorEnd, status);
    }
    auto s2 = AwaitStatus(editorEnd, reader, 3);
    ludus::foundation::uint64 ticksStillPaused = 0;
    REQUIRE(LatestStatusUint(s2, "sim_ticks", ticksStillPaused));
    REQUIRE(ticksStillPaused == ticksPaused);

    // One Step: exactly one additional simulation tick.
    {
        Message step;
        step.SetString("command", protocol::CommandKindName(CommandKind::Step));
        step.SetHexId("request", 4);
        SendCommand(editorEnd, step);
    }
    (void)AwaitStatus(editorEnd, reader, 4);
    {
        Message status;
        status.SetString("command", protocol::CommandKindName(CommandKind::Status));
        status.SetHexId("request", 5);
        SendCommand(editorEnd, status);
    }
    auto s3 = AwaitStatus(editorEnd, reader, 5);
    ludus::foundation::uint64 ticksAfterStep = 0;
    REQUIRE(LatestStatusUint(s3, "sim_ticks", ticksAfterStep));
    REQUIRE(ticksAfterStep == ticksPaused + 1);

    {
        Message stop;
        stop.SetString("command", protocol::CommandKindName(CommandKind::Stop));
        stop.SetHexId("request", 6);
        SendCommand(editorEnd, stop);
    }
    (void)AwaitEvent(editorEnd, reader, "SessionEnded");
    hostThread.join();
    REQUIRE(result == RunResult::Ok);
    CloseSocket(editorEnd);
    CloseSocket(hostEnd);
}

namespace
{
class ReloadWireSockets final
{
public:
    ReloadWireSockets()
    {
        REQUIRE(MakeSocketPair(mSockets));
    }
    ~ReloadWireSockets()
    {
        CloseSocket(Editor());
        CloseSocket(Host());
    }
    [[nodiscard]] LUDUS_INLINE int32 Editor() const noexcept
    {
        return mSockets[0];
    }
    [[nodiscard]] LUDUS_INLINE int32 Host() const noexcept
    {
        return mSockets[1];
    }

private:
    int32 mSockets[2] = {-1, -1};
};

[[nodiscard]] const Message& FindReply(const Array<Message>& events, uint64 request)
{
    for (const Message& event : events)
    {
        uint64 eventRequest = 0;
        std::string eventName;
        if (event.GetString("event", eventName) == true && eventName == "CommandResult" &&
            event.GetHexId("request", eventRequest) == true && eventRequest == request)
        {
            return event;
        }
    }
    FAIL("missing CommandResult for request " << request);
    LUDUS_UNREACHABLE();
}

class ReloadWireSession final
{
public:
    explicit ReloadWireSession(std::string_view module, bool shouldStartPaused = true)
        : mWorker(start(module, shouldStartPaused), [this] { mResult = mSession.RunLoop(0); })
    {
        if (shouldStartPaused == true)
        {
            REQUIRE(HasStatus(AwaitStatus(mSockets.Editor(), mReader, 1), 1, "Ok"));
        }
    }

    [[nodiscard]] Array<Message> Exchange(const char* name, Message command = {}, const char* expectedStatus = "Ok")
    {
        const uint64 request = mNextRequest++;
        command.SetString("command", name);
        command.SetHexId("request", request);
        SendCommand(mSockets.Editor(), command);
        Array<Message> events = AwaitStatus(mSockets.Editor(), mReader, request);
        REQUIRE(HasStatus(events, request, expectedStatus));
        return events;
    }

    [[nodiscard]] Message GetStatus()
    {
        const uint64 request = mNextRequest;
        const Array<Message> events = Exchange("Status");
        return FindReply(events, request);
    }

    [[nodiscard]] Message ReadProperty(uint64 property)
    {
        const uint64 request = mNextRequest;
        const Array<Message> events = Exchange("ReadProperties");
        for (const Message& event : events)
        {
            uint64 eventRequest = 0;
            Array<Message> rows;
            if (event.GetHexId("request", eventRequest) == false || eventRequest != request ||
                event.GetRecords("properties", rows) == false)
            {
                continue;
            }
            for (const Message& row : rows)
            {
                uint64 rowProperty = 0;
                if (row.GetHexId("property", rowProperty) == true && rowProperty == property)
                {
                    return row;
                }
            }
        }
        FAIL("missing fixture property " << property);
        LUDUS_UNREACHABLE();
    }

    void ApplyEdit(Message edit, uint64 schemaEpoch)
    {
        Message command;
        command.SetUint("schema_epoch", schemaEpoch);
        command.SetUint("schema_version", 1);
        command.SetRecords("edits", {&edit, 1});
        (void)Exchange("ApplyEdits", command);
    }

    [[nodiscard]] Array<Message> Reload(std::string_view module, uint64 generation, const char* status = "Ok")
    {
        Message command;
        command.SetString("module_path", module);
        command.SetHexId("generation", generation);
        return Exchange("Reload", command, status);
    }

    void Stop()
    {
        Message stop;
        stop.SetString("command", "Stop");
        stop.SetHexId("request", mNextRequest);
        SendCommand(mSockets.Editor(), stop);
        (void)AwaitEvent(mSockets.Editor(), mReader, "SessionEnded");
        mWorker.join();
        CHECK(mResult == RunResult::Ok);
    }

private:
    [[nodiscard]] int32 start(std::string_view module, bool shouldStartPaused)
    {
        REQUIRE(mSession.LoadInitial(module));
        (void)AwaitEvent(mSockets.Editor(), mReader, "ModuleReady");
        if (shouldStartPaused == true)
        {
            // The first command is queued before the host can advance a simulation tick.
            Message pause;
            pause.SetString("command", "Pause");
            pause.SetHexId("request", mNextRequest++);
            SendCommand(mSockets.Editor(), pause);
        }
        else
        {
            // Let the worker fixture acquire its lease before sending the reload command.
            mSession.AdvanceOneFrame();
        }
        return mSockets.Editor();
    }

    ReloadWireSockets mSockets;
    HostSession mSession{1, 1, mSockets.Host()};
    FrameReader mReader;
    uint64 mNextRequest = 1;
    RunResult mResult = RunResult::Internal;
    HostWorker mWorker;
};

constexpr uint64 FIXTURE_OBJECT = 0x1001;
constexpr uint64 SPEED_PROPERTY = 0x2001;
constexpr uint64 BOUNCES_PROPERTY = 0x2002;
constexpr uint64 LABEL_PROPERTY = 0x2003;
constexpr uint64 ENERGY_PROPERTY = 0x2004;

[[nodiscard]] uint64 ReadUint(const Message& message, const char* field)
{
    uint64 value = 0;
    REQUIRE(message.GetUint(field, value));
    return value;
}

[[nodiscard]] uint64 ReadHexId(const Message& message, const char* field)
{
    uint64 value = 0;
    REQUIRE(message.GetHexId(field, value));
    return value;
}

void EditFixtureSpeed(ReloadWireSession& inoutSession, uint64 speedBits)
{
    const Message currentSpeed = inoutSession.ReadProperty(SPEED_PROPERTY);
    Message edit;
    edit.SetHexId("object", FIXTURE_OBJECT);
    edit.SetHexId("property", SPEED_PROPERTY);
    edit.SetHexId("revision", ReadHexId(currentSpeed, "revision"));
    edit.SetUint("kind", static_cast<uint64>(ludus::runtime::game_api::PropertyKind::Float32));
    edit.SetUint("bits", speedBits);
    inoutSession.ApplyEdit(edit, 0);
}

void CheckReloadPhases(const Array<Message>& events, std::initializer_list<std::string_view> phases)
{
    REQUIRE(phases.size() != 0);
    const std::string_view* nextPhase = phases.begin();
    for (const Message& event : events)
    {
        std::string phase;
        if (event.GetString("phase", phase) == true)
        {
            REQUIRE(nextPhase != phases.end());
            CHECK(phase == *nextPhase);
            ++nextPhase;
        }
    }
    CHECK(nextPhase == phases.end());
}

void CheckReloadPublished(const Array<Message>& events, uint64 oldGeneration, uint64 newGeneration)
{
    CheckReloadPhases(events, {"Validate", "Quiesce", "Snapshot", "Stage", "Commit", "Retire", "Done"});
    for (const Message& event : events)
    {
        std::string phase;
        if (event.GetString("phase", phase) == true)
        {
            const bool hasPublished = phase == "Retire" || phase == "Done";
            CHECK(ReadHexId(event, "generation") == (hasPublished == true ? newGeneration : oldGeneration));
        }
    }
}

void CheckPausedGeneration(const Message& status, uint64 generation, uint64 ticks)
{
    CHECK(ReadHexId(status, "generation") == generation);
    CHECK(ReadUint(status, "sim_ticks") == ticks);
    std::string state;
    REQUIRE(status.GetString("state", state));
    CHECK(state == "Paused");
}
} // namespace

TEST_CASE("the pre-refactor checkpoint restores through reload and tampering fails at snapshot", "[session][reload]")
{
    using ludus::foundation::int32;
    using ludus::foundation::uint8;
    using ludus::runtime::game_api::PropertyValue;
    using ludus::tests::GAME_CHECKPOINT_BODY;
    using ludus::tests::GAME_CHECKPOINT_BOUNCES;
    using ludus::tests::GAME_CHECKPOINT_TICKS;

    ReloadWireSockets sockets;
    FrameReader reader;
    HostSession session(1, 1, sockets.Host());
    REQUIRE(session.LoadInitial(LUDUS_FIXTURE_A_PATH));
    (void)AwaitEvent(sockets.Editor(), reader, "ModuleReady");
    for (uint64 tick = 0; tick < GAME_CHECKPOINT_TICKS; ++tick)
    {
        session.AdvanceOneFrame();
    }

    constexpr usize BODY_SIZE = sizeof(GAME_CHECKPOINT_BODY);
    std::array<uint8, BODY_SIZE> body = {};
    REQUIRE(session.CaptureCheckpoint(body.data(), body.size()) == body.size());
    CHECK(std::memcmp(body.data(), GAME_CHECKPOINT_BODY, body.size()) == 0);

    REQUIRE(SetFixtureFailure("checkpoint-digest"));
    const usize tamperedSize = session.CaptureCheckpoint(body.data(), body.size());
    const protocol::CommandStatus rejected = session.ReloadTo(LUDUS_FIXTURE_B_PATH, 2);
    REQUIRE(SetFixtureFailure(nullptr));
    REQUIRE(tamperedSize == body.size());
    body.back() ^= 1;
    CHECK(std::memcmp(body.data(), GAME_CHECKPOINT_BODY, body.size()) == 0);
    REQUIRE(rejected == protocol::CommandStatus::ReloadRejected);
    CheckReloadPhases(AwaitEvents(sockets.Editor(),
                                  reader,
                                  [](const Array<Message>& events) { return HasReloadPhase(events, "Rejected"); }),
                      {"Validate", "Quiesce", "Snapshot", "Rejected"});
    CHECK(session.ActiveGeneration() == 1);
    CHECK(session.State() == PlayState::Running);
    REQUIRE(session.CaptureCheckpoint(body.data(), body.size()) == body.size());
    CHECK(std::memcmp(body.data(), GAME_CHECKPOINT_BODY, body.size()) == 0);

    REQUIRE(session.ReloadTo(LUDUS_FIXTURE_B_PATH, 2) == protocol::CommandStatus::Ok);
    CheckReloadPublished(AwaitEvents(sockets.Editor(),
                                     reader,
                                     [](const Array<Message>& events) { return HasReloadPhase(events, "Done"); }),
                         1,
                         2);
    CHECK(session.ActiveGeneration() == 2);

    constexpr usize FIXTURE_PROPERTY_CAPACITY = 4;
    std::array<PropertyValue, FIXTURE_PROPERTY_CAPACITY> properties = {};
    const usize bytes = session.ReadActiveProperties(reinterpret_cast<uint8*>(properties.data()), sizeof(properties));
    REQUIRE(bytes > 0);
    REQUIRE(bytes <= sizeof(properties));
    REQUIRE(bytes % sizeof(PropertyValue) == 0);
    for (usize index = 0; index < bytes / sizeof(PropertyValue); ++index)
    {
        if (properties[index].PropertyId == BOUNCES_PROPERTY)
        {
            int32 bounces = 0;
            std::memcpy(&bounces, &properties[index].IntOrEnum, sizeof(bounces));
            CHECK(bounces == GAME_CHECKPOINT_BOUNCES);
            return;
        }
    }
    FAIL("missing restored Bounces property");
}

TEST_CASE("paused reload recovers, accepts ABI 1.0, and preserves migrated state on the next load", "[session][reload]")
{
    ReloadWireSession session(LUDUS_FIXTURE_A_PATH);
    const Array<Message> rejected = session.Reload(LUDUS_FIXTURE_BADID_PATH, 2, "IncompatibleModule");
    CheckReloadPhases(rejected, {"Validate", "Rejected"});
    CheckPausedGeneration(session.GetStatus(), 1, 0);
    (void)session.Exchange("Step");
    CheckPausedGeneration(session.GetStatus(), 1, 1);

    constexpr uint64 SPEED_TEN_BITS = 0x41200000;
    EditFixtureSpeed(session, SPEED_TEN_BITS);
    const Message editedSpeed = session.ReadProperty(SPEED_PROPERTY);
    CHECK(ReadUint(editedSpeed, "bits") == SPEED_TEN_BITS);

    CheckReloadPublished(session.Reload(LUDUS_FIXTURE_LEGACY_PATH, 2), 1, 2);
    const Message legacy = session.GetStatus();
    CheckPausedGeneration(legacy, 2, 1);
    CHECK(session.ReadProperty(SPEED_PROPERTY).Serialize() == editedSpeed.Serialize());
    CHECK(ReadUint(session.ReadProperty(ENERGY_PROPERTY), "bits") == 0);
    const uint64 capabilities = ReadUint(legacy, "capabilities");
    CHECK((capabilities & static_cast<uint64>(ludus::runtime::game_api::Capability::ScriptDebug)) == 0);

    // Twelve 1/60-second updates at speed 10 produce one bounce, which adds 0.1 to Energy.
    constexpr uint64 ADDED_TICKS = 12;
    for (uint64 index = 0; index < ADDED_TICKS; ++index)
    {
        (void)session.Exchange("Step");
    }
    const Message priorEnergy = session.ReadProperty(ENERGY_PROPERTY);
    constexpr uint64 ENERGY_ONE_BOUNCE_BITS = 0x3DCCCCCD;
    CHECK(ReadUint(priorEnergy, "bits") == ENERGY_ONE_BOUNCE_BITS);
    const Message priorSpeed = session.ReadProperty(SPEED_PROPERTY);

    CheckReloadPublished(session.Reload(LUDUS_FIXTURE_NEXT_PATH, 3), 2, 3);
    CheckPausedGeneration(session.GetStatus(), 3, 1 + ADDED_TICKS);
    CHECK(session.ReadProperty(ENERGY_PROPERTY).Serialize() == priorEnergy.Serialize());
    CHECK(session.ReadProperty(SPEED_PROPERTY).Serialize() == priorSpeed.Serialize());
    (void)session.Exchange("Step");
    CheckPausedGeneration(session.GetStatus(), 3, 2 + ADDED_TICKS);
    CHECK(ReadUint(session.ReadProperty(ENERGY_PROPERTY), "bits") == ENERGY_ONE_BOUNCE_BITS);
    session.Stop();
}

TEST_CASE("held worker lease rejects reload before checkpoint and allows a fresh request", "[session][reload]")
{
    ReloadWireSession session(LUDUS_FIXTURE_WORKER_PATH, false);
    const Message initial = session.GetStatus();
    REQUIRE(ReadUint(initial, "work_leases") == 1);
    const timing::Timestamp began = timing::Now();
    const Array<Message> rejected = session.Reload(LUDUS_FIXTURE_B_PATH, 2, "Busy");
    timing::Duration rejectionTime;
    REQUIRE(timing::TryElapsed(began, timing::Now(), rejectionTime) == timing::TimeStatus::Ok);
    CheckReloadPhases(rejected, {"Validate", "Quiesce", "Rejected"});
    const Message stillActive = session.GetStatus();
    CHECK(ReadHexId(stillActive, "generation") == 1);
    CHECK(ReadUint(stillActive, "work_leases") == 1);
    CHECK(ReadUint(stillActive, "sim_ticks") > ReadUint(initial, "sim_ticks"));

    const Message label = session.ReadProperty(LABEL_PROPERTY);
    Message release;
    release.SetHexId("object", FIXTURE_OBJECT);
    release.SetHexId("property", LABEL_PROPERTY);
    release.SetHexId("revision", ReadHexId(label, "revision"));
    release.SetUint("kind", static_cast<uint64>(ludus::runtime::game_api::PropertyKind::String));
    release.SetString("value", "release-worker");
    const timing::Timestamp released = timing::Now();
    session.ApplyEdit(release, 0);
    REQUIRE(ReadUint(session.GetStatus(), "work_leases") == 0);
    CheckReloadPublished(session.Reload(LUDUS_FIXTURE_B_PATH, 2), 1, 2);
    timing::Duration readyTime;
    REQUIRE(timing::TryElapsed(released, timing::Now(), readyTime) == timing::TimeStatus::Ok);
    INFO("request to Busy (ns): " << rejectionTime.Nanoseconds);
    INFO("release to ready (ns): " << readyTime.Nanoseconds);
    CHECK(ReadHexId(session.GetStatus(), "generation") == 2);
    session.Stop();
}

TEST_CASE("a late candidate rejection preserves the next paused tick and observable values", "[session][reload]")
{
    constexpr uint64 TICKS_BEFORE_BOUNCE = 12;
    const auto prepareNextBounce = [](ReloadWireSession& inoutSession) {
        // At speed eight, each of the first twelve ticks moves 0.08. The next tick must bounce.
        constexpr uint64 SPEED_EIGHT_BITS = 0x41000000;
        EditFixtureSpeed(inoutSession, SPEED_EIGHT_BITS);
        for (uint64 tick = 0; tick < TICKS_BEFORE_BOUNCE; ++tick)
        {
            (void)inoutSession.Exchange("Step");
        }
        const Message before = inoutSession.ReadProperty(BOUNCES_PROPERTY);
        ludus::foundation::int64 bounces = 0;
        REQUIRE(before.GetInt("value", bounces));
        CHECK(bounces == 0);
    };
    Message expectedBounces;
    Message expectedSpeed;
    {
        ReloadWireSession control(LUDUS_FIXTURE_A_PATH);
        prepareNextBounce(control);
        (void)control.Exchange("Step");
        CheckPausedGeneration(control.GetStatus(), 1, TICKS_BEFORE_BOUNCE + 1);
        expectedBounces = control.ReadProperty(BOUNCES_PROPERTY);
        ludus::foundation::int64 bounces = 0;
        REQUIRE(expectedBounces.GetInt("value", bounces));
        CHECK(bounces == 1);
        expectedSpeed = control.ReadProperty(SPEED_PROPERTY);
        control.Stop();
    }

    ReloadWireSession session(LUDUS_FIXTURE_A_PATH);
    prepareNextBounce(session);
    const Message before = session.GetStatus();
    const Message initialSpeed = session.ReadProperty(SPEED_PROPERTY);
    const Array<Message> rejected = session.Reload(LUDUS_FIXTURE_REJECTED_PATH, 2, "ReloadRejected");
    CheckReloadPhases(rejected, {"Validate", "Quiesce", "Snapshot", "Stage", "Rejected"});
    const Message afterRejection = session.GetStatus();
    CheckPausedGeneration(afterRejection, 1, TICKS_BEFORE_BOUNCE);
    CHECK(ReadUint(afterRejection, "host_allocations") == ReadUint(before, "host_allocations"));
    CHECK(session.ReadProperty(SPEED_PROPERTY).Serialize() == initialSpeed.Serialize());
    (void)session.Exchange("Step");
    CheckPausedGeneration(session.GetStatus(), 1, TICKS_BEFORE_BOUNCE + 1);
    CHECK(session.ReadProperty(BOUNCES_PROPERTY).Serialize() == expectedBounces.Serialize());
    CHECK(session.ReadProperty(SPEED_PROPERTY).Serialize() == expectedSpeed.Serialize());
    session.Stop();
}

TEST_CASE("fast-forward runs fixed tick batches and paused Step stays singular", "[session][fast-forward]")
{
    int sockets[2] = {-1, -1};
    REQUIRE(MakeSocketPair(sockets));
    const int editorEnd = sockets[0];
    HostSession session(1, 1, sockets[1]);
    REQUIRE(session.LoadInitial(LUDUS_FIXTURE_A_PATH));
    HostWorker worker(editorEnd, [&] { (void)session.RunLoop(0); });
    FrameReader reader;
    const Array<Message> startup = AwaitEvent(editorEnd, reader, "ModuleReady");
    uint64 multiplier = 0;
    for (const Message& event : startup)
    {
        if (event.GetUint("fast_forward_multiplier", multiplier) == true)
        {
            break;
        }
    }
    REQUIRE(multiplier == HOST_FAST_FORWARD_TICKS_PER_FRAME);

    uint64 nextRequest = 1;
    const auto send = [&](CommandKind kind, Message command = {}) {
        const uint64 request = nextRequest++;
        command.SetString("command", protocol::CommandKindName(kind));
        command.SetHexId("request", request);
        SendCommand(editorEnd, command);
        Array<Message> events = AwaitStatus(editorEnd, reader, request);
        REQUIRE(HasStatus(events, request, "Ok"));
        return events;
    };
    const auto readTiming = [&]() {
        const Array<Message> events = send(CommandKind::Status);
        for (const Message& event : events)
        {
            Array<Message> records;
            if (event.GetRecords(TIMING_RECORD_KEY, records) == true)
            {
                TimingReport report;
                REQUIRE(records.GetSize() == 1);
                REQUIRE(ReadTimingRecord(records[0], report));
                return report;
            }
        }
        FAIL("Expected a timing record in Status");
        return TimingReport{};
    };

    Message speed;
    speed.SetBool("fast_forward", true);
    const Array<Message> enabled = send(CommandKind::SetFastForward, speed);
    bool isFastForwarding = false;
    for (const Message& event : enabled)
    {
        if (event.GetBool("fast_forward", isFastForwarding) == true)
        {
            break;
        }
    }
    REQUIRE(isFastForwarding == true);
    const TimingReport first = readTiming();
    const TimingReport second = readTiming();
    REQUIRE(second.Frames > first.Frames);
    CHECK(second.SimulationTicks - first.SimulationTicks == multiplier * (second.Frames - first.Frames));

    (void)send(CommandKind::Pause);
    const TimingReport paused = readTiming();
    const TimingReport stillPaused = readTiming();
    CHECK(stillPaused.SimulationTicks == paused.SimulationTicks);
    (void)send(CommandKind::Step);
    CHECK(readTiming().SimulationTicks == paused.SimulationTicks + 1);

    speed.SetBool("fast_forward", false);
    (void)send(CommandKind::SetFastForward, speed);
    (void)send(CommandKind::Resume);
    const TimingReport normalFirst = readTiming();
    const TimingReport normalSecond = readTiming();
    REQUIRE(normalSecond.Frames > normalFirst.Frames);
    CHECK(normalSecond.SimulationTicks - normalFirst.SimulationTicks == normalSecond.Frames - normalFirst.Frames);

    Message stop;
    stop.SetString("command", protocol::CommandKindName(CommandKind::Stop));
    stop.SetHexId("request", nextRequest);
    SendCommand(editorEnd, stop);
    const Array<Message> ended = AwaitEvent(editorEnd, reader, "SessionEnded");
    CHECK(HasStatus(ended, nextRequest, "Ok"));
    worker.join();
    CloseSocket(editorEnd);
    CloseSocket(sockets[1]);
}

TEST_CASE("duplicate Step is applied once and acknowledged IDs are never replayed", "[session][protocol]")
{
    int sv[2] = {-1, -1};
    REQUIRE(MakeSocketPair(sv));
    const int editorEnd = sv[0];
    HostSession session(1, 1, sv[1]);
    REQUIRE(session.LoadInitial(LUDUS_FIXTURE_A_PATH));
    HostWorker worker(editorEnd, [&] { (void)session.RunLoop(0); });
    FrameReader reader;
    (void)AwaitEvent(editorEnd, reader, "ModuleReady");
    Message pause;
    pause.SetString("command", "Pause");
    pause.SetHexId("request", 1);
    SendCommand(editorEnd, pause);
    (void)AwaitStatus(editorEnd, reader, 1);
    Message status;
    status.SetString("command", "Status");
    status.SetHexId("request", 2);
    SendCommand(editorEnd, status);
    auto before = AwaitStatus(editorEnd, reader, 2);
    uint64 ticks = 0;
    REQUIRE(LatestStatusUint(before, "sim_ticks", ticks));
    Message step;
    step.SetString("command", "Step");
    step.SetHexId("request", 3);
    SendCommand(editorEnd, step);
    SendCommand(editorEnd, step);
    (void)AwaitStatus(editorEnd, reader, 3);
    status.SetHexId("request", 4);
    SendCommand(editorEnd, status);
    auto after = AwaitStatus(editorEnd, reader, 4);
    uint64 advanced = 0;
    REQUIRE(LatestStatusUint(after, "sim_ticks", advanced));
    REQUIRE(advanced == ticks + 1);
    Message mismatch = step;
    mismatch.SetString("command", "Resume");
    SendCommand(editorEnd, mismatch);
    REQUIRE(HasStatus(AwaitStatus(editorEnd, reader, 3), 3, "InvalidRequest"));
    Message ack;
    ack.SetString("command", "Ack");
    ack.SetHexId("request", 5);
    ack.SetHexId("acknowledge", 3);
    SendCommand(editorEnd, ack);
    (void)AwaitStatus(editorEnd, reader, 5);
    SendCommand(editorEnd, step);
    REQUIRE(HasStatus(AwaitStatus(editorEnd, reader, 3), 3, "InvalidRequest"));
    Message stop;
    stop.SetString("command", "Stop");
    stop.SetHexId("request", 6);
    SendCommand(editorEnd, stop);
    (void)AwaitEvent(editorEnd, reader, "SessionEnded");
    worker.join();
    CloseSocket(editorEnd);
    CloseSocket(sv[1]);
}

TEST_CASE("a full retained-result store replays known Steps and admits refused requests after Ack",
          "[session][protocol]")
{
    int32 sockets[2] = {-1, -1};
    REQUIRE(MakeSocketPair(sockets));
    const int32 editor = sockets[0];
    HostSession session(1, 1, sockets[1]);
    REQUIRE(session.LoadInitial(LUDUS_FIXTURE_A_PATH));
    HostWorker worker(editor, [&session] { (void)session.RunLoop(0); });
    FrameReader reader;
    (void)AwaitEvent(editor, reader, "ModuleReady");

    uint64 nextRequest = 1;
    auto exchange = [&](const char* commandName, uint64 request, const char* expected, uint64 acknowledged = 0) {
        Message command;
        command.SetString("command", commandName);
        command.SetHexId("request", request);
        if (acknowledged != 0)
        {
            command.SetHexId("acknowledge", acknowledged);
        }
        SendCommand(editor, command);
        const Array<Message> events = AwaitStatus(editor, reader, request);
        for (const Message& event : events)
        {
            uint64 replied = 0;
            std::string status;
            if (event.GetHexId("request", replied) == true && replied == request &&
                event.GetString("status", status) == true)
            {
                CHECK(status == expected);
                return event;
            }
        }
        FAIL("missing reply for request " << request);
        LUDUS_UNREACHABLE();
    };
    auto checkStatus = [&](uint64 expectedTicks, uint64 expectedRetained) {
        const Message status = exchange("Status", nextRequest++, "Ok");
        uint64 ticks = 0;
        REQUIRE(status.GetUint("sim_ticks", ticks));
        CHECK(ticks == expectedTicks);
        uint64 retained = 0;
        REQUIRE(status.GetUint("retained_results", retained));
        CHECK(retained == expectedRetained);
    };

    const uint64 pause = nextRequest++;
    (void)exchange("Pause", pause, "Ok");
    (void)exchange("Ack", nextRequest++, "Ok", pause);
    const Message before = exchange("Status", nextRequest++, "Ok");
    uint64 initialTicks = 0;
    REQUIRE(before.GetUint("sim_ticks", initialTicks));
    // Read every reply as it arrives, leaving only the retention ledger full.
    const uint64 firstStep = nextRequest++;
    const Message original = exchange("Step", firstStep, "Ok");
    for (uint64 index = 1; index < protocol::kMaxRetainedResults; ++index)
    {
        (void)exchange("Step", nextRequest++, "Ok");
    }
    const uint64 fullTicks = initialTicks + protocol::kMaxRetainedResults;
    checkStatus(fullTicks, protocol::kMaxRetainedResults);
    CHECK(exchange("Step", firstStep, "Ok").Serialize() == original.Serialize());
    checkStatus(fullTicks, protocol::kMaxRetainedResults);

    const uint64 refused = nextRequest++;
    (void)exchange("Step", refused, "Busy");
    checkStatus(fullTicks, protocol::kMaxRetainedResults);
    for (uint64 index = 0; index < protocol::kMaxRetainedResults; ++index)
    {
        (void)exchange("Ack", nextRequest++, "Ok", firstStep + index);
    }
    checkStatus(fullTicks, 0);
    const Message accepted = exchange("Step", refused, "Ok");
    checkStatus(fullTicks + 1, 1);
    CHECK(exchange("Step", refused, "Ok").Serialize() == accepted.Serialize());
    checkStatus(fullTicks + 1, 1);

    Message stop;
    stop.SetString("command", "Stop");
    stop.SetHexId("request", nextRequest);
    SendCommand(editor, stop);
    (void)AwaitEvent(editor, reader, "SessionEnded");
    worker.join();
    CloseSocket(editor);
    CloseSocket(sockets[1]);
}

TEST_CASE("Status reports runtime-computed frame timing", "[session][timing]")
{
    ludus::foundation::StaticArray<ludus::foundation::int32, 2> sockets{-1, -1};
    int32 pair[2] = {-1, -1};
    REQUIRE(MakeSocketPair(pair));
    sockets[0] = pair[0];
    sockets[1] = pair[1];
    const ludus::foundation::int32 editorEnd = sockets[0];
    HostSession session(1, 1, sockets[1]);
    REQUIRE(session.LoadInitial(LUDUS_FIXTURE_A_PATH));
    HostWorker worker(editorEnd, [&] { (void)session.RunLoop(0); });
    FrameReader reader;
    (void)AwaitEvent(editorEnd, reader, "ModuleReady");

    // Poll until the paced loop has measured a few frames; real time, so only
    // structural and policy facts are asserted, never host-dependent durations.
    constexpr ludus::foundation::uint64 MEASURED_FRAMES = 5;
    TimingReport report;
    ludus::foundation::uint64 ticks = 0;
    timing::Deadline deadline;
    REQUIRE(deadline.Arm(timing::Now(), timing::Seconds(5)) == timing::TimeStatus::Ok);
    ludus::foundation::uint64 request = 1;
    while (report.WindowFrames < MEASURED_FRAMES && deadline.IsExpired(timing::Now()) == false)
    {
        Message status;
        status.SetString("command", "Status");
        status.SetHexId("request", request);
        SendCommand(editorEnd, status);
        for (const Message& event : AwaitStatus(editorEnd, reader, request))
        {
            uint64 id = 0;
            Array<Message> records;
            if (event.GetHexId("request", id) == true && id == request &&
                event.GetRecords(TIMING_RECORD_KEY, records) == true)
            {
                REQUIRE(records.GetSize() == 1);
                REQUIRE(ReadTimingRecord(records[0], report));
                REQUIRE(event.GetUint("sim_ticks", ticks));
            }
        }
        ++request;
    }
    CHECK(report.WindowFrames >= MEASURED_FRAMES);
    CHECK(report.WindowFrames <= TIMING_WINDOW_FRAMES);
    CHECK(report.Frames >= report.WindowFrames);
    CHECK(report.Baselines == 1);
    CHECK(report.PacingIntervalNanoseconds == 16'666'667);
    CHECK(report.SimulationTicks == ticks);
    CHECK(report.WindowIntervalMinimumNanoseconds <= report.WindowIntervalMeanNanoseconds);
    CHECK(report.WindowIntervalMeanNanoseconds <= report.WindowIntervalMaximumNanoseconds);

    Message stop;
    stop.SetString("command", "Stop");
    stop.SetHexId("request", request);
    SendCommand(editorEnd, stop);
    (void)AwaitEvent(editorEnd, reader, "SessionEnded");
    worker.join();
    CloseSocket(editorEnd);
    CloseSocket(sockets[1]);
}

TEST_CASE("Stop is bounded under output backpressure without corrupting frames", "[session][backpressure]")
{
#if LUDUS_TARGET_OS != LUDUS_OS_LINUX
    SKIP("The Linux socket-buffer saturation fixture has not been ported to macOS or Windows");
#endif
    int sv[2] = {-1, -1};
    REQUIRE(MakeSocketPair(sv));
    REQUIRE(SetSendBuffer(sv[1], 1024));
    const int editorEnd = sv[0];
    HostSession session(1, 1, sv[1]);
    REQUIRE(session.LoadInitial(LUDUS_FIXTURE_A_PATH));
    RunResult result = RunResult::Internal;
    HostWorker worker(editorEnd, [&] { result = session.RunLoop(0); });
    FrameReader reader;
    (void)DrainEvents(editorEnd, reader, 50);
    for (uint64 i = 1; i <= 512; ++i)
    {
        Message status;
        status.SetString("command", "Status");
        status.SetHexId("request", i);
        SendCommand(editorEnd, status);
    }
    threading::SleepFor(timing::Milliseconds(400));
    Message stop;
    stop.SetString("command", "Stop");
    stop.SetHexId("request", 513);
    SendCommand(editorEnd, stop);
    auto ending = DrainEvents(editorEnd, reader, 1200);
    worker.join();
    CHECK_FALSE(reader.Failed());
    CHECK(HasEvent(ending, "SessionEnded"));
    CHECK(result == RunResult::Ok);
    CloseSocket(editorEnd);
    CloseSocket(sv[1]);
}
