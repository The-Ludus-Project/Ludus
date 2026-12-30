#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>

#include <ludus/audio/audio_types.h>

/// Desktop Standard MIDI File inspection and offline scheduling.
namespace ludus::audio::midi
{
/// Maximum captured file extent, including chunk headers.
inline constexpr usize MAX_FILE_BYTES = usize{4} * 1024 * 1024;
/// Maximum simultaneous tracks in format 1.
inline constexpr uint16 MAX_TRACKS = 64;
/// Includes end markers and skipped metadata.
inline constexpr uint32 MAX_EVENTS = 200000;
/// Default tempo before the first change, in microseconds per quarter note.
inline constexpr uint32 DEFAULT_TEMPO = 500000;
/// Canonical stereo PCM16 header size in bytes.
inline constexpr uint64 WAV_HEADER_BYTES = 44;
/// Two signed 16-bit samples per frame.
inline constexpr uint64 FRAME_BYTES = 2 * sizeof(foundation::int16);
/// Maximum 48 kHz frames before any additional instrument tails.
inline constexpr uint64 MAX_FRAMES = (BROWSER_ENCODED_CAP_BYTES - WAV_HEADER_BYTES) / FRAME_BYTES;

/// File position, with zero-based indices. For events, ByteOffset points to the delta.
struct Location final
{
    uint64 Tick = 0;           ///< Absolute tick, or preceding tick for an unreadable delta.
    uint32 ByteOffset = 0;     ///< Byte within the original capture, possibly its end.
    uint32 Ordinal = 0;        ///< Within the track, including skipped metadata.
    uint16 Track = MAX_TRACKS; ///< File order, or MAX_TRACKS outside a track.
};

/// A ruler label independent of elapsed time.
struct Meter final
{
    /// Default beats per bar in the absence of a time signature.
    static constexpr uint8 COMMON_TIME_BEATS = 4;
    /// MIDI clock pulses per quarter note.
    static constexpr uint8 CLOCKS_PER_QUARTER = 24;
    /// Normal notation without a change in beat units.
    static constexpr uint8 STANDARD_THIRTY_SECONDS = 8;

    uint8 Numerator = COMMON_TIME_BEATS;                     ///< Beats per bar.
    uint8 DenominatorPower = 2;                              ///< Log base two of the beat denominator.
    uint8 ClocksPerClick = CLOCKS_PER_QUARTER;               ///< MIDI clocks between metronome clicks.
    uint8 ThirtySecondsPerQuarter = STANDARD_THIRTY_SECONDS; ///< Notated 32nd notes per MIDI quarter note.
};

/// Retained event vocabulary. Channel numbers and programs are zero-based.
enum class Kind : uint8
{
    NoteOn,        ///< Number is the key, Value is nonzero velocity.
    NoteOff,       ///< Includes zero-velocity attacks. Value is release velocity.
    Control,       ///< Number is the controller, Value its setting.
    Program,       ///< Value selects the program.
    PitchBend,     ///< Value is the unsigned 14-bit bend.
    Tempo,         ///< Value is microseconds per quarter.
    TimeSignature, ///< See Event::Signature.
    TrackName,     ///< Display text only.
    Marker,        ///< Display text only, without playback semantics.
    End            ///< Final event of one track.
};

/// One owned event. Unused payload fields have no meaning.
struct Event final
{
    Location Source;       ///< Original file position.
    uint64 Frame = 0;      ///< Apply before this absolute output frame.
    Kind Type = Kind::End; ///< Selects the payload.
    uint8 Channel = 0;     ///< Valid for channel messages only.
    uint8 Number = 0;      ///< Key or controller.
    uint32 Value = 0;      ///< Numeric payload described by Kind.
    Meter Signature;       ///< New meter for TimeSignature.
    uint32 TextOffset = 0; ///< First character in Score::Text.
    uint32 TextLength = 0; ///< Characters to display as plain text, no terminator.
};

/// Exact prefix for converting arbitrary ruler ticks without summing rounded frames.
struct TempoSegment final
{
    uint64 Tick = 0;                               ///< Inclusive start.
    uint64 WeightedTicks = 0;                      ///< Sum of previous tick intervals times their tempos.
    uint32 MicrosecondsPerQuarter = DEFAULT_TEMPO; ///< Rate from this tick onward.
};

/// Owned host result. Treat it as immutable while querying or sharing it between workers.
struct Score final
{
    uint16 Format = 0;                      ///< SMF 0 or 1.
    uint16 TrackCount = 0;                  ///< Number of complete tracks.
    uint16 TicksPerQuarter = 0;             ///< Shared positive time division.
    uint16 ChannelMask = 0;                 ///< Bit i indicates channel i was used on any track.
    uint32 SkippedMetadata = 0;             ///< Well-framed metadata omitted from Events.
    uint64 EndTick = 0;                     ///< Latest track end including rests.
    uint64 EndFrame = 0;                    ///< First frame after the score, before instrument tails.
    foundation::Array<Event> Events;        ///< Ordered by tick, track, ordinal, including ends.
    foundation::Array<TempoSegment> Tempos; ///< Starts at tick zero.
    foundation::Array<char> Text;           ///< Printable ASCII, with other bytes replaced by '?'.
};

/// Result of a host read.
enum class Status : uint8
{
    Ok,          ///< Complete timeline published.
    Malformed,   ///< Structural or data error.
    Unsupported, ///< Outside the supported event or timing profile.
    Limit,       ///< Admission ceiling exceeded.
    Overflow,    ///< Timing cannot be represented.
    Cancelled,   ///< Caller stopped preparation.
    OutOfMemory  ///< Candidate storage unavailable.
};

/// Failure details have no dependency on the input lifetime.
struct Diagnostic final
{
    Status Result = Status::Ok; ///< Why the read stopped.
    Location Source;            ///< Offending byte or event.
    const char* Repair = "";    ///< Static explanation and next step, empty on success.
    uint64 Required = 0;        ///< For limits, minimum observed count or bytes (including WAV header for duration).
    uint64 Allowed = 0;         ///< Corresponding inclusive limit.
};

/// Optional worker cancellation, borrowed only for the synchronous call.
struct Cancellation final
{
    bool (*IsRequestedOrNull)(void* contextOrNull) noexcept = nullptr; ///< Thread-safe poll or null to continue.
    void* ContextOrNull = nullptr;                                     ///< Caller-owned callback state.
};

/// Validate and time an immutable capture on a host worker. No device or file access.
/// Keep bytes alive and unchanged throughout both passes. On failure inoutScore and its
/// borrows survive. On success all previous borrows expire. Polls between events and before publication.
[[nodiscard]] Diagnostic
ReadScore(foundation::BorrowedView<const uint8> bytes, Score& inoutScore, Cancellation cancellation = {}) noexcept;

/// Convert a tick through EndTick to the first 48 kHz frame at or after it.
/// Returns false for an empty score, out-of-range tick or arithmetic error, preserving outFrame.
[[nodiscard]] bool TryGetFrame(const Score& score, uint64 tick, uint64& outFrame) noexcept;

/// Borrow events in [startFrame, endFrame) from a successful read, in playback order.
/// Empty or reversed intervals return no events. The score must outlive the view.
/// Include EndFrame in the final dispatch to process releases and end markers there.
[[nodiscard]] foundation::BorrowedView<const Event>
GetEvents(const Score& score, uint64 startFrame, uint64 endFrame) noexcept;
} // namespace ludus::audio::midi
