#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/network/core/link_simulator.h>
#include <ludus/network/core/sequence.h>
#include <ludus/network/core/wire.h>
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

struct ReplicationTrace final
{
    const ReplicationRegistry& Registry;
    ReplicationClient& Client;
    usize Spawns = 0;
    usize Keyframes = 0;
    usize Snapshots = 0;
    usize Hides = 0;
    uint32 Sequence = 0;
};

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
    MessageView decoded;
    if (EncodeMessage(header, MakeSpan(payload), packet.Bytes, packet.Size) != WireStatus::Ok ||
        DecodeMessage(packet.GetBytes(), decoded) != WireStatus::Ok ||
        trace.Client.ValidateUpdate(decoded.Header.Lane, decoded.Header.Kind, MakeBorrowedView(decoded.Payload)) ==
            false)
    {
        return false;
    }
    trace.Client.ReceiveUpdate(decoded.Header.Lane, decoded.Header.Kind, MakeBorrowedView(decoded.Payload));
    ++trace.Sequence;
    trace.Spawns += decoded.Header.Kind == trace.Registry.GetKind(ReplicationKind::Spawn) ? 1 : 0;
    trace.Keyframes += decoded.Header.Kind == trace.Registry.GetKind(ReplicationKind::Keyframe) ? 1 : 0;
    trace.Snapshots += decoded.Header.Kind == trace.Registry.GetKind(ReplicationKind::Snapshot) ? 1 : 0;
    trace.Hides += decoded.Header.Kind == trace.Registry.GetKind(ReplicationKind::Hide) ? 1 : 0;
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
    return ExerciseInstalledReplication() == true ? 0 : 8;
}
