#include <ludus/content/sequence_content/sequence_content.h>

#include "internal/sequence_content_common.h"

namespace ludus::content::sequence_content
{
namespace
{
namespace sequencer = gameplay::sequencer;
using internal::FieldPath;

struct RotationEditDraft final
{
    foundation::Array<SequenceTrackRecord> Tracks;
    foundation::Array<sequencer::SequenceRotationKey> Keys;
};

bool HasRotationKeys(const SequenceTrackRecord& track) noexcept
{
    return track.Channel == sequencer::SequenceChannel::Rotation ||
           track.Channel == sequencer::SequenceChannel::CameraRotation;
}

usize FindTrack(const RotationEditDraft& draft, uint64 trackId) noexcept
{
    for (usize index = 0; index < draft.Tracks.GetSize(); ++index)
    {
        if (draft.Tracks[index].TrackId == trackId)
        {
            return index;
        }
    }
    return sequencer::SEQUENCE_NO_INDEX;
}

usize FindKey(const RotationEditDraft& draft, const SequenceTrackRecord& track, uint64 tick) noexcept
{
    const usize end = track.KeyOffset + track.KeyCount;
    usize first = track.KeyOffset;
    usize last = end;
    while (first < last)
    {
        const usize middle = first + (last - first) / 2;
        if (draft.Keys[middle].Tick < tick)
        {
            first = middle + 1;
        }
        else
        {
            last = middle;
        }
    }
    return first;
}

bool IsKeyAt(const RotationEditDraft& draft, const SequenceTrackRecord& track, usize position, uint64 tick) noexcept
{
    return position < track.KeyOffset + track.KeyCount && draft.Keys[position].Tick == tick;
}

SequenceContentStatus MakeCandidate(const SequenceDocument& document,
                                    RotationEditDraft& outCandidate,
                                    SequenceContentError& outError) noexcept
{
    const SequenceContentStatus status = TryValidateSequenceDocument(document, outError);
    if (status != SequenceContentStatus::Success)
    {
        return status;
    }
    if (outCandidate.Tracks.TryAddRange(document.Tracks.AsView()) == false)
    {
        return internal::Fail(outError, SequenceContentStatus::OutOfMemory, "tracks");
    }
    // The reader packs each track separately. Do the same for a caller-built
    // document so an edited key cannot change another view of the same storage.
    for (SequenceTrackRecord& track : outCandidate.Tracks)
    {
        if (HasRotationKeys(track) == true)
        {
            const usize offset = track.KeyOffset;
            track.KeyOffset = outCandidate.Keys.GetSize();
            if (outCandidate.Keys.TryAddRange({document.RotationKeys.GetData() + offset, track.KeyCount}) == false)
            {
                return internal::Fail(outError, SequenceContentStatus::OutOfMemory, "rotation keys");
            }
        }
    }
    return SequenceContentStatus::Success;
}

SequenceContentStatus CommitCandidate(RotationEditDraft& inoutCandidate,
                                      SequenceDocument& inoutDocument,
                                      SequenceContentError& outError) noexcept
{
    // Validation is synchronous and reads only. On rejection, put the
    // original arrays and their storage back into the document.
    inoutDocument.Tracks.Swap(inoutCandidate.Tracks);
    inoutDocument.RotationKeys.Swap(inoutCandidate.Keys);
    const SequenceContentStatus status = TryValidateSequenceDocument(inoutDocument, outError);
    if (status != SequenceContentStatus::Success)
    {
        inoutDocument.Tracks.Swap(inoutCandidate.Tracks);
        inoutDocument.RotationKeys.Swap(inoutCandidate.Keys);
    }
    return status;
}

SequenceContentStatus SelectObjectRotationTrack(const RotationEditDraft& draft,
                                                uint64 trackId,
                                                usize& outTrackIndex,
                                                SequenceContentError& outError) noexcept
{
    const usize index = FindTrack(draft, trackId);
    if (index == sequencer::SEQUENCE_NO_INDEX)
    {
        outError.Sequence.TrackId = trackId;
        return internal::Fail(outError, SequenceContentStatus::Malformed, "track id");
    }
    if (draft.Tracks[index].Channel != sequencer::SequenceChannel::Rotation)
    {
        return internal::Fail(outError,
                              SequenceContentStatus::Malformed,
                              FieldPath("tracks").Element(index).Member("channel").GetView());
    }
    outTrackIndex = index;
    return SequenceContentStatus::Success;
}

SequenceContentStatus InsertKey(RotationEditDraft& inoutCandidate,
                                usize trackIndex,
                                usize position,
                                const sequencer::SequenceRotationKey& key,
                                SequenceContentError& outError) noexcept
{
    SequenceTrackRecord& track = inoutCandidate.Tracks[trackIndex];
    if (inoutCandidate.Keys.TryInsertAt(position, key) == nullptr)
    {
        return internal::Fail(outError,
                              SequenceContentStatus::OutOfMemory,
                              FieldPath("tracks").Element(trackIndex).Member("keys").GetView());
    }
    ++track.KeyCount;
    for (usize index = 0; index < inoutCandidate.Tracks.GetSize(); ++index)
    {
        SequenceTrackRecord& other = inoutCandidate.Tracks[index];
        if (index != trackIndex && HasRotationKeys(other) == true && other.KeyOffset >= position)
        {
            ++other.KeyOffset;
        }
    }
    return SequenceContentStatus::Success;
}
} // namespace

SequenceContentStatus TryAddSequenceObjectRotationTrack(uint64 bindingId,
                                                        uint64 trackId,
                                                        const sequencer::SequenceRotationKey& key,
                                                        SequenceDocument& inoutDocument,
                                                        SequenceContentError& outError) noexcept
{
    RotationEditDraft candidate;
    const SequenceContentStatus status = MakeCandidate(inoutDocument, candidate, outError);
    if (status != SequenceContentStatus::Success)
    {
        return status;
    }
    const SequenceTrackRecord track
    {
        .TrackId = trackId,
        .BindingId = bindingId,
        .Channel = sequencer::SequenceChannel::Rotation,
        .KeyOffset = candidate.Keys.GetSize(),
        .KeyCount = 1,
    };
    if (candidate.Tracks.TryAdd(track) == false || candidate.Keys.TryAdd(key) == false)
    {
        return internal::Fail(outError, SequenceContentStatus::OutOfMemory, "rotation track");
    }
    return CommitCandidate(candidate, inoutDocument, outError);
}

SequenceContentStatus TrySetSequenceObjectRotationKey(uint64 trackId,
                                                      const sequencer::SequenceRotationKey& key,
                                                      SequenceDocument& inoutDocument,
                                                      SequenceContentError& outError) noexcept
{
    RotationEditDraft candidate;
    SequenceContentStatus status = MakeCandidate(inoutDocument, candidate, outError);
    usize trackIndex = 0;
    if (status == SequenceContentStatus::Success)
    {
        status = SelectObjectRotationTrack(candidate, trackId, trackIndex, outError);
    }
    if (status != SequenceContentStatus::Success)
    {
        return status;
    }
    const SequenceTrackRecord& track = candidate.Tracks[trackIndex];
    const usize position = FindKey(candidate, track, key.Tick);
    if (IsKeyAt(candidate, track, position, key.Tick) == true)
    {
        candidate.Keys[position] = key;
    }
    else
    {
        status = InsertKey(candidate, trackIndex, position, key, outError);
        if (status != SequenceContentStatus::Success)
        {
            return status;
        }
    }
    return CommitCandidate(candidate, inoutDocument, outError);
}

SequenceContentStatus TryMoveSequenceObjectRotationKey(SequenceRotationKeyAddress address,
                                                       uint64 destinationTick,
                                                       SequenceDocument& inoutDocument,
                                                       SequenceContentError& outError) noexcept
{
    RotationEditDraft candidate;
    SequenceContentStatus status = MakeCandidate(inoutDocument, candidate, outError);
    usize trackIndex = 0;
    if (status == SequenceContentStatus::Success)
    {
        status = SelectObjectRotationTrack(candidate, address.TrackId, trackIndex, outError);
    }
    if (status != SequenceContentStatus::Success)
    {
        return status;
    }
    const SequenceTrackRecord& track = candidate.Tracks[trackIndex];
    const FieldPath keyPath = FieldPath("tracks").Element(trackIndex).Member("keys");
    const usize source = FindKey(candidate, track, address.Tick);
    if (IsKeyAt(candidate, track, source, address.Tick) == false)
    {
        return internal::Fail(outError, SequenceContentStatus::Malformed, keyPath.GetView());
    }
    if (address.Tick == destinationTick)
    {
        return SequenceContentStatus::Success;
    }
    const usize destination = FindKey(candidate, track, destinationTick);
    if (IsKeyAt(candidate, track, destination, destinationTick) == true)
    {
        outError.Sequence =
        {
            .Status = sequencer::SequenceStatus::InvalidKeys,
            .BindingId = track.BindingId,
            .TrackId = track.TrackId,
        };
        return internal::Fail(outError,
                              SequenceContentStatus::InvalidSequence,
                              keyPath.Element(destination - track.KeyOffset).Member("tick").GetView());
    }
    // The size of the track stays fixed. Slide its own span while preserving the other tracks' offsets.
    sequencer::SequenceRotationKey key = candidate.Keys[source];
    key.Tick = destinationTick;
    if (source < destination)
    {
        for (usize index = source; index + 1 < destination; ++index)
        {
            candidate.Keys[index] = candidate.Keys[index + 1];
        }
        candidate.Keys[destination - 1] = key;
    }
    else
    {
        for (usize index = source; index > destination; --index)
        {
            candidate.Keys[index] = candidate.Keys[index - 1];
        }
        candidate.Keys[destination] = key;
    }
    return CommitCandidate(candidate, inoutDocument, outError);
}
} // namespace ludus::content::sequence_content
