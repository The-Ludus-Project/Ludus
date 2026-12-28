#include <ludus/content/camera_source/physical_camera_source.h>

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::camera_source
{
namespace
{
using namespace gameplay::camera;
using foundation::float32;
using foundation::float64;
using foundation::StaticArray;
using foundation::StaticString;
using foundation::uint32;
using foundation::uint8;
using foundation::usize;
using foundation::parsing::JsonDocument;
using foundation::parsing::JsonLimits;
using foundation::parsing::JsonValue;
using foundation::parsing::JsonWriter;
using foundation::parsing::ParseError;
using foundation::parsing::ParseStatus;
namespace math = foundation::math;

using Message = StaticString<MAX_PHYSICAL_CAMERA_MESSAGE_BYTES>;

/// Root, section, value.
constexpr usize MAX_BLOCK_DEPTH = 3;
/// More members than any object of the block has.
constexpr usize MAX_BLOCK_MEMBERS = 16;
/// The whole block has fewer values than this.
constexpr usize MAX_BLOCK_VALUES = 128;
/// Holds the parser's values and its copy of the text.
constexpr usize MAX_BLOCK_WORKSPACE_BYTES = MAX_PHYSICAL_CAMERA_JSON_BYTES * 4;
/// Longest JSON text of one number, with room to spare.
constexpr usize MAX_NUMBER_BYTES = 40;
constexpr float64 DECIMAL_BASE = 10.0;
/// Significant decimal digits that distinguish every binary32 value.
constexpr uint32 MAX_FLOAT32_DIGITS = 9;

/// Fraction the JSON writer gives a whole number.
constexpr std::string_view WHOLE_NUMBER_FRACTION = ".0";
constexpr std::string_view FOCUS_AT_INFINITY = "infinity";
constexpr std::string_view GATE_FITS[] = {"fill", "overscan", "horizontal", "vertical"};
constexpr std::string_view EXPOSURE_POLICIES[] = {"physical", "metered", "manual"};
constexpr std::string_view EXPOSURE_PRIORITIES[] = {"aperture", "shutter", "iso"};
constexpr std::string_view EFFECT_POLICIES[] = {"physical", "off", "override"};
static_assert(static_cast<usize>(CameraGateFit::Vertical) + 1 == std::size(GATE_FITS));
static_assert(static_cast<usize>(CameraExposurePolicy::Manual) + 1 == std::size(EXPOSURE_POLICIES));
static_assert(static_cast<usize>(CameraExposurePriority::Iso) + 1 == std::size(EXPOSURE_PRIORITIES));
static_assert(static_cast<usize>(CameraEffectPolicy::Override) + 1 == std::size(EFFECT_POLICIES));

/// Append text that the message capacity may cut; a cut message still names the member.
void Append(Message& inoutMessage, std::string_view text) noexcept
{
    static_cast<void>(inoutMessage.TryAppend(text));
}

void AppendNumber(Message& inoutMessage, float64 value) noexcept
{
    if (math::IsFinite(value) == false)
    {
        Append(inoutMessage, "a nonfinite number");
        return;
    }
    StaticArray<uint8, MAX_NUMBER_BYTES> storage{};
    JsonWriter writer({storage.GetData(), storage.GetSize()});
    writer.Number(GetShortestDecimal(static_cast<float32>(value)));
    std::span<const uint8> bytes;
    if (writer.Finish(bytes) == ParseStatus::Ok)
    {
        // Finish appends one newline, and whole numbers keep a fraction that prose does not need.
        std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size() - 1);
        if (text.ends_with(WHOLE_NUMBER_FRACTION) == true)
        {
            text.remove_suffix(WHOLE_NUMBER_FRACTION.size());
        }
        Append(inoutMessage, text);
    }
}

/// Member name of a setting without its section.
[[nodiscard]] std::string_view GetLeafName(PhysicalCameraSetting setting) noexcept
{
    const std::string_view name = GetPhysicalCameraSettingName(setting);
    const usize dot = name.find('.');
    return dot == std::string_view::npos ? name : name.substr(dot + 1);
}

[[nodiscard]] bool IsNamed(std::string_view name, std::initializer_list<PhysicalCameraSetting> settings) noexcept
{
    for (const PhysicalCameraSetting setting : settings)
    {
        if (GetLeafName(setting) == name)
        {
            return true;
        }
    }
    return false;
}

/// Reads members until the first failure; later reads do nothing.
class BlockReader final
{
public:
    explicit BlockReader(JsonValue block) noexcept : mBlock(block) {}

    [[nodiscard]] LUDUS_INLINE const PhysicalCameraSourceError& GetError() const noexcept
    {
        return mError;
    }

    [[nodiscard]] LUDUS_INLINE bool HasFailed() const noexcept
    {
        return mError.Status != PhysicalCameraSourceStatus::Success;
    }

    void Reject(std::string_view member, PhysicalCameraSourceStatus status, std::string_view message) noexcept
    {
        if (HasFailed() == true)
        {
            return;
        }
        mError.Status = status;
        // A longer member is an unknown name from the file; the message says so.
        static_cast<void>(mError.Member.TryAssign(member));
        static_cast<void>(mError.Message.TryAssign(message));
    }

    /// Enter a section and reject members other than `settings`. An omitted section reads as empty.
    void BeginSection(std::string_view name, std::initializer_list<PhysicalCameraSetting> settings) noexcept
    {
        mSection = mBlock.Get(name);
        if (mSection.Valid() == false || HasFailed() == true)
        {
            return;
        }
        if (mSection.Object() == false)
        {
            Reject(name, PhysicalCameraSourceStatus::Malformed, "must be an object");
            return;
        }
        for (usize index = 0; index < mSection.MemberCount(); ++index)
        {
            std::string_view key;
            JsonValue value;
            if (mSection.MemberAt(index, key, value) == true && IsNamed(key, settings) == false)
            {
                rejectUnknown(name, settings, key);
                return;
            }
        }
    }

    /// Whether the current section has the setting's member.
    [[nodiscard]] bool HasMember(PhysicalCameraSetting setting) const noexcept
    {
        return mSection.Get(GetLeafName(setting)).Valid();
    }

    void ReadNumber(PhysicalCameraSetting setting, float32& inoutValue) noexcept
    {
        ReadNumber(setting, mSection.Get(GetLeafName(setting)), inoutValue);
    }

    /// Read a value whose section is the block itself, or a member found another way; absent keeps the default.
    void ReadNumber(PhysicalCameraSetting setting, JsonValue value, float32& inoutValue) noexcept
    {
        float64 number = 0.0;
        if (value.Valid() == false || HasFailed() == true)
        {
            return;
        }
        if (value.Number(number) == false)
        {
            Reject(GetPhysicalCameraSettingName(setting), PhysicalCameraSourceStatus::Malformed, "must be a number");
            return;
        }
        // An overflow narrows to infinity, which validation rejects with the accepted range.
        inoutValue = static_cast<float32>(number);
    }

    void ReadCount(PhysicalCameraSetting setting, uint32& inoutValue) noexcept
    {
        const JsonValue value = mSection.Get(GetLeafName(setting));
        float64 number = 0.0;
        if (value.Valid() == false || HasFailed() == true)
        {
            return;
        }
        // Other JSON writers may spell a whole number 5.0.
        if (value.Number(number) == false || number < 0.0 || math::Floor(number) != number)
        {
            Reject(GetPhysicalCameraSettingName(setting),
                   PhysicalCameraSourceStatus::Malformed,
                   "must be a whole number that is not negative");
            return;
        }
        constexpr float64 LARGEST = static_cast<float64>(~uint32{0});
        inoutValue = static_cast<uint32>(math::Min(number, LARGEST));
    }

    template <typename Enumeration, usize Count>
    void
    ReadChoice(PhysicalCameraSetting setting, const std::string_view (&names)[Count], Enumeration& inoutChoice) noexcept
    {
        uint8 choice = static_cast<uint8>(inoutChoice);
        readChoice(setting, {names, Count}, choice);
        inoutChoice = static_cast<Enumeration>(choice);
    }

    /// Focus distance: a number, or "infinity".
    void ReadFocusDistance(CameraLensSettings& inoutLens) noexcept
    {
        const JsonValue value = mSection.Get(GetLeafName(PhysicalCameraSetting::FocusDistance));
        std::string_view text;
        if (value.Valid() == false || value.String(text) == false)
        {
            ReadNumber(PhysicalCameraSetting::FocusDistance, value, inoutLens.FocusDistance);
            return;
        }
        if (text != FOCUS_AT_INFINITY)
        {
            Reject(GetPhysicalCameraSettingName(PhysicalCameraSetting::FocusDistance),
                   PhysicalCameraSourceStatus::InvalidValue,
                   "must be a positive number of world units or \"infinity\"");
            return;
        }
        inoutLens.IsFocusedAtInfinity = true;
        inoutLens.FocusDistance = 0.0F;
    }

private:
    void readChoice(PhysicalCameraSetting setting, std::span<const std::string_view> names, uint8& inoutChoice) noexcept
    {
        const JsonValue value = mSection.Get(GetLeafName(setting));
        if (value.Valid() == false || HasFailed() == true)
        {
            return;
        }
        std::string_view text;
        const bool isText = value.String(text);
        for (usize index = 0; isText == true && index < names.size(); ++index)
        {
            if (names[index] == text)
            {
                inoutChoice = static_cast<uint8>(index);
                return;
            }
        }
        Message message;
        Append(message, "must be one of");
        for (usize index = 0; index < names.size(); ++index)
        {
            Append(message, index == 0 ? " \"" : ", \"");
            Append(message, names[index]);
            Append(message, "\"");
        }
        Reject(GetPhysicalCameraSettingName(setting),
               isText == true ? PhysicalCameraSourceStatus::InvalidValue : PhysicalCameraSourceStatus::Malformed,
               message.GetView());
    }

    void rejectUnknown(std::string_view section,
                       std::initializer_list<PhysicalCameraSetting> settings,
                       std::string_view key) noexcept
    {
        StaticString<MAX_PHYSICAL_CAMERA_MEMBER_BYTES> member;
        static_cast<void>(member.TryAssign(section));
        static_cast<void>(member.TryAppend("."));
        static_cast<void>(member.TryAppend(key));
        Message message;
        Append(message, "is unknown; use");
        usize index = 0;
        for (const PhysicalCameraSetting setting : settings)
        {
            Append(message, index == 0 ? " " : ", ");
            Append(message, GetLeafName(setting));
            ++index;
        }
        Reject(member.GetView(), PhysicalCameraSourceStatus::Malformed, message.GetView());
    }

    JsonValue mBlock;
    JsonValue mSection;
    PhysicalCameraSourceError mError;
};

/// Reject members of the block other than its sections and `metres_per_world_unit`.
void CheckSections(JsonValue block, BlockReader& inoutReader) noexcept
{
    constexpr std::string_view SECTIONS[] =
        {"sensor", "lens", "shutter", "sensitivity", "exposure", "white_balance", "effects", "metres_per_world_unit"};
    if (block.Object() == false)
    {
        inoutReader.Reject({}, PhysicalCameraSourceStatus::Malformed, "must be an object");
        return;
    }
    for (usize index = 0; index < block.MemberCount(); ++index)
    {
        std::string_view key;
        JsonValue value;
        static_cast<void>(block.MemberAt(index, key, value));
        bool isKnown = false;
        for (const std::string_view section : SECTIONS)
        {
            isKnown = isKnown == true || section == key;
        }
        if (isKnown == false)
        {
            inoutReader.Reject(
                key,
                PhysicalCameraSourceStatus::Malformed,
                "is unknown; use sensor, lens, shutter, sensitivity, exposure, white_balance, effects or "
                "metres_per_world_unit");
            return;
        }
    }
}

void ReadFieldOfView(const CameraVerticalFov& verticalFov,
                     BlockReader& inoutReader,
                     CameraLensSettings& inoutLens) noexcept
{
    using enum PhysicalCameraSetting;
    if (inoutReader.HasMember(FocalLength) == false)
    {
        if (verticalFov.Role == VerticalFovRole::Absent)
        {
            inoutReader.Reject(GetPhysicalCameraSettingName(FocalLength),
                               PhysicalCameraSourceStatus::Malformed,
                               "is missing; add it, or give the camera a vertical_fov_degrees");
        }
        inoutLens.VerticalFov = verticalFov.Radians;
        return;
    }
    if (verticalFov.Role == VerticalFovRole::Authored)
    {
        inoutReader.Reject(GetPhysicalCameraSettingName(FocalLength),
                           PhysicalCameraSourceStatus::InvalidValue,
                           "conflicts with the camera's vertical_fov_degrees; remove one of the two");
        return;
    }
    inoutLens.Authority = CameraFieldOfViewAuthority::FocalLength;
    inoutLens.VerticalFov = 0.0F;
    inoutReader.ReadNumber(FocalLength, inoutLens.FocalLengthMillimetres);
}

void ReadShutter(BlockReader& inoutReader, CameraShutterSettings& inoutShutter) noexcept
{
    using enum PhysicalCameraSetting;
    inoutReader.BeginSection("shutter", {ExposureTime, ShutterAngle, FrameRate, ShutterOffset});
    if (inoutReader.HasMember(ShutterAngle) == true)
    {
        if (inoutReader.HasMember(ExposureTime) == true)
        {
            inoutReader.Reject(GetPhysicalCameraSettingName(ShutterAngle),
                               PhysicalCameraSourceStatus::InvalidValue,
                               "conflicts with shutter.exposure_time_seconds; remove one of the two");
            return;
        }
        inoutShutter.Authority = CameraShutterAuthority::Angle;
        inoutShutter.ExposureTimeSeconds = 0.0F;
        inoutReader.ReadNumber(ShutterAngle, inoutShutter.AngleDegrees);
    }
    inoutReader.ReadNumber(ExposureTime, inoutShutter.ExposureTimeSeconds);
    inoutReader.ReadNumber(FrameRate, inoutShutter.FrameRate);
    inoutReader.ReadNumber(ShutterOffset, inoutShutter.OffsetSeconds);
}

void ReadSettings(JsonValue block,
                  const CameraVerticalFov& verticalFov,
                  BlockReader& inoutReader,
                  PhysicalCameraSettings& outSettings) noexcept
{
    using enum PhysicalCameraSetting;
    outSettings = {};
    CheckSections(block, inoutReader);

    inoutReader.BeginSection("sensor", {SensorWidth, SensorHeight, GateFit, AnamorphicSqueeze});
    inoutReader.ReadNumber(SensorWidth, outSettings.Sensor.WidthMillimetres);
    inoutReader.ReadNumber(SensorHeight, outSettings.Sensor.HeightMillimetres);
    inoutReader.ReadChoice(GateFit, GATE_FITS, outSettings.Sensor.GateFit);
    inoutReader.ReadNumber(AnamorphicSqueeze, outSettings.Sensor.AnamorphicSqueeze);

    inoutReader.BeginSection("lens", {FocalLength, FNumber, TStop, FocusDistance, BladeCount, BladeRotation});
    ReadFieldOfView(verticalFov, inoutReader, outSettings.Lens);
    inoutReader.ReadNumber(FNumber, outSettings.Lens.FNumber);
    inoutReader.ReadNumber(TStop, outSettings.Lens.TStop);
    inoutReader.ReadFocusDistance(outSettings.Lens);
    inoutReader.ReadCount(BladeCount, outSettings.Lens.BladeCount);
    inoutReader.ReadNumber(BladeRotation, outSettings.Lens.BladeRotation);

    ReadShutter(inoutReader, outSettings.Shutter);

    inoutReader.BeginSection("sensitivity", {Iso, ExposureCompensation});
    inoutReader.ReadNumber(Iso, outSettings.Sensitivity.Iso);
    inoutReader.ReadNumber(ExposureCompensation, outSettings.Sensitivity.CompensationStops);

    inoutReader.BeginSection("exposure",
                             {ExposurePolicy,
                              ExposurePriority,
                              ManualExposureValue100,
                              MinimumFNumber,
                              MaximumFNumber,
                              MinimumExposureTime,
                              MaximumExposureTime,
                              MinimumIso,
                              MaximumIso});
    inoutReader.ReadChoice(ExposurePolicy, EXPOSURE_POLICIES, outSettings.Exposure.Policy);
    inoutReader.ReadChoice(ExposurePriority, EXPOSURE_PRIORITIES, outSettings.Exposure.Priority);
    inoutReader.ReadNumber(ManualExposureValue100, outSettings.Exposure.ManualExposureValue100);
    inoutReader.ReadNumber(MinimumFNumber, outSettings.Exposure.MinimumFNumber);
    inoutReader.ReadNumber(MaximumFNumber, outSettings.Exposure.MaximumFNumber);
    inoutReader.ReadNumber(MinimumExposureTime, outSettings.Exposure.MinimumExposureTimeSeconds);
    inoutReader.ReadNumber(MaximumExposureTime, outSettings.Exposure.MaximumExposureTimeSeconds);
    inoutReader.ReadNumber(MinimumIso, outSettings.Exposure.MinimumIso);
    inoutReader.ReadNumber(MaximumIso, outSettings.Exposure.MaximumIso);

    inoutReader.BeginSection("white_balance", {WhiteTemperature, WhiteTint});
    outSettings.WhiteBalance.IsEnabled = block.Get("white_balance").Valid();
    inoutReader.ReadNumber(WhiteTemperature, outSettings.WhiteBalance.TemperatureKelvin);
    inoutReader.ReadNumber(WhiteTint, outSettings.WhiteBalance.TintDuv);

    inoutReader.BeginSection("effects", {DepthOfField, OverrideFNumber, MotionBlur, OverrideExposureTime});
    inoutReader.ReadChoice(DepthOfField, EFFECT_POLICIES, outSettings.Effects.DepthOfField);
    inoutReader.ReadNumber(OverrideFNumber, outSettings.Effects.OverrideFNumber);
    inoutReader.ReadChoice(MotionBlur, EFFECT_POLICIES, outSettings.Effects.MotionBlur);
    inoutReader.ReadNumber(OverrideExposureTime, outSettings.Effects.OverrideExposureTimeSeconds);

    inoutReader.ReadNumber(MetresPerWorldUnit,
                           block.Get(GetPhysicalCameraSettingName(MetresPerWorldUnit)),
                           outSettings.MetresPerWorldUnit);
}

/// Writes sections and members with their separators.
class BlockWriter final
{
public:
    explicit BlockWriter(std::span<uint8> storage) noexcept : mWriter(storage)
    {
        mWriter.Raw("{");
    }

    void BeginSection(std::string_view name) noexcept
    {
        writeKey(name);
        mWriter.Raw("{");
        mIsFirst = true;
    }

    void EndSection() noexcept
    {
        mWriter.Raw("}");
        mIsFirst = false;
    }

    void WriteNumber(PhysicalCameraSetting setting, float32 value) noexcept
    {
        writeKey(GetLeafName(setting));
        mWriter.Number(GetShortestDecimal(value));
    }

    void WriteCount(PhysicalCameraSetting setting, uint32 value) noexcept
    {
        writeKey(GetLeafName(setting));
        mWriter.Integer(value);
    }

    void WriteText(PhysicalCameraSetting setting, std::string_view value) noexcept
    {
        writeKey(GetLeafName(setting));
        mWriter.String(value);
    }

    [[nodiscard]] bool TryFinish(std::string_view& outText) noexcept
    {
        mWriter.Raw("}");
        std::span<const uint8> bytes;
        if (mWriter.Finish(bytes) != ParseStatus::Ok)
        {
            return false;
        }
        outText = {reinterpret_cast<const char*>(bytes.data()), bytes.size() - 1};
        return true;
    }

private:
    void writeKey(std::string_view name) noexcept
    {
        if (mIsFirst == false)
        {
            mWriter.Raw(",");
        }
        mIsFirst = false;
        mWriter.String(name);
        mWriter.Raw(":");
    }

    JsonWriter mWriter;
    bool mIsFirst = true;
};

void WriteSensorAndLens(const PhysicalCameraSettings& settings, BlockWriter& inoutWriter) noexcept
{
    using enum PhysicalCameraSetting;
    const CameraSensorSettings& sensor = settings.Sensor;
    inoutWriter.BeginSection("sensor");
    inoutWriter.WriteNumber(SensorWidth, sensor.WidthMillimetres);
    inoutWriter.WriteNumber(SensorHeight, sensor.HeightMillimetres);
    inoutWriter.WriteText(GateFit, GATE_FITS[static_cast<usize>(sensor.GateFit)]);
    inoutWriter.WriteNumber(AnamorphicSqueeze, sensor.AnamorphicSqueeze);
    inoutWriter.EndSection();

    const CameraLensSettings& lens = settings.Lens;
    inoutWriter.BeginSection("lens");
    if (lens.Authority == CameraFieldOfViewAuthority::FocalLength)
    {
        inoutWriter.WriteNumber(FocalLength, lens.FocalLengthMillimetres);
    }
    inoutWriter.WriteNumber(FNumber, lens.FNumber);
    if (lens.TStop != 0.0F)
    {
        inoutWriter.WriteNumber(TStop, lens.TStop);
    }
    if (lens.IsFocusedAtInfinity == true)
    {
        inoutWriter.WriteText(FocusDistance, FOCUS_AT_INFINITY);
    }
    else
    {
        inoutWriter.WriteNumber(FocusDistance, lens.FocusDistance);
    }
    inoutWriter.WriteCount(BladeCount, lens.BladeCount);
    inoutWriter.WriteNumber(BladeRotation, lens.BladeRotation);
    inoutWriter.EndSection();
}

void WriteExposure(const PhysicalCameraSettings& settings, BlockWriter& inoutWriter) noexcept
{
    using enum PhysicalCameraSetting;
    const CameraShutterSettings& shutter = settings.Shutter;
    inoutWriter.BeginSection("shutter");
    if (shutter.Authority == CameraShutterAuthority::Angle)
    {
        inoutWriter.WriteNumber(ShutterAngle, shutter.AngleDegrees);
    }
    else
    {
        inoutWriter.WriteNumber(ExposureTime, shutter.ExposureTimeSeconds);
    }
    inoutWriter.WriteNumber(FrameRate, shutter.FrameRate);
    inoutWriter.WriteNumber(ShutterOffset, shutter.OffsetSeconds);
    inoutWriter.EndSection();

    inoutWriter.BeginSection("sensitivity");
    inoutWriter.WriteNumber(Iso, settings.Sensitivity.Iso);
    inoutWriter.WriteNumber(ExposureCompensation, settings.Sensitivity.CompensationStops);
    inoutWriter.EndSection();

    const CameraExposureSettings& exposure = settings.Exposure;
    inoutWriter.BeginSection("exposure");
    inoutWriter.WriteText(ExposurePolicy, EXPOSURE_POLICIES[static_cast<usize>(exposure.Policy)]);
    inoutWriter.WriteText(ExposurePriority, EXPOSURE_PRIORITIES[static_cast<usize>(exposure.Priority)]);
    if (exposure.Policy == CameraExposurePolicy::Manual)
    {
        inoutWriter.WriteNumber(ManualExposureValue100, exposure.ManualExposureValue100);
    }
    inoutWriter.WriteNumber(MinimumFNumber, exposure.MinimumFNumber);
    inoutWriter.WriteNumber(MaximumFNumber, exposure.MaximumFNumber);
    inoutWriter.WriteNumber(MinimumExposureTime, exposure.MinimumExposureTimeSeconds);
    inoutWriter.WriteNumber(MaximumExposureTime, exposure.MaximumExposureTimeSeconds);
    inoutWriter.WriteNumber(MinimumIso, exposure.MinimumIso);
    inoutWriter.WriteNumber(MaximumIso, exposure.MaximumIso);
    inoutWriter.EndSection();
}

void WriteColourAndEffects(const PhysicalCameraSettings& settings, BlockWriter& inoutWriter) noexcept
{
    using enum PhysicalCameraSetting;
    if (settings.WhiteBalance.IsEnabled == true)
    {
        inoutWriter.BeginSection("white_balance");
        inoutWriter.WriteNumber(WhiteTemperature, settings.WhiteBalance.TemperatureKelvin);
        inoutWriter.WriteNumber(WhiteTint, settings.WhiteBalance.TintDuv);
        inoutWriter.EndSection();
    }
    const CameraEffectSettings& effects = settings.Effects;
    inoutWriter.BeginSection("effects");
    inoutWriter.WriteText(DepthOfField, EFFECT_POLICIES[static_cast<usize>(effects.DepthOfField)]);
    if (effects.DepthOfField == CameraEffectPolicy::Override)
    {
        inoutWriter.WriteNumber(OverrideFNumber, effects.OverrideFNumber);
    }
    inoutWriter.WriteText(MotionBlur, EFFECT_POLICIES[static_cast<usize>(effects.MotionBlur)]);
    if (effects.MotionBlur == CameraEffectPolicy::Override)
    {
        inoutWriter.WriteNumber(OverrideExposureTime, effects.OverrideExposureTimeSeconds);
    }
    inoutWriter.EndSection();
    inoutWriter.WriteNumber(MetresPerWorldUnit, settings.MetresPerWorldUnit);
}
} // namespace

