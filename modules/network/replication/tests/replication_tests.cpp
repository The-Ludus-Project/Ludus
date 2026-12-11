#include "internal/replication_wire.hpp"
#include "internal/session.hpp"
#include "remote_latency_trace.hpp"

#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/hash/hash.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/network/core/link_simulator.h>
#include <ludus/network/replication/latency.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <set>

namespace
{
using namespace ludus::network;
using namespace ludus::network::replication;
using namespace ludus::foundation::time;
using ludus::foundation::MakeBorrowedView;
using ludus::foundation::MakeSpan;

constexpr uint16 FIRST_KIND = 40;
constexpr uint16 OBJECT_TYPE = 7;
constexpr uint16 REQUIRED_TYPE = 9;
constexpr uint8 QUANTIZED_BITS = 12;
constexpr uint8 FULL_WIDTH = 32;
constexpr uint64 ROOM_A = 1;
constexpr uint64 ROOM_B = 2;
constexpr usize PEER_COUNT = 2;
constexpr usize KIND_COUNT = static_cast<usize>(ReplicationKind::Request) + 1;
constexpr usize SERVER_PEER = 0;
constexpr usize OTHER_PEER = 1;
constexpr uint64 FIRST_EPOCH = 2;
constexpr uint32 ENDURANCE_TICKS = 1024;

constexpr StaticArray<ReplicationSchema, 2> SCHEMAS{{
    {OBJECT_TYPE, 1, 2, {{QUANTIZED_BITS, FULL_WIDTH}}},
    {REQUIRED_TYPE, 1, 1, {{QUANTIZED_BITS}}},
}};

ReplicationRegistry MakeRegistry()
{
    ReplicationRegistry registry;
    REQUIRE(registry.Initialize(FIRST_KIND, {SCHEMAS.GetData(), SCHEMAS.GetSize()}));
    return registry;
}

ReplicationState MakeState(uint32 value, uint32 secondary = 0)
{
    return ReplicationState{{value, secondary}};
}

ReplicationRelevance MakeRelevance(uint64 groups, int32 x = 0)
{
    return {groups, {{x, 0, 0}}};
}

struct Trace final
{
    usize Bytes = 0;
    StaticArray<usize, KIND_COUNT> KindCount{};
    StaticArray<usize, KIND_COUNT> KindBytes{};
    StaticArray<usize, MAX_REPLICATION_OBJECTS> StateSends{};
    StaticArray<usize, MAX_REPLICATION_OBJECTS> LifecycleSends{};
    StaticArray<usize, MAX_REPLICATION_OBJECTS> Hides{};
};

struct SimulatedLinks final
{
    LinkSimulator& Ingress;
    LinkSimulator& Egress;
};

using test::SnapshotTrace;

class TraceTransport final : public SessionTransport
{
public:
    TraceTransport(const ReplicationRegistry& registry, SimulatedLinks links) noexcept
        : mRegistry(registry), mLinks(links)
    {
    }

    TransportState Poll() noexcept override
    {
        return mIsClosed == true ? TransportState::Closed : TransportState::Authenticated;
    }

    [[nodiscard]] BorrowedView<const char> GetPeerIdentity() const noexcept override
    {
        return {"headless", sizeof("headless") - 1};
    }

    TransportResult Send(Channel, BorrowedView<const uint8> bytes) noexcept override
    {
        MessageView message;
        if (DecodeMessage(MakeSpan(bytes), message) != WireStatus::Ok)
        {
            return TransportResult::Failed;
        }
        const uint16 kind = message.Header.Kind;
        if (kind < FIRST_KIND || kind >= FIRST_KIND + KIND_COUNT)
        {
            return sendBytes(message.Header.Lane, bytes);
        }

        const ReplicationKind role = static_cast<ReplicationKind>(kind - FIRST_KIND);
        const usize roleIndex = static_cast<usize>(role);
        Update update;
        if (role <= ReplicationKind::Snapshot &&
            DecodeUpdate(mRegistry, message.Header.Lane, kind, MakeBorrowedView(message.Payload), update) == false)
        {
            return TransportResult::Failed;
        }
        if (role > ReplicationKind::Snapshot)
        {
            Feedback feedback;
            if (DecodeFeedback(mRegistry, message.Header.Lane, kind, MakeBorrowedView(message.Payload), feedback) ==
                false)
            {
                return TransportResult::Failed;
            }
        }
        const bool isKeyframeDropped =
            role == ReplicationKind::Keyframe && DropKeyframes > 0 && update.Records[0].Key.Id.Slot == DropSlot;
        const bool isSnapshotHeld = role == ReplicationKind::Snapshot && shouldHoldSnapshot == true;
        if (isKeyframeDropped == true)
        {
            --DropKeyframes;
        }
        else if (isSnapshotHeld == true)
        {
            shouldHoldSnapshot = false;
            for (usize index = 0; index < bytes.GetSize(); ++index)
            {
                Held.Bytes[index] = bytes[index];
            }
            Held.Size = bytes.GetSize();
        }
        else
        {
            const TransportResult result = sendBytes(message.Header.Lane, bytes);
            if (result != TransportResult::Ok)
            {
                return result;
            }
        }

        ++Current.KindCount[roleIndex];
        ++Total.KindCount[roleIndex];
        Current.KindBytes[roleIndex] += bytes.GetSize();
        Total.KindBytes[roleIndex] += bytes.GetSize();
        Current.Bytes += bytes.GetSize();
        Total.Bytes += bytes.GetSize();
        for (usize index = 0; index < update.Count; ++index)
        {
            const usize slot = update.Records[index].Key.Id.Slot;
            if (role == ReplicationKind::Hide)
            {
                ++Current.Hides[slot];
                ++Total.Hides[slot];
            }
            else if (role == ReplicationKind::Spawn)
            {
                ++Current.LifecycleSends[slot];
                ++Total.LifecycleSends[slot];
            }
            else
            {
                ++Current.StateSends[slot];
                ++Total.StateSends[slot];
            }
        }
        if (role == ReplicationKind::Required && update.Records[0].Key.Id.Slot == UnrelatedSlot)
        {
            UnrelatedBytes += bytes.GetSize();
        }
        return TransportResult::Ok;
    }

    TransportResult Receive(ReceivedFrame& outFrame) noexcept override
    {
        LinkStatus result = mLinks.Ingress.Receive(NowMicroseconds, outFrame.Message);
        if (result == LinkStatus::Empty && SnapshotIngressOrNull != nullptr)
        {
            result = SnapshotIngressOrNull->Receive(NowMicroseconds, outFrame.Message);
        }
        if (result == LinkStatus::Empty)
        {
            return TransportResult::Empty;
        }
        MessageView view;
        if (result != LinkStatus::Ok || DecodeMessage(outFrame.Message.GetBytes(), view) != WireStatus::Ok)
        {
            return TransportResult::Failed;
        }
        outFrame.Lane = view.Header.Lane;
        if (SnapshotTraceOrNull != nullptr && outFrame.Lane == Channel::Snapshot &&
            SnapshotTraceOrNull->ArrivalCount < SnapshotTraceOrNull->Arrivals.GetSize())
        {
            Update update;
            if (DecodeUpdate(mRegistry, outFrame.Lane, view.Header.Kind, MakeBorrowedView(view.Payload), update) ==
                true)
            {
                SnapshotTraceOrNull->Arrivals[SnapshotTraceOrNull->ArrivalCount++] = {update.Tick, NowMicroseconds};
            }
        }
        return TransportResult::Ok;
    }

