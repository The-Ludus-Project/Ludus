#include "internal/replication_wire.hpp"

#include <ludus/foundation/base/checked_integer.hpp>

#include <ludus/foundation/containers/span_compatibility.hpp>

namespace ludus::network
{
namespace
{
using foundation::int64;
using foundation::MakeSpan;
using namespace replication;

constexpr uint32 LAST_GENERATION = ~uint32{0};

usize GetPayloadCapacity(const ReplicationBudget& budget, const ReplicationTraffic& traffic) noexcept
{
    if (traffic.Messages >= budget.Messages || budget.Bytes - traffic.Bytes <= MESSAGE_HEADER_BYTES)
    {
        return 0;
    }
    const usize remaining = budget.Bytes - traffic.Bytes - MESSAGE_HEADER_BYTES;
    const usize limit = budget.PayloadBytes < MAX_PAYLOAD_BYTES ? budget.PayloadBytes : MAX_PAYLOAD_BYTES;
    return remaining < limit ? remaining : limit;
}

bool SendLifecycle(const ReplicationRegistry& registry,
                   const ReplicationSender& sender,
                   usize capacity,
                   const ObjectViewKey& key,
                   ReplicationKind kind,
                   uint16 type,
                   ReplicationTraffic& inoutTraffic) noexcept
{
    Payload payload{};
    BitWriter writer{MakeSpan(BorrowedView<uint8>{payload.GetData(), capacity})};
    if (WriteKey(writer, key) == false ||
        (kind == ReplicationKind::Spawn && writer.WriteBits(type, TYPE_BITS) != WireStatus::Ok))
    {
        return false;
    }
    return TrySend(registry, sender, Channel::Control, kind, {payload.GetData(), writer.GetByteCount()}, inoutTraffic);
}

bool SendState(const ReplicationRegistry& registry,
               const ReplicationSender& sender,
               usize capacity,
               const ReplicationSchema& schema,
               const StateRecord& record,
               ReplicationKind kind,
               uint32 tick,
               ReplicationTraffic& inoutTraffic) noexcept
{
    Payload payload{};
    BitWriter writer{MakeSpan(BorrowedView<uint8>{payload.GetData(), capacity})};
    if (writer.WriteBits(tick, FIELD_WIDTH_BITS) != WireStatus::Ok || WriteState(writer, schema, record) == false ||
        writer.AlignToByte() != WireStatus::Ok)
    {
        return false;
    }
    return TrySend(registry, sender, Channel::Control, kind, {payload.GetData(), writer.GetByteCount()}, inoutTraffic);
}
} // namespace

bool IsReplicationRelevant(const ReplicationRule& rule,
                           const ReplicationRelevance& object,
                           const ReplicationRelevance& peer) noexcept
{
    switch (rule.Policy)
    {
        case ReplicationPolicy::GameplayCritical:
        case ReplicationPolicy::CosmeticAlways:
            return true;
        // Thank you to Thomas A. Funkhouser, RING, I3D 1995, pp. 85–92, for server-owned selection,
        // and Graham Morgan, Fengyun Lu and Kier Storey, Interest Management Middleware for
        // Networked Games, I3D 2005, for spatial groups. An authored membership union selects a peer once.
        // https://collaborate.princeton.edu/en/publications/ring-a-client-server-system-for-multi-user-virtual-environments/
        // https://research.ncl.ac.uk/game/research/publications/E3997d01.pdf
        case ReplicationPolicy::CosmeticGroups:
            return (object.Groups & peer.Groups) != 0;
        case ReplicationPolicy::CosmeticProximity: {
            // Thank you to Yohai Makbily, Craig Gotsman and Reuven Bar-Yehuda, Geometric Algorithms
            // for Message Filtering in Decentralized Virtual Environments, I3D 1999, Fig. 1.
            // Recompute from both accepted positions every tick; no irrelevance certificate survives motion.
            // https://www.cs.princeton.edu/courses/archive/spring01/cs598b/papers/makbily99.pdf
            const int64 extent = rule.ProximityExtent;
            for (usize axis = 0; axis < RELEVANCE_AXIS_COUNT; ++axis)
            {
                const int64 separation = static_cast<int64>(object.PositionWorld[axis]) - peer.PositionWorld[axis];
                if (separation < -extent || separation > extent)
                {
                    return false;
                }
            }
            return true;
        }
    }
    return false;
}

ReplicationServer::ReplicationServer(const ReplicationRegistry& registry) noexcept : mRegistry(registry) {}

bool ReplicationServer::ReserveStorage(usize peers, usize objects) noexcept
{
    if (mHasStarted == true || mExpandedViews.GetSize() != 0 || peers < MAX_REPLICATION_PEERS ||
        peers > MAX_CONFIGURED_REPLICATION_PEERS || objects < MAX_REPLICATION_OBJECTS ||
        objects > MAX_CONFIGURED_REPLICATION_OBJECTS)
    {
        return false;
    }
    if (peers == MAX_REPLICATION_PEERS && objects == MAX_REPLICATION_OBJECTS)
    {
        return true;
    }
    usize viewCount = 0;
    foundation::Array<Object> objectStorage;
    foundation::Array<Peer> peerStorage;
    foundation::Array<ObjectView> viewStorage;
    if (foundation::TryMultiply(peers, objects, viewCount) == false || objectStorage.TryResize(objects) == false ||
        peerStorage.TryResize(peers) == false || viewStorage.TryResize(viewCount) == false)
    {
        return false;
    }
    mExpandedObjects = foundation::Move(objectStorage);
    mExpandedPeers = foundation::Move(peerStorage);
    mExpandedViews = foundation::Move(viewStorage);
    return true;
}

BorrowedView<ReplicationServer::Object> ReplicationServer::getObjects() noexcept
{
    return mExpandedObjects.GetSize() != 0 ? BorrowedView<Object>{mExpandedObjects} : BorrowedView<Object>{mObjects};
}

BorrowedView<const ReplicationServer::Object> ReplicationServer::getObjects() const noexcept
{
    return mExpandedObjects.GetSize() != 0 ? BorrowedView<const Object>{mExpandedObjects}
                                           : BorrowedView<const Object>{mObjects};
}

BorrowedView<ReplicationServer::Peer> ReplicationServer::getPeers() noexcept
{
    return mExpandedPeers.GetSize() != 0 ? BorrowedView<Peer>{mExpandedPeers} : BorrowedView<Peer>{mPeers};
}

BorrowedView<ReplicationServer::ObjectView> ReplicationServer::getViews(usize peerIndex) noexcept
{
    const usize objects = getObjects().GetSize();
    ObjectView* storage = mExpandedViews.GetSize() != 0 ? mExpandedViews.GetData() : mViews.GetData();
    return {storage + peerIndex * objects, objects};
}

ReplicationServer::Object* ReplicationServer::findObjectOrNull(ReplicationId id) noexcept
{
    const BorrowedView<Object> objects = getObjects();
    if (id.Slot >= objects.GetSize())
    {
        return nullptr;
    }
    Object& object = objects[id.Slot];
    return object.Type != 0 && id.Generation == object.Generation ? &object : nullptr;
}

bool ReplicationServer::Spawn(uint16 type,
                              const ReplicationRule& rule,
                              const ReplicationRelevance& relevance,
                              const ReplicationState& state,
                              ReplicationId& outId) noexcept
{
    const ReplicationSchema* schemaOrNull = mRegistry.FindSchemaOrNull(type);
    if (schemaOrNull == nullptr || IsStateValid(*schemaOrNull, state) == false ||
        rule.Policy > ReplicationPolicy::CosmeticProximity)
    {
        return false;
    }
    const BorrowedView<Object> objects = getObjects();
    for (usize index = 0; index < objects.GetSize(); ++index)
    {
        Object& object = objects[index];
        if (object.Type == 0 && object.Generation != LAST_GENERATION)
        {
            object = {object.Generation + 1, type, rule, relevance, state};
            outId = {static_cast<uint16>(index), object.Generation};
            mHasStarted = true;
            return true;
        }
    }
    return false;
}

bool ReplicationServer::SetObject(ReplicationId id,
                                  const ReplicationRelevance& relevance,
                                  const ReplicationState& state) noexcept
{
    Object* objectOrNull = findObjectOrNull(id);
    if (objectOrNull == nullptr)
    {
        return false;
    }
    const ReplicationSchema* schemaOrNull = mRegistry.FindSchemaOrNull(objectOrNull->Type);
    if (schemaOrNull == nullptr || IsStateValid(*schemaOrNull, state) == false)
    {
        return false;
    }
    objectOrNull->Relevance = relevance;
    objectOrNull->State = state;
    return true;
}

bool ReplicationServer::Despawn(ReplicationId id) noexcept
{
    Object* objectOrNull = findObjectOrNull(id);
    if (objectOrNull == nullptr)
    {
        return false;
    }
    objectOrNull->Type = 0;
    return true;
}

bool ReplicationServer::StartPeer(usize peerIndex, const ReplicationRelevance& relevance) noexcept
{
    const BorrowedView<Peer> peers = getPeers();
    if (peerIndex >= peers.GetSize())
    {
        return false;
    }
    StopPeer(peerIndex);
    Peer& peer = peers[peerIndex];
    peer.Relevance = relevance;
    peer.isActive = true;
    mHasStarted = true;
    return true;
}

bool ReplicationServer::SetPeer(usize peerIndex, const ReplicationRelevance& relevance) noexcept
{
    const BorrowedView<Peer> peers = getPeers();
    if (peerIndex >= peers.GetSize() || peers[peerIndex].isActive == false)
    {
        return false;
    }
    peers[peerIndex].Relevance = relevance;
    return true;
}

void ReplicationServer::StopPeer(usize peerIndex) noexcept
{
    const BorrowedView<Peer> peers = getPeers();
    if (peerIndex < peers.GetSize())
    {
        peers[peerIndex] = {};
        for (ObjectView& view : getViews(peerIndex))
        {
            view = {};
        }
    }
}

bool ReplicationServer::ValidateFeedback(Channel lane, uint16 kind, BorrowedView<const uint8> payload) const noexcept
{
    Feedback feedback;
    return DecodeFeedback(mRegistry, lane, kind, payload, feedback, getObjects().GetSize());
}

void ReplicationServer::ReceiveFeedback(usize peerIndex,
                                        Channel lane,
                                        uint16 kind,
                                        BorrowedView<const uint8> payload) noexcept
{
    const BorrowedView<Peer> peers = getPeers();
    Feedback feedback;
    if (peerIndex >= peers.GetSize() || peers[peerIndex].isActive == false ||
        DecodeFeedback(mRegistry, lane, kind, payload, feedback, getObjects().GetSize()) == false)
    {
        return;
    }

    Peer& peer = peers[peerIndex];
    ObjectView& view = getViews(peerIndex)[feedback.Key.Id.Slot];
    if (view.View != feedback.Key.View || view.Generation != feedback.Key.Id.Generation || view.shouldHide == true ||
        view.BaselineTick == 0 || feedback.BaselineTick > view.BaselineTick)
    {
        return;
    }
    if (feedback.isRequest == false)
    {
        if (feedback.BaselineTick == view.BaselineTick)
        {
            view.hasAcknowledgement = true;
            view.shouldRepair = false;
        }
        return;
    }

    // Thank you to Michael J. Franklin and Stanley B. Zdonik, A Framework for Scalable
    // Dissemination-Based Systems, SIGMOD 1997, §§2.1–2.3. Keep on-demand repair separate
    // from server-driven updates and charge each request to its own peer.
    // https://doi.org/10.1145/263698.263725
    if (peer.hasAcceptedRequest == false)
    {
        peer.hasAcceptedRequest = true;
        view.shouldRepair = true;
    }
}

void ReplicationServer::sendControl(Peer& inoutPeer,
                                    BorrowedView<ObjectView> views,
                                    uint32 tick,
                                    const ReplicationBudget& budget,
                                    const ReplicationSender& sender,
                                    ReplicationTraffic& inoutTraffic) noexcept
{
    const BorrowedView<const Object> objects = getObjects();
    const usize start = inoutPeer.ControlCursor;
    for (usize offset = 0; offset < objects.GetSize(); ++offset)
    {
        const usize index = WrapCursor(start + offset, objects.GetSize());
        const Object& object = objects[index];
        ObjectView& view = views[index];
        const usize capacity = GetPayloadCapacity(budget, inoutTraffic);
        if (capacity == 0)
        {
            break;
        }

        const usize messagesBefore = inoutTraffic.Messages;
        const ReplicationId id{static_cast<uint16>(index), view.Generation};
        const ObjectViewKey key{id, view.View};
        if (view.shouldHide == true)
        {
            if (SendLifecycle(mRegistry, sender, capacity, key, ReplicationKind::Hide, 0, inoutTraffic) == true)
            {
                view = {};
            }
        }
        else if (view.View == 0)
        {
            const ObjectViewKey nextKey{{id.Slot, object.Generation}, tick};
            if (object.Type != 0 && IsReplicationRelevant(object.Rule, object.Relevance, inoutPeer.Relevance) == true &&
                SendLifecycle(mRegistry,
                              sender,
                              capacity,
                              nextKey,
                              ReplicationKind::Spawn,
                              object.Type,
                              inoutTraffic) == true)
            {
                view.Generation = object.Generation;
                view.View = tick;
            }
        }
        else
        {
            const ReplicationSchema* schemaOrNull = mRegistry.FindSchemaOrNull(object.Type);
            if (schemaOrNull != nullptr)
            {
                const bool isKeyframe = view.BaselineTick == 0 || view.shouldRepair == true;
                const bool isRequired = object.Rule.Policy == ReplicationPolicy::GameplayCritical &&
                                        ComputeDifferenceMask(*schemaOrNull, view.LastRequired, object.State) != 0;
                if (isKeyframe == true || isRequired == true)
                {
                    const uint32 baseline = isKeyframe == true ? tick : view.BaselineTick;
                    const uint32 mask = isKeyframe == true || view.hasAcknowledgement == false
                                            ? ComputeFullMask(*schemaOrNull)
                                            : ComputeDifferenceMask(*schemaOrNull, view.Baseline, object.State);
                    const ReplicationKind kind =
                        isKeyframe == true ? ReplicationKind::Keyframe : ReplicationKind::Required;
                    if (SendState(mRegistry,
                                  sender,
                                  capacity,
                                  *schemaOrNull,
                                  {key, object.Type, baseline, mask, object.State},
                                  kind,
                                  tick,
                                  inoutTraffic) == true)
                    {
                        view.LastRequired = object.State;
                        if (isKeyframe == true)
                        {
                            view.Baseline = object.State;
                            view.BaselineTick = baseline;
                            view.hasAcknowledgement = false;
                            view.shouldRepair = false;
                        }
                    }
                }
            }
        }
        if (inoutTraffic.Messages != messagesBefore)
        {
            inoutPeer.ControlCursor = WrapCursor(index + 1, objects.GetSize());
        }
    }
}

void ReplicationServer::sendSnapshot(Peer& inoutPeer,
                                     BorrowedView<const ObjectView> views,
                                     uint32 tick,
                                     const ReplicationBudget& budget,
                                     const ReplicationSender& sender,
                                     ReplicationTraffic& inoutTraffic) const noexcept
{
    const BorrowedView<const Object> objects = getObjects();
    const usize start = inoutPeer.SnapshotCursor;
    usize offset = 0;
    for (usize batch = 0; batch < budget.SnapshotBatches && offset < objects.GetSize(); ++batch)
    {
        const usize capacity = GetPayloadCapacity(budget, inoutTraffic);
        Payload payload{};
        const BorrowedView<uint8> bytes{payload.GetData(), capacity};
        BitWriter writer{MakeSpan(bytes)};
        if (writer.WriteBits(tick, FIELD_WIDTH_BITS) != WireStatus::Ok ||
            writer.WriteBits(0, COUNT_BITS) != WireStatus::Ok)
        {
            return;
        }

        uint32 count = 0;
        for (; offset < objects.GetSize() && count < MAX_RECORDS_PER_SNAPSHOT; ++offset)
        {
            const usize index = WrapCursor(start + offset, objects.GetSize());
            const Object& object = objects[index];
            const ObjectView& view = views[index];
            if (view.BaselineTick == 0 || view.BaselineTick == tick || view.shouldHide == true ||
                object.Rule.Policy == ReplicationPolicy::GameplayCritical)
            {
                continue;
            }
            const ReplicationSchema* schemaOrNull = mRegistry.FindSchemaOrNull(object.Type);
            if (schemaOrNull == nullptr)
            {
                continue;
            }
            const uint32 mask = view.hasAcknowledgement == true
                                    ? ComputeDifferenceMask(*schemaOrNull, view.Baseline, object.State)
                                    : ComputeFullMask(*schemaOrNull);
            const StateRecord state{{{static_cast<uint16>(index), object.Generation}, view.View},
                                    object.Type,
                                    view.BaselineTick,
                                    mask,
                                    object.State};
            BitWriter candidate = writer;
            if (WriteState(candidate, *schemaOrNull, state) == false)
            {
                if (count > 0)
                {
                    break;
                }
                continue;
            }
            writer = candidate;
            ++count;
        }

        BitWriter header{MakeSpan(bytes)};
        if (count == 0 || writer.AlignToByte() != WireStatus::Ok ||
            header.WriteBits(tick, FIELD_WIDTH_BITS) != WireStatus::Ok ||
            header.WriteBits(count, COUNT_BITS) != WireStatus::Ok ||
            TrySend(mRegistry,
                    sender,
                    Channel::Snapshot,
                    ReplicationKind::Snapshot,
                    {payload.GetData(), writer.GetByteCount()},
                    inoutTraffic) == false)
        {
            return;
        }
        inoutPeer.SnapshotCursor = WrapCursor(start + offset, objects.GetSize());
    }
}

ReplicationTraffic ReplicationServer::SendTick(usize peerIndex,
                                               const ReplicationBudget& budget,
                                               uint32 tick,
                                               const ReplicationSender& sender) noexcept
{
    const BorrowedView<Peer> peers = getPeers();
    ReplicationTraffic traffic;
    if (peerIndex >= peers.GetSize())
    {
        return traffic;
    }
    Peer& peer = peers[peerIndex];
    if (peer.isActive == false || tick <= peer.LastTick)
    {
        return traffic;
    }

    peer.LastTick = tick;
    peer.hasAcceptedRequest = false;
    const BorrowedView<Object> objects = getObjects();
    const BorrowedView<ObjectView> views = getViews(peerIndex);
    for (usize index = 0; index < objects.GetSize(); ++index)
    {
        const Object& object = objects[index];
        ObjectView& view = views[index];
        if (view.View != 0 && (view.Generation != object.Generation || object.Type == 0 ||
                               IsReplicationRelevant(object.Rule, object.Relevance, peer.Relevance) == false))
        {
            view.shouldHide = true;
        }
    }
    sendControl(peer, views, tick, budget, sender, traffic);
    sendSnapshot(peer, views, tick, budget, sender, traffic);
    return traffic;
}
} // namespace ludus::network
