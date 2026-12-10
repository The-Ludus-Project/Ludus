#pragma once

#include "internal/session.hpp"

#include <ludus/network/replication/replication.hpp>

namespace ludus::network::qualification
{
inline constexpr usize NATIVE_PEER = 0;
inline constexpr usize BROWSER_PEER = 1;
inline constexpr usize FIXTURE_PEERS = 2;
inline constexpr uint16 REPLICATION_KIND_BASE = 16;
inline constexpr uint16 SPAWN_READY_KIND = 32;
inline constexpr uint16 INPUT_KIND = 33;
inline constexpr uint16 SCHEMA_TYPE = 1;
inline constexpr uint8 CHOICE_LEFT = 1;
inline constexpr uint8 CHOICE_RIGHT = 2;
// Chromium's minimum exercised datagram capacity includes the gateway lane byte.
inline constexpr uint16 BROWSER_DATAGRAM_BYTES = 1024;
inline constexpr uint16 BROWSER_FRAME_BYTES = BROWSER_DATAGRAM_BYTES - sizeof(Channel);
inline constexpr usize COOKED_BYTES = 8;
inline constexpr usize TICKET_BYTES = 24;
using CookedBytes = StaticArray<uint8, COOKED_BYTES>;
using Ticket = StaticArray<uint8, TICKET_BYTES>;

bool OpenFixture(const CookedBytes& bytes, ReplicationRegistry& outRegistry, SessionSettings& outSettings) noexcept;
bool QueueReplication(void* contextOrNull, Channel lane, uint16 kind, BorrowedView<const uint8> bytes) noexcept;
bool IsChoice(uint8 choice) noexcept;

// One connection, one caller thread. The host supplies the physical lane and
// drains accepted outbound frames. Full ingress is backpressure for streams.
class Mailbox final : public SessionTransport
{
public:
    [[nodiscard]] TransportState Poll() noexcept override;
    [[nodiscard]] BorrowedView<const char> GetPeerIdentity() const noexcept override;
    TransportResult Receive(ReceivedFrame& outFrame) noexcept override;
    TransportResult Send(Channel lane, BorrowedView<const uint8> bytes) noexcept override;
    void Close() noexcept override;

    void Open() noexcept;
    TransportResult Push(Channel lane, BorrowedView<const uint8> bytes) noexcept;
    TransportResult Pop(ReceivedFrame& outFrame) noexcept;

private:
    struct Queue final
    {
        StaticArray<ReceivedFrame, SEND_QUEUE_CAPACITY_PER_CHANNEL> Frames{};
        usize Head = 0;
        usize Count = 0;

        TransportResult Push(Channel lane, BorrowedView<const uint8> bytes) noexcept;
        TransportResult Pop(ReceivedFrame& outFrame) noexcept;
    };

    TransportState mState = TransportState::Connecting;
    Queue mInbound;
    Queue mOutbound;
};

class Player final
{
public:
    Player(SessionTransport& inoutTransport, const ReplicationRegistry& registry) noexcept;
    bool Start(SessionSettings settings, const Ticket& ticket, bool hasMismatch) noexcept;
    void Pump(Timestamp now) noexcept;
    bool Submit(uint8 choice) noexcept;
    [[nodiscard]] bool Read(ReplicationSample& outSample) const noexcept;

    SessionInspector Inspector;
    Session Connection;

private:
    static bool validate(void* contextOrNull, Channel lane, uint16 kind, BorrowedView<const uint8> bytes) noexcept;
    static void deliver(void* contextOrNull, Channel lane, uint16 kind, BorrowedView<const uint8> bytes) noexcept;

    ReplicationClient mReplica;
    uint32 mTick = 0;
    bool mHasSentReady = false;
    bool mHasSubmitted = false;
};

class Authority final
{
public:
    explicit Authority(const ReplicationRegistry& registry) noexcept;
    bool Start() noexcept;
    bool Connect(usize peer, Session& inoutSession, BorrowedView<const char> identity, const Ticket& ticket) noexcept;
    void Pump(Timestamp now) noexcept;
    [[nodiscard]] bool IsReady(usize peer) const noexcept;
    [[nodiscard]] const SessionInspector& GetInspector(usize peer) const noexcept;
    [[nodiscard]] const ReplicationState& GetState() const noexcept;

    SessionSettings Settings;

private:
    struct Peer final
    {
        Authority* OwnerOrNull = nullptr;
        Session* ConnectionOrNull = nullptr;
        BorrowedView<const char> Identity;
        Ticket AdmissionTicket{};
        SessionInspector Inspector;
        Timestamp Expires;
        usize Index = 0;
        bool hasAdmitted = false;
        bool hasStarted = false;
        bool isReady = false;
    };

    static bool
    admit(void* contextOrNull, BorrowedView<const char> identity, BorrowedView<const uint8> ticket) noexcept;
    static bool validate(void* contextOrNull, Channel lane, uint16 kind, BorrowedView<const uint8> bytes) noexcept;
    static void deliver(void* contextOrNull, Channel lane, uint16 kind, BorrowedView<const uint8> bytes) noexcept;

    ReplicationServer mReplication;
    StaticArray<Peer, FIXTURE_PEERS> mPeers{};
    ReplicationId mObject;
    ReplicationState mState{};
    uint64 mEpoch = 1;
    uint32 mTick = 0;
    uint8 mPendingChoice = 0;
};
} // namespace ludus::network::qualification
