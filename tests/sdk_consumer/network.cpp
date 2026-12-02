#include "../support/network_latency_route.hpp"

#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/network/core/link_simulator.h>
#include <ludus/network/core/sequence.h>
#include <ludus/network/core/wire.h>
#include <ludus/network/replication/latency.hpp>
#include <ludus/network/replication/replication.hpp>

namespace
{
using namespace ludus::network;
using ludus::foundation::MakeBorrowedView;
using ludus::foundation::MakeSpan;

constexpr uint16 REPLICATION_FIRST_KIND = 40;
constexpr uint8 EXERCISE_FIELD_BITS = 8;
constexpr uint64 WEST_REGION = 1;
constexpr uint64 EAST_REGION = 2;
constexpr uint32 OVERLAP_SAMPLE_TICK = 3;
constexpr uint32 ABSENT_SAMPLE_TICK = 4;
constexpr uint32 REENTRY_SPAWN_TICK = 5;
constexpr uint32 REENTRY_BASELINE_TICK = 6;

struct SnapshotDelivery final
{
    LinkSimulator Link;
    OwnedMessage Held;
    uint32 Tick = 0;
    bool shouldHold = false;
};

struct ReplicationTrace final
{
    const ReplicationRegistry& Registry;
    ReplicationClient& Client;
    usize Spawns = 0;
    usize Keyframes = 0;
    usize Snapshots = 0;
    usize Hides = 0;
    uint32 Sequence = 0;
    SnapshotDelivery* SnapshotDeliveryOrNull = nullptr;
};

bool ApplyReplicationPacket(ReplicationClient& inoutClient, const OwnedMessage& packet) noexcept
{
    MessageView decoded;
    if (DecodeMessage(packet.GetBytes(), decoded) != WireStatus::Ok ||
        inoutClient.ValidateUpdate(decoded.Header.Lane, decoded.Header.Kind, MakeBorrowedView(decoded.Payload)) ==
            false)
    {
        return false;
    }
    inoutClient.ReceiveUpdate(decoded.Header.Lane, decoded.Header.Kind, MakeBorrowedView(decoded.Payload));
    return true;
}

bool TraceReplication(void* contextOrNull, Channel lane, uint16 kind, BorrowedView<const uint8> payload) noexcept
{
    if (contextOrNull == nullptr)
    {
        return false;
    }
    ReplicationTrace& trace = *static_cast<ReplicationTrace*>(contextOrNull);
    OwnedMessage packet;
    const MessageHeader header
    {
        .Lane = lane,
        .Kind = kind,
        .Session = 1,
        .Sequence = trace.Sequence,
    };
    if (EncodeMessage(header, MakeSpan(payload), packet.Bytes, packet.Size) != WireStatus::Ok)
    {
        return false;
    }
    SnapshotDelivery* deliveryOrNull = trace.SnapshotDeliveryOrNull;
    if (lane == Channel::Snapshot && deliveryOrNull != nullptr)
    {
        if (deliveryOrNull->shouldHold == true)
        {
            deliveryOrNull->Held = packet;
        }
        else
        {
            const LinkStatus result = deliveryOrNull->Link.Send(deliveryOrNull->Tick, packet.GetBytes());
            if (result != LinkStatus::Ok && result != LinkStatus::Dropped)
            {
                return false;
            }
        }
    }
    else if (ApplyReplicationPacket(trace.Client, packet) == false)
    {
        return false;
    }
    ++trace.Sequence;
    trace.Spawns += kind == trace.Registry.GetKind(ReplicationKind::Spawn) ? 1 : 0;
    trace.Keyframes += kind == trace.Registry.GetKind(ReplicationKind::Keyframe) ? 1 : 0;
    trace.Snapshots += kind == trace.Registry.GetKind(ReplicationKind::Snapshot) ? 1 : 0;
    trace.Hides += kind == trace.Registry.GetKind(ReplicationKind::Hide) ? 1 : 0;
    return true;
}

bool ExerciseInstalledReplication() noexcept
{
    const ReplicationSchema schema{1, 1, 1, {{EXERCISE_FIELD_BITS}}};
    ReplicationRegistry registry;
    if (registry.Initialize(REPLICATION_FIRST_KIND, {&schema, 1}) == false)
    {
        return false;
    }
    ReplicationServer server{registry};
    ReplicationClient first{registry};
    ReplicationClient second{registry};
    ReplicationTrace firstTrace{registry, first};
    ReplicationTrace secondTrace{registry, second};
    const ReplicationRelevance overlap{WEST_REGION | EAST_REGION};
    const ReplicationRelevance single{WEST_REGION};
    const ReplicationRule rule{ReplicationPolicy::CosmeticGroups};
    ReplicationId object;
    if (server.StartPeer(0, overlap) == false || server.StartPeer(1, single) == false ||
        server.Spawn(schema.Type, rule, overlap, {{1}}, object) == false)
    {
        return false;
    }
    for (uint32 tick = 1; tick <= REENTRY_BASELINE_TICK; ++tick)
    {
        if ((tick == OVERLAP_SAMPLE_TICK && server.SetPeer(0, single) == false) ||
            (tick == ABSENT_SAMPLE_TICK && server.SetPeer(1, {}) == false) ||
            (tick == REENTRY_SPAWN_TICK && server.SetPeer(1, {EAST_REGION}) == false) ||
            server.SetObject(object, overlap, {{tick}}) == false)
        {
            return false;
        }
        const ReplicationTraffic firstTraffic = server.SendTick(0, {}, tick, {&firstTrace, TraceReplication});
        const ReplicationTraffic secondTraffic = server.SendTick(1, {}, tick, {&secondTrace, TraceReplication});
        if (firstTraffic.Messages != 1 || secondTraffic.Messages != 1 || firstTraffic.Bytes <= MESSAGE_HEADER_BYTES ||
            secondTraffic.Bytes <= MESSAGE_HEADER_BYTES)
        {
            return false;
        }
        ReplicationSample firstSample;
        ReplicationSample secondSample;
        if ((tick >= 2 && (first.Read(object, firstSample) == false || firstSample.BaselineTick != 2 ||
                           firstSample.State[0] != tick)) ||
            ((tick == ABSENT_SAMPLE_TICK || tick == REENTRY_SPAWN_TICK) && second.Read(object, secondSample) == true) ||
            (tick == REENTRY_BASELINE_TICK && (second.Read(object, secondSample) == false ||
                                               secondSample.BaselineTick != tick || secondSample.State[0] != tick)))
        {
            return false;
        }
    }
    if (firstTrace.Spawns != 1 || firstTrace.Keyframes != 1 || firstTrace.Snapshots != REENTRY_BASELINE_TICK - 2 ||
        firstTrace.Hides != 0 || secondTrace.Spawns != 2 || secondTrace.Keyframes != 2 || secondTrace.Snapshots != 1 ||
        secondTrace.Hides != 1)
    {
        return false;
    }

    ReplicationId replacement;
    if (server.Despawn(object) == false || server.Spawn(schema.Type, rule, overlap, {{1}}, replacement) == false ||
        replacement.Slot != object.Slot || replacement.Generation != object.Generation + 1)
    {
        return false;
    }
    constexpr uint32 REPLACEMENT_LIFECYCLE_TICKS = 3;
    constexpr uint32 REPLACEMENT_BASELINE_TICK = REENTRY_BASELINE_TICK + REPLACEMENT_LIFECYCLE_TICKS;
    for (uint32 tick = REENTRY_BASELINE_TICK + 1; tick <= REPLACEMENT_BASELINE_TICK; ++tick)
    {
        const ReplicationTraffic firstTraffic = server.SendTick(0, {}, tick, {&firstTrace, TraceReplication});
        const ReplicationTraffic secondTraffic = server.SendTick(1, {}, tick, {&secondTrace, TraceReplication});
        ReplicationSample former;
        if (firstTraffic.Messages != 1 || secondTraffic.Messages != 1 || first.Read(object, former) == true ||
            second.Read(object, former) == true)
        {
            return false;
        }
    }
    ReplicationSample firstSample;
    ReplicationSample secondSample;
    return firstTrace.Hides == 1 && secondTrace.Hides == 2 && first.Read(replacement, firstSample) == true &&
           second.Read(replacement, secondSample) == true && firstSample.BaselineTick == REPLACEMENT_BASELINE_TICK &&
           secondSample.BaselineTick == REPLACEMENT_BASELINE_TICK && firstSample.State[0] == 1 &&
           secondSample.State[0] == 1;
}
ReplicationState
StepInstalledPrediction(const void*, uint32, const ReplicationState& previous, PredictionInput input) noexcept
{
    return {{previous[0] + input}};
}

bool ExerciseInstalledPrediction() noexcept
{
    InputPrediction prediction{{nullptr, StepInstalledPrediction}};
    prediction.Reset(0, {{1}});
    if (prediction.Predict(1, 2) == false || prediction.Predict(2, 1) == false)
    {
        return false;
    }
    const ReconciliationResult correction = prediction.Reconcile(1, {{1}});
    return correction.Status == ReconciliationStatus::Applied && correction.ResimulatedTicks == 1 &&
           prediction.GetAcknowledgedTick() == 1 && prediction.GetStateTick() == 2 && prediction.GetState()[0] == 2;
}

struct FeedbackReceiver final
{
    ReplicationServer& Server;
    usize Peer;
};

bool ApplyReplicationFeedback(void* contextOrNull,
                              Channel lane,
                              uint16 kind,
                              BorrowedView<const uint8> payload) noexcept
{
    if (contextOrNull == nullptr)
    {
        return false;
    }
    FeedbackReceiver& receiver = *static_cast<FeedbackReceiver*>(contextOrNull);
    if (receiver.Server.ValidateFeedback(lane, kind, payload) == false)
    {
        return false;
    }
    receiver.Server.ReceiveFeedback(receiver.Peer, lane, kind, payload);
    return true;
}

struct LatencyConsumer final
{
    ReplicationClient Replica;
    SnapshotDelivery Delivery{};
    ReplicationTrace Trace;
    ReplicationHistory History;
    uint32 LastSampleTick = 0;
    uint32 Underflows = 0;
    ludus::foundation::float64 PresentedPosition = 0;