float64 GetShortestDecimal(float32 value) noexcept
{
    const float64 wide = static_cast<float64>(value);
    const float64 magnitude = math::Abs(wide);
    if (math::IsFinite(value) == false || magnitude == 0.0)
    {
        return wide;
    }
    // Decimal exponent of the leading digit; binary32 spans fewer than fifty decades either way.
    foundation::int32 exponent = 0;
    float64 leading = magnitude;
    while (leading >= DECIMAL_BASE)
    {
        leading /= DECIMAL_BASE;
        ++exponent;
    }
    while (leading < 1.0)
    {
        leading *= DECIMAL_BASE;
        --exponent;
    }
    for (uint32 digits = 1; digits <= MAX_FLOAT32_DIGITS; ++digits)
    {
        const foundation::int32 shift = static_cast<foundation::int32>(digits) - 1 - exponent;
        float64 power = 1.0;
        for (foundation::int32 step = 0; step < (shift < 0 ? -shift : shift); ++step)
        {
            power *= DECIMAL_BASE;
        }
        // Divide by the integral power: a reciprocal power of ten is not exact in binary.
        const float64 rounded =
            shift < 0 ? math::Floor(magnitude / power + 0.5) * power : math::Floor(magnitude * power + 0.5) / power;
        if (static_cast<float32>(rounded) == static_cast<float32>(magnitude))
        {
            return wide < 0.0 ? -rounded : rounded;
        }
    }
    return wide;
}