    void Close() noexcept override
    {
        mIsClosed = true;
    }

    void ReleaseHeld()
    {
        REQUIRE(Held.Size != 0);
        REQUIRE(mLinks.Egress.Send(NowMicroseconds, Held.GetBytes()) == LinkStatus::Ok);
    }

    SnapshotTrace* SnapshotTraceOrNull = nullptr;
    LinkSimulator* SnapshotIngressOrNull = nullptr;
    LinkSimulator* SnapshotEgressOrNull = nullptr;
    uint64 NowMicroseconds = 0;
    uint16 DropSlot = 0;
    uint16 UnrelatedSlot = 0;
    usize DropKeyframes = 0;
    usize UnrelatedBytes = 0;
    bool shouldHoldSnapshot = false;
    OwnedMessage Held;
    Trace Current;
    Trace Total;

private:
    TransportResult sendBytes(Channel lane, BorrowedView<const uint8> bytes) noexcept
    {
        LinkSimulator& link =
            lane == Channel::Snapshot && SnapshotEgressOrNull != nullptr ? *SnapshotEgressOrNull : mLinks.Egress;
        const LinkStatus result = link.Send(NowMicroseconds, MakeSpan(bytes));
        if (result == LinkStatus::Ok || result == LinkStatus::Dropped)
        {
            return TransportResult::Ok;
        }
        return result == LinkStatus::Full ? TransportResult::WouldBlock : TransportResult::Failed;
    }

    const ReplicationRegistry& mRegistry;
    SimulatedLinks mLinks;
    bool mIsClosed = false;
};

struct ServerConnection final
{
    ReplicationServer& Server;
    usize Index;
};

bool AdmitTicket(void*, BorrowedView<const char> peer, BorrowedView<const uint8> ticket) noexcept
{
    return peer.IsEmpty() == false && ticket.GetSize() == 1 && ticket[0] == 1;
}

bool ValidateClient(void* contextOrNull, Channel lane, uint16 kind, BorrowedView<const uint8> payload) noexcept
{
    return static_cast<const ServerConnection*>(contextOrNull)->Server.ValidateFeedback(lane, kind, payload);
}

void DeliverClient(void* contextOrNull, Channel lane, uint16 kind, BorrowedView<const uint8> payload) noexcept
{
    ServerConnection& connection = *static_cast<ServerConnection*>(contextOrNull);
    connection.Server.ReceiveFeedback(connection.Index, lane, kind, payload);
}

struct ClientConnection final
{
    ReplicationClient& Replica;
    SnapshotTrace* TraceOrNull = nullptr;
    uint32 ClockTick = 0;
};

bool ValidateServer(void* contextOrNull, Channel lane, uint16 kind, BorrowedView<const uint8> payload) noexcept
{
    return static_cast<const ClientConnection*>(contextOrNull)->Replica.ValidateUpdate(lane, kind, payload);
}

void DeliverServer(void* contextOrNull, Channel lane, uint16 kind, BorrowedView<const uint8> payload) noexcept
{
    ClientConnection& connection = *static_cast<ClientConnection*>(contextOrNull);
    SnapshotTrace* traceOrNull = connection.TraceOrNull;
    ReplicationSample previous;
    if (traceOrNull != nullptr)
    {
        static_cast<void>(connection.Replica.Read(traceOrNull->Id, previous));
    }
    connection.Replica.ReceiveUpdate(lane, kind, payload);
    if (traceOrNull != nullptr && traceOrNull->ApplicationCount < traceOrNull->Applications.GetSize())
    {
        ReplicationSample sample;
        if (connection.Replica.Read(traceOrNull->Id, sample) == true && sample.Tick > previous.Tick)
        {
            traceOrNull->Applications[traceOrNull->ApplicationCount++] = {sample, connection.ClockTick};
        }
    }
}

bool QueueMessage(void* contextOrNull, Channel lane, uint16 kind, BorrowedView<const uint8> payload) noexcept
{
    const SessionSendResult result = static_cast<Session*>(contextOrNull)->Queue(lane, kind, payload);
    return result == SessionSendResult::Ok || result == SessionSendResult::ReplacedSnapshot;
}

struct ClientPeer final
{
    ClientPeer(const ReplicationRegistry& registry, ReplicationServer& inoutServer, usize index)
        : Replica(registry), Context{inoutServer, index}, Outbound(registry,
                                                                   {
                                                                       .Ingress = ToServer,
                                                                       .Egress = ToClient,
                                                                   }),
          Inbound(registry, { .Ingress = ToClient, .Egress = ToServer })
    {
        const SessionSettings settings
        {
            .ProtocolVersion = 1,
            .SchemaFingerprint = registry.GetFingerprint(),
            .ContentFingerprint = 1,
        };
        const uint8 ticket = 1;
        REQUIRE(
            Client.StartClient(settings, {}, {&ticket, 1}, {&ClientContext, nullptr, ValidateServer, DeliverServer}));
        REQUIRE(Server.StartServer(settings,
                                   {},
                                   FIRST_EPOCH + index,
                                   {&Context, AdmitTicket, ValidateClient, DeliverClient}));
        Client.Pump({});
        Server.Pump({});
        Client.Pump({});
        Server.Pump({});
        REQUIRE(Client.GetState() == SessionState::Active);
        REQUIRE(Server.GetState() == SessionState::Active);
    }

    void Step(uint32 tick, const ReplicationBudget& budget)
    {
        Outbound.Current = {};
        Inbound.Current = {};
        ClientContext.ClockTick = tick;
        Outbound.NowMicroseconds = tick;
        Inbound.NowMicroseconds = tick;
        const Timestamp now{Microseconds(tick).Nanoseconds};

        ReplicationBudget negotiated = budget;
        if (negotiated.PayloadBytes > Server.GetPayloadCapacity())
        {
            negotiated.PayloadBytes = Server.GetPayloadCapacity();
        }
        const ReplicationTraffic queued =
            Context.Server.SendTick(Context.Index, negotiated, tick, {&Server, QueueMessage});
        Server.Pump(now);
        REQUIRE(queued.Messages <= budget.Messages);
        REQUIRE(queued.Bytes <= budget.Bytes);
        Client.Pump(now);
        const ReplicationTraffic feedback = Replica.SendFeedback(tick, {&Client, QueueMessage});
        REQUIRE(feedback.Messages <= 2);
        Client.Pump(now);
        Server.Pump(now);
        REQUIRE(Server.GetState() == SessionState::Active);
        REQUIRE(Client.GetState() == SessionState::Active);
    }

    void DeliverHeldAfterTick()
    {
        Outbound.ReleaseHeld();
        Client.Pump({Microseconds(Inbound.NowMicroseconds).Nanoseconds});
    }

