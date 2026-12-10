#include "fixture.hpp"

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/hash/hash.hpp>
#include <ludus/foundation/time/time.hpp>

#include <cstring>

namespace ludus::network::qualification
{
namespace
{
constexpr char GATEWAY_IDENTITY[] = "n5-browser";
constexpr uint32 FIXTURE_FORMAT = 1;
constexpr usize OBJECT_FIELD_COUNT = 3;
constexpr uint8 STATE_FIELD_BITS = 8;
constexpr ReplicationId FIXTURE_OBJECT{ .Slot = 0, .Generation = 1 };
constexpr usize POSITION_FIELD = 0;
constexpr usize ACKNOWLEDGEMENT_FIELD = 1;
constexpr usize CHOICE_FIELD = 2;
constexpr Duration TICKET_LIFETIME = foundation::time::Seconds(15);
} // namespace

bool OpenFixture(const CookedBytes& bytes, ReplicationRegistry& outRegistry, SessionSettings& outSettings) noexcept
{
    const BorrowedView<const uint8> view{bytes.GetData(), bytes.GetSize()};
    uint32 format = 0;
    uint32 content = 0;
    if (foundation::TryReadLittleEndian(view, format) == false || format != FIXTURE_FORMAT ||
        foundation::TryReadLittleEndian({bytes.GetData() + sizeof(format), sizeof(content)}, content) == false ||
        content == 0)
    {
        return false;
    }
    const ReplicationSchema schema
    {
        .Type = SCHEMA_TYPE,
        .Version = 1,
        .FieldCount = OBJECT_FIELD_COUNT,
        .FieldBits = {{STATE_FIELD_BITS, STATE_FIELD_BITS, STATE_FIELD_BITS}},
    };
    if (outRegistry.Initialize(REPLICATION_KIND_BASE, {&schema, 1}) == false)
    {
        return false;
    }
    outSettings.ProtocolVersion = 1;
    outSettings.SchemaFingerprint = outRegistry.GetFingerprint();
    outSettings.ContentFingerprint = foundation::TableHash64({bytes.GetData(), bytes.GetSize()});
    outSettings.MessageBytes = BROWSER_FRAME_BYTES;
    return true;
}

bool QueueReplication(void* contextOrNull, Channel lane, uint16 kind, BorrowedView<const uint8> bytes) noexcept
{
    const SessionSendResult result = static_cast<Session*>(contextOrNull)->Queue(lane, kind, bytes);
    return result == SessionSendResult::Ok || result == SessionSendResult::ReplacedSnapshot;
}

bool IsChoice(uint8 choice) noexcept
{
    return choice == CHOICE_LEFT || choice == CHOICE_RIGHT;
}

TransportResult Mailbox::Queue::Push(Channel lane, BorrowedView<const uint8> bytes) noexcept
{
    if (bytes.IsValid() == false || bytes.GetSize() < MESSAGE_HEADER_BYTES || bytes.GetSize() > BROWSER_FRAME_BYTES)
    {
        return TransportResult::Failed;
    }
    if (Count == Frames.GetSize())
    {
        return TransportResult::WouldBlock;
    }
    ReceivedFrame& frame = Frames[(Head + Count) % Frames.GetSize()];
    frame.Lane = lane;
    frame.Message.Size = bytes.GetSize();
    std::memcpy(frame.Message.Bytes, bytes.GetDataOrNull(), bytes.GetSize());
    ++Count;
    return TransportResult::Ok;
}

TransportResult Mailbox::Queue::Pop(ReceivedFrame& outFrame) noexcept
{
    if (Count == 0)
    {
        return TransportResult::Empty;
    }
    outFrame = Frames[Head];
    Head = (Head + 1) % Frames.GetSize();
    --Count;
    return TransportResult::Ok;
}

TransportState Mailbox::Poll() noexcept
{
    return mState;
}

BorrowedView<const char> Mailbox::GetPeerIdentity() const noexcept
{
    return {GATEWAY_IDENTITY, sizeof(GATEWAY_IDENTITY) - 1};
}

TransportResult Mailbox::Receive(ReceivedFrame& outFrame) noexcept
{
    return mInbound.Pop(outFrame);
}

TransportResult Mailbox::Send(Channel lane, BorrowedView<const uint8> bytes) noexcept
{
    return mState == TransportState::Authenticated ? mOutbound.Push(lane, bytes) : TransportResult::Failed;
}

void Mailbox::Close() noexcept
{
    mState = TransportState::Closed;
    mInbound.Count = 0;
    mOutbound.Count = 0;
}

void Mailbox::Open() noexcept
{
    mState = TransportState::Authenticated;
}

TransportResult Mailbox::Push(Channel lane, BorrowedView<const uint8> bytes) noexcept
{
    return mState == TransportState::Authenticated ? mInbound.Push(lane, bytes) : TransportResult::Failed;
}

TransportResult Mailbox::Pop(ReceivedFrame& outFrame) noexcept
{
    return mOutbound.Pop(outFrame);
}

Player::Player(SessionTransport& inoutTransport, const ReplicationRegistry& registry) noexcept
    : Connection(inoutTransport), mReplica(registry)
{
}

bool Player::Start(SessionSettings settings, const Ticket& ticket, bool hasMismatch) noexcept
{
    if (hasMismatch == true)
    {
        settings.ContentFingerprint ^= 1;
    }
    return Connection.StartClient(settings,
                                  foundation::time::Now(),
                                  {ticket.GetData(), ticket.GetSize()},
                                  {
                                      .ContextOrNull = this,
                                      .ValidateOrNull = validate,
                                      .DeliverOrNull = deliver,
                                      .InspectorOrNull = &Inspector,
                                  });
}

void Player::Pump(Timestamp now) noexcept
{
    Connection.Pump(now);
    if (Connection.GetState() != SessionState::Active)
    {
        return;
    }
    // The initial Spawn and Keyframe share reliable ordering. Wait until both
    // arrived before starting replication feedback for this one-object fixture.
    ReplicationSample sample;
    if (Read(sample) == false)
    {
        return;
    }
    static_cast<void>(mReplica.SendFeedback(++mTick, { .ContextOrNull = &Connection, .SendOrNull = QueueReplication }));
    if (mHasSentReady == false)
    {
        mHasSentReady = Connection.Queue(Channel::Control, SPAWN_READY_KIND, {}) == SessionSendResult::Ok;
    }
    Connection.Pump(now);
}

bool Player::Submit(uint8 choice) noexcept
{
    if (mHasSentReady == false || mHasSubmitted == true || IsChoice(choice) == false)
    {
        return false;
    }
    mHasSubmitted = Connection.Queue(Channel::Input, INPUT_KIND, {&choice, 1}) == SessionSendResult::Ok;
    return mHasSubmitted;
}

bool Player::Read(ReplicationSample& outSample) const noexcept
{
    return mReplica.Read(FIXTURE_OBJECT, outSample);
}

bool Player::validate(void* contextOrNull, Channel lane, uint16 kind, BorrowedView<const uint8> bytes) noexcept
{
    const Player& player = *static_cast<Player*>(contextOrNull);
    return player.mReplica.ValidateUpdate(lane, kind, bytes);
}

void Player::deliver(void* contextOrNull, Channel lane, uint16 kind, BorrowedView<const uint8> bytes) noexcept
{
    Player& player = *static_cast<Player*>(contextOrNull);
    player.mReplica.ReceiveUpdate(lane, kind, bytes);
}

Authority::Authority(const ReplicationRegistry& registry) noexcept : mReplication(registry) {}

bool Authority::Start() noexcept
{
    mState[POSITION_FIELD] = 1;
    return mReplication.Spawn(SCHEMA_TYPE, { .Policy = ReplicationPolicy::GameplayCritical }, {}, mState, mObject) &&
           mObject == FIXTURE_OBJECT;
}

bool Authority::Connect(usize peer,
                        Session& inoutSession,
                        BorrowedView<const char> identity,
                        const Ticket& ticket) noexcept
{
    Peer& state = mPeers[peer];
    state.OwnerOrNull = this;
    state.ConnectionOrNull = &inoutSession;
    state.Identity = identity;
    state.AdmissionTicket = ticket;
    state.Index = peer;
    const Timestamp now = foundation::time::Now();
    return foundation::time::TryAdd(now, TICKET_LIFETIME, state.Expires) == foundation::time::TimeStatus::Ok &&
           inoutSession.StartServer(Settings,
                                    now,
                                    ++mEpoch,
                                    {
                                        .ContextOrNull = &state,
                                        .AdmitOrNull = admit,
                                        .ValidateOrNull = validate,
                                        .DeliverOrNull = deliver,
                                        .InspectorOrNull = &state.Inspector,
                                    });
}

bool Authority::admit(void* contextOrNull, BorrowedView<const char> identity, BorrowedView<const uint8> ticket) noexcept
{
    Peer& peer = *static_cast<Peer*>(contextOrNull);
    if (peer.hasAdmitted == true || foundation::time::Now().Nanoseconds >= peer.Expires.Nanoseconds ||
        identity.GetSize() != peer.Identity.GetSize() || ticket.GetSize() != peer.AdmissionTicket.GetSize() ||
        std::memcmp(identity.GetDataOrNull(), peer.Identity.GetDataOrNull(), identity.GetSize()) != 0 ||
        std::memcmp(ticket.GetDataOrNull(), peer.AdmissionTicket.GetData(), ticket.GetSize()) != 0)
    {
        return false;
    }
    peer.hasAdmitted = true;
    peer.AdmissionTicket = {};
    return true;
}

bool Authority::validate(void* contextOrNull, Channel lane, uint16 kind, BorrowedView<const uint8> bytes) noexcept
{
    const Peer& peer = *static_cast<Peer*>(contextOrNull);
    if (kind == SPAWN_READY_KIND)
    {
        return lane == Channel::Control && bytes.IsEmpty() == true && peer.isReady == false;
    }
    if (kind == INPUT_KIND)
    {
        const Authority& authority = *peer.OwnerOrNull;
        return lane == Channel::Input && bytes.GetSize() == 1 && IsChoice(bytes[0]) == true && peer.isReady == true &&
               authority.mPendingChoice == 0 && authority.mState[ACKNOWLEDGEMENT_FIELD] == 0;
    }
    return peer.OwnerOrNull->mReplication.ValidateFeedback(lane, kind, bytes);
}

void Authority::deliver(void* contextOrNull, Channel lane, uint16 kind, BorrowedView<const uint8> bytes) noexcept
{
    Peer& peer = *static_cast<Peer*>(contextOrNull);
    if (kind == SPAWN_READY_KIND)
    {
        peer.isReady = true;
    }
    else if (kind == INPUT_KIND)
    {
        peer.OwnerOrNull->mPendingChoice = bytes[0];
    }
    else
    {
        peer.OwnerOrNull->mReplication.ReceiveFeedback(peer.Index, lane, kind, bytes);
    }
}

void Authority::Pump(Timestamp now) noexcept
{
    ++mTick;
    for (Peer& peer : mPeers)
    {
        if (peer.ConnectionOrNull == nullptr)
        {
            continue;
        }
        Session& session = *peer.ConnectionOrNull;
        session.Pump(now);
        if (session.GetState() == SessionState::Active && peer.hasStarted == false)
        {
            peer.hasStarted = mReplication.StartPeer(peer.Index, {});
        }
        if (session.GetState() == SessionState::Closed && peer.hasStarted == true)
        {
            mReplication.StopPeer(peer.Index);
            peer.hasStarted = false;
            peer.isReady = false;
        }
    }
    if (mPendingChoice != 0)
    {
        ReplicationState next = mState;
        next[POSITION_FIELD] = mPendingChoice == CHOICE_LEFT ? 0 : 2;
        next[ACKNOWLEDGEMENT_FIELD] = 1;
        next[CHOICE_FIELD] = mPendingChoice;
        if (mReplication.SetObject(mObject, {}, next) == true)
        {
            mState = next;
            mPendingChoice = 0;
        }
    }
    for (Peer& peer : mPeers)
    {
        if (peer.hasStarted == true)
        {
            Session& session = *peer.ConnectionOrNull;
            const ReplicationBudget budget{ .PayloadBytes = session.GetPayloadCapacity() };
            const ReplicationSender sender{ .ContextOrNull = &session, .SendOrNull = QueueReplication };
            static_cast<void>(mReplication.SendTick(peer.Index, budget, mTick, sender));
            session.Pump(now);
        }
    }
}

bool Authority::IsReady(usize peer) const noexcept
{
    return mPeers[peer].isReady;
}

const SessionInspector& Authority::GetInspector(usize peer) const noexcept
{
    return mPeers[peer].Inspector;
}

const ReplicationState& Authority::GetState() const noexcept
{
    return mState;
}
} // namespace ludus::network::qualification