    explicit LatencyConsumer(const ReplicationRegistry& registry) noexcept
        : Replica(registry), Trace{ .Registry = registry, .Client = Replica, .SnapshotDeliveryOrNull = &Delivery }
    {
    }

    bool CaptureNewSample(ReplicationId id) noexcept
    {
        ReplicationSample sample;
        if (Replica.Read(id, sample) == false || sample.Tick <= LastSampleTick)
        {
            return true;
        }
        LastSampleTick = sample.Tick;
        return sample.State[0] == test::GetRoutePosition(sample.Tick) && History.Record(sample) == true;
    }

    bool Step(ReplicationServer& inoutServer, usize peer, ReplicationId id, uint32 tick) noexcept
    {
        Delivery.Tick = tick;
        Delivery.shouldHold = peer == 0 && tick == test::LATE_PACKET_SEND_TICK;
        const ReplicationTraffic traffic = inoutServer.SendTick(peer, {}, tick, {&Trace, TraceReplication});
        if (traffic.Messages != 1 || CaptureNewSample(id) == false)
        {
            return false;
        }

        OwnedMessage packet;
        LinkStatus result;
        while ((result = Delivery.Link.Receive(tick, packet)) == LinkStatus::Ok)
        {
            if (ApplyReplicationPacket(Replica, packet) == false || CaptureNewSample(id) == false)
            {
                return false;
            }
        }
        if (result != LinkStatus::Empty)
        {
            return false;
        }
        FeedbackReceiver receiver{inoutServer, peer};
        static_cast<void>(Replica.SendFeedback(tick, {&receiver, ApplyReplicationFeedback}));
        if (peer == 0 && tick == test::LATE_PACKET_ARRIVAL_TICK)
        {
            const uint32 newest = LastSampleTick;
            if (ApplyReplicationPacket(Replica, Delivery.Held) == false || CaptureNewSample(id) == false ||
                newest != LastSampleTick)
            {
                return false;
            }
        }
        return true;
    }