void DescribePhysicalCameraDiagnostic(const PhysicalCameraDiagnostic& diagnostic,
                                      StaticString<MAX_PHYSICAL_CAMERA_MESSAGE_BYTES>& outMessage) noexcept
{
    outMessage.Clear();
    if (diagnostic.ConflictingSetting != PhysicalCameraSetting::None)
    {
        Append(outMessage, "conflicts with ");
        Append(outMessage, GetPhysicalCameraSettingName(diagnostic.ConflictingSetting));
        Append(outMessage, "; change or remove one of the two");
        return;
    }
    const std::string_view unit = GetPhysicalCameraSettingUnit(diagnostic.Setting);
    AppendNumber(outMessage, diagnostic.Value);
    Append(outMessage, " is outside ");
    AppendNumber(outMessage, diagnostic.Minimum);
    Append(outMessage, " to ");
    AppendNumber(outMessage, diagnostic.Maximum);
    if (unit.empty() == false)
    {
        Append(outMessage, " ");
        Append(outMessage, unit);
    }
    if (diagnostic.Setting == PhysicalCameraSetting::FocusDistance)
    {
        Append(outMessage, "; focus farther away at infinity");
    }
    else if (diagnostic.Status == CameraStatus::OutOfRange)
    {
        Append(outMessage, " with the other exposure settings unchanged");
    }
}