    void ReplayHeldAtApplicationBoundary()
    {
        MessageView message;
        REQUIRE(DecodeMessage(Outbound.Held.GetBytes(), message) == WireStatus::Ok);
        REQUIRE(Replica.ValidateUpdate(message.Header.Lane, message.Header.Kind, MakeBorrowedView(message.Payload)));
        Replica.ReceiveUpdate(message.Header.Lane, message.Header.Kind, MakeBorrowedView(message.Payload));
    }

    [[nodiscard]] ReplicationSample Read(ReplicationId id) const
    {
        ReplicationSample sample;
        REQUIRE(Replica.Read(id, sample));
        return sample;
    }

    [[nodiscard]] bool Has(ReplicationId id) const
    {
        ReplicationSample sample;
        return Replica.Read(id, sample);
    }

    LinkSimulator ToClient;
    LinkSimulator ToServer;
    ReplicationClient Replica;
    ClientConnection ClientContext{Replica};
    ServerConnection Context;
    TraceTransport Outbound;
    TraceTransport Inbound;
    Session Client{Inbound};
    Session Server{Outbound};
};

struct Fixture final
{
    Fixture()
    {
        REQUIRE(Server.StartPeer(SERVER_PEER, {}));
        REQUIRE(Server.StartPeer(OTHER_PEER, {}));
    }

    void Step(const ReplicationBudget& budget = {})
    {
        ++Tick;
        First.Step(Tick, budget);
        Second.Step(Tick, budget);
    }

    ReplicationId Spawn(uint16 type, const ReplicationRule& rule, const ReplicationRelevance& relevance, uint32 value)
    {
        ReplicationId id;
        REQUIRE(Server.Spawn(type, rule, relevance, MakeState(value), id));
        return id;
    }

    ReplicationRegistry Registry = MakeRegistry();
    ReplicationServer Server{Registry};
    ClientPeer First{Registry, Server, SERVER_PEER};
    ClientPeer Second{Registry, Server, OTHER_PEER};
    uint32 Tick = 0;
};

usize CountSelected(const ClientPeer& peer, ReplicationId id)
{
    return peer.Outbound.Current.StateSends[id.Slot] + peer.Outbound.Current.LifecycleSends[id.Slot];
}

usize ReadKindCount(const Trace& trace, ReplicationKind kind)
{
    return trace.KindCount[static_cast<usize>(kind)];
}

struct RoomResult final
{
    usize BytesOutside = 0;
    uint32 ConvergedState = 0;
};

RoomResult RunRooms(ReplicationPolicy moverPolicy)
{
    Fixture fixture;
    const ReplicationRelevance roomA = MakeRelevance(ROOM_A);
    const ReplicationRelevance roomB = MakeRelevance(ROOM_B);
    REQUIRE(fixture.Server.SetPeer(SERVER_PEER, roomA));
    REQUIRE(fixture.Server.SetPeer(OTHER_PEER, roomA));
    const ReplicationId mover = fixture.Spawn(OBJECT_TYPE, {moverPolicy}, roomA, 1);
    const ReplicationId critical = fixture.Spawn(REQUIRED_TYPE, {}, roomA, 1);
    fixture.Step();
    CHECK_FALSE(fixture.Second.Has(mover));
    fixture.Step();
    REQUIRE(fixture.Second.Read(mover).State[0] == 1);

    fixture.Second.Outbound.shouldHoldSnapshot = true;
    REQUIRE(fixture.Server.SetObject(mover, roomA, MakeState(2)));
    fixture.Step();
    REQUIRE(fixture.Second.Outbound.Held.Size > 0);
    REQUIRE(fixture.Server.SetPeer(OTHER_PEER, roomB));
    const usize startingBytes = fixture.Second.Outbound.Total.Bytes;
    constexpr uint32 FIRST_OUTSIDE_VALUE = 3;
    constexpr uint32 LAST_OUTSIDE_VALUE = 10;
    for (uint32 value = FIRST_OUTSIDE_VALUE; value <= LAST_OUTSIDE_VALUE; ++value)
    {
        REQUIRE(fixture.Server.SetObject(mover, roomA, MakeState(value)));
        REQUIRE(fixture.Server.SetObject(critical, roomA, MakeState(value)));
        fixture.Step();
        REQUIRE(fixture.Second.Read(critical).State[0] == value);
        REQUIRE(fixture.First.Read(mover).State[0] == value);
        if (moverPolicy == ReplicationPolicy::CosmeticGroups)
        {
            CHECK(CountSelected(fixture.Second, mover) == 0);
            CHECK_FALSE(fixture.Second.Has(mover));
        }
    }
    const usize outsideBytes = fixture.Second.Outbound.Total.Bytes - startingBytes;

    REQUIRE(fixture.Server.SetPeer(OTHER_PEER, roomA));
    fixture.Step();
    if (moverPolicy == ReplicationPolicy::CosmeticGroups)
    {
        CHECK_FALSE(fixture.Second.Has(mover));
    }
    fixture.Step();
    const ReplicationSample baseline = fixture.Second.Read(mover);
    REQUIRE(baseline.State[0] == LAST_OUTSIDE_VALUE);
    if (moverPolicy == ReplicationPolicy::CosmeticGroups)
    {
        CHECK(baseline.BaselineTick == fixture.Tick);
        fixture.Second.DeliverHeldAfterTick();
        fixture.Second.ReplayHeldAtApplicationBoundary();
        CHECK(fixture.Second.Read(mover).Tick == baseline.Tick);
        CHECK(fixture.Second.Read(mover).State[0] == baseline.State[0]);

        REQUIRE(fixture.Server.Despawn(mover));
        CHECK_FALSE(fixture.Server.SetObject(mover, roomA, MakeState(1)));
        const ReplicationId replacement = fixture.Spawn(OBJECT_TYPE, {moverPolicy}, roomA, 1);
        REQUIRE(replacement.Slot == mover.Slot);
        REQUIRE(replacement.Generation == mover.Generation + 1);
        fixture.Step();
        CHECK_FALSE(fixture.Second.Has(mover));
        fixture.Step();
        fixture.Step();
        fixture.Second.ReplayHeldAtApplicationBoundary();
        CHECK_FALSE(fixture.Second.Has(mover));
        CHECK(fixture.Second.Read(replacement).State[0] == 1);
    }
    return {outsideBytes, baseline.State[0]};
}

struct RecoveryResult final
{
    usize Requests = 0;
    usize RequestBytes = 0;
    uint32 RecoveryTick = 0;
    usize UnaffectedBytes = 0;
    usize UnrelatedBytes = 0;
    uint32 AffectedValue = 0;
    uint32 UnaffectedValue = 0;
};

RecoveryResult RunRecovery(bool shouldSuppress)
{
    Fixture fixture;
    const ReplicationId mover = fixture.Spawn(OBJECT_TYPE, {ReplicationPolicy::CosmeticAlways}, {}, 1);
    const ReplicationId critical = fixture.Spawn(REQUIRED_TYPE, {}, {}, 1);
    fixture.First.Outbound.DropSlot = mover.Slot;
    fixture.First.Outbound.UnrelatedSlot = critical.Slot;
    fixture.First.Outbound.DropKeyframes = shouldSuppress == true ? 2 : 0;
    uint32 firstAcceptedTick = 0;
    uint32 previousRequestTick = 0;
    constexpr uint32 LAST_TICK = 12;
    for (uint32 tick = 1; tick <= LAST_TICK; ++tick)
    {
        REQUIRE(fixture.Server.SetObject(mover, {}, MakeState(tick)));
        REQUIRE(fixture.Server.SetObject(critical, {}, MakeState(tick)));
        fixture.Step();
        if (tick >= 2)
        {
            REQUIRE(fixture.Second.Read(mover).Tick == tick);
            REQUIRE(fixture.Second.Read(mover).State[0] == tick);
            REQUIRE(fixture.First.Read(critical).State[0] == tick);
        }
        const usize requests = ReadKindCount(fixture.First.Inbound.Current, ReplicationKind::Request);
        CHECK(requests <= 1);
        if (requests != 0)
        {
            CHECK(tick - previousRequestTick >= REPLICATION_RETRY_TICKS);
            CHECK_FALSE(fixture.First.Has(mover));
            CHECK(fixture.First.Outbound.Current.StateSends[mover.Slot] == 1);
            previousRequestTick = tick;
        }
        if (fixture.First.Has(mover) == true)
        {
            if (firstAcceptedTick == 0)
            {
                firstAcceptedTick = tick;
                CHECK(fixture.First.Read(mover).BaselineTick == tick);
            }
            CHECK(fixture.First.Read(mover).State[0] == tick);
        }
    }
    REQUIRE(fixture.First.Outbound.DropKeyframes == 0);
    CHECK(ReadKindCount(fixture.Second.Inbound.Total, ReplicationKind::Request) == 0);
    return {ReadKindCount(fixture.First.Inbound.Total, ReplicationKind::Request),
            fixture.First.Inbound.Total.KindBytes[static_cast<usize>(ReplicationKind::Request)],
            firstAcceptedTick,
            fixture.Second.Outbound.Total.Bytes,
            fixture.First.Outbound.UnrelatedBytes,
            fixture.First.Read(mover).State[0],
            fixture.Second.Read(mover).State[0]};
}

struct SelectionResult final
{
    usize Misses = 0;
    usize Unnecessary = 0;
    usize Duplicates = 0;
};

void CompareSelection(const ClientPeer& peer, ReplicationId id, bool isExpected, SelectionResult& inoutResult)
{
    const usize selected = CountSelected(peer, id);
    inoutResult.Misses += isExpected == true && selected == 0 ? 1 : 0;
    inoutResult.Unnecessary += isExpected == false && selected != 0 ? 1 : 0;
    inoutResult.Duplicates += selected > 1 ? selected - 1 : 0;
}
} // namespace

