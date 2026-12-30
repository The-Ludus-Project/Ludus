#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/content/sequence_content/sequence_content.h>
#include <ludus/foundation/base/borrowed_view.hpp>

/// @file
/// Authoring commands over a SequenceDocument, shared by every editing surface.
///
/// Each command works on a private copy, validates the complete result and then
/// replaces the document, so a rejected edit leaves the document and its storage
/// untouched. Commands name tracks, bindings and keys by their durable identity
/// and authored time, never by row. An editor owns the undo history: one accepted
/// command is one undoable edit. See docs/architecture/sequencer-cinematics.md,
/// "Edit a sequence". All commands are cold paths that may allocate, without
/// thread affinity; synchronize access to one document externally.
namespace ludus::content::sequence_content
{
/// Track identity and authored time naming one key of any channel.
struct SequenceKeyAddress final
{
    /// The track's nonzero durable ID.
    uint64 TrackId = 0;
    /// The key's time in authored ticks.
    uint64 Tick = 0;
};

/// One key of any channel. Channel selects the meaningful value member; the others keep their defaults.
struct SequenceKey final
{
    /// Authored time in ticks.
    uint64 Tick = 0;
    /// Channel this key belongs to.
    gameplay::sequencer::SequenceChannel Channel = gameplay::sequencer::SequenceChannel::Translation;
    /// Outgoing span kind; Visibility keys always step and ignore it.
    gameplay::sequencer::SequenceInterpolation Interpolation = gameplay::sequencer::SequenceInterpolation::Linear;
    /// Translation (parent-local world units) or Scale (dimensionless, strictly positive).
    foundation::math::Vector3 Vector{};
    /// CameraPosition in float64 world units.
    foundation::math::Vector3d PositionWorld{};
    /// Rotation (local to parent) or CameraRotation (local to world).
    foundation::math::Quaternion Rotation{};
    /// CameraLens value.
    gameplay::camera::CameraLens Lens{};
    /// Visibility value.
    bool IsVisible = true;
    /// Physical camera channel value in the channel's unit: millimetres, f-number, seconds, ISO or world units.
    float32 Optics = 1;
    /// CameraFocusDistance: focus at infinity, which ignores Optics.
    bool IsInfinite = false;
};

/// The tick that keeps a timebase conversion from being exact.
struct SequenceTimebaseConflict final
{
    /// The track whose key cannot land on a whole tick, or zero for a playback or camera-cut boundary.
    uint64 TrackId = 0;
    /// The offending time in the document's current ticks.
    uint64 Tick = 0;
    /// The nearest current tick that lands on a whole tick of the requested timebase; ties choose the earlier.
    uint64 NearestTick = 0;
};

/// Replace one track with ordered editable keys of its channel, preserving its id and row.
/// Keys are borrowed for the call. Invalid keys, missing tracks and allocation failures leave the document intact.
[[nodiscard]] SequenceContentStatus TryReplaceSequenceKeys(uint64 trackId,
                                                           foundation::BorrowedView<const SequenceKey> keys,
                                                           SequenceDocument& inoutDocument,
                                                           SequenceContentError& outError) noexcept;

/// Timing of a generated path through position keys.
enum class TravelTiming : foundation::uint8
{
    Authored,      ///< Visit each point at its authored fraction of the requested duration, including holds.
    ConstantSpeed, ///< Traverse the prepared distance map uniformly between the first and last moving keys.
};

/// Settings for a Catmull-Rom traversal. Source ticks pin the authored time-to-distance channel.
struct SequenceTravel final
{
    uint64 TrackId = 0;                           ///< Existing camera position or local translation track.
    uint64 Duration = 0;                          ///< Positive ticks from the first key to the last, including holds.
    TravelTiming Timing = TravelTiming::Authored; ///< How to distribute distance over time.
    foundation::float64 PositionError = 0;        ///< Positive maximum deviation in track units.
    usize MaxKeys = 0;                            ///< Hard output budget including endpoints.
    uint64 Revision = 0;               ///< Caller-assigned identity of the control geometry, independent of duration.
    bool ShouldCheckClearance = false; ///< Check the continuous baked path over the closed X interval below.
    foundation::float64 StartX = 0;    ///< First obstacle coordinate in track space.
    foundation::float64 EndX = 0;      ///< Last obstacle coordinate in track space.
    foundation::float64 MinimumY = 0;  ///< Minimum center height including lower extent and desired clearance.
};

/// Generated key summary. Orientation remains on the original channel, with zero additional angular error.
struct SequenceTravelReport final
{
    foundation::float64 Length = 0;       ///< Prepared arc length estimate in track units.
    foundation::float64 MaximumError = 0; ///< Upper bound across all accepted chords in track units.
    usize KeyCount = 0;                   ///< Number of editable output keys.
    uint64 Revision = 0;                  ///< Prepared path revision.
    uint64 FirstTick = 0;                 ///< Start of a failed clearance interval.
    uint64 LastTick = 0;                  ///< End of that interval.
    usize Control = 0;                    ///< Source waypoint preceding the interval.
};

/// Bake one position track into a private document. On success only, replace that track with linear keys.
/// A failed bound, clearance check or budget preserves all source keys and reports the repair in outError.
[[nodiscard]] SequenceContentStatus TryBakeSequenceTravel(const SequenceTravel& travel,
                                                          SequenceDocument& inoutDocument,
                                                          SequenceTravelReport& outReport,
                                                          SequenceContentError& outError) noexcept;

/// Settings that make a track come to rest at each of its keys instead of changing speed abruptly.
struct SequenceEase final
{
    uint64 TrackId = 0;                   ///< Existing translation, rotation, scale or camera pose track.
    foundation::float64 MaximumError = 0; ///< Positive bound: track units for vectors, radians for rotations.
    usize MaxKeys = 0;                    ///< Hard output budget including the existing keys.
};

/// Generated ease summary.
struct SequenceEaseReport final
{
    /// Upper bound between linear playback and the ease, in the units of SequenceEase::MaximumError. Excludes the
    /// rounding of stored values.
    foundation::float64 MaximumError = 0;
    usize KeyCount = 0;   ///< Number of editable output keys.
    uint64 FirstTick = 0; ///< Start of the last span examined, which is the failed span after a rejection.
    uint64 LastTick = 0;  ///< End of that span.
};

/// Insert linear keys so each moving Linear span starts and ends at rest, following u²(3 - 2u) along the same line
/// or arc. Every existing key keeps its tick, value and blend, and Step spans and holds gain no keys. Easing an
/// eased track again rests at every inserted key, so ease the original poses instead.
/// @param ease Track, error bound and key budget.
/// @param inoutDocument Replaced only on success.
/// @param outReport Replaced on every call.
/// @param outError Replaced on every call; its Reason states the repair.
/// @return Success; InvalidSequence for an unsupported or motionless track, a nonpositive error, poses too close in
/// time or an exhausted budget; a validation failure or OutOfMemory.
[[nodiscard]] SequenceContentStatus TryEaseSequenceKeys(const SequenceEase& ease,
                                                        SequenceDocument& inoutDocument,
                                                        SequenceEaseReport& outReport,
                                                        SequenceContentError& outError) noexcept;

/// Index of a track by identity, or gameplay::sequencer::SEQUENCE_NO_INDEX.
[[nodiscard]] usize FindSequenceTrack(const SequenceDocument& document, uint64 trackId) noexcept;
/// Index of a binding by identity, or gameplay::sequencer::SEQUENCE_NO_INDEX.
[[nodiscard]] usize FindSequenceBinding(const SequenceDocument& document, uint64 bindingId) noexcept;
/// Smallest nonzero identity above every binding and track ID in use, so a new row never revives an old identity.
/// @return The identity, or zero when the 64-bit range is exhausted.
[[nodiscard]] uint64 GetNextSequenceId(const SequenceDocument& document) noexcept;

/// Read one key by its index within a track.
/// @param document Document owning the track.
/// @param trackIndex Index into SequenceDocument::Tracks.
/// @param keyIndex Index within the track, in time order.
/// @param outKey Replaced only on success.
/// @return False when either index or the track's key range is invalid.
[[nodiscard]] bool
TryGetSequenceKey(const SequenceDocument& document, usize trackIndex, usize keyIndex, SequenceKey& outKey) noexcept;

/// Index within a track of its first key at or after a tick; the track's key count when there is none.
/// @param document Document owning the track.
/// @param trackIndex Valid index into SequenceDocument::Tracks.
/// @param tick Authored tick.
[[nodiscard]] usize FindSequenceKey(const SequenceDocument& document, usize trackIndex, uint64 tick) noexcept;

/// Append a binding. The first sequence camera is also selected for the whole playback range,
/// because a sequence with a camera must always select one.
/// @param binding Record with an unused nonzero BindingId.
/// @param inoutDocument Replaced only on success.
/// @param outError Replaced on every call.
/// @return Success, a validation failure or OutOfMemory.
[[nodiscard]] SequenceContentStatus TryAddSequenceBinding(const SequenceBindingRecord& binding,
                                                          SequenceDocument& inoutDocument,
                                                          SequenceContentError& outError) noexcept;

/// Remove a binding with every track that writes it. A camera that a cut still selects is refused;
/// removing the last camera also clears the selection.
/// @param bindingId Existing binding.
/// @param inoutDocument Replaced only on success.
/// @param outError Replaced on every call.
/// @return Success, Malformed for an unknown binding, a validation failure or OutOfMemory.
[[nodiscard]] SequenceContentStatus
TryRemoveSequenceBinding(uint64 bindingId, SequenceDocument& inoutDocument, SequenceContentError& outError) noexcept;

/// Point an object binding at another World object. Its identity, tracks and keys stay unchanged, so keyed
/// parent-local values are now relative to the new object's parent.
/// @param bindingId Existing object binding.
/// @param target Record giving Kind, Object, SubobjectKey, LegacyKey and Label; its BindingId and Camera are ignored.
/// @param inoutDocument Replaced only on success.
/// @param outError Replaced on every call.
/// @return Success, Malformed for an unknown binding or a camera on either side, a validation failure or OutOfMemory.
[[nodiscard]] SequenceContentStatus TryRetargetSequenceBinding(uint64 bindingId,
                                                               const SequenceBindingRecord& target,
                                                               SequenceDocument& inoutDocument,
                                                               SequenceContentError& outError) noexcept;

/// Append a track with its first key.
/// @param track Record giving Label, TrackId, BindingId, Channel and IsEnabled; its key range is ignored.
/// @param key First key; its Channel must equal the track's.
/// @param inoutDocument Replaced only on success.
/// @param outError Replaced on every call; a conflicting enabled writer names both tracks.
/// @return Success, Malformed for a channel mismatch, a validation failure or OutOfMemory.
[[nodiscard]] SequenceContentStatus TryAddSequenceTrack(const SequenceTrackRecord& track,
                                                        const SequenceKey& key,
                                                        SequenceDocument& inoutDocument,
                                                        SequenceContentError& outError) noexcept;

/// Remove a track and its keys; its binding stays.
/// @param trackId Existing track.
/// @param inoutDocument Replaced only on success.
/// @param outError Replaced on every call.
/// @return Success, Malformed for an unknown track or OutOfMemory.
[[nodiscard]] SequenceContentStatus
TryRemoveSequenceTrack(uint64 trackId, SequenceDocument& inoutDocument, SequenceContentError& outError) noexcept;

/// Mute or unmute a track. A muted channel shows its base value.
/// @param trackId Existing track.
/// @param isEnabled Whether the track writes its channel.
/// @param inoutDocument Replaced only on success.
/// @param outError Replaced on every call; unmuting a second writer names both tracks.
/// @return Success, Malformed for an unknown track, a validation failure or OutOfMemory.
[[nodiscard]] SequenceContentStatus TrySetSequenceTrackEnabled(uint64 trackId,
                                                               bool isEnabled,
                                                               SequenceDocument& inoutDocument,
                                                               SequenceContentError& outError) noexcept;

/// Move a track to another row. Order never changes sampled values, identities or bindings.
/// @param trackId Existing track.
/// @param destinationIndex Row index after the move; must be below the track count.
/// @param inoutDocument Replaced only on success.
/// @param outError Replaced on every call.
/// @return Success, Malformed for an unknown track or row, or OutOfMemory.
[[nodiscard]] SequenceContentStatus TryReorderSequenceTrack(uint64 trackId,
                                                            usize destinationIndex,
                                                            SequenceDocument& inoutDocument,
                                                            SequenceContentError& outError) noexcept;

/// Insert a key, or replace the key already at its tick.
/// @param trackId Existing track of the key's Channel.
/// @param key Key to store.
/// @param inoutDocument Replaced only on success.
/// @param outError Replaced on every call.
/// @return Success, Malformed for an unknown track or channel mismatch, a validation failure or OutOfMemory.
[[nodiscard]] SequenceContentStatus TrySetSequenceKey(uint64 trackId,
                                                      const SequenceKey& key,
                                                      SequenceDocument& inoutDocument,
                                                      SequenceContentError& outError) noexcept;

/// Move one key to a free tick, preserving its value and outgoing interpolation. It may pass other keys.
/// @param address Existing key.
/// @param destinationTick New tick; the key's own tick succeeds unchanged.
/// @param inoutDocument Replaced only on success.
/// @param outError Replaced on every call; an occupied tick names the occupying key's `tick` field.
/// @return Success, Malformed for an unknown key, InvalidSequence for an occupied tick or OutOfMemory.
[[nodiscard]] SequenceContentStatus TryMoveSequenceKey(SequenceKeyAddress address,
                                                       uint64 destinationTick,
                                                       SequenceDocument& inoutDocument,
                                                       SequenceContentError& outError) noexcept;

/// Shift every key of one track in [firstTick, lastTick] by the same offset. Other tracks keep their times.
/// @param trackId Existing track.
/// @param firstTick First affected tick.
/// @param lastTick Last affected tick, inclusive.
/// @param offsetTicks Signed shift.
/// @param inoutDocument Replaced only on success.
/// @param outError Replaced on every call; names the unshifted key that the shifted keys would reach or pass.
/// @return Success, Malformed for an unknown track or an empty range, InvalidSequence for a collision,
/// Limit when a shifted tick leaves the uint64 range, or OutOfMemory.
[[nodiscard]] SequenceContentStatus
TryShiftSequenceKeys(uint64 trackId,
                     uint64 firstTick, // NOLINT(bugprone-easily-swappable-parameters)
                     uint64 lastTick,
                     int64 offsetTicks,
                     SequenceDocument& inoutDocument,
                     SequenceContentError& outError) noexcept;

/// Remove one key. A track needs at least one key, so its last key is refused: remove the track instead.
/// @param address Existing key.
/// @param inoutDocument Replaced only on success.
/// @param outError Replaced on every call.
/// @return Success, Malformed for an unknown key, InvalidSequence for the last key or OutOfMemory.
[[nodiscard]] SequenceContentStatus TryRemoveSequenceKey(SequenceKeyAddress address,
                                                         SequenceDocument& inoutDocument,
                                                         SequenceContentError& outError) noexcept;

/// Change the playback range. The first and last camera intervals follow the new boundaries.
/// @param startTick Inclusive start.
/// @param endTick Exclusive end, greater than startTick.
/// @param inoutDocument Replaced only on success.
/// @param outError Replaced on every call.
/// @return Success; InvalidSequence for an empty range or one that would drop a camera cut, naming
/// its interval; a validation failure or OutOfMemory.
[[nodiscard]] SequenceContentStatus
TrySetSequencePlaybackRange(uint64 startTick, // NOLINT(bugprone-easily-swappable-parameters)
                            uint64 endTick,
                            SequenceDocument& inoutDocument,
                            SequenceContentError& outError) noexcept;

/// Select a camera from a tick until the next cut, adding a cut there or replacing the camera of an existing one.
/// @param tick Cut time inside the playback range.
/// @param cameraBindingId Existing sequence-camera binding.
/// @param inoutDocument Replaced only on success.
/// @param outError Replaced on every call.
/// @return Success, Malformed for a tick outside the range, a validation failure or OutOfMemory.
[[nodiscard]] SequenceContentStatus TrySetSequenceCameraCut(uint64 tick, // NOLINT(bugprone-easily-swappable-parameters)
                                                            uint64 cameraBindingId,
                                                            SequenceDocument& inoutDocument,
                                                            SequenceContentError& outError) noexcept;

/// Remove the cut at a tick; the preceding camera continues to the next cut. The first interval has no cut to remove.
/// @param tick Start tick of an existing interval after the first.
/// @param inoutDocument Replaced only on success.
/// @param outError Replaced on every call.
/// @return Success, Malformed when no cut starts there, or OutOfMemory.
[[nodiscard]] SequenceContentStatus
TryRemoveSequenceCameraCut(uint64 tick, SequenceDocument& inoutDocument, SequenceContentError& outError) noexcept;

/// Convert every authored time to another timebase exactly. No time is rounded.
/// @param ticksPerSecond Positive new tick frequency.
/// @param inoutDocument Replaced only on success; seconds, values and identities are unchanged.
/// @param outConflict Replaced on every call; names the first time that cannot land on a whole tick, else zeros.
/// @param outError Replaced on every call; InvalidSequence with the conflicting `tick` field for a conflict.
/// @return Success, Malformed for a zero timebase, InvalidSequence for a conflict, Limit for a time
/// beyond uint64, a validation failure or OutOfMemory.
[[nodiscard]] SequenceContentStatus TryConvertSequenceTimebase(uint32 ticksPerSecond,
                                                               SequenceDocument& inoutDocument,
                                                               SequenceTimebaseConflict& outConflict,
                                                               SequenceContentError& outError) noexcept;
} // namespace ludus::content::sequence_content