PhysicalCameraSourceStatus ReadPhysicalCamera(JsonValue block,
                                              const CameraVerticalFov& verticalFov,
                                              PhysicalCameraSettings& outSettings,
                                              PhysicalCameraSourceError& outError) noexcept
{
    BlockReader reader(block);
    PhysicalCameraSettings settings;
    ReadSettings(block, verticalFov, reader, settings);
    PhysicalCameraDiagnostic diagnostic;
    if (reader.HasFailed() == false && ValidatePhysicalCameraSettings(settings, diagnostic) != CameraStatus::Success)
    {
        Message message;
        DescribePhysicalCameraDiagnostic(diagnostic, message);
        reader.Reject(GetPhysicalCameraSettingName(diagnostic.Setting),
                      PhysicalCameraSourceStatus::InvalidValue,
                      message.GetView());
    }
    if (reader.HasFailed() == true)
    {
        outError = reader.GetError();
        return outError.Status;
    }
    outSettings = settings;
    return PhysicalCameraSourceStatus::Success;
}

PhysicalCameraSourceStatus ParsePhysicalCamera(std::string_view text,
                                               const CameraVerticalFov& verticalFov,
                                               PhysicalCameraSettings& outSettings,
                                               PhysicalCameraSourceError& outError) noexcept
{
    const JsonLimits limits
    {
        .MaxInputBytes = MAX_PHYSICAL_CAMERA_JSON_BYTES,
        .MaxWorkspaceBytes = MAX_BLOCK_WORKSPACE_BYTES,
        .MaxDepth = MAX_BLOCK_DEPTH,
        .MaxObjectMembers = MAX_BLOCK_MEMBERS,
        .MaxArrayElements = MAX_BLOCK_VALUES,
        .MaxValues = MAX_BLOCK_VALUES,
        .MaxStringBytes = MAX_PHYSICAL_CAMERA_MEMBER_BYTES,
    };
    JsonDocument document;
    ParseError parseError;
    if (document.Read(text, parseError, limits) != ParseStatus::Ok)
    {
        outError = {};
        outError.Status = PhysicalCameraSourceStatus::Malformed;
        static_cast<void>(outError.Message.TryAssign("is not a JSON object of a physical camera"));
        return outError.Status;
    }
    return ReadPhysicalCamera(document.Root(), verticalFov, outSettings, outError);
}

