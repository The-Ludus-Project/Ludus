#include "fixture.hpp"
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>

#include <ludus/foundation/time/time.hpp>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace
{
using namespace ludus::network;
using namespace ludus::network::qualification;
using ludus::foundation::time::Now;

constexpr usize INITIAL_PEERS = 16;
constexpr usize SCALE_PEERS = 128;
constexpr usize PROPOSED_OBJECTS = 1000;
constexpr usize LOAD_MESSAGE_BYTES = 1024;
constexpr usize MAX_SNAPSHOT_BATCHES = 24;
constexpr uint32 SIMULATION_HZ = 60;
constexpr uint32 SNAPSHOT_HZ = 20;
constexpr uint32 SNAPSHOT_INTERVAL = SIMULATION_HZ / SNAPSHOT_HZ;
constexpr uint32 RUN_SECONDS = 10;
constexpr usize SAMPLE_COUNT = RUN_SECONDS * SIMULATION_HZ;
constexpr uint64 TICK_BUDGET_NS = ludus::foundation::time::Seconds(1).Nanoseconds / SIMULATION_HZ;
constexpr uint32 WARMUP_TICKS = SIMULATION_HZ;
constexpr uint32 FIELD_STATES = 256;
constexpr uint32 AGE_LIMIT_TICKS = SNAPSHOT_INTERVAL * 2;
constexpr usize PERCENT = 100;
constexpr usize MEDIAN = 50;
constexpr usize P95 = 95;
constexpr usize P99 = 99;

struct Peer final
{
    explicit Peer(const ReplicationRegistry& registry) noexcept : Replica(registry) {}

    ReplicationClient Replica;
    ReplicationServer* ServerOrNull = nullptr;
    usize Index = 0;
    uint64 DecodeNanoseconds = 0;
    uint64 Bytes = 0;
    uint64 Frames = 0;
    uint64 Inputs = 0;
};

bool ReceiveUpdate(void* contextOrNull, Channel lane, uint16 kind, BorrowedView<const uint8> payload) noexcept
{
    Peer& peer = *static_cast<Peer*>(contextOrNull);
    const Timestamp start = Now();
    if (peer.Replica.ValidateUpdate(lane, kind, payload) == false)
    {
        return false;
    }
    peer.Replica.ReceiveUpdate(lane, kind, payload);
    peer.DecodeNanoseconds += Now().Nanoseconds - start.Nanoseconds;
    peer.Bytes += MESSAGE_HEADER_BYTES + payload.GetSize();
    ++peer.Frames;
    return true;
}

bool ReceiveFeedback(void* contextOrNull, Channel lane, uint16 kind, BorrowedView<const uint8> payload) noexcept
{
    Peer& peer = *static_cast<Peer*>(contextOrNull);
    if (peer.ServerOrNull->ValidateFeedback(lane, kind, payload) == false)
    {
        return false;
    }
    peer.ServerOrNull->ReceiveFeedback(peer.Index, lane, kind, payload);
    return true;
}

bool AdmitInput(uint32 expectedTick, Peer& inoutPeer) noexcept
{
    constexpr uint8 TICK_BITS = 32;
    constexpr usize INPUT_BYTES = sizeof(expectedTick);
    StaticArray<uint8, INPUT_BYTES> payload{};
    BitWriter writer({payload.GetData(), payload.GetSize()});
    uint32 observed = 0;
    if (writer.WriteBits(expectedTick, TICK_BITS) != WireStatus::Ok)
    {
        return false;
    }
    BitReader reader({payload.GetData(), payload.GetSize()});
    if (reader.ReadBits(TICK_BITS, observed) != WireStatus::Ok || observed != expectedTick)
    {
        return false;
    }
    ++inoutPeer.Inputs;
    return true;
}

struct Performance final
{
    StaticArray<uint64, SAMPLE_COUNT> Tick{};
    StaticArray<uint64, SAMPLE_COUNT> Decode{};
    StaticArray<uint64, SAMPLE_COUNT> Driver{};
    StaticArray<uint64, SAMPLE_COUNT> PeakClientDecode{};
    uint64 Bytes = 0;
    uint64 Frames = 0;
    uint64 Inputs = 0;
    uint32 MaximumAge = 0;
};

bool Measure(const ReplicationRegistry& registry, usize peerCount, usize objectCount, Performance& outPerformance)
{
    ReplicationServer server(registry);
    ludus::foundation::Array<ReplicationId> objects;
    ludus::foundation::Array<ludus::foundation::UniquePtr<Peer>> peers;
    if (server.ReserveStorage(peerCount, objectCount) == false || objects.TryResize(objectCount) == false ||
        peers.TryResize(peerCount) == false)
    {
        return false;
    }
    for (ReplicationId& object : objects)
    {
        if (server.Spawn(SCHEMA_TYPE, { .Policy = ReplicationPolicy::CosmeticAlways }, {}, {}, object) == false)
        {
            return false;
        }
    }
    for (usize index = 0; index < peers.GetSize(); ++index)
    {
        peers[index].Reset(new Peer(registry)); // Benchmark setup, outside the measured loop.
        Peer& peer = *peers[index];
        peer.ServerOrNull = &server;
        peer.Index = index;
        if (peer.Replica.ReserveStorage(objectCount) == false || server.StartPeer(index, {}) == false)
        {
            return false;
        }
    }
    const usize batchCount = objects.GetSize() > MAX_REPLICATION_OBJECTS ? MAX_SNAPSHOT_BATCHES : 1;
    const usize messages = DEFAULT_REPLICATION_MESSAGES_PER_TICK + batchCount;
    const ReplicationBudget budget
    {
        .Messages = messages,
        .Bytes = messages * LOAD_MESSAGE_BYTES,
        .PayloadBytes = LOAD_MESSAGE_BYTES - MESSAGE_HEADER_BYTES,
        .SnapshotBatches = batchCount,
    };
    // Each client can acknowledge one baseline per tick. Complete lifecycle
    // publication and that acknowledgement backlog before measuring steady state.
    const uint32 warmupTicks = WARMUP_TICKS + static_cast<uint32>(objectCount);
    for (uint32 tick = 1; tick <= warmupTicks + SAMPLE_COUNT; ++tick)
    {
        const Timestamp start = Now();
        const bool isSnapshotTick = tick % SNAPSHOT_INTERVAL == 0;
        if (isSnapshotTick == true)
        {
            ReplicationState state{};
            state[0] = tick % FIELD_STATES;
            for (const ReplicationId object : objects)
            {
                if (server.SetObject(object, {}, state) == false)
                {
                    return false;
                }
            }
        }
        uint64 decode = 0;
        uint64 slowestClient = 0;
        for (const ludus::foundation::UniquePtr<Peer>& owner : peers)
        {
            Peer& peer = *owner;
            peer.DecodeNanoseconds = 0;
            if (AdmitInput(tick, peer) == false)
            {
                return false;
            }
            static_cast<void>(peer.Replica.SendFeedback(tick,
                                                        {
                                                            .ContextOrNull = &peer,
                                                            .SendOrNull = ReceiveFeedback,
                                                        }));
            if (isSnapshotTick == true)
            {
                static_cast<void>(
                    server.SendTick(peer.Index, budget, tick, { .ContextOrNull = &peer, .SendOrNull = ReceiveUpdate }));
            }
            decode += peer.DecodeNanoseconds;
            slowestClient = std::max(slowestClient, peer.DecodeNanoseconds);
        }
        const uint64 elapsed = Now().Nanoseconds - start.Nanoseconds;
        if (tick > warmupTicks)
        {
            const usize index = tick - warmupTicks - 1;
            outPerformance.Tick[index] = elapsed - decode;
            outPerformance.Driver[index] = elapsed;
            outPerformance.Decode[index] = decode;
            outPerformance.PeakClientDecode[index] = slowestClient;
            if (isSnapshotTick == true)
            {
                for (const ludus::foundation::UniquePtr<Peer>& owner : peers)
                {
                    for (const ReplicationId object : objects)
                    {
                        ReplicationSample sample;
                        if (owner->Replica.Read(object, sample) == false ||
                            sample.State[0] != sample.Tick % FIELD_STATES)
                        {
                            return false;
                        }
                        outPerformance.MaximumAge = std::max(outPerformance.MaximumAge, tick - sample.Tick);
                    }
                }
            }
        }
        if (tick == warmupTicks)
        {
            for (const ludus::foundation::UniquePtr<Peer>& owner : peers)
            {
                owner->Bytes = 0;
                owner->Frames = 0;
                owner->Inputs = 0;
            }
        }
    }
    for (const ludus::foundation::UniquePtr<Peer>& owner : peers)
    {
        outPerformance.Bytes += owner->Bytes;
        outPerformance.Frames += owner->Frames;
        outPerformance.Inputs += owner->Inputs;
    }
    return true;
}

uint64 Percentile(const StaticArray<uint64, SAMPLE_COUNT>& values, usize percent) noexcept
{
    return values[(values.GetSize() * percent + PERCENT - 1) / PERCENT - 1];
}

int Run(const char* name, usize peers, usize objects)
{
    std::printf("{\"profile\":\"%s\",\"peers\":%zu,\"objects\":%zu,\"simulation_hz\":%u,\"snapshot_hz\":%u,",
                name,
                peers,
                objects,
                SIMULATION_HZ,
                SNAPSHOT_HZ);
    if (peers > MAX_CONFIGURED_REPLICATION_PEERS || objects > MAX_CONFIGURED_REPLICATION_OBJECTS)
    {
        std::printf("\"result\":\"capacity-rejected\",\"peer_capacity\":%zu,\"object_capacity\":%zu}\n",
                    MAX_CONFIGURED_REPLICATION_PEERS,
                    MAX_CONFIGURED_REPLICATION_OBJECTS);
        return 2;
    }
    ReplicationRegistry registry;
    SessionSettings settings;
    const CookedBytes cooked{{1, 0, 0, 0, 1, 0, 0, 0}};
    Performance performance;
    if (OpenFixture(cooked, registry, settings) == false || Measure(registry, peers, objects, performance) == false)
    {
        std::puts("\"result\":\"invalid-run\"}");
        return 1;
    }
    std::sort(performance.Tick.begin(), performance.Tick.end());
    std::sort(performance.Decode.begin(), performance.Decode.end());
    std::sort(performance.Driver.begin(), performance.Driver.end());
    std::sort(performance.PeakClientDecode.begin(), performance.PeakClientDecode.end());
    const bool hasPassed = Percentile(performance.Tick, P99) < TICK_BUDGET_NS &&
                           performance.MaximumAge <= AGE_LIMIT_TICKS && performance.Inputs == peers * SAMPLE_COUNT;
    std::printf("\"result\":\"%s\",\"sample_ticks\":%zu,\"input_round_trips\":%llu,\"outbound_frames\":%llu,"
                "\"outbound_application_bytes\":%llu,\"max_replica_age_ticks\":%u,\"tick_budget_ns\":%llu,"
                "\"tick_ns\":[%llu,%llu,%llu],\"decode_ns\":[%llu,%llu,%llu],"
                "\"driver_ns\":[%llu,%llu,%llu],\"slowest_client_decode_ns\":[%llu,%llu,%llu]}\n",
                hasPassed ? "pass" : "fail",
                SAMPLE_COUNT,
                static_cast<unsigned long long>(performance.Inputs),
                static_cast<unsigned long long>(performance.Frames),
                static_cast<unsigned long long>(performance.Bytes),
                performance.MaximumAge,
                static_cast<unsigned long long>(TICK_BUDGET_NS),
                static_cast<unsigned long long>(Percentile(performance.Tick, MEDIAN)),
                static_cast<unsigned long long>(Percentile(performance.Tick, P95)),
                static_cast<unsigned long long>(Percentile(performance.Tick, P99)),
                static_cast<unsigned long long>(Percentile(performance.Decode, MEDIAN)),
                static_cast<unsigned long long>(Percentile(performance.Decode, P95)),
                static_cast<unsigned long long>(Percentile(performance.Decode, P99)),
                static_cast<unsigned long long>(Percentile(performance.Driver, MEDIAN)),
                static_cast<unsigned long long>(Percentile(performance.Driver, P95)),
                static_cast<unsigned long long>(Percentile(performance.Driver, P99)),
                static_cast<unsigned long long>(Percentile(performance.PeakClientDecode, MEDIAN)),
                static_cast<unsigned long long>(Percentile(performance.PeakClientDecode, P95)),
                static_cast<unsigned long long>(Percentile(performance.PeakClientDecode, P99)));
    return hasPassed ? 0 : 1;
}
} // namespace

int main(int argumentCount, char** arguments)
{
    if (argumentCount != 2)
    {
        std::fputs("Choose initial-16, scale-128, or current-limit.\n", stderr);
        return 1;
    }
    if (std::strcmp(arguments[1], "initial-16") == 0)
    {
        return Run(arguments[1], INITIAL_PEERS, PROPOSED_OBJECTS);
    }
    if (std::strcmp(arguments[1], "scale-128") == 0)
    {
        return Run(arguments[1], SCALE_PEERS, PROPOSED_OBJECTS);
    }
    if (std::strcmp(arguments[1], "current-limit") == 0)
    {
        return Run(arguments[1], MAX_REPLICATION_PEERS, MAX_REPLICATION_OBJECTS);
    }
    std::fputs("Unknown profile. Choose initial-16, scale-128, or current-limit.\n", stderr);
    return 1;
}