TEST_CASE("Authored rooms suppress cosmetics and send a fresh baseline on reentry", "[network][replication]")
{
    const RoomResult grouped = RunRooms(ReplicationPolicy::CosmeticGroups);
    const RoomResult always = RunRooms(ReplicationPolicy::CosmeticAlways);
    INFO("Out-of-room application bytes, filtered " << grouped.BytesOutside << ", always relevant "
                                                    << always.BytesOutside);
    CHECK(grouped.BytesOutside < always.BytesOutside);
    CHECK(grouped.ConvergedState == always.ConvergedState);
}

TEST_CASE("Both actors' current positions determine the proximity recipient set", "[network][replication]")
{
    Fixture fixture;
    constexpr uint32 EXTENT = 4;
    constexpr int32 OUTSIDE = 10;
    constexpr int32 INSIDE = 2;
    const ReplicationRule proximity{ReplicationPolicy::CosmeticProximity, EXTENT};
    const ReplicationId first = fixture.Spawn(OBJECT_TYPE, proximity, MakeRelevance(0, -OUTSIDE), 1);
    const ReplicationId second = fixture.Spawn(OBJECT_TYPE, proximity, MakeRelevance(0, OUTSIDE), 1);
    const ReplicationId critical = fixture.Spawn(REQUIRED_TYPE, {}, {}, 1);
    constexpr usize STEP_COUNT = 8;
    const StaticArray<int32, STEP_COUNT> firstPositions{
        {-OUTSIDE, -INSIDE, -INSIDE, -OUTSIDE, -INSIDE, -OUTSIDE, -INSIDE, -INSIDE}};
    const StaticArray<int32, STEP_COUNT> secondPositions{
        {OUTSIDE, INSIDE, INSIDE, INSIDE, INSIDE, INSIDE, INSIDE, INSIDE}};
    Duration selection;
    Duration oracle;
    SelectionResult recipients;
    for (usize index = 0; index < STEP_COUNT; ++index)
    {
        const int32 firstPosition = firstPositions[index];
        const int32 secondPosition = secondPositions[index];
        const ReplicationRelevance firstView = MakeRelevance(0, firstPosition);
        const ReplicationRelevance secondView = MakeRelevance(0, secondPosition);
        const uint32 value = static_cast<uint32>(index + 1);
        REQUIRE(fixture.Server.SetObject(first, firstView, MakeState(value)));
        REQUIRE(fixture.Server.SetObject(second, secondView, MakeState(value)));
        REQUIRE(fixture.Server.SetObject(critical, {}, MakeState(value)));
        REQUIRE(fixture.Server.SetPeer(SERVER_PEER, firstView));
        REQUIRE(fixture.Server.SetPeer(OTHER_PEER, secondView));
        fixture.Step();
        const Timestamp oracleStart = Now();
        const bool isExpected = firstPosition + static_cast<int32>(EXTENT) >= secondPosition;
        Duration elapsed;
        REQUIRE(TryElapsed(oracleStart, Now(), elapsed) == TimeStatus::Ok);
        oracle.Nanoseconds += elapsed.Nanoseconds;
        const Timestamp selectionStart = Now();
        const bool isFirstSelected = IsReplicationRelevant(proximity, secondView, firstView);
        const bool isSecondSelected = IsReplicationRelevant(proximity, firstView, secondView);
        REQUIRE(TryElapsed(selectionStart, Now(), elapsed) == TimeStatus::Ok);
        selection.Nanoseconds += elapsed.Nanoseconds;
        REQUIRE(isFirstSelected == isExpected);
        REQUIRE(isSecondSelected == isExpected);
        CompareSelection(fixture.First, second, isExpected, recipients);
        CompareSelection(fixture.Second, first, isExpected, recipients);
        if (index > 0)
        {
            CHECK(fixture.First.Read(critical).State[0] == value);
            CHECK(fixture.Second.Read(critical).State[0] == value);
        }
    }
    INFO("Proximity pair checks / exact fixture oracle nanoseconds " << selection.Nanoseconds << " / "
                                                                     << oracle.Nanoseconds);
    CHECK(recipients.Misses == 0);
    CHECK(recipients.Unnecessary == 0);
    CHECK(recipients.Duplicates == 0);
    CHECK(fixture.First.Read(second).State[0] == STEP_COUNT);
    CHECK(fixture.Second.Read(first).State[0] == STEP_COUNT);
}

