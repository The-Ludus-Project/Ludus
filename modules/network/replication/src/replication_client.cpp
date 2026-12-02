#include "internal/replication_wire.hpp"

#include <ludus/foundation/containers/span_compatibility.hpp>

namespace ludus::network
{
namespace
{
using foundation::MakeSpan;
using namespace replication;

bool SendFeedbackMessage(const ReplicationRegistry& registry,
                         const ReplicationSender& sender,
                         const ObjectViewKey& key,
                         uint32 baselineTick,
                         ReplicationKind kind,
                         ReplicationTraffic& inoutTraffic) noexcept
{
    Payload payload{};
    BitWriter writer{MakeSpan(payload)};
    return WriteKey(writer, key) == true && writer.WriteBits(baselineTick, FIELD_WIDTH_BITS) == WireStatus::Ok &&
           TrySend(registry,
                   sender,
                   Channel::Control,
                   kind,
                   {payload.GetData(), writer.GetByteCount()},
                   inoutTraffic) == true;
}
} // namespace

ReplicationClient::ReplicationClient(const ReplicationRegistry& registry) noexcept : mRegistry(registry) {}

void ReplicationClient::Reset() noexcept
{
    mObjects = {};
    mLastFeedbackTick = 0;
    mAcknowledgementCursor = 0;
    mRequestCursor = 0;
}

bool ReplicationClient::ValidateUpdate(Channel lane, uint16 kind, BorrowedView<const uint8> payload) const noexcept
{
    Update update;
    return DecodeUpdate(mRegistry, lane, kind, payload, update);
}

void ReplicationClient::ReceiveUpdate(Channel lane, uint16 kind, BorrowedView<const uint8> payload) noexcept
{
    Update update;
    if (DecodeUpdate(mRegistry, lane, kind, payload, update) == false)
    {
        return;
    }

    for (usize index = 0; index < update.Count; ++index)
    {
        const StateRecord& record = update.Records[index];
        ObjectView& view = mObjects[record.Key.Id.Slot];
        if (update.Kind == ReplicationKind::Spawn || update.Kind == ReplicationKind::Hide)
        {
            const uint32 generation = record.Key.Id.Generation;
            if (generation < view.Sample.Id.Generation ||
                (generation == view.Sample.Id.Generation && record.Key.View < view.Sample.View) ||
                (update.Kind == ReplicationKind::Spawn && record.Key.View <= view.Sample.View))
            {
                continue;
            }
            view = {};
            view.Sample.Id = record.Key.Id;
            view.Sample.Type = record.Type;
            view.Sample.View = record.Key.View;
            view.isVisible = update.Kind == ReplicationKind::Spawn;
            view.LastRequest = mLastFeedbackTick;
            continue;
        }
        if (view.isVisible == false || view.Sample.View != record.Key.View || view.Sample.Id != record.Key.Id ||
            view.Sample.Type != record.Type || update.Tick <= view.Sample.Tick ||
            record.BaselineTick < view.RequiredBaseline)
        {
            continue;
        }

        if (update.Kind == ReplicationKind::Keyframe)
        {
            view.Baseline = record.Values;
            view.Sample.BaselineTick = record.BaselineTick;
            view.Sample.Tick = update.Tick;
            view.Sample.State = record.Values;
            view.RequiredBaseline = record.BaselineTick;
            view.shouldAcknowledge = true;
            continue;
        }
        if (record.BaselineTick != view.Sample.BaselineTick)
        {
            view.RequiredBaseline = record.BaselineTick;
            continue;
        }

        ReplicationState state = view.Baseline;
        for (usize field = 0; field < MAX_REPLICATION_FIELDS; ++field)
        {
            if ((record.Mask & (uint32{1} << field)) != 0)
            {
                state[field] = record.Values[field];
            }
        }
        view.Sample.State = state;
        view.Sample.Tick = update.Tick;
    }
}

ReplicationTraffic ReplicationClient::SendFeedback(uint32 tick, const ReplicationSender& sender) noexcept
{
    ReplicationTraffic traffic;
    if (tick <= mLastFeedbackTick)
    {
        return traffic;
    }
    mLastFeedbackTick = tick;

    for (usize offset = 0; offset < mObjects.GetSize(); ++offset)
    {
        const usize index = (mAcknowledgementCursor + offset) % mObjects.GetSize();
        ObjectView& view = mObjects[index];
        if (view.shouldAcknowledge == true)
        {
            if (SendFeedbackMessage(mRegistry,
                                    sender,
                                    {view.Sample.Id, view.Sample.View},
                                    view.Sample.BaselineTick,
                                    ReplicationKind::Acknowledge,
                                    traffic) == true)
            {
                view.shouldAcknowledge = false;
                mAcknowledgementCursor = (index + 1) % mObjects.GetSize();
            }
            break;
        }
    }

    for (usize offset = 0; offset < mObjects.GetSize(); ++offset)
    {
        const usize index = (mRequestCursor + offset) % mObjects.GetSize();
        ObjectView& view = mObjects[index];
        if (view.isVisible == true &&
            (view.Sample.BaselineTick == 0 || view.RequiredBaseline > view.Sample.BaselineTick) &&
            tick - view.LastRequest >= REPLICATION_RETRY_TICKS)
        {
            if (SendFeedbackMessage(mRegistry,
                                    sender,
                                    {view.Sample.Id, view.Sample.View},
                                    view.RequiredBaseline,
                                    ReplicationKind::Request,
                                    traffic) == true)
            {
                view.LastRequest = tick;
                mRequestCursor = (index + 1) % mObjects.GetSize();
            }
            break;
        }
    }
    return traffic;
}

bool ReplicationClient::Read(ReplicationId id, ReplicationSample& outSample) const noexcept
{
    if (id.Slot >= mObjects.GetSize())
    {
        return false;
    }
    const ObjectView& view = mObjects[id.Slot];
    if (view.isVisible == false || view.Sample.Id != id || view.Sample.BaselineTick == 0)
    {
        return false;
    }
    outSample = view.Sample;
    return true;
}
} // namespace ludus::network
