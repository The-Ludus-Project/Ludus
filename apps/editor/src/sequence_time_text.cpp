#include "internal/sequence_time_text.h"

#include "internal/world_camera.h"
#include "internal/world_document.h"

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <QCoreApplication>
#include <QJsonArray>
#include <QStringList>

#include <limits>

namespace ludus::editor
{
using namespace foundation;
using namespace Qt::StringLiterals;
namespace sequence = content::sequence_content;
namespace sequencer = gameplay::sequencer;
namespace
{
/// Stepping grid of the units that show no frames.
constexpr sequencer::SequenceFrameRate DEFAULT_RATE{ .Numerator = 60 };
constexpr uint32 NTSC_DENOMINATOR = 1001;
constexpr uint64 MICROSECONDS_PER_SECOND = 1'000'000;
constexpr uint64 DECIMAL_BASE = 10;
/// Fewer digits than uint64 holds, so a typed mantissa cannot overflow before the checked arithmetic.
constexpr qsizetype MAX_TYPED_DIGITS = 18;
constexpr int FLOAT32_SHORT_DIGITS = 6;
constexpr int FLOAT32_EXACT_DIGITS = 9;
constexpr int FRAME_DECIMALS = 2;
constexpr qsizetype AXIS_COUNT = 3;
const QString APPROXIMATE = QStringLiteral("≈");

QString Translate(const char* text)
{
    return QCoreApplication::translate("ludus::editor::SequenceTimeText", text);
}

uint64 GetGreatestCommonDivisor(uint64 left, uint64 right) noexcept
{
    while (right != 0)
    {
        const uint64 remainder = left % right;
        left = right;
        right = remainder;
    }
    return left;
}

/// Read a physical camera value: a positive number or fraction with an optional unit before or after it. Whether the
/// camera accepts it is decided when the edit is applied.
/// @param problem Message for text that is not such a number.
/// @param inoutKey Its Optics is replaced only on success.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool TryParseOptics(const QString& text,
                    QLatin1StringView prefix, // NOLINT(bugprone-easily-swappable-parameters)
                    QLatin1StringView suffix,
                    const QString& problem,
                    sequence::SequenceKey& inoutKey,
                    QString& outError)
{
    QString number = text.trimmed();
    if (prefix.isEmpty() == false && number.startsWith(prefix, Qt::CaseInsensitive) == true)
    {
        number.remove(0, prefix.size());
    }
    if (suffix.isEmpty() == false && number.endsWith(suffix, Qt::CaseInsensitive) == true)
    {
        number.chop(suffix.size());
    }
    float64 value = 0;
    if (TryParseCameraNumber(number, value) == false || static_cast<float32>(value) <= 0 ||
        math::IsFinite(static_cast<float32>(value)) == false)
    {
        outError = problem;
        return false;
    }
    inoutKey.Optics = static_cast<float32>(value);
    return true;
}

/// ticks / frames as a reduced fraction: one frame lasts Numerator / Denominator ticks.
struct FrameLength final
{
    uint64 Numerator = 1;
    uint64 Denominator = 1;
};

FrameLength GetFrameLength(uint32 ticksPerSecond, sequencer::SequenceFrameRate rate) noexcept
{
    const uint64 numerator = uint64{ticksPerSecond} * rate.Denominator;
    const uint64 divisor = GetGreatestCommonDivisor(numerator, rate.Numerator);
    return { .Numerator = numerator / divisor, .Denominator = rate.Numerator / divisor };
}

/// Index of the frame containing a tick, and whether the tick starts it.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool TryGetFrame(uint64 tick, const FrameLength& length, uint64& outFrame, uint64& outRemainder) noexcept
{
    uint64 scaled = 0;
    if (TryMultiply(tick, length.Denominator, scaled) == false)
    {
        return false;
    }
    outFrame = scaled / length.Numerator;
    outRemainder = scaled % length.Numerator;
    return true;
}

/// First whole tick at or after the start of a frame.
bool TryGetFrameTick(uint64 frame, const FrameLength& length, uint64& outTick) noexcept
{
    uint64 scaled = 0;
    if (TryMultiply(frame, length.Numerator, scaled) == false)
    {
        return false;
    }
    outTick = scaled / length.Denominator + (scaled % length.Denominator == 0 ? 0 : 1);
    return true;
}

QString FormatVector(float64 x, float64 y, float64 z, const QString& unit)
{
    return QStringLiteral("%1, %2, %3%4")
        .arg(QString::number(x, 'g', QLocale::FloatingPointShortest),
             QString::number(y, 'g', QLocale::FloatingPointShortest),
             QString::number(z, 'g', QLocale::FloatingPointShortest),
             unit);
}

QString FormatVector(math::Vector3 value, const QString& unit)
{
    return QStringLiteral("%1, %2, %3%4")
        .arg(FormatFloat32(value.X), FormatFloat32(value.Y), FormatFloat32(value.Z), unit);
}

/// The text of a number without its trailing unit letters or degree sign.
QString StripUnit(const QString& text)
{
    qsizetype size = text.size();
    while (size > 0 && text.at(size - 1).isDigit() == false && text.at(size - 1) != '.'_L1)
    {
        --size;
    }
    return text.first(size);
}

bool TryNarrow(math::Vector3d value, math::Vector3& outValue) noexcept
{
    const math::Vector3 narrowed{static_cast<float32>(value.X),
                                 static_cast<float32>(value.Y),
                                 static_cast<float32>(value.Z)};
    if (math::IsFinite(narrowed) == false)
    {
        return false;
    }
    outValue = narrowed;
    return true;
}
} // namespace

