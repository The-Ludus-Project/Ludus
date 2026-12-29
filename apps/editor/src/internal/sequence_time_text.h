#pragma once

#include <ludus/content/sequence_content/sequence_edit.h>
#include <ludus/foundation/base/types.h>

#include <QList>
#include <QString>

namespace ludus::editor
{
/// Decimals a time in seconds shows, down to a microsecond.
inline constexpr int SEQUENCE_TIME_DECIMALS = 6;

enum class SequenceTimeUnitKind : foundation::uint8
{
    Seconds,
    Frames,
    Ticks,
};

/// How the timeline writes times. Frames count from tick zero at Rate.
struct SequenceTimeUnit final
{
    SequenceTimeUnitKind Kind = SequenceTimeUnitKind::Seconds;
    /// Grid that stepping follows in every unit, and that Frames shows.
    gameplay::sequencer::SequenceFrameRate Rate{};
};

/// The units a timeline offers: seconds, the common frame rates and authored ticks.
[[nodiscard]] QList<SequenceTimeUnit> GetSequenceTimeUnits();
[[nodiscard]] QString DescribeSequenceTimeUnit(const SequenceTimeUnit& unit);

/// Write a tick with its unit, such as `1.5 s`, `36 f` or `1058400000 t`. A time that the unit cannot write
/// exactly starts with `≈`, so it is never mistaken for one that can be typed back.
[[nodiscard]] QString
FormatSequenceTime(foundation::uint64 tick, foundation::uint32 ticksPerSecond, const SequenceTimeUnit& unit);

enum class SequenceTimeParse : foundation::uint8
{
    Exact,        ///< The text names one whole tick.
    BetweenTicks, ///< The text is a time that falls between two ticks.
    Invalid,      ///< The text is not a time.
};

/// Magnitude and sign of a typed time.
struct SequenceTimeText final
{
    /// The named tick, or the nearest earlier one for BetweenTicks.
    foundation::uint64 Tick = 0;
    /// Whether the text started with a minus sign, which only a shift accepts.
    bool IsNegative = false;
};

/// Read a time typed as a decimal with an optional `s`, `f` or `t` suffix; without one the number is in `unit`.
/// No time is rounded silently.
/// @param outTime Replaced unless the result is Invalid.
[[nodiscard]] SequenceTimeParse TryParseSequenceTime(const QString& text,
                                                     foundation::uint32 ticksPerSecond,
                                                     const SequenceTimeUnit& unit,
                                                     SequenceTimeText& outTime);

/// The first tick of the frame after or before `tick` on the unit's grid; tick zero stops a backward step.
[[nodiscard]] foundation::uint64 StepSequenceFrame(foundation::uint64 tick,
                                                   foundation::uint32 ticksPerSecond,
                                                   const SequenceTimeUnit& unit,
                                                   bool isForward);
/// The first tick of the frame that contains `tick` on the unit's grid.
[[nodiscard]] foundation::uint64
SnapSequenceFrame(foundation::uint64 tick, foundation::uint32 ticksPerSecond, const SequenceTimeUnit& unit);

/// Short channel name for rows, buttons and messages.
[[nodiscard]] QString GetSequenceChannelName(gameplay::sequencer::SequenceChannel channel);

/// Channel name followed by the track's label when it has one, such as `Rotation · Take 2`.
[[nodiscard]] QString GetSequenceTrackName(const content::sequence_content::SequenceTrackRecord& track);

/// Write a key's value with its units: metres, degrees, a scale factor, `shown` or `hidden`.
[[nodiscard]] QString FormatSequenceValue(const content::sequence_content::SequenceKey& key);
/// Read the value members of a key from text, keeping its time and interpolation.
/// @param inoutKey Supplies the channel; its value changes only on success.
/// @param outError Says what the channel expects; replaced only on failure.
[[nodiscard]] bool
TryParseSequenceValue(const QString& text, content::sequence_content::SequenceKey& inoutKey, QString& outError);
/// Read three finite numbers separated by commas or spaces; trailing unit letters are ignored.
[[nodiscard]] bool TryParseSequenceVector(const QString& text, foundation::math::Vector3d& outValue);
/// Shortest text that reads back as the same float32.
[[nodiscard]] QString FormatFloat32(foundation::float32 value);
/// Map an offset to the same fraction of a new duration. Reject fractional or out-of-range ticks.
[[nodiscard]] bool TryRetimeSequenceOffset(foundation::uint64 offset,
                                           foundation::uint64 duration,
                                           foundation::uint64 newDuration,
                                           foundation::uint64& outOffset) noexcept;
} // namespace ludus::editor