    bool CheckPresentation(uint32 tick) noexcept
    {
        if (tick < test::FIRST_PRESENTATION_TICK)
        {
            return true;
        }
        const ludus::foundation::float64 frame = tick + test::LATE_PRESENTATION_PHASE;
        ReplicationPresentation presentation;
        const PresentationStatus status = History.ReadPresentation(frame - test::PLAYOUT_DELAY_TICKS, presentation);
        if (status == PresentationStatus::Unavailable)
        {
            return false;
        }
        Underflows += status == PresentationStatus::Underflow ? 1 : 0;
        const ludus::foundation::float64 displayed =
            presentation.Earlier.Tick + (presentation.Later.Tick - presentation.Earlier.Tick) * presentation.Fraction;
        const ludus::foundation::float64 earlier = presentation.Earlier.State[0];
        const ludus::foundation::float64 later = presentation.Later.State[0];
        PresentedPosition = earlier + (later - earlier) * presentation.Fraction;
        const ludus::foundation::float64 error = PresentedPosition - test::GetRoutePosition(displayed);
        return frame - displayed <= test::MAX_DISPLAY_AGE_TICKS && Underflows <= test::MAX_PRESENTATION_UNDERFLOWS &&
               error >= -static_cast<ludus::foundation::float64>(test::MAX_DISPLAY_ERROR) &&
               error <= test::MAX_DISPLAY_ERROR;
    }
};

bool ExerciseInstalledRemoteLatency() noexcept
{
    const ReplicationSchema schema{1, 1, 1, {{EXERCISE_FIELD_BITS}}};
    ReplicationRegistry registry;
    if (registry.Initialize(REPLICATION_FIRST_KIND, {&schema, 1}) == false)
    {
        return false;
    }
    ReplicationServer server{registry};
    LatencyConsumer first{registry};
    LatencyConsumer second{registry};
    ReplicationHistory authority;
    ReplicationId id;
    const ReplicationRule rule{ReplicationPolicy::CosmeticAlways};
    if (server.StartPeer(0, {}) == false || server.StartPeer(1, {}) == false ||
        server.Spawn(schema.Type, rule, {}, {{test::START_POSITION}}, id) == false ||
        second.Delivery.Link.Reset(test::ASYMMETRIC_LINK) != LinkStatus::Ok)
    {
        return false;
    }
    for (uint32 tick = 1; tick <= test::ROUTE_TICKS; ++tick)
    {
        const ReplicationState state{{static_cast<uint32>(test::GetRoutePosition(tick))}};
        if (server.SetObject(id, {}, state) == false ||
            authority.Record({ .Id = id, .Type = schema.Type, .Tick = tick, .State = state, .View = 1 }) == false ||
            first.Step(server, 0, id, tick) == false || second.Step(server, 1, id, tick) == false ||
            first.CheckPresentation(tick) == false || second.CheckPresentation(tick) == false)
        {
            return false;
        }
    }
    ReplicationSample rewind;
    ReplicationSample firstSample;
    ReplicationSample secondSample;
    return authority.ReadRewind(id, test::ROUTE_TICKS, test::SETTLE_TICK, MAX_REWIND_AGE_TICKS, true, rewind) == true &&
           first.Replica.Read(id, firstSample) == true && second.Replica.Read(id, secondSample) == true &&
           firstSample.State == rewind.State && secondSample.State == rewind.State &&
           first.PresentedPosition == rewind.State[0] && second.PresentedPosition == rewind.State[0];
}
} // namespace

