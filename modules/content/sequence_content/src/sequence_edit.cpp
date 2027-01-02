#include <ludus/content/sequence_content/sequence_edit.h>

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/gameplay/sequencer/time.hpp>

#include "internal/sequence_content_common.h"

#include <type_traits>

namespace ludus::content::sequence_content
{
namespace
{
namespace sequencer = gameplay::sequencer;
using internal::FieldPath;
using sequencer::SequenceChannel;

SequenceKey ToKey(const sequencer::SequenceVectorKey& stored) noexcept
{
    return { .Tick = stored.Tick, .Interpolation = stored.Interpolation, .Vector = stored.Value };
}

SequenceKey ToKey(const sequencer::SequenceRotationKey& stored) noexcept
{
    return { .Tick = stored.Tick, .Interpolation = stored.Interpolation, .Rotation = stored.Value };
}

SequenceKey ToKey(const sequencer::SequencePositionKey& stored) noexcept
{
    return { .Tick = stored.Tick, .Interpolation = stored.Interpolation, .PositionWorld = stored.PositionWorld };
}

SequenceKey ToKey(const sequencer::SequenceVisibilityKey& stored) noexcept
{
    return
    {
        .Tick = stored.Tick,
        .Interpolation = sequencer::SequenceInterpolation::Step,
        .IsVisible = stored.IsVisible,
    };
}

SequenceKey ToKey(const sequencer::SequenceLensKey& stored) noexcept
{
    return { .Tick = stored.Tick, .Interpolation = stored.Interpolation, .Lens = stored.Value };
}

SequenceKey ToKey(const sequencer::SequenceOpticsKey& stored) noexcept
{
    return
    {
        .Tick = stored.Tick,
        .Interpolation = stored.Interpolation,
        .Optics = stored.Value,
        .IsInfinite = stored.IsInfinite,
    };
}

void StoreKey(const SequenceKey& key, sequencer::SequenceVectorKey& outStored) noexcept
{
    outStored = { .Tick = key.Tick, .Value = key.Vector, .Interpolation = key.Interpolation };
}

void StoreKey(const SequenceKey& key, sequencer::SequenceRotationKey& outStored) noexcept
{
    outStored = { .Tick = key.Tick, .Value = key.Rotation, .Interpolation = key.Interpolation };
}

void StoreKey(const SequenceKey& key, sequencer::SequencePositionKey& outStored) noexcept
{
    outStored = { .Tick = key.Tick, .PositionWorld = key.PositionWorld, .Interpolation = key.Interpolation };
}

void StoreKey(const SequenceKey& key, sequencer::SequenceVisibilityKey& outStored) noexcept
{
    outStored = { .Tick = key.Tick, .IsVisible = key.IsVisible };
}

void StoreKey(const SequenceKey& key, sequencer::SequenceLensKey& outStored) noexcept
{
    outStored = { .Tick = key.Tick, .Value = key.Lens, .Interpolation = key.Interpolation };
}

void StoreKey(const SequenceKey& key, sequencer::SequenceOpticsKey& outStored) noexcept
{
    outStored =
    {
        .Tick = key.Tick,
        .Value = key.Optics,
        .IsInfinite = key.IsInfinite,
        .Interpolation = key.Interpolation,
    };
}

/// Call `visitor` with the document key array that stores a channel.
/// @return The visitor's result, or false for an unknown channel.
template <typename DocumentType, typename VisitorType>
bool VisitKeys(DocumentType& inoutDocument, SequenceChannel channel, const VisitorType& visitor) noexcept
{
    switch (channel)
    {
        case SequenceChannel::Translation:
        case SequenceChannel::Scale:
            return visitor(inoutDocument.VectorKeys);
        case SequenceChannel::Rotation:
        case SequenceChannel::CameraRotation:
            return visitor(inoutDocument.RotationKeys);
        case SequenceChannel::CameraPosition:
            return visitor(inoutDocument.PositionKeys);
        case SequenceChannel::Visibility:
            return visitor(inoutDocument.VisibilityKeys);
        case SequenceChannel::CameraLens:
            return visitor(inoutDocument.LensKeys);
        case SequenceChannel::CameraFocalLength:
        case SequenceChannel::CameraFNumber:
        case SequenceChannel::CameraExposureTime:
        case SequenceChannel::CameraIso:
        case SequenceChannel::CameraFocusDistance:
            return visitor(inoutDocument.OpticsKeys);
    }
    return false;
}

/// Tag for the array that stores a channel's keys: the first channel sharing that array.
SequenceChannel GetStorageChannel(SequenceChannel channel) noexcept
{
    switch (channel)
    {
        case SequenceChannel::Scale:
            return SequenceChannel::Translation;
        case SequenceChannel::CameraRotation:
            return SequenceChannel::Rotation;
        case SequenceChannel::CameraFNumber:
        case SequenceChannel::CameraExposureTime:
        case SequenceChannel::CameraIso:
        case SequenceChannel::CameraFocusDistance:
            return SequenceChannel::CameraFocalLength;
        case SequenceChannel::Translation:
        case SequenceChannel::Rotation:
        case SequenceChannel::Visibility:
        case SequenceChannel::CameraPosition:
        case SequenceChannel::CameraLens:
        case SequenceChannel::CameraFocalLength:
            break;
    }
    return channel;
}

SequenceContentStatus FailTrack(SequenceContentError& outError,
                                SequenceContentStatus status,
                                const SequenceTrackRecord& track,
                                const FieldPath& path) noexcept
{
    outError.Sequence =
    {
        .Status = status == SequenceContentStatus::InvalidSequence ? sequencer::SequenceStatus::InvalidKeys
                                                                   : sequencer::SequenceStatus::Success,
        .BindingId = track.BindingId,
        .TrackId = track.TrackId,
    };
    return internal::Fail(outError, status, path.GetView());
}

FieldPath MakeKeyPath(usize trackIndex, usize keyIndex) noexcept
{
    return FieldPath("tracks").Element(trackIndex).Member("keys").Element(keyIndex);
}

/// Copy a valid document, packing each track's keys separately so an edited key
/// cannot change another track that a caller-built document points at the same storage.
SequenceContentStatus
MakeCandidate(const SequenceDocument& document, SequenceDocument& outCandidate, SequenceContentError& outError) noexcept
{
    const SequenceContentStatus status = TryValidateSequenceDocument(document, outError);
    if (status != SequenceContentStatus::Success)
    {
        return status;
    }
    outCandidate.Sequence = document.Sequence;
    outCandidate.World = document.World;
    outCandidate.WorldPath = document.WorldPath;
    outCandidate.TicksPerSecond = document.TicksPerSecond;
    outCandidate.PlaybackStartTick = document.PlaybackStartTick;
    outCandidate.PlaybackEndTick = document.PlaybackEndTick;
    if (outCandidate.Bindings.TryAddRange(document.Bindings.AsView()) == false ||
        outCandidate.Tracks.TryAddRange(document.Tracks.AsView()) == false ||
        outCandidate.CameraSelection.TryAddRange(document.CameraSelection.AsView()) == false)
    {
        return internal::Fail(outError, SequenceContentStatus::OutOfMemory, "sequence");
    }
    for (SequenceTrackRecord& track : outCandidate.Tracks)
    {
        const usize sourceOffset = track.KeyOffset;
        const usize count = track.KeyCount;
        const bool isPacked = VisitKeys(
            outCandidate,
            track.Channel,
            [&]<typename KeyType>(foundation::Array<KeyType>& inoutKeys) noexcept {
                track.KeyOffset = inoutKeys.GetSize();
                return VisitKeys(document,
                                 track.Channel,
                                 [&]<typename SourceType>(const foundation::Array<SourceType>& keys) noexcept {
                                     if constexpr (std::is_same_v<KeyType, SourceType>)
                                     {
                                         return inoutKeys.TryAddRange({keys.GetData() + sourceOffset, count});
                                     }
                                     else
                                     {
                                         // Both visits use one channel, so their key types always match.
                                         return false;
                                     }
                                 });
            });
        if (isPacked == false)
        {
            return internal::Fail(outError, SequenceContentStatus::OutOfMemory, "keys");
        }
    }
    return SequenceContentStatus::Success;
}

/// Validate an edited candidate and publish it. Rejection leaves the document's own arrays in place.
SequenceContentStatus CommitCandidate(SequenceDocument& inoutCandidate,
                                      SequenceDocument& inoutDocument,
                                      SequenceContentError& outError) noexcept
{
    const SequenceContentStatus status = TryValidateSequenceDocument(inoutCandidate, outError);
    if (status == SequenceContentStatus::Success)
    {
        inoutDocument = foundation::Move(inoutCandidate);
    }
    return status;
}

/// Copy the document and find a track in the copy.
SequenceContentStatus MakeTrackCandidate(const SequenceDocument& document,
                                         uint64 trackId,
                                         SequenceDocument& outCandidate,
                                         usize& outTrackIndex,
                                         SequenceContentError& outError) noexcept
{
    const SequenceContentStatus status = MakeCandidate(document, outCandidate, outError);
    if (status != SequenceContentStatus::Success)
    {
        return status;
    }
    const usize index = FindSequenceTrack(outCandidate, trackId);
    if (index == sequencer::SEQUENCE_NO_INDEX)
    {
        outError.Sequence.TrackId = trackId;
        return internal::Fail(outError, SequenceContentStatus::Malformed, "track id");
    }
    outTrackIndex = index;
    return SequenceContentStatus::Success;
}

bool IsKeyAt(const SequenceDocument& document, usize trackIndex, usize keyIndex, uint64 tick) noexcept
{
    SequenceKey key;
    return TryGetSequenceKey(document, trackIndex, keyIndex, key) == true && key.Tick == tick;
}

/// Insert a key into a packed document at an index within its track and shift the following tracks.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool TryInsertKey(SequenceDocument& inoutDocument, usize trackIndex, usize keyIndex, const SequenceKey& key) noexcept
{
    SequenceTrackRecord& track = inoutDocument.Tracks[trackIndex];
    const usize position = track.KeyOffset + keyIndex;
    const bool isInserted =
        VisitKeys(inoutDocument, track.Channel, [&]<typename KeyType>(foundation::Array<KeyType>& inoutKeys) noexcept {
            KeyType stored;
            StoreKey(key, stored);
            return inoutKeys.TryInsertAt(position, stored) != nullptr;
        });
    if (isInserted == false)
    {
        return false;
    }
    ++track.KeyCount;
    for (usize index = 0; index < inoutDocument.Tracks.GetSize(); ++index)
    {
        SequenceTrackRecord& other = inoutDocument.Tracks[index];
        if (index != trackIndex && GetStorageChannel(other.Channel) == GetStorageChannel(track.Channel) &&
            other.KeyOffset >= position)
        {
            ++other.KeyOffset;
        }
    }
    return true;
}

/// Remove a run of a track's keys from a packed document and shift the following tracks.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
void RemoveKeys(SequenceDocument& inoutDocument, usize trackIndex, usize firstKey, usize count) noexcept
{
    SequenceTrackRecord& track = inoutDocument.Tracks[trackIndex];
    const usize position = track.KeyOffset + firstKey;
    [[maybe_unused]] const bool isVisited =
        VisitKeys(inoutDocument, track.Channel, [&]<typename KeyType>(foundation::Array<KeyType>& inoutKeys) noexcept {
            inoutKeys.RemoveRange(position, position + count);
            return true;
        });
    LUDUS_ASSERT(isVisited == true);
    track.KeyCount -= count;
    for (usize index = 0; index < inoutDocument.Tracks.GetSize(); ++index)
    {
        SequenceTrackRecord& other = inoutDocument.Tracks[index];
        if (index != trackIndex && GetStorageChannel(other.Channel) == GetStorageChannel(track.Channel) &&
            other.KeyOffset > position)
        {
            other.KeyOffset -= count;
        }
    }
}

/// Store a new time on an existing key without changing its position in the track.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
void SetKeyTick(SequenceDocument& inoutDocument, usize trackIndex, usize keyIndex, uint64 tick) noexcept
{
    const SequenceTrackRecord& track = inoutDocument.Tracks[trackIndex];
    [[maybe_unused]] const bool isVisited =
        VisitKeys(inoutDocument, track.Channel, [&]<typename KeyType>(foundation::Array<KeyType>& inoutKeys) noexcept {
            inoutKeys[track.KeyOffset + keyIndex].Tick = tick;
            return true;
        });
    LUDUS_ASSERT(isVisited == true);
}

void RemoveTrackAt(SequenceDocument& inoutDocument, usize trackIndex) noexcept
{
    RemoveKeys(inoutDocument, trackIndex, 0, inoutDocument.Tracks[trackIndex].KeyCount);
    inoutDocument.Tracks.RemoveAt(trackIndex);
}

bool HasSequenceCamera(const SequenceDocument& document) noexcept
{
    for (const SequenceBindingRecord& binding : document.Bindings)
    {
        if (binding.Kind == sequencer::SequenceBindingKind::SequenceCamera)
        {
            return true;
        }
    }
    return false;
}

/// Shift a tick by a signed offset without wrapping.
bool TryOffsetTick(uint64 tick, int64 offset, uint64& outTick) noexcept
{
    // Unsigned negation gives the magnitude of every int64, including the most negative one.
    return offset >= 0 ? foundation::TryAdd(tick, static_cast<uint64>(offset), outTick)
                       : foundation::TrySubtract(tick, uint64{0} - static_cast<uint64>(offset), outTick);
}

SequenceContentStatus FailInterval(SequenceContentError& outError,
                                   SequenceContentStatus status,
                                   usize index,
                                   std::string_view member) noexcept
{
    outError.Sequence.Index = index;
    if (status == SequenceContentStatus::InvalidSequence)
    {
        outError.Sequence.Status = sequencer::SequenceStatus::InvalidSelection;
    }
    return internal::Fail(outError, status, FieldPath("camera_selection").Element(index).Member(member).GetView());
}

/// Where a converted time is stored, for a conflict's diagnostics.
struct TimeOwner final
{
    /// Track of a key time, or zero for a sequence-level boundary.
    uint64 TrackId = 0;
    FieldPath Path;
};

/// Conversion between two timebases, collecting the first inexact time.
struct TimebaseConversion final
{
    uint32 FromTicksPerSecond = 1;
    uint32 ToTicksPerSecond = 1;
};

SequenceContentStatus ConvertTick(const TimebaseConversion& conversion,
                                  const TimeOwner& owner,
                                  uint64& inoutTick,
                                  SequenceTimebaseConflict& outConflict,
                                  SequenceContentError& outError) noexcept
{
    const uint64 tick = inoutTick;
    uint64 nearest = 0;
    const sequencer::SequenceStatus status = sequencer::TryConvertSequenceTick(tick,
                                                                               conversion.FromTicksPerSecond,
                                                                               conversion.ToTicksPerSecond,
                                                                               inoutTick,
                                                                               nearest);
    if (status == sequencer::SequenceStatus::Success)
    {
        return SequenceContentStatus::Success;
    }
    outError.Sequence = { .Status = status, .TrackId = owner.TrackId };
    if (status == sequencer::SequenceStatus::OutOfRange)
    {
        return internal::Fail(outError, SequenceContentStatus::Limit, owner.Path.GetView());
    }
    outConflict = { .TrackId = owner.TrackId, .Tick = tick, .NearestTick = nearest };
    return internal::Fail(outError, SequenceContentStatus::InvalidSequence, owner.Path.GetView());
}

/// Convert the playback range and camera intervals.
SequenceContentStatus ConvertBoundaries(const TimebaseConversion& conversion,
                                        SequenceDocument& inoutDocument,
                                        SequenceTimebaseConflict& outConflict,
                                        SequenceContentError& outError) noexcept
{
    const FieldPath playback("playback");
    SequenceContentStatus status = ConvertTick(conversion,
                                               { .Path = playback.Member("start") },
                                               inoutDocument.PlaybackStartTick,
                                               outConflict,
                                               outError);
    if (status == SequenceContentStatus::Success)
    {
        status = ConvertTick(conversion,
                             { .Path = playback.Member("end") },
                             inoutDocument.PlaybackEndTick,
                             outConflict,
                             outError);
    }
    for (usize index = 0; status == SequenceContentStatus::Success && index < inoutDocument.CameraSelection.GetSize();
         ++index)
    {
        sequencer::SequenceCameraInterval& interval = inoutDocument.CameraSelection[index];
        const FieldPath path = FieldPath("camera_selection").Element(index);
        status = ConvertTick(conversion, { .Path = path.Member("start") }, interval.StartTick, outConflict, outError);
        if (status == SequenceContentStatus::Success)
        {
            status = ConvertTick(conversion, { .Path = path.Member("end") }, interval.EndTick, outConflict, outError);
        }
    }
    return status;
}
} // namespace

usize FindSequenceTrack(const SequenceDocument& document, uint64 trackId) noexcept
{
    for (usize index = 0; index < document.Tracks.GetSize(); ++index)
    {
        if (document.Tracks[index].TrackId == trackId)
        {
            return index;
        }
    }
    return sequencer::SEQUENCE_NO_INDEX;
}

usize FindSequenceBinding(const SequenceDocument& document, uint64 bindingId) noexcept
{
    for (usize index = 0; index < document.Bindings.GetSize(); ++index)
    {
        if (document.Bindings[index].BindingId == bindingId)
        {
            return index;
        }
    }
    return sequencer::SEQUENCE_NO_INDEX;
}

uint64 GetNextSequenceId(const SequenceDocument& document) noexcept
{
    uint64 largest = 0;
    for (const SequenceBindingRecord& binding : document.Bindings)
    {
        largest = binding.BindingId > largest ? binding.BindingId : largest;
    }
    for (const SequenceTrackRecord& track : document.Tracks)
    {
        largest = track.TrackId > largest ? track.TrackId : largest;
    }
    // The largest ID wraps to zero, the documented exhausted result.
    return largest + 1;
}

bool TryGetSequenceKey(const SequenceDocument& document, usize trackIndex, usize keyIndex, SequenceKey& outKey) noexcept
{
    if (trackIndex >= document.Tracks.GetSize() || keyIndex >= document.Tracks[trackIndex].KeyCount)
    {
        return false;
    }
    const SequenceTrackRecord& track = document.Tracks[trackIndex];
    return VisitKeys(document, track.Channel, [&]<typename KeyType>(const foundation::Array<KeyType>& keys) noexcept {
        usize position = 0;
        if (foundation::TryAdd(track.KeyOffset, keyIndex, position) == false || position >= keys.GetSize())
        {
            return false;
        }
        outKey = ToKey(keys[position]);
        outKey.Channel = track.Channel;
        return true;
    });
}

usize FindSequenceKey(const SequenceDocument& document, usize trackIndex, uint64 tick) noexcept
{
    LUDUS_ASSERT(trackIndex < document.Tracks.GetSize());
    usize first = 0;
    usize last = document.Tracks[trackIndex].KeyCount;
    while (first < last)
    {
        const usize middle = first + (last - first) / 2;
        SequenceKey key;
        if (TryGetSequenceKey(document, trackIndex, middle, key) == true && key.Tick < tick)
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

SequenceContentStatus internal::CopyDocument(const SequenceDocument& document,
                                             SequenceDocument& outCopy,
                                             SequenceContentError& outError) noexcept
{
    return MakeCandidate(document, outCopy, outError);
}

SequenceContentStatus TryAddSequenceBinding(const SequenceBindingRecord& binding,
                                            SequenceDocument& inoutDocument,
                                            SequenceContentError& outError) noexcept
{
    SequenceDocument candidate;
    const SequenceContentStatus status = MakeCandidate(inoutDocument, candidate, outError);
    if (status != SequenceContentStatus::Success)
    {
        return status;
    }
    const bool isFirstCamera =
        binding.Kind == sequencer::SequenceBindingKind::SequenceCamera && HasSequenceCamera(candidate) == false;
    const sequencer::SequenceCameraInterval interval
    {
        .StartTick = candidate.PlaybackStartTick,
        .EndTick = candidate.PlaybackEndTick,
        .CameraBindingId = binding.BindingId,
    };
    if (candidate.Bindings.TryAdd(binding) == false ||
        (isFirstCamera == true && candidate.CameraSelection.TryAdd(interval) == false))
    {
        return internal::Fail(outError, SequenceContentStatus::OutOfMemory, "bindings");
    }
    return CommitCandidate(candidate, inoutDocument, outError);
}

SequenceContentStatus
TryRemoveSequenceBinding(uint64 bindingId, SequenceDocument& inoutDocument, SequenceContentError& outError) noexcept
{
    SequenceDocument candidate;
    const SequenceContentStatus status = MakeCandidate(inoutDocument, candidate, outError);
    if (status != SequenceContentStatus::Success)
    {
        return status;
    }
    const usize bindingIndex = FindSequenceBinding(candidate, bindingId);
    if (bindingIndex == sequencer::SEQUENCE_NO_INDEX)
    {
        outError.Sequence.BindingId = bindingId;
        return internal::Fail(outError, SequenceContentStatus::Malformed, "binding id");
    }
    for (usize index = candidate.Tracks.GetSize(); index > 0; --index)
    {
        if (candidate.Tracks[index - 1].BindingId == bindingId)
        {
            RemoveTrackAt(candidate, index - 1);
        }
    }
    candidate.Bindings.RemoveAt(bindingIndex);
    if (HasSequenceCamera(candidate) == false)
    {
        candidate.CameraSelection.Clear();
    }
    return CommitCandidate(candidate, inoutDocument, outError);
}

SequenceContentStatus TryRetargetSequenceBinding(uint64 bindingId,
                                                 const SequenceBindingRecord& target,
                                                 SequenceDocument& inoutDocument,
                                                 SequenceContentError& outError) noexcept
{
    SequenceDocument candidate;
    const SequenceContentStatus status = MakeCandidate(inoutDocument, candidate, outError);
    if (status != SequenceContentStatus::Success)
    {
        return status;
    }
    const usize bindingIndex = FindSequenceBinding(candidate, bindingId);
    if (bindingIndex == sequencer::SEQUENCE_NO_INDEX ||
        candidate.Bindings[bindingIndex].Kind == sequencer::SequenceBindingKind::SequenceCamera ||
        target.Kind == sequencer::SequenceBindingKind::SequenceCamera)
    {
        outError.Sequence.BindingId = bindingId;
        return internal::Fail(outError, SequenceContentStatus::Malformed, "binding id");
    }
    SequenceBindingRecord& binding = candidate.Bindings[bindingIndex];
    binding.Kind = target.Kind;
    binding.Object = target.Object;
    binding.SubobjectKey = target.SubobjectKey;
    binding.LegacyKey = target.LegacyKey;
    binding.Label = target.Label;
    return CommitCandidate(candidate, inoutDocument, outError);
}

SequenceContentStatus TryAddSequenceTrack(const SequenceTrackRecord& track,
                                          const SequenceKey& key,
                                          SequenceDocument& inoutDocument,
                                          SequenceContentError& outError) noexcept
{
    SequenceDocument candidate;
    const SequenceContentStatus status = MakeCandidate(inoutDocument, candidate, outError);
    if (status != SequenceContentStatus::Success)
    {
        return status;
    }
    const usize trackIndex = candidate.Tracks.GetSize();
    if (key.Channel != track.Channel)
    {
        return FailTrack(outError,
                         SequenceContentStatus::Malformed,
                         track,
                         FieldPath("tracks").Element(trackIndex).Member("channel"));
    }
    SequenceTrackRecord record = track;
    record.KeyCount = 0;
    const bool isPlaced =
        VisitKeys(candidate, track.Channel, [&]<typename KeyType>(const foundation::Array<KeyType>& keys) noexcept {
            record.KeyOffset = keys.GetSize();
            return true;
        });
    if (isPlaced == false)
    {
        return FailTrack(outError,
                         SequenceContentStatus::Malformed,
                         track,
                         FieldPath("tracks").Element(trackIndex).Member("channel"));
    }
    if (candidate.Tracks.TryAdd(record) == false || TryInsertKey(candidate, trackIndex, 0, key) == false)
    {
        return internal::Fail(outError, SequenceContentStatus::OutOfMemory, "tracks");
    }
    return CommitCandidate(candidate, inoutDocument, outError);
}

SequenceContentStatus
TryRemoveSequenceTrack(uint64 trackId, SequenceDocument& inoutDocument, SequenceContentError& outError) noexcept
{
    SequenceDocument candidate;
    usize trackIndex = 0;
    const SequenceContentStatus status = MakeTrackCandidate(inoutDocument, trackId, candidate, trackIndex, outError);
    if (status != SequenceContentStatus::Success)
    {
        return status;
    }
    RemoveTrackAt(candidate, trackIndex);
    return CommitCandidate(candidate, inoutDocument, outError);
}

SequenceContentStatus TrySetSequenceTrackEnabled(uint64 trackId,
                                                 bool isEnabled,
                                                 SequenceDocument& inoutDocument,
                                                 SequenceContentError& outError) noexcept
{
    SequenceDocument candidate;
    usize trackIndex = 0;
    const SequenceContentStatus status = MakeTrackCandidate(inoutDocument, trackId, candidate, trackIndex, outError);
    if (status != SequenceContentStatus::Success)
    {
        return status;
    }
    candidate.Tracks[trackIndex].IsEnabled = isEnabled;
    return CommitCandidate(candidate, inoutDocument, outError);
}

SequenceContentStatus TryReorderSequenceTrack(uint64 trackId, // NOLINT(bugprone-easily-swappable-parameters)
                                              usize destinationIndex,
                                              SequenceDocument& inoutDocument,
                                              SequenceContentError& outError) noexcept
{
    SequenceDocument candidate;
    usize trackIndex = 0;
    const SequenceContentStatus status = MakeTrackCandidate(inoutDocument, trackId, candidate, trackIndex, outError);
    if (status != SequenceContentStatus::Success)
    {
        return status;
    }
    if (destinationIndex >= candidate.Tracks.GetSize())
    {
        return FailTrack(outError, SequenceContentStatus::Malformed, candidate.Tracks[trackIndex], FieldPath("row"));
    }
    const SequenceTrackRecord track = candidate.Tracks[trackIndex];
    candidate.Tracks.RemoveAt(trackIndex);
    if (candidate.Tracks.TryInsertAt(destinationIndex, track) == nullptr)
    {
        return internal::Fail(outError, SequenceContentStatus::OutOfMemory, "tracks");
    }
    return CommitCandidate(candidate, inoutDocument, outError);
}

SequenceContentStatus TryReplaceSequenceKeys(uint64 trackId,
                                             foundation::BorrowedView<const SequenceKey> keys,
                                             SequenceDocument& inoutDocument,
                                             SequenceContentError& outError) noexcept
{
    SequenceDocument candidate;
    usize trackIndex = 0;
    const SequenceContentStatus status = MakeTrackCandidate(inoutDocument, trackId, candidate, trackIndex, outError);
    if (status != SequenceContentStatus::Success)
    {
        return status;
    }
    const SequenceTrackRecord& track = candidate.Tracks[trackIndex];
    if (keys.IsValid() == false || keys.GetSize() == 0)
    {
        return internal::Fail(outError, SequenceContentStatus::Malformed, "keys");
    }
    if (keys.GetSize() > GetSequenceContentLimits().Sampler.MaxKeys)
    {
        return internal::Fail(outError, SequenceContentStatus::Limit, "keys");
    }
    RemoveKeys(candidate, trackIndex, 0, track.KeyCount);
    for (const SequenceKey& key : keys)
    {
        if (key.Channel != track.Channel)
        {
            return internal::Fail(outError, SequenceContentStatus::Malformed, "channel");
        }
        if (TryInsertKey(candidate, trackIndex, track.KeyCount, key) == false)
        {
            return internal::Fail(outError, SequenceContentStatus::OutOfMemory, "keys");
        }
    }
    return CommitCandidate(candidate, inoutDocument, outError);
}

SequenceContentStatus TrySetSequenceKey(uint64 trackId,
                                        const SequenceKey& key,
                                        SequenceDocument& inoutDocument,
                                        SequenceContentError& outError) noexcept
{
    SequenceDocument candidate;
    usize trackIndex = 0;
    const SequenceContentStatus status = MakeTrackCandidate(inoutDocument, trackId, candidate, trackIndex, outError);
    if (status != SequenceContentStatus::Success)
    {
        return status;
    }
    if (candidate.Tracks[trackIndex].Channel != key.Channel)
    {
        return FailTrack(outError,
                         SequenceContentStatus::Malformed,
                         candidate.Tracks[trackIndex],
                         FieldPath("tracks").Element(trackIndex).Member("channel"));
    }
    const usize keyIndex = FindSequenceKey(candidate, trackIndex, key.Tick);
    if (IsKeyAt(candidate, trackIndex, keyIndex, key.Tick) == true)
    {
        RemoveKeys(candidate, trackIndex, keyIndex, 1);
    }
    if (TryInsertKey(candidate, trackIndex, keyIndex, key) == false)
    {
        return internal::Fail(outError, SequenceContentStatus::OutOfMemory, "keys");
    }
    return CommitCandidate(candidate, inoutDocument, outError);
}

SequenceContentStatus TryMoveSequenceKey(SequenceKeyAddress address,
                                         uint64 destinationTick,
                                         SequenceDocument& inoutDocument,
                                         SequenceContentError& outError) noexcept
{
    SequenceDocument candidate;
    usize trackIndex = 0;
    const SequenceContentStatus status =
        MakeTrackCandidate(inoutDocument, address.TrackId, candidate, trackIndex, outError);
    if (status != SequenceContentStatus::Success)
    {
        return status;
    }
    const SequenceTrackRecord track = candidate.Tracks[trackIndex];
    const usize source = FindSequenceKey(candidate, trackIndex, address.Tick);
    SequenceKey key;
    if (TryGetSequenceKey(candidate, trackIndex, source, key) == false || key.Tick != address.Tick)
    {
        return FailTrack(outError,
                         SequenceContentStatus::Malformed,
                         track,
                         FieldPath("tracks").Element(trackIndex).Member("keys"));
    }
    if (address.Tick == destinationTick)
    {
        return SequenceContentStatus::Success;
    }
    const usize occupied = FindSequenceKey(candidate, trackIndex, destinationTick);
    if (IsKeyAt(candidate, trackIndex, occupied, destinationTick) == true)
    {
        return FailTrack(outError,
                         SequenceContentStatus::InvalidSequence,
                         track,
                         MakeKeyPath(trackIndex, occupied).Member("tick"));
    }
    RemoveKeys(candidate, trackIndex, source, 1);
    key.Tick = destinationTick;
    const usize destination = source < occupied ? occupied - 1 : occupied;
    if (TryInsertKey(candidate, trackIndex, destination, key) == false)
    {
        return internal::Fail(outError, SequenceContentStatus::OutOfMemory, "keys");
    }
    return CommitCandidate(candidate, inoutDocument, outError);
}

SequenceContentStatus TryShiftSequenceKeys(uint64 trackId, // NOLINT(bugprone-easily-swappable-parameters)
                                           uint64 firstTick,
                                           uint64 lastTick, // NOLINT(bugprone-easily-swappable-parameters)
                                           int64 offsetTicks,
                                           SequenceDocument& inoutDocument,
                                           SequenceContentError& outError) noexcept
{
    SequenceDocument candidate;
    usize trackIndex = 0;
    const SequenceContentStatus status = MakeTrackCandidate(inoutDocument, trackId, candidate, trackIndex, outError);
    if (status != SequenceContentStatus::Success)
    {
        return status;
    }
    const SequenceTrackRecord track = candidate.Tracks[trackIndex];
    const usize first = FindSequenceKey(candidate, trackIndex, firstTick);
    usize end = FindSequenceKey(candidate, trackIndex, lastTick);
    end += IsKeyAt(candidate, trackIndex, end, lastTick) == true ? 1 : 0;
    if (first >= end)
    {
        return FailTrack(outError,
                         SequenceContentStatus::Malformed,
                         track,
                         FieldPath("tracks").Element(trackIndex).Member("keys"));
    }
    for (usize index = first; index < end; ++index)
    {
        SequenceKey key;
        uint64 shifted = 0;
        if (TryGetSequenceKey(candidate, trackIndex, index, key) == false ||
            TryOffsetTick(key.Tick, offsetTicks, shifted) == false)
        {
            return FailTrack(outError,
                             SequenceContentStatus::Limit,
                             track,
                             MakeKeyPath(trackIndex, index).Member("tick"));
        }
        SetKeyTick(candidate, trackIndex, index, shifted);
    }
    // The run kept its own order, so only its two unshifted neighbors can collide with it.
    SequenceKey before;
    SequenceKey firstShifted;
    SequenceKey lastShifted;
    SequenceKey after;
    const bool hasRun = TryGetSequenceKey(candidate, trackIndex, first, firstShifted) == true &&
                        TryGetSequenceKey(candidate, trackIndex, end - 1, lastShifted) == true;
    LUDUS_ASSERT(hasRun == true);
    const bool doesHitBefore = hasRun == true && first > 0 &&
                               TryGetSequenceKey(candidate, trackIndex, first - 1, before) == true &&
                               before.Tick >= firstShifted.Tick;
    const bool doesHitAfter = hasRun == true && TryGetSequenceKey(candidate, trackIndex, end, after) == true &&
                              after.Tick <= lastShifted.Tick;
    if (doesHitBefore == true || doesHitAfter == true)
    {
        return FailTrack(outError,
                         SequenceContentStatus::InvalidSequence,
                         track,
                         MakeKeyPath(trackIndex, doesHitBefore == true ? first - 1 : end).Member("tick"));
    }
    return CommitCandidate(candidate, inoutDocument, outError);
}

SequenceContentStatus TryRemoveSequenceKey(SequenceKeyAddress address,
                                           SequenceDocument& inoutDocument,
                                           SequenceContentError& outError) noexcept
{
    SequenceDocument candidate;
    usize trackIndex = 0;
    const SequenceContentStatus status =
        MakeTrackCandidate(inoutDocument, address.TrackId, candidate, trackIndex, outError);
    if (status != SequenceContentStatus::Success)
    {
        return status;
    }
    const SequenceTrackRecord track = candidate.Tracks[trackIndex];
    const usize keyIndex = FindSequenceKey(candidate, trackIndex, address.Tick);
    const FieldPath keys = FieldPath("tracks").Element(trackIndex).Member("keys");
    if (IsKeyAt(candidate, trackIndex, keyIndex, address.Tick) == false)
    {
        return FailTrack(outError, SequenceContentStatus::Malformed, track, keys);
    }
    if (track.KeyCount == 1)
    {
        return FailTrack(outError, SequenceContentStatus::InvalidSequence, track, keys);
    }
    RemoveKeys(candidate, trackIndex, keyIndex, 1);
    return CommitCandidate(candidate, inoutDocument, outError);
}

SequenceContentStatus TrySetSequencePlaybackRange(uint64 startTick,
                                                  uint64 endTick,
                                                  SequenceDocument& inoutDocument,
                                                  SequenceContentError& outError) noexcept
{
    SequenceDocument candidate;
    const SequenceContentStatus status = MakeCandidate(inoutDocument, candidate, outError);
    if (status != SequenceContentStatus::Success)
    {
        return status;
    }
    if (endTick <= startTick)
    {
        outError.Sequence.Status = sequencer::SequenceStatus::InvalidArgument;
        return internal::Fail(outError, SequenceContentStatus::InvalidSequence, "playback.end");
    }
    if (candidate.CameraSelection.IsEmpty() == false)
    {
        const usize lastIndex = candidate.CameraSelection.GetSize() - 1;
        if (candidate.CameraSelection.GetFirst().EndTick <= startTick && lastIndex > 0)
        {
            return FailInterval(outError, SequenceContentStatus::InvalidSequence, 0, "end");
        }
        if (candidate.CameraSelection.GetLast().StartTick >= endTick && lastIndex > 0)
        {
            return FailInterval(outError, SequenceContentStatus::InvalidSequence, lastIndex, "start");
        }
        candidate.CameraSelection.GetFirst().StartTick = startTick;
        candidate.CameraSelection.GetLast().EndTick = endTick;
    }
    candidate.PlaybackStartTick = startTick;
    candidate.PlaybackEndTick = endTick;
    return CommitCandidate(candidate, inoutDocument, outError);
}

SequenceContentStatus TrySetSequenceCameraCut(uint64 tick,
                                              uint64 cameraBindingId,
                                              SequenceDocument& inoutDocument,
                                              SequenceContentError& outError) noexcept
{
    SequenceDocument candidate;
    const SequenceContentStatus status = MakeCandidate(inoutDocument, candidate, outError);
    if (status != SequenceContentStatus::Success)
    {
        return status;
    }
    for (usize index = 0; index < candidate.CameraSelection.GetSize(); ++index)
    {
        sequencer::SequenceCameraInterval& interval = candidate.CameraSelection[index];
        if (tick < interval.StartTick || tick >= interval.EndTick)
        {
            continue;
        }
        if (tick == interval.StartTick)
        {
            interval.CameraBindingId = cameraBindingId;
            return CommitCandidate(candidate, inoutDocument, outError);
        }
        const sequencer::SequenceCameraInterval added
        {
            .StartTick = tick,
            .EndTick = interval.EndTick,
            .CameraBindingId = cameraBindingId,
        };
        interval.EndTick = tick;
        if (candidate.CameraSelection.TryInsertAt(index + 1, added) == nullptr)
        {
            return internal::Fail(outError, SequenceContentStatus::OutOfMemory, "camera_selection");
        }
        return CommitCandidate(candidate, inoutDocument, outError);
    }
    outError.Sequence.BindingId = cameraBindingId;
    return internal::Fail(outError, SequenceContentStatus::Malformed, "camera_selection");
}

SequenceContentStatus
TryRemoveSequenceCameraCut(uint64 tick, SequenceDocument& inoutDocument, SequenceContentError& outError) noexcept
{
    SequenceDocument candidate;
    const SequenceContentStatus status = MakeCandidate(inoutDocument, candidate, outError);
    if (status != SequenceContentStatus::Success)
    {
        return status;
    }
    for (usize index = 1; index < candidate.CameraSelection.GetSize(); ++index)
    {
        if (candidate.CameraSelection[index].StartTick == tick)
        {
            candidate.CameraSelection[index - 1].EndTick = candidate.CameraSelection[index].EndTick;
            candidate.CameraSelection.RemoveAt(index);
            return CommitCandidate(candidate, inoutDocument, outError);
        }
    }
    return internal::Fail(outError, SequenceContentStatus::Malformed, "camera_selection");
}

SequenceContentStatus TryConvertSequenceTimebase(uint32 ticksPerSecond,
                                                 SequenceDocument& inoutDocument,
                                                 SequenceTimebaseConflict& outConflict,
                                                 SequenceContentError& outError) noexcept
{
    outConflict = {};
    SequenceDocument candidate;
    SequenceContentStatus status = MakeCandidate(inoutDocument, candidate, outError);
    if (status != SequenceContentStatus::Success)
    {
        return status;
    }
    if (ticksPerSecond == 0)
    {
        return internal::Fail(outError, SequenceContentStatus::Malformed, "ticks_per_second");
    }
    const TimebaseConversion conversion
    {
        .FromTicksPerSecond = candidate.TicksPerSecond,
        .ToTicksPerSecond = ticksPerSecond,
    };
    status = ConvertBoundaries(conversion, candidate, outConflict, outError);
    for (usize trackIndex = 0; trackIndex < candidate.Tracks.GetSize(); ++trackIndex)
    {
        const SequenceTrackRecord track = candidate.Tracks[trackIndex];
        for (usize keyIndex = 0; status == SequenceContentStatus::Success && keyIndex < track.KeyCount; ++keyIndex)
        {
            SequenceKey key;
            [[maybe_unused]] const bool isRead = TryGetSequenceKey(candidate, trackIndex, keyIndex, key);
            LUDUS_ASSERT(isRead == true);
            status = ConvertTick(conversion,
                                 { .TrackId = track.TrackId, .Path = MakeKeyPath(trackIndex, keyIndex).Member("tick") },
                                 key.Tick,
                                 outConflict,
                                 outError);
            SetKeyTick(candidate, trackIndex, keyIndex, key.Tick);
        }
    }
    if (status != SequenceContentStatus::Success)
    {
        return status;
    }
    candidate.TicksPerSecond = ticksPerSecond;
    return CommitCandidate(candidate, inoutDocument, outError);
}

SequenceContentStatus TryAddSequenceObjectRotationTrack(uint64 bindingId,
                                                        uint64 trackId,
                                                        const sequencer::SequenceRotationKey& key,
                                                        SequenceDocument& inoutDocument,
                                                        SequenceContentError& outError) noexcept
{
    SequenceKey stored = ToKey(key);
    stored.Channel = SequenceChannel::Rotation;
    const SequenceTrackRecord track
    {
        .TrackId = trackId,
        .BindingId = bindingId,
        .Channel = SequenceChannel::Rotation,
    };
    return TryAddSequenceTrack(track, stored, inoutDocument, outError);
}

SequenceContentStatus TrySetSequenceObjectRotationKey(uint64 trackId,
                                                      const sequencer::SequenceRotationKey& key,
                                                      SequenceDocument& inoutDocument,
                                                      SequenceContentError& outError) noexcept
{
    SequenceKey stored = ToKey(key);
    stored.Channel = SequenceChannel::Rotation;
    return TrySetSequenceKey(trackId, stored, inoutDocument, outError);
}

SequenceContentStatus TryMoveSequenceObjectRotationKey(SequenceRotationKeyAddress address,
                                                       uint64 destinationTick,
                                                       SequenceDocument& inoutDocument,
                                                       SequenceContentError& outError) noexcept
{
    const usize trackIndex = FindSequenceTrack(inoutDocument, address.TrackId);
    if (trackIndex != sequencer::SEQUENCE_NO_INDEX &&
        inoutDocument.Tracks[trackIndex].Channel != SequenceChannel::Rotation)
    {
        outError = {};
        return FailTrack(outError,
                         SequenceContentStatus::Malformed,
                         inoutDocument.Tracks[trackIndex],
                         FieldPath("tracks").Element(trackIndex).Member("channel"));
    }
    return TryMoveSequenceKey({ .TrackId = address.TrackId, .Tick = address.Tick },
                              destinationTick,
                              inoutDocument,
                              outError);
}
} // namespace ludus::content::sequence_content