TEST_CASE("Overlapping relevance groups emit one update and retain the view on partial exit", "[network][replication]")
{
    Fixture grouped;
    Fixture direct;
    const ReplicationRule membership{ReplicationPolicy::CosmeticGroups};
    const ReplicationRelevance overlap = MakeRelevance(ROOM_A | ROOM_B);
    ReplicationId mover = grouped.Spawn(OBJECT_TYPE, membership, overlap, 1);
    ReplicationId control = direct.Spawn(OBJECT_TYPE, membership, MakeRelevance(ROOM_A), 1);
    const ReplicationId critical = grouped.Spawn(REQUIRED_TYPE, {}, {}, 1);
    const ReplicationId directCritical = direct.Spawn(REQUIRED_TYPE, {}, {}, 1);
    constexpr usize STEP_COUNT = 10;
    const StaticArray<uint64, STEP_COUNT> firstGroups{
        {ROOM_A | ROOM_B, ROOM_A | ROOM_B, ROOM_A, ROOM_B, 0, ROOM_A, ROOM_A | ROOM_B, 0, ROOM_B, ROOM_B}};
    const StaticArray<uint64, STEP_COUNT> secondGroups{
        {0, ROOM_B, ROOM_A | ROOM_B, ROOM_B, ROOM_B, 0, ROOM_A, ROOM_A, ROOM_B, ROOM_B}};
    const std::set<uint64> regions{ROOM_A, ROOM_B};
    SelectionResult recipients;
    Duration selection;
    Duration directSelection;
    Duration oracle;
    uint32 firstBaseline = 0;
    for (usize index = 0; index < STEP_COUNT; ++index)
    {
        const uint32 value = static_cast<uint32>(index + 1);
        if (index == STEP_COUNT - REPLICATION_RETRY_TICKS)
        {
            REQUIRE(grouped.Server.Despawn(mover));
            REQUIRE(direct.Server.Despawn(control));
            const ReplicationId former = mover;
            mover = grouped.Spawn(OBJECT_TYPE, membership, overlap, value);
            control = direct.Spawn(OBJECT_TYPE, membership, MakeRelevance(ROOM_A), value);
            REQUIRE(mover.Slot == former.Slot);
            REQUIRE(mover.Generation == former.Generation + 1);
        }
        StaticArray<bool, PEER_COUNT> expected{};
        for (usize peerIndex = 0; peerIndex < PEER_COUNT; ++peerIndex)
        {
            const uint64 groups = peerIndex == SERVER_PEER ? firstGroups[index] : secondGroups[index];
            const ReplicationRelevance peerView = MakeRelevance(groups);
            const Timestamp oracleStart = Now();
            std::set<uint64> authored;
            for (uint64 region : regions)
            {
                if ((region & groups) != 0)
                {
                    authored.insert(region);
                }
            }
            expected[peerIndex] = authored.empty() == false;
            Duration elapsed;
            REQUIRE(TryElapsed(oracleStart, Now(), elapsed) == TimeStatus::Ok);
            oracle.Nanoseconds += elapsed.Nanoseconds;
            const Timestamp selectionStart = Now();
            const bool isSelected = IsReplicationRelevant(membership, overlap, peerView);
            REQUIRE(TryElapsed(selectionStart, Now(), elapsed) == TimeStatus::Ok);
            selection.Nanoseconds += elapsed.Nanoseconds;
            const ReplicationRelevance directPeer = MakeRelevance(expected[peerIndex] == true ? ROOM_A : 0);
            const ReplicationRelevance directObject = MakeRelevance(ROOM_A);
            const Timestamp directStart = Now();
            const bool isDirectlySelected = IsReplicationRelevant(membership, directObject, directPeer);
            REQUIRE(TryElapsed(directStart, Now(), elapsed) == TimeStatus::Ok);
            directSelection.Nanoseconds += elapsed.Nanoseconds;
            REQUIRE(isSelected == expected[peerIndex]);
            REQUIRE(isDirectlySelected == expected[peerIndex]);
            REQUIRE(grouped.Server.SetPeer(peerIndex, peerView));
            REQUIRE(direct.Server.SetPeer(peerIndex, directPeer));
        }
        REQUIRE(grouped.Server.SetObject(mover, overlap, MakeState(value)));
        REQUIRE(direct.Server.SetObject(control, MakeRelevance(ROOM_A), MakeState(value)));
        REQUIRE(grouped.Server.SetObject(critical, {}, MakeState(value)));
        REQUIRE(direct.Server.SetObject(directCritical, {}, MakeState(value)));
        grouped.Step();
        direct.Step();
        const bool wasRetired = index == STEP_COUNT - REPLICATION_RETRY_TICKS;
        const bool isFirstRetiring = wasRetired == true && (firstGroups[index - 1] & (ROOM_A | ROOM_B)) != 0;
        const bool isSecondRetiring = wasRetired == true && (secondGroups[index - 1] & (ROOM_A | ROOM_B)) != 0;
        CompareSelection(grouped.First, mover, expected[SERVER_PEER] == true && isFirstRetiring == false, recipients);
        CompareSelection(grouped.Second, mover, expected[OTHER_PEER] == true && isSecondRetiring == false, recipients);
        CHECK(grouped.First.Outbound.Current.Bytes == direct.First.Outbound.Current.Bytes);
        CHECK(grouped.Second.Outbound.Current.Bytes == direct.Second.Outbound.Current.Bytes);
        if (index == 1)
        {
            firstBaseline = grouped.First.Read(mover).BaselineTick;
        }
        if (index == 2 || index == 3)
        {
            CHECK(grouped.First.Read(mover).BaselineTick == firstBaseline);
            CHECK(ReadKindCount(grouped.First.Outbound.Current, ReplicationKind::Keyframe) == 0);
        }
        if (index > 0)
        {
            CHECK(grouped.First.Read(critical).State[0] == value);
            CHECK(grouped.Second.Read(critical).State[0] == value);
        }
    }
    INFO("Group and direct replay bytes " << grouped.First.Outbound.Total.Bytes + grouped.Second.Outbound.Total.Bytes);
    INFO("Group / direct / set oracle nanoseconds " << selection.Nanoseconds << " / " << directSelection.Nanoseconds
                                                    << " / " << oracle.Nanoseconds);
    CHECK(recipients.Misses == 0);
    CHECK(recipients.Unnecessary == 0);
    CHECK(recipients.Duplicates == 0);
    CHECK(grouped.First.Read(mover).State[0] == STEP_COUNT);
    CHECK(grouped.Second.Read(mover).State[0] == STEP_COUNT);
}