int ExerciseInstalledNetwork() noexcept
{
    using namespace ludus::network;
    OwnedMessage encoded;
    const uint8 payload[] = {3, 1, 4};
    if (EncodeMessage({ .Lane = Channel::Input, .Session = 1, .Sequence = 42 }, payload, encoded.Bytes, encoded.Size) !=
        WireStatus::Ok)
    {
        return 8;
    }
    SendQueue queue;
    LinkSimulator link;
    OwnedMessage received;
    if (queue.Enqueue(encoded.GetBytes()) != QueueStatus::Ok ||
        queue.Dequeue(MAX_MESSAGE_BYTES, received) != QueueStatus::Ok ||
        link.Send(0, received.GetBytes()) != LinkStatus::Ok || link.Receive(0, received) != LinkStatus::Ok)
    {
        return 8;
    }
    MessageView view;
    SequenceWindow window;
    if (DecodeMessage(received.GetBytes(), view) != WireStatus::Ok || view.Header.Sequence != 42 ||
        view.Payload.size() != 3 || view.Payload[2] != 4 || window.Observe(42) != SequenceStatus::Newest ||
        window.Observe(42) != SequenceStatus::Duplicate)
    {
        return 8;
    }
    return ExerciseInstalledReplication() == true && ExerciseInstalledPrediction() == true &&
                   ExerciseInstalledRemoteLatency() == true
               ? 0
               : 8;
}
