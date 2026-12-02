#pragma once

#include "network_latency_route.hpp"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/network/replication/replication.hpp>

namespace ludus::network::test
{
struct PacketArrival final
{
    uint32 ServerTick;
    uint64 ArrivalTick;
};

struct StateApplication final
{
    ReplicationSample Sample;
    uint64 ApplicationTick;
};

constexpr usize MAX_LATENCY_TRACE_EVENTS = static_cast<usize>(ROUTE_TICKS) * 2;
struct SnapshotTrace final
{
    ReplicationId Id;
    StaticArray<PacketArrival, MAX_LATENCY_TRACE_EVENTS> Arrivals{};
    StaticArray<StateApplication, MAX_LATENCY_TRACE_EVENTS> Applications{};
    usize ArrivalCount = 0;
    usize ApplicationCount = 0;
};

struct RemoteTraces final
{
    SnapshotTrace First;
    SnapshotTrace Second;
    uint32 DroppedPackets = 0;
    uint32 StalePackets = 0;
};

RemoteTraces CollectRemoteTraces(const LinkConfig& link);
} // namespace ludus::network::test