QList<SequenceTimeUnit> GetSequenceTimeUnits()
{
    using Kind = SequenceTimeUnitKind;
    QList<SequenceTimeUnit> units{{ .Kind = Kind::Seconds, .Rate = DEFAULT_RATE }};
    constexpr sequencer::SequenceFrameRate RATES[]{
        {24'000, NTSC_DENOMINATOR}, // ludus-style: magic-number standard frame rate
        {24},                       // ludus-style: magic-number standard frame rate
        {25},                       // ludus-style: magic-number standard frame rate
        {30'000, NTSC_DENOMINATOR}, // ludus-style: magic-number standard frame rate
        {30},                       // ludus-style: magic-number standard frame rate
        {48},                       // ludus-style: magic-number standard frame rate
        {50},                       // ludus-style: magic-number standard frame rate
        {60'000, NTSC_DENOMINATOR}, // ludus-style: magic-number standard frame rate
        {60},                       // ludus-style: magic-number standard frame rate
        {90},                       // ludus-style: magic-number standard frame rate
        {120},                      // ludus-style: magic-number standard frame rate
    };
    for (const sequencer::SequenceFrameRate& rate : RATES)
    {
        units.append({ .Kind = Kind::Frames, .Rate = rate });
    }
    units.append({ .Kind = Kind::Ticks, .Rate = DEFAULT_RATE });
    return units;
}

QString DescribeSequenceTimeUnit(const SequenceTimeUnit& unit)
{
    switch (unit.Kind)
    {
        case SequenceTimeUnitKind::Seconds:
            return Translate("Seconds");
        case SequenceTimeUnitKind::Ticks:
            return Translate("Ticks");
        case SequenceTimeUnitKind::Frames:
            break;
    }
    const float64 rate = static_cast<float64>(unit.Rate.Numerator) / unit.Rate.Denominator;
    constexpr int RATE_DECIMALS = 3;
    return Translate("Frames at %1/s")
        .arg(unit.Rate.Denominator == 1 ? QString::number(unit.Rate.Numerator)
                                        : QString::number(rate, 'f', RATE_DECIMALS));
}

QString FormatSequenceTime(uint64 tick, uint32 ticksPerSecond, const SequenceTimeUnit& unit)
{
    if (ticksPerSecond == 0 || unit.Kind == SequenceTimeUnitKind::Ticks)
    {
        return QStringLiteral("%1 t").arg(tick);
    }
    if (unit.Kind == SequenceTimeUnitKind::Frames)
    {
        const FrameLength length = GetFrameLength(ticksPerSecond, unit.Rate);
        uint64 frame = 0;
        uint64 remainder = 0;
        if (TryGetFrame(tick, length, frame, remainder) == false)
        {
            return QStringLiteral("%1 t").arg(tick);
        }
        const float64 part = static_cast<float64>(remainder) / static_cast<float64>(length.Numerator);
        return remainder == 0
                   ? QStringLiteral("%1 f").arg(frame)
                   : APPROXIMATE +
                         QStringLiteral("%1 f").arg(static_cast<float64>(frame) + part, 0, 'f', FRAME_DECIMALS);
    }
    const uint64 scaled = tick % ticksPerSecond * MICROSECONDS_PER_SECOND;
    uint64 seconds = tick / ticksPerSecond;
    uint64 microseconds = scaled / ticksPerSecond;
    const bool isExact = scaled % ticksPerSecond == 0;
    if (scaled % ticksPerSecond > ticksPerSecond / 2)
    {
        ++microseconds;
    }
    if (microseconds == MICROSECONDS_PER_SECOND)
    {
        ++seconds;
        microseconds = 0;
    }
    QString text = QString::number(seconds);
    if (microseconds != 0)
    {
        QString decimals = QString::number(microseconds).rightJustified(SEQUENCE_TIME_DECIMALS, '0'_L1);
        while (decimals.endsWith('0'_L1) == true)
        {
            decimals.chop(1);
        }
        text += '.'_L1 + decimals;
    }
    return (isExact == true ? QString() : APPROXIMATE) + text + " s"_L1;
}

SequenceTimeParse TryParseSequenceTime(const QString& text,
                                       uint32 ticksPerSecond,
                                       const SequenceTimeUnit& unit,
                                       SequenceTimeText& outTime)
{
    QString number = text.trimmed().toLower();
    SequenceTimeUnitKind kind = unit.Kind;
    if (number.endsWith('s'_L1) == true)
    {
        kind = SequenceTimeUnitKind::Seconds;
        number.chop(1);
    }
    else if (number.endsWith('f'_L1) == true)
    {
        kind = SequenceTimeUnitKind::Frames;
        number.chop(1);
    }
    else if (number.endsWith('t'_L1) == true)
    {
        kind = SequenceTimeUnitKind::Ticks;
        number.chop(1);
    }
    number = number.trimmed();
    SequenceTimeText time;
    if (number.startsWith('-'_L1) == true || number.startsWith('+'_L1) == true)
    {
        time.IsNegative = number.startsWith('-'_L1);
        number.remove(0, 1);
    }
    const qsizetype point = number.indexOf('.'_L1);
    const qsizetype decimals = point < 0 ? 0 : number.size() - point - 1;
    if (point >= 0)
    {
        number.remove(point, 1);
    }
    if (number.isEmpty() == true || number.size() > MAX_TYPED_DIGITS || ticksPerSecond == 0)
    {
        return SequenceTimeParse::Invalid;
    }
    uint64 mantissa = 0;
    for (const QChar digit : number)
    {
        if (digit < '0'_L1 || digit > '9'_L1)
        {
            return SequenceTimeParse::Invalid;
        }
        mantissa = mantissa * DECIMAL_BASE + static_cast<uint64>(digit.unicode() - u'0');
    }
    // The time in ticks is the mantissa over a power of ten times the unit's length in ticks.
    FrameLength length;
    if (kind == SequenceTimeUnitKind::Seconds)
    {
        length.Numerator = ticksPerSecond;
    }
    else if (kind == SequenceTimeUnitKind::Frames)
    {
        length = GetFrameLength(ticksPerSecond, unit.Rate);
    }
    uint64 denominator = length.Denominator;
    for (qsizetype index = 0; index < decimals; ++index)
    {
        if (length.Numerator % DECIMAL_BASE == 0)
        {
            length.Numerator /= DECIMAL_BASE;
        }
        else if (TryMultiply(denominator, DECIMAL_BASE, denominator) == false)
        {
            return SequenceTimeParse::Invalid;
        }
    }
    const uint64 divisor = GetGreatestCommonDivisor(mantissa, denominator);
    denominator /= math::Max(uint64{1}, divisor);
    uint64 scaled = 0;
    if (TryMultiply(mantissa / math::Max(uint64{1}, divisor), length.Numerator, scaled) == false)
    {
        return SequenceTimeParse::Invalid;
    }
    time.Tick = scaled / denominator;
    outTime = time;
    return scaled % denominator == 0 ? SequenceTimeParse::Exact : SequenceTimeParse::BetweenTicks;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
uint64 SnapSequenceFrame(uint64 tick, uint32 ticksPerSecond, const SequenceTimeUnit& unit)
{
    const FrameLength length = GetFrameLength(ticksPerSecond, unit.Rate);
    uint64 frame = 0;
    uint64 remainder = 0;
    uint64 start = tick;
    if (TryGetFrame(tick, length, frame, remainder) == false || TryGetFrameTick(frame, length, start) == false)
    {
        return tick;
    }
    // A frame start that falls between ticks rounds up, which can only happen when the tick itself is that start.
    return math::Min(start, tick);
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
uint64 StepSequenceFrame(uint64 tick, uint32 ticksPerSecond, const SequenceTimeUnit& unit, bool isForward)
{
    const FrameLength length = GetFrameLength(ticksPerSecond, unit.Rate);
    uint64 frame = 0;
    uint64 remainder = 0;
    uint64 stepped = tick;
    if (TryGetFrame(tick, length, frame, remainder) == false)
    {
        return tick;
    }
    if (isForward == true)
    {
        // A timebase coarser than the rate gives several frames one tick, so advance until the tick moves.
        while (stepped <= tick)
        {
            ++frame;
            if (TryGetFrameTick(frame, length, stepped) == false)
            {
                return tick;
            }
        }
        return stepped;
    }
    while (TryGetFrameTick(frame, length, stepped) == true && stepped >= tick && frame > 0)
    {
        --frame;
    }
    return math::Min(stepped, tick);
}

QString GetSequenceChannelName(sequencer::SequenceChannel channel)
{
    switch (channel)
    {
        case sequencer::SequenceChannel::Translation:
            return Translate("Position");
        case sequencer::SequenceChannel::Rotation:
            return Translate("Rotation");
        case sequencer::SequenceChannel::Scale:
            return Translate("Scale");
        case sequencer::SequenceChannel::Visibility:
            return Translate("Visibility");
        case sequencer::SequenceChannel::CameraPosition:
            return Translate("Camera Position");
        case sequencer::SequenceChannel::CameraRotation:
            return Translate("Camera Rotation");
        case sequencer::SequenceChannel::CameraLens:
            return Translate("Camera Lens");
        case sequencer::SequenceChannel::CameraFocalLength:
            return Translate("Focal Length");
        case sequencer::SequenceChannel::CameraFNumber:
            return Translate("F-number");
        case sequencer::SequenceChannel::CameraExposureTime:
            return Translate("Exposure Time");
        case sequencer::SequenceChannel::CameraIso:
            return Translate("ISO");
        case sequencer::SequenceChannel::CameraFocusDistance:
            return Translate("Focus Distance");
    }
    return {};
}

QString GetSequenceTrackName(const sequence::SequenceTrackRecord& track)
{
    const std::string_view label = track.Label.View();
    const QString channel = GetSequenceChannelName(track.Channel);
    return label.empty() == true
               ? channel
               : QStringLiteral("%1 · %2").arg(channel,
                                               QString::fromUtf8(label.data(), static_cast<qsizetype>(label.size())));
}

QString FormatFloat32(float32 value)
{
    for (int digits = FLOAT32_SHORT_DIGITS; digits < FLOAT32_EXACT_DIGITS; ++digits)
    {
        const QString text = QString::number(static_cast<float64>(value), 'g', digits);
        if (static_cast<float32>(text.toDouble()) == value)
        {
            return text;
        }
    }
    return QString::number(static_cast<float64>(value), 'g', FLOAT32_EXACT_DIGITS);
}

QString FormatSequenceValue(const sequence::SequenceKey& key)
{
    switch (key.Channel)
    {
        case sequencer::SequenceChannel::Translation:
            return FormatVector(key.Vector, QStringLiteral(" m"));
        case sequencer::SequenceChannel::Scale:
            return FormatVector(key.Vector, {});
        case sequencer::SequenceChannel::CameraPosition:
            return FormatVector(key.PositionWorld.X, key.PositionWorld.Y, key.PositionWorld.Z, QStringLiteral(" m"));
        case sequencer::SequenceChannel::Rotation:
        case sequencer::SequenceChannel::CameraRotation: {
            // The quaternion's float32 noise is finer than this grid; showing it would read as an authored angle.
            constexpr float64 STEPS_PER_DEGREE = 10'000;
            const QJsonArray degrees = WorldDocument::MakeGizmoDegrees(key.Rotation);
            const auto round = [&](qsizetype axis) {
                return static_cast<float32>(math::Floor(degrees.at(axis).toDouble() * STEPS_PER_DEGREE + 0.5) /
                                            STEPS_PER_DEGREE);
            };
            return FormatVector({round(0), round(1), round(2)}, QStringLiteral("°"));
        }
        case sequencer::SequenceChannel::Visibility:
            return key.IsVisible == true ? Translate("shown") : Translate("hidden");
        case sequencer::SequenceChannel::CameraLens:
            return key.Lens.Projection == gameplay::camera::CameraProjection::OrthographicFinite
                       ? Translate("%1 m tall").arg(FormatFloat32(key.Lens.VerticalSpan))
                       : Translate("%1° tall").arg(FormatFloat32(math::RadiansToDegrees(key.Lens.VerticalFov)));
        case sequencer::SequenceChannel::CameraFocalLength:
            return QStringLiteral("%1 mm").arg(FormatCameraDecimal(key.Optics));
        case sequencer::SequenceChannel::CameraFNumber:
            return QStringLiteral("f/%1").arg(FormatCameraDecimal(key.Optics));
        case sequencer::SequenceChannel::CameraExposureTime:
            return QStringLiteral("%1 s").arg(FormatCameraSeconds(key.Optics));
        case sequencer::SequenceChannel::CameraIso:
            return QStringLiteral("ISO %1").arg(FormatCameraDecimal(key.Optics));
        case sequencer::SequenceChannel::CameraFocusDistance:
            return key.IsInfinite == true ? Translate("infinity")
                                          : QStringLiteral("%1 m").arg(FormatCameraDecimal(key.Optics));
    }
    return {};
}

bool TryParseSequenceVector(const QString& text, math::Vector3d& outValue)
{
    const QStringList parts = text.simplified().replace(' '_L1, ','_L1).split(','_L1, Qt::SkipEmptyParts);
    StaticArray<float64, static_cast<usize>(AXIS_COUNT)> axes{};
    qsizetype count = 0;
    for (const QString& part : parts)
    {
        const QString number = StripUnit(part);
        if (number.isEmpty() == true && count == AXIS_COUNT)
        {
            continue; // A unit written after a space, as in `1, 2, 3 m`.
        }
        bool isNumber = false;
        const float64 value = number.toDouble(&isNumber);
        if (isNumber == false || math::IsFinite(value) == false || count == AXIS_COUNT)
        {
            return false;
        }
        axes[static_cast<usize>(count)] = value;
        ++count;
    }
    if (count != AXIS_COUNT)
    {
        return false;
    }
    outValue = {axes[0], axes[1], axes[2]};
    return true;
}

bool TryParseSequenceValue(const QString& text, sequence::SequenceKey& inoutKey, QString& outError)
{
    math::Vector3d vector;
    math::Vector3 narrowed;
    switch (inoutKey.Channel)
    {
        case sequencer::SequenceChannel::Translation:
            if (TryParseSequenceVector(text, vector) == false || TryNarrow(vector, narrowed) == false)
            {
                outError = Translate("Enter a position as three distances in metres, such as 1, 0, -2.5.");
                return false;
            }
            inoutKey.Vector = narrowed;
            return true;
        case sequencer::SequenceChannel::Scale:
            if (TryParseSequenceVector(text, vector) == false || TryNarrow(vector, narrowed) == false ||
                narrowed.X <= 0 || narrowed.Y <= 0 || narrowed.Z <= 0)
            {
                outError = Translate("Enter a scale as three factors above zero, such as 1, 2, 1.");
                return false;
            }
            inoutKey.Vector = narrowed;
            return true;
        case sequencer::SequenceChannel::CameraPosition:
            if (TryParseSequenceVector(text, vector) == false)
            {
                outError = Translate("Enter a position as three distances in metres, such as 1, 0, -2.5.");
                return false;
            }
            inoutKey.PositionWorld = vector;
            return true;
        case sequencer::SequenceChannel::Rotation:
        case sequencer::SequenceChannel::CameraRotation:
            if (TryParseSequenceVector(text, vector) == false || TryNarrow(vector, narrowed) == false)
            {
                outError = Translate("Enter a rotation as X, Y and Z degrees, such as 0, 90, 0.");
                return false;
            }
            inoutKey.Rotation = WorldDocument::MakeScenePlacementRotation({vector.X, vector.Y, vector.Z});
            return true;
        case sequencer::SequenceChannel::Visibility: {
            const QString word = text.trimmed().toLower();
            if (word != Translate("shown") && word != Translate("hidden"))
            {
                outError = Translate("Enter shown or hidden.");
                return false;
            }
            inoutKey.IsVisible = word == Translate("shown");
            return true;
        }
        case sequencer::SequenceChannel::CameraLens: {
            bool isNumber = false;
            const float32 value =
                static_cast<float32>(text.simplified().section(' '_L1, 0, 0).remove(u'°').toDouble(&isNumber));
            if (inoutKey.Lens.Projection == gameplay::camera::CameraProjection::OrthographicFinite)
            {
                if (isNumber == false || math::IsFinite(value) == false || value <= 0)
                {
                    outError = Translate("Enter the height of the view in metres, such as 14.");
                    return false;
                }
                inoutKey.Lens.VerticalSpan = value;
                return true;
            }
            constexpr float32 HALF_TURN_DEGREES = 180;
            if (isNumber == false || math::IsFinite(value) == false || value <= 0 || value >= HALF_TURN_DEGREES)
            {
                outError = Translate("Enter a vertical field of view between 0 and 180 degrees, such as 50.");
                return false;
            }
            inoutKey.Lens.VerticalFov = math::DegreesToRadians(value);
            return true;
        }
        case sequencer::SequenceChannel::CameraFocalLength:
            return TryParseOptics(text,
                                  {},
                                  "mm"_L1,
                                  Translate("Enter a focal length in millimetres, such as 50."),
                                  inoutKey,
                                  outError);
        case sequencer::SequenceChannel::CameraFNumber:
            return TryParseOptics(text, "f/"_L1, {}, Translate("Enter an f-number, such as 2.8."), inoutKey, outError);
        case sequencer::SequenceChannel::CameraExposureTime:
            return TryParseOptics(text,
                                  {},
                                  "s"_L1,
                                  Translate("Enter an exposure time in seconds, such as 1/60 or 0.5."),
                                  inoutKey,
                                  outError);
        case sequencer::SequenceChannel::CameraIso:
            return TryParseOptics(text,
                                  "iso"_L1,
                                  {},
                                  Translate("Enter an ISO speed, such as 400."),
                                  inoutKey,
                                  outError);
        case sequencer::SequenceChannel::CameraFocusDistance:
            if (text.trimmed().compare(Translate("infinity"), Qt::CaseInsensitive) == 0)
            {
                inoutKey.IsInfinite = true;
                return true;
            }
            if (TryParseOptics(text,
                               {},
                               "m"_L1,
                               Translate("Enter a focus distance in metres, such as 2.5, or infinity."),
                               inoutKey,
                               outError) == false)
            {
                return false;
            }
            inoutKey.IsInfinite = false;
            return true;
    }
    return false;
}
bool TryRetimeSequenceOffset(uint64 offset, uint64 duration, uint64 newDuration, uint64& outOffset) noexcept
{
    if (duration == 0 || newDuration == 0 || offset > duration)
    {
        return false;
    }
    const uint64 divisor = GetGreatestCommonDivisor(duration, newDuration);
    const uint64 denominator = duration / divisor;
    return offset % denominator == 0 && TryMultiply(offset / denominator, newDuration / divisor, outOffset) == true;
}
} // namespace ludus::editor
