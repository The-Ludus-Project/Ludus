#include "fixture.hpp"

#include <ludus/foundation/time/time.hpp>

#include <emscripten.h>

namespace
{
using namespace ludus::network;
using namespace ludus::network::qualification;

Mailbox transport;
ReplicationRegistry registry;
SessionSettings settings;
CookedBytes cooked;
Ticket ticket;
StaticArray<uint8, BROWSER_FRAME_BYTES> ingress;
ReceivedFrame outbound;

Player& GetPlayer() noexcept
{
    static Player player(transport, registry);
    return player;
}
} // namespace

extern "C" {
EMSCRIPTEN_KEEPALIVE uint8* GetCookedBytes() noexcept
{
    return cooked.GetData();
}

EMSCRIPTEN_KEEPALIVE uint8* GetTicketBytes() noexcept
{
    return ticket.GetData();
}

EMSCRIPTEN_KEEPALIVE uint8* GetIngress() noexcept
{
    return ingress.GetData();
}

EMSCRIPTEN_KEEPALIVE int StartPlayer(int hasMismatch) noexcept
{
    if (OpenFixture(cooked, registry, settings) == false)
    {
        return 0;
    }
    transport.Open();
    const bool hasStarted = GetPlayer().Start(settings, ticket, hasMismatch != 0);
    ticket = {};
    return static_cast<int>(hasStarted);
}

EMSCRIPTEN_KEEPALIVE int PushFrame(uint8 lane, usize size) noexcept
{
    if (size > ingress.GetSize() || lane >= CHANNEL_COUNT)
    {
        return static_cast<int>(TransportResult::Failed);
    }
    return static_cast<int>(transport.Push(static_cast<Channel>(lane), {ingress.GetData(), size}));
}

EMSCRIPTEN_KEEPALIVE usize PopFrame() noexcept
{
    return transport.Pop(outbound) == TransportResult::Ok ? outbound.Message.Size : 0;
}

EMSCRIPTEN_KEEPALIVE uint8 GetOutboundLane() noexcept
{
    return static_cast<uint8>(outbound.Lane);
}

EMSCRIPTEN_KEEPALIVE const uint8* GetOutboundBytes() noexcept
{
    return outbound.Message.Bytes;
}

EMSCRIPTEN_KEEPALIVE void PumpPlayer() noexcept
{
    GetPlayer().Pump(ludus::foundation::time::Now());
}

EMSCRIPTEN_KEEPALIVE int SubmitChoice(uint8 choice) noexcept
{
    return static_cast<int>(GetPlayer().Submit(choice));
}

EMSCRIPTEN_KEEPALIVE int ReadReplica(usize field) noexcept
{
    ReplicationSample sample;
    if (field >= sample.State.GetSize() || GetPlayer().Read(sample) == false)
    {
        return -1;
    }
    return static_cast<int>(sample.State[field]);
}

EMSCRIPTEN_KEEPALIVE void ClosePlayer() noexcept
{
    GetPlayer().Connection.Close();
}
}