TEST_CASE("Missing keyframes retry within one peer without interrupting other streams", "[network][replication]")
{
    const RecoveryResult repaired = RunRecovery(true);
    const RecoveryResult control = RunRecovery(false);
    INFO("Requests " << repaired.Requests << ", request bytes " << repaired.RequestBytes << ", first accepted ticks "
                     << repaired.RecoveryTick << " / " << control.RecoveryTick << ", unrelated required bytes "
                     << repaired.UnrelatedBytes);
    CHECK(repaired.Requests == 2);
    CHECK(control.Requests == 0);
    CHECK(control.RecoveryTick == 2);
    CHECK(repaired.RecoveryTick == 2 * REPLICATION_RETRY_TICKS + 1);
    CHECK(repaired.RequestBytes == repaired.Requests * (MESSAGE_HEADER_BYTES + 14));
    CHECK(repaired.UnaffectedBytes == control.UnaffectedBytes);
    CHECK(repaired.UnrelatedBytes == control.UnrelatedBytes);
    CHECK(repaired.AffectedValue == control.AffectedValue);
    CHECK(repaired.UnaffectedValue == control.UnaffectedValue);
}

TEST_CASE("Replication validates schemas and rejects a truncated batch atomically", "[network][replication]")
{
    ReplicationRegistry registry = MakeRegistry();
    const uint64 fingerprint = registry.GetFingerprint();
    ReplicationSchema wider = SCHEMAS[0];
    ++wider.FieldBits[0];
    REQUIRE(registry.Initialize(FIRST_KIND, {&wider, 1}));
    CHECK(registry.GetFingerprint() != fingerprint);
    const uint64 changed = registry.GetFingerprint();
    wider.FieldBits[0] = 0;
    CHECK_FALSE(registry.Initialize(FIRST_KIND, {&wider, 1}));
    CHECK(registry.GetFingerprint() == changed);

    Fixture fixture;
    const ReplicationId first = fixture.Spawn(OBJECT_TYPE, {ReplicationPolicy::CosmeticAlways}, {}, 1);
    const ReplicationId second = fixture.Spawn(OBJECT_TYPE, {ReplicationPolicy::CosmeticAlways}, {}, 1);
    fixture.Step();
    fixture.Step();
    fixture.First.Outbound.shouldHoldSnapshot = true;
    REQUIRE(fixture.Server.SetObject(first, {}, MakeState(2, ~uint32{0})));
    REQUIRE(fixture.Server.SetObject(second, {}, MakeState(2)));
    fixture.Step();
    MessageView message;
    REQUIRE(DecodeMessage(fixture.First.Outbound.Held.GetBytes(), message) == WireStatus::Ok);
    for (usize length = 0; length < message.Payload.size(); ++length)
    {
        const BorrowedView<const uint8> truncated{message.Payload.data(), length};
        CHECK_FALSE(fixture.First.Replica.ValidateUpdate(message.Header.Lane, message.Header.Kind, truncated));
        fixture.First.Replica.ReceiveUpdate(message.Header.Lane, message.Header.Kind, truncated);
        CHECK(fixture.First.Read(first).State[0] == 1);
        CHECK(fixture.First.Read(second).State[0] == 1);
    }
    fixture.First.DeliverHeldAfterTick();
    CHECK(fixture.First.Read(first).State[1] == ~uint32{0});
    CHECK(fixture.First.Read(second).State[0] == 2);
}

TEST_CASE("Repairs and exact relevance remain bounded through a seeded loss soak", "[network][replication]")
{
    LinkSimulator adverseSnapshots;
    Fixture fixture;
    LinkConfig settings;
    settings.Seed = 154;
    settings.LossPerTenThousand = 900;
    settings.JitterUs = 4;
    settings.DuplicatePerTenThousand = 700;
    REQUIRE(adverseSnapshots.Reset(settings) == LinkStatus::Ok);
    fixture.First.Outbound.SnapshotEgressOrNull = &adverseSnapshots;
    fixture.First.Inbound.SnapshotIngressOrNull = &adverseSnapshots;
    const ReplicationId current =
        fixture.Spawn(OBJECT_TYPE, {ReplicationPolicy::CosmeticGroups}, MakeRelevance(ROOM_A), 1);
    for (uint32 tick = 1; tick <= ENDURANCE_TICKS; ++tick)
    {
        const uint64 group = (tick / 13) % 2 == 0 ? ROOM_A : ROOM_B;
        REQUIRE(fixture.Server.SetPeer(SERVER_PEER, MakeRelevance(group)));
        REQUIRE(fixture.Server.SetPeer(OTHER_PEER, MakeRelevance(ROOM_A)));
        REQUIRE(fixture.Server.SetObject(current, MakeRelevance(ROOM_A), MakeState(tick)));
        fixture.Step();
        const usize requests = ReadKindCount(fixture.First.Inbound.Current, ReplicationKind::Request);
        CHECK(requests <= 1);
    }
    CHECK(adverseSnapshots.GetCounters().Dropped > 0);
    CHECK(adverseSnapshots.GetCounters().Duplicated > 0);
    REQUIRE(adverseSnapshots.Reset({}) == LinkStatus::Ok);
    REQUIRE(fixture.Server.SetPeer(SERVER_PEER, MakeRelevance(ROOM_A)));
    fixture.Step();
    fixture.Step();
    fixture.Step();
    CHECK(fixture.First.Read(current).State[0] == ENDURANCE_TICKS);
    CHECK(fixture.Second.Read(current).State[0] == ENDURANCE_TICKS);
}

TEST_CASE("Replaceable state reconstructs from its acknowledged baseline after an intervening loss",
          "[network][replication]")
{
    Fixture fixture;
    const ReplicationId mover = fixture.Spawn(OBJECT_TYPE, {ReplicationPolicy::CosmeticAlways}, {}, 1);
    fixture.Step();
    fixture.Step();
    const uint32 baseline = fixture.First.Read(mover).BaselineTick;
    REQUIRE(fixture.Server.SetObject(mover, {}, MakeState(2, 1)));
    fixture.Step();
    CHECK(fixture.First.Read(mover).State[0] == 2);

    fixture.First.Outbound.shouldHoldSnapshot = true;
    REQUIRE(fixture.Server.SetObject(mover, {}, MakeState(3, 2)));
    fixture.Step();
    CHECK(fixture.First.Read(mover).State[0] == 2);

    REQUIRE(fixture.Server.SetObject(mover, {}, MakeState(1, 2)));
    fixture.Step();
    REQUIRE(fixture.First.Read(mover).BaselineTick == baseline);
    CHECK(fixture.First.Read(mover).State[0] == 1);
    CHECK(fixture.First.Read(mover).State[1] == 2);
    fixture.First.ReplayHeldAtApplicationBoundary();
    CHECK(fixture.First.Read(mover).State[0] == 1);
}

