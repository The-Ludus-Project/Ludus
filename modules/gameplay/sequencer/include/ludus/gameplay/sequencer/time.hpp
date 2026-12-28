#pragma once

#include <ludus/foundation/base/types.h>

namespace ludus::gameplay::sequencer
{
/// Result of sequence preparation or sampling. Failure preserves the requested output.
enum class SequenceStatus : foundation::uint8
{
    Success,            ///< A complete validated result was published.
    InvalidArgument,    ///< An invalid view, time, rate, base value or enum was supplied.
    InvalidKeys,        ///< Keys are unordered, nonfinite, nonunit or outside the channel's domain.
    DuplicateBinding,   ///< Groups, bindings or tracks share one identity, or two bindings name one target.
    BudgetExceeded,     ///< The requested track/key/storage payload exceeds the supplied limits.
    OutOfMemory,        ///< A fallible preparation allocation failed.
    OutOfRange,         ///< Checked time arithmetic or a sampled value is not representable.
    Unprepared,         ///< The sequence has no accepted prepared revision.
    MissingBinding,     ///< No track of the requested kind has that binding identity, or no scene target matches it.
    ConflictingWriter,  ///< Two enabled tracks write the same binding channel; the diagnostic names both tracks.
    InvalidSelection,   ///< Camera selection intervals leave a gap, overlap, miss the range or name a non-camera.
    AmbiguousTarget,    ///< More than one scene target matches one durable binding identity.
    UnsupportedChannel, ///< The bound scene target cannot accept the channel (for example no writable transform).
    ParentCycle,        ///< The bound target's parent chain loops instead of reaching a root.
    WorldMismatch,      ///< The scene's World identity or pinned content digest differs from the sequence's.
    /// An animated object's composed world position exceeds the float32 resolution the caller accepts.
    InsufficientPrecision,
};

/// @brief Authored timebase of 705,600,000 ticks per second (one tick is one "flick").
///
/// Every frame of 24, 25, 30, 48, 50, 60, 90, 100, 120 and 144 Hz, of the NTSC
/// rates 24000, 30000, 60000 and 120000 / 1001 Hz, and every sample of 8, 16,
/// 22.05, 24, 32, 44.1, 48, 88.2, 96 and 192 kHz audio starts on a whole tick, so
/// keys set on any of those grids are exact in one sequence. Any positive
/// TicksPerSecond stays valid; this is the timebase to choose when a sequence has
/// no single native rate. It fits the uint32 timebase field, and a span of
/// `MAX_SEQUENCE_SPAN_TICKS` covers about 147 days.
///
/// Thanks to Christopher Horvath and the Facebook contributors for the flick unit,
/// [Flicks](https://github.com/facebookarchive/Flicks) README, "Details"
/// (BSD-3-Clause, archived 2020). Ludus adopts the tick rate only: authored times
/// stay integer ticks and output rates stay exact rationals (`SequenceFrameRate`),
/// not a `std::chrono` duration or float64 seconds.
inline constexpr foundation::uint32 FLICKS_PER_SECOND = 705'600'000;

/// Positive rational frames per second; neither component may be zero.
struct SequenceFrameRate final
{
    foundation::uint32 Numerator = 1;   ///< Frames in Denominator seconds.
    foundation::uint32 Denominator = 1; ///< Seconds per Numerator frames.
};

/// Immutable clock inputs for an image sequence. Changing these creates a different sample schedule.
struct SequenceFrameSchedule final
{
    SequenceFrameRate Rate{};              ///< Positive rational output frames per second.
    foundation::uint32 TicksPerSecond = 1; ///< Positive authored tick frequency.
    foundation::uint64 StartTick = 0;      ///< Nonnegative start tick, added once to each absolute ordinal's time.
};

/// Nonnegative exact time in authored ticks: Tick + Numerator / Denominator.
/// Denominator must be positive and Numerator < Denominator. Equivalent proper
/// fractions are accepted; there is no floating-point clock or tick-grid rounding.
struct SequenceTime final
{
    foundation::uint64 Tick = 0;        ///< Whole ticks from the sequence epoch.
    foundation::uint32 Numerator = 0;   ///< Fractional tick numerator.
    foundation::uint32 Denominator = 1; ///< Fractional tick denominator.
};

/// Compute startTick + frameOrdinal * ticksPerSecond / rate exactly.
/// @param schedule Positive rate/frequency and nonnegative epoch; rate need not already be reduced.
/// @param frameOrdinal Absolute nonnegative output frame ordinal, including subset renders.
/// @param outTime Replaced by a reduced proper fraction on Success; unchanged otherwise.
/// @return InvalidArgument for a zero rate/frequency; OutOfRange when the resulting
/// whole tick exceeds uint64. Avoidable intermediate multiplication overflow is handled.
/// @note Allocation-free, no thread affinity. Negative/pre-roll times are not supported yet.
[[nodiscard]] SequenceStatus TryGetSequenceFrameTime(const SequenceFrameSchedule& schedule,
                                                     foundation::uint64 frameOrdinal,
                                                     SequenceTime& outTime) noexcept;

/// Express an authored tick in another timebase without rounding.
/// @param tick Time in ticks of `fromTicksPerSecond`.
/// @param fromTicksPerSecond Positive frequency the tick is expressed in.
/// @param toTicksPerSecond Positive frequency to convert to.
/// @param outTick The equal time in the new timebase; replaced only on Success.
/// @param outNearestTick Nearest source tick that converts exactly, ties choosing the earlier one:
/// the given tick on Success, a repair candidate on InvalidKeys and unchanged otherwise.
/// @return Success; InvalidArgument for a zero frequency; InvalidKeys when the time falls between
/// ticks of the new timebase; OutOfRange when the converted tick exceeds uint64. Allocation-free.
[[nodiscard]] SequenceStatus
TryConvertSequenceTick(foundation::uint64 tick,
                       foundation::uint32 fromTicksPerSecond, // NOLINT(bugprone-easily-swappable-parameters)
                       foundation::uint32 toTicksPerSecond,
                       foundation::uint64& outTick,
                       foundation::uint64& outNearestTick) noexcept;
} // namespace ludus::gameplay::sequencer