float32 ComputeStoredVerticalFov(const PhysicalCameraSettings& settings) noexcept
{
    if (settings.Lens.Authority == CameraFieldOfViewAuthority::VerticalFov)
    {
        return settings.Lens.VerticalFov;
    }
    const float32 aspect =
        settings.Sensor.WidthMillimetres * settings.Sensor.AnamorphicSqueeze / settings.Sensor.HeightMillimetres;
    PhysicalCameraResolution resolution;
    PhysicalCameraDiagnostic diagnostic;
    [[maybe_unused]] const CameraStatus status = TryResolvePhysicalCamera(
        settings,
        { .Projection = CameraProjection::PerspectiveInfinite },
        { .ViewportAspect = math::Clamp(aspect, 1.0F / MAX_CAMERA_VIEWPORT_ASPECT, MAX_CAMERA_VIEWPORT_ASPECT) },
        resolution,
        diagnostic);
    LUDUS_ASSERT(status == CameraStatus::Success);
    return resolution.Lens.VerticalFov;
}

PhysicalCameraSourceStatus WritePhysicalCamera(const PhysicalCameraSettings& settings,
                                               std::span<uint8> storage,
                                               std::string_view& outText) noexcept
{
    PhysicalCameraDiagnostic diagnostic;
    if (ValidatePhysicalCameraSettings(settings, diagnostic) != CameraStatus::Success)
    {
        return PhysicalCameraSourceStatus::InvalidValue;
    }
    BlockWriter writer(storage);
    WriteSensorAndLens(settings, writer);
    WriteExposure(settings, writer);
    WriteColourAndEffects(settings, writer);
    return writer.TryFinish(outText) == true ? PhysicalCameraSourceStatus::Success
                                             : PhysicalCameraSourceStatus::CapacityExceeded;
}
} // namespace ludus::content::camera_source