TEST_CASE("Control byte exhaustion rotates lifecycle work and preserves required delivery", "[network][replication]")
{
    Fixture fixture;
    const ReplicationId first = fixture.Spawn(REQUIRED_TYPE, {}, {}, 1);
    const ReplicationId second = fixture.Spawn(REQUIRED_TYPE, {}, {}, 1);
    const ReplicationId third = fixture.Spawn(REQUIRED_TYPE, {}, {}, 1);
    ReplicationBudget limited;
    limited.Bytes = MESSAGE_HEADER_BYTES + 28;
    constexpr uint32 LAST_TICK = 12;
    for (uint32 value = 1; value <= LAST_TICK; ++value)
    {
        REQUIRE(fixture.Server.SetObject(first, {}, MakeState(value)));
        REQUIRE(fixture.Server.SetObject(second, {}, MakeState(value)));
        REQUIRE(fixture.Server.SetObject(third, {}, MakeState(value)));
        fixture.Step(limited);
    }
    CHECK(fixture.First.Read(first).Tick >= LAST_TICK - 2);
    CHECK(fixture.First.Read(second).Tick >= LAST_TICK - 2);
    CHECK(fixture.First.Read(third).Tick >= LAST_TICK - 2);
    fixture.Step();
    CHECK(fixture.First.Read(first).State[0] == LAST_TICK);
    CHECK(fixture.First.Read(second).State[0] == LAST_TICK);
    CHECK(fixture.First.Read(third).State[0] == LAST_TICK);
}

namespace ludus::network::test
{
namespace
{
uint64 HashTickState(uint32 tick, const ReplicationState& state)
{
    constexpr usize HASH_INPUT_BYTES = (1 + MAX_REPLICATION_FIELDS) * sizeof(uint32);
    StaticArray<uint8, HASH_INPUT_BYTES> bytes{};
    BitWriter writer{MakeSpan(bytes)};
    REQUIRE(writer.WriteBits(tick, FULL_WIDTH) == WireStatus::Ok);
    for (const uint32 field : state)
    {
        REQUIRE(writer.WriteBits(field, FULL_WIDTH) == WireStatus::Ok);
    }
    return ludus::foundation::TableHash64(MakeSpan(bytes));
}

} // namespace

RemoteTraces CollectRemoteTraces(const LinkConfig& link)
{
    Fixture fixture;
    LinkSimulator adverse;
    REQUIRE(adverse.Reset(link) == LinkStatus::Ok);
    fixture.Second.Outbound.SnapshotEgressOrNull = &adverse;
    fixture.Second.Inbound.SnapshotIngressOrNull = &adverse;

    const ReplicationId id = fixture.Spawn(OBJECT_TYPE, {ReplicationPolicy::CosmeticAlways}, {}, START_POSITION);
    RemoteTraces traces{};
    traces.First.Id = id;
    traces.Second.Id = id;
    fixture.First.Inbound.SnapshotTraceOrNull = &traces.First;
    fixture.Second.Inbound.SnapshotTraceOrNull = &traces.Second;
    fixture.First.ClientContext.TraceOrNull = &traces.First;
    fixture.Second.ClientContext.TraceOrNull = &traces.Second;

    // Thanks to Friston, Griffith, Swapp, Lrondi, Jjunju, Ward, Marshall and Steed,
    // Quality of Service Impact on Edge Physics Simulations for VR (TVCG 27(5),
    // sections 8–9, https://doi.org/10.1109/TVCG.2021.3067757). Capture application
    // arrivals and accepted states independently before replaying presentation clocks.
    StaticArray<uint64, ROUTE_TICKS + 1> authoritativeHashes{};
    for (uint32 tick = 1; tick <= ROUTE_TICKS; ++tick)
    {
        fixture.First.Outbound.shouldHoldSnapshot = tick == LATE_PACKET_SEND_TICK;
        const uint32 position = static_cast<uint32>(GetRoutePosition(tick));
        const ReplicationState state = MakeState(position);
        authoritativeHashes[tick] = HashTickState(tick, state);
        REQUIRE(fixture.Server.SetObject(id, {}, state));
        fixture.Step();
        if (tick == LATE_PACKET_ARRIVAL_TICK)
        {
            const ReplicationSample newer = fixture.First.Read(id);
            fixture.First.DeliverHeldAfterTick();
            fixture.First.ReplayHeldAtApplicationBoundary();
            const ReplicationSample after = fixture.First.Read(id);
            CHECK(after.Tick == newer.Tick);
            CHECK(after.State == newer.State);
        }
    }
    CHECK(adverse.GetCounters().RejectedFull == 0);
    traces.DroppedPackets = static_cast<uint32>(adverse.GetCounters().Dropped);
    CHECK(fixture.First.Read(id).State[0] == GetRoutePosition(ROUTE_TICKS));
    CHECK(fixture.Second.Read(id).State[0] == GetRoutePosition(ROUTE_TICKS));

    for (const SnapshotTrace* trace : {&traces.First, &traces.Second})
    {
        REQUIRE(trace->ArrivalCount < trace->Arrivals.GetSize());
        REQUIRE(trace->ApplicationCount < trace->Applications.GetSize());
        uint32 newestArrival = 0;
        for (usize index = 0; index < trace->ArrivalCount; ++index)
        {
            const PacketArrival& arrival = trace->Arrivals[index];
            CAPTURE(arrival.ServerTick, arrival.ArrivalTick);
            CHECK(arrival.ArrivalTick >= arrival.ServerTick);
            if (arrival.ServerTick < newestArrival)
            {
                ++traces.StalePackets;
            }
            if (arrival.ServerTick > newestArrival)
            {
                newestArrival = arrival.ServerTick;
            }
        }
        uint32 lastAccepted = 0;
        for (usize index = 0; index < trace->ApplicationCount; ++index)
        {
            const StateApplication& applied = trace->Applications[index];
            CAPTURE(applied.Sample.Tick, applied.ApplicationTick);
            REQUIRE(applied.Sample.Tick > lastAccepted);
            REQUIRE(applied.Sample.Tick <= ROUTE_TICKS);
            REQUIRE(HashTickState(applied.Sample.Tick, applied.Sample.State) ==
                    authoritativeHashes[applied.Sample.Tick]);
            lastAccepted = applied.Sample.Tick;
            if (applied.Sample.Tick == applied.Sample.BaselineTick)
            {
                continue;
            }
            bool hasArrival = false;
            for (usize arrivalIndex = 0; arrivalIndex < trace->ArrivalCount; ++arrivalIndex)
            {
                const PacketArrival& arrival = trace->Arrivals[arrivalIndex];
                if (arrival.ServerTick == applied.Sample.Tick && arrival.ArrivalTick <= applied.ApplicationTick)
                {
                    hasArrival = true;
                    break;
                }
            }
            CHECK(hasArrival);
        }
    }
    return traces;
}

} // namespace ludus::network::test

TEST_CASE("Presentation brackets never cross a relevance view or object replacement", "[network][latency]")
{
    Fixture fixture;
    ReplicationHistory history;
    REQUIRE(fixture.Server.SetPeer(SERVER_PEER, MakeRelevance(ROOM_A)));
    const ReplicationId original =
        fixture.Spawn(OBJECT_TYPE, {ReplicationPolicy::CosmeticGroups}, MakeRelevance(ROOM_A), 1);
    fixture.Step();
    fixture.Step();
    const ReplicationSample old = fixture.First.Read(original);
    REQUIRE(history.Record(old));

    REQUIRE(fixture.Server.SetPeer(SERVER_PEER, MakeRelevance(ROOM_B)));
    fixture.Step();
    CHECK_FALSE(fixture.First.Has(original));
    REQUIRE(fixture.Server.SetPeer(SERVER_PEER, MakeRelevance(ROOM_A)));
    fixture.Step();
    REQUIRE(fixture.Server.SetObject(original, MakeRelevance(ROOM_A), MakeState(2)));
    fixture.Step();
    const ReplicationSample reentered = fixture.First.Read(original);
    REQUIRE(reentered.View > old.View);
    REQUIRE(history.Record(reentered));
    CHECK_FALSE(history.Record(old));
    ReplicationPresentation presentation;
    CHECK(history.ReadPresentation(reentered.Tick - 0.5, presentation) == PresentationStatus::BeforeHistory);
    CHECK(presentation.Earlier.View == reentered.View);
    CHECK(presentation.Later.View == reentered.View);

    REQUIRE(fixture.Server.Despawn(original));
    const ReplicationId replacement =
        fixture.Spawn(OBJECT_TYPE, {ReplicationPolicy::CosmeticGroups}, MakeRelevance(ROOM_A), 1);
    fixture.Step();
    fixture.Step();
    fixture.Step();
    const ReplicationSample current = fixture.First.Read(replacement);
    REQUIRE(history.Record(current));
    CHECK_FALSE(history.Record(reentered));
    CHECK(history.ReadPresentation(current.Tick - 0.5, presentation) == PresentationStatus::BeforeHistory);
    CHECK(presentation.Earlier.Id == replacement);
    CHECK(presentation.Later.Id == replacement);
    history.Reset();
    CHECK(history.ReadPresentation(current.Tick, presentation) == PresentationStatus::Unavailable);
    CHECK(presentation.Earlier.Id == replacement);
}

TEST_CASE("Expanded replication admits high object slots and sends bounded independent snapshot batches",
          "[network][replication]")
{
    const ReplicationRegistry registry = MakeRegistry();
    ReplicationServer server(registry);
    ReplicationClient client(registry);
    ReplicationClient defaultClient(registry);
    constexpr usize OBJECTS = MAX_REPLICATION_OBJECTS + 1;
    constexpr usize PEER = MAX_CONFIGURED_REPLICATION_PEERS - 1;
    REQUIRE_FALSE(server.StartPeer(PEER, {}));
    REQUIRE_FALSE(server.ReserveStorage(MAX_CONFIGURED_REPLICATION_PEERS + 1, OBJECTS));
    REQUIRE(server.ReserveStorage(MAX_CONFIGURED_REPLICATION_PEERS, OBJECTS));
    REQUIRE_FALSE(server.ReserveStorage(MAX_CONFIGURED_REPLICATION_PEERS, OBJECTS));
    REQUIRE(client.ReserveStorage(OBJECTS));
    REQUIRE(server.StartPeer(PEER, {}));
    ReplicationId last;
    for (usize index = 0; index < OBJECTS; ++index)
    {
        REQUIRE(server.Spawn(OBJECT_TYPE, { .Policy = ReplicationPolicy::CosmeticAlways }, {}, MakeState(1), last));
    }
    REQUIRE(last.Slot == MAX_REPLICATION_OBJECTS);
    CHECK_FALSE(server.Spawn(OBJECT_TYPE, {}, {}, {}, last));
    CHECK(last.Slot == MAX_REPLICATION_OBJECTS);

    struct DirectReceiver final
    {
        ReplicationClient& Client;
        ReplicationClient& DefaultClient;
        usize RejectedByDefault = 0;
        usize Snapshots = 0;
        usize SnapshotRecords = 0;
        const ReplicationRegistry& Registry;
    };
    DirectReceiver receiver{client, defaultClient, 0, 0, 0, registry};
    const ReplicationSender sender
    {
        .ContextOrNull = &receiver,
        .SendOrNull =
            [](void* contextOrNull, Channel lane, uint16 kind, BorrowedView<const uint8> payload) noexcept {
                DirectReceiver& state = *static_cast<DirectReceiver*>(contextOrNull);
                if (state.Client.ValidateUpdate(lane, kind, payload) == false)
                {
                    return false;
                }
                if (state.DefaultClient.ValidateUpdate(lane, kind, payload) == false)
                {
                    ++state.RejectedByDefault;
                }
                if (lane == Channel::Snapshot)
                {
                    Update update;
                    if (DecodeUpdate(state.Registry, lane, kind, payload, update, OBJECTS) == false)
                    {
                        return false;
                    }
                    ++state.Snapshots;
                    state.SnapshotRecords += update.Count;
                }
                state.Client.ReceiveUpdate(lane, kind, payload);
                return true;
            },
    };
    const ReplicationBudget budget{ .Messages = OBJECTS, .SnapshotBatches = 3 };
    REQUIRE(server.SendTick(PEER, budget, 1, sender).Messages == OBJECTS);
    REQUIRE(server.SendTick(PEER, budget, 2, sender).Messages == OBJECTS);

    ReplicationSample sample;
    REQUIRE(client.Read(last, sample));
    CHECK(sample.State == MakeState(1));
    CHECK(receiver.RejectedByDefault == 2);
    CHECK_FALSE(defaultClient.Read(last, sample));
    REQUIRE(server.SetObject(last, {}, MakeState(2)));
    const ReplicationTraffic traffic = server.SendTick(PEER, budget, 3, sender);
    CHECK(traffic.Messages == receiver.Snapshots);
    CHECK(receiver.Snapshots > 1);
    CHECK(receiver.SnapshotRecords == OBJECTS);
    REQUIRE(client.Read(last, sample));
    CHECK(sample.State == MakeState(2));
    ReplicationHistory history;
    REQUIRE(history.Record(sample));

    const StateRecord duplicate{{last, sample.View}, OBJECT_TYPE, sample.BaselineTick, 0, {}};
    Payload payload{};
    BitWriter writer{MakeSpan(payload)};
    REQUIRE(writer.WriteBits(4, FIELD_WIDTH_BITS) == WireStatus::Ok);
    REQUIRE(writer.WriteBits(2, COUNT_BITS) == WireStatus::Ok);
    const ReplicationSchema* schemaOrNull = registry.FindSchemaOrNull(OBJECT_TYPE);
    REQUIRE(schemaOrNull != nullptr);
    REQUIRE(WriteState(writer, *schemaOrNull, duplicate));
    REQUIRE(WriteState(writer, *schemaOrNull, duplicate));
    REQUIRE(writer.AlignToByte() == WireStatus::Ok);
    CHECK_FALSE(client.ValidateUpdate(Channel::Snapshot,
                                      registry.GetKind(ReplicationKind::Snapshot),
                                      {payload.GetData(), writer.GetByteCount()}));

    server.StopPeer(PEER);
    client.Reset();
    CHECK_FALSE(client.Read(last, sample));
    CHECK(server.SendTick(PEER, budget, 4, sender).Messages == 0);
    REQUIRE(server.StartPeer(PEER, {}));
    REQUIRE(server.SendTick(PEER, budget, 5, sender).Messages == OBJECTS);
    REQUIRE(server.SendTick(PEER, budget, 6, sender).Messages == OBJECTS);
    REQUIRE(client.Read(last, sample));
    CHECK(sample.View == 5);
}
