#include <ludus/gameplay/camera/physical_camera.hpp>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::gameplay::camera
{
namespace math = foundation::math;
using foundation::float32;
using foundation::float64;
using foundation::StaticArray;
using foundation::uint32;
using foundation::uint8;
using foundation::usize;

namespace
{
/// Open field of view interval, in radians, that both the projection and its reciprocal represent.
constexpr float64 MIN_VERTICAL_FOV = 1.0e-6;
constexpr float64 MAX_VERTICAL_FOV = math::kPi - 1.0e-6;
/// ISO speed EV100 is defined at.
constexpr float64 REFERENCE_ISO = 100.0;
constexpr float64 MILLIMETRES_PER_METRE = 1000.0;
/// Relative field of view change below which optics already match a lens; both store binary32 values.
constexpr float64 FIELD_OF_VIEW_TOLERANCE = 1.0e-6;
/// Rounding slack when a derived value is compared with a range it was solved for, in stops.
constexpr float64 STOP_TOLERANCE = 1.0e-5;

struct SettingDescription final
{
    std::string_view Name;
    std::string_view Unit;
};

/// Indexed by PhysicalCameraSetting.
constexpr StaticArray<SettingDescription, PHYSICAL_CAMERA_SETTING_COUNT> SETTINGS{{
    {"", ""},
    {"sensor.width_mm", "mm"},
    {"sensor.height_mm", "mm"},
    {"sensor.gate_fit", ""},
    {"sensor.anamorphic_squeeze", ""},
    {"lens.field_of_view_authority", ""},
    {"vertical_fov", "rad"},
    {"lens.focal_length_mm", "mm"},
    {"lens.f_number", ""},
    {"lens.t_stop", ""},
    {"lens.focus_distance", "world units"},
    {"lens.blade_count", ""},
    {"lens.blade_rotation", "rad"},
    {"shutter.authority", ""},
    {"shutter.exposure_time_seconds", "s"},
    {"shutter.angle_degrees", "degrees"},
    {"shutter.frame_rate", "fps"},
    {"shutter.offset_seconds", "s"},
    {"sensitivity.iso", ""},
    {"sensitivity.compensation_stops", "stops"},
    {"exposure.policy", ""},
    {"exposure.priority", ""},
    {"exposure.manual_ev100", "EV100"},
    {"exposure.min_f_number", ""},
    {"exposure.max_f_number", ""},
    {"exposure.min_exposure_time_seconds", "s"},
    {"exposure.max_exposure_time_seconds", "s"},
    {"exposure.min_iso", ""},
    {"exposure.max_iso", ""},
    {"white_balance.temperature_kelvin", "K"},
    {"white_balance.tint_duv", "Duv"},
    {"effects.depth_of_field", ""},
    {"effects.override_f_number", ""},
    {"effects.motion_blur", ""},
    {"effects.override_exposure_time_seconds", "s"},
    {"metres_per_world_unit", "m"},
    {"viewport_aspect", ""},
    {"meter_ev100", "EV100"},
    {"projection", ""},
}};

[[nodiscard]] constexpr float64 Widen(float32 value) noexcept
{
    return static_cast<float64>(value);
}

[[nodiscard]] constexpr float32 Narrow(float64 value) noexcept
{
    return static_cast<float32>(value);
}

/// Inclusive limits of one setting.
struct SettingRange final
{
    float64 Minimum = 0.0;
    float64 Maximum = 0.0;
};

/// Collects the first rejected setting of one validation.
class SettingChecker final
{
public:
    explicit SettingChecker(PhysicalCameraDiagnostic& outDiagnostic) noexcept : mDiagnostic(outDiagnostic)
    {
        outDiagnostic = {};
    }

    /// Require value within range; NaN fails.
    void RequireRange(PhysicalCameraSetting setting, float32 value, const SettingRange& range) noexcept
    {
        const float64 wide = Widen(value);
        if ((wide >= range.Minimum && wide <= range.Maximum) == false)
        {
            Reject(
            {
                .Status = CameraStatus::InvalidInput,
                .Setting = setting,
                .Value = wide,
                .Minimum = range.Minimum,
                .Maximum = range.Maximum,
            });
        }
    }

    /// Require an enumerator no greater than last.
    template <typename EnumType>
    void RequireEnumerator(PhysicalCameraSetting setting, EnumType value, EnumType last) noexcept
    {
        RequireRange(setting, static_cast<float32>(static_cast<uint8>(value)), {0.0, static_cast<float64>(last)});
    }

    /// Require the unauthored half of a pair to be zero.
    void RequireUnauthored(PhysicalCameraSetting setting, float32 value, PhysicalCameraSetting authoredInstead) noexcept
    {
        if (value != 0.0F)
        {
            Reject(
            {
                .Status = CameraStatus::InvalidInput,
                .Setting = setting,
                .ConflictingSetting = authoredInstead,
                .Value = Widen(value),
            });
        }
    }

    void Reject(const PhysicalCameraDiagnostic& diagnostic) noexcept
    {
        if (mDiagnostic.Status == CameraStatus::Success)
        {
            mDiagnostic = diagnostic;
        }
    }

    [[nodiscard]] CameraStatus GetStatus() const noexcept
    {
        return mDiagnostic.Status;
    }

private:
    PhysicalCameraDiagnostic& mDiagnostic;
};

/// Aperture, exposure time and ISO that together decide an exposure.
struct ExposureTriangle final
{
    float64 FNumber = 0.0;
    float64 ExposureTimeSeconds = 0.0;
    float64 Iso = 0.0;
};

/// Ratio of the exposure stop to the f-number: T-stop / f-number of the authored lens, one when lossless.
[[nodiscard]] float64 GetTransmissionRatio(const CameraLensSettings& lens) noexcept
{
    return lens.TStop > 0.0F ? Widen(lens.TStop) / Widen(lens.FNumber) : 1.0;
}

[[nodiscard]] float64 GetExposureTimeSeconds(const CameraShutterSettings& shutter) noexcept
{
    return shutter.Authority == CameraShutterAuthority::ExposureTime
               ? Widen(shutter.ExposureTimeSeconds)
               : Widen(shutter.AngleDegrees) / Widen(MAX_SHUTTER_ANGLE_DEGREES) / Widen(shutter.FrameRate);
}

/// EV100 = log2(N_e^2 / t) - log2(S / 100), before exposure compensation.
///
/// Thanks to Sebastien Lagarde and Charles de Rousiers, "Moving Frostbite to Physically Based Rendering 3.0",
/// SIGGRAPH 2014 course notes, section 5.1, for the EV100 convention the renderer's exposure multiplier already uses,
/// and to Matt Pharr, Wenzel Jakob and Greg Humphreys, "Physically Based Rendering: From Theory to Implementation",
/// 4th edition, section 5.4.2, "Modeling Sensor Response", https://pbr-book.org/4ed/Cameras_and_Film/Film_and_Imaging:
/// exposure time and ISO fold into one imaging ratio at the sensor. Ludus applies the ratio as an EV100 value and
/// adds the T-stop term here; callers subtract the compensation.
[[nodiscard]] float64 ComputeExposureValue100(const ExposureTriangle& triangle, float64 transmissionRatio) noexcept
{
    const float64 stop = triangle.FNumber * transmissionRatio;
    return math::Log2(stop * stop / triangle.ExposureTimeSeconds) - math::Log2(triangle.Iso / REFERENCE_ISO);
}

/// A setting the meter may move, with its allowed range.
struct MeterRange final
{
    PhysicalCameraSetting Setting = PhysicalCameraSetting::None;
    float64 Minimum = 0.0;
    float64 Maximum = 0.0;
};

/// Move value to target within range and report whether the range stopped it.
[[nodiscard]] bool ClampToRange(float64 target, const MeterRange& range, float64& outValue) noexcept
{
    outValue = math::Clamp(target, range.Minimum, range.Maximum);
    return math::Abs(math::Log2(target / outValue)) > STOP_TOLERANCE;
}

/// Solve the exposure triangle for a target EV100, moving two settings in priority order.
void SolveMeteredExposure(const PhysicalCameraSettings& settings,
                          float64 targetExposureValue100,
                          float64 transmissionRatio,
                          ExposureTriangle& inoutTriangle,
                          PhysicalCameraReadout& inoutReadout) noexcept
{
    const CameraExposureSettings& exposure = settings.Exposure;
    const MeterRange apertureRange
    {
        .Setting = PhysicalCameraSetting::FNumber,
        .Minimum = Widen(exposure.MinimumFNumber),
        .Maximum = Widen(exposure.MaximumFNumber),
    };
    const MeterRange timeRange
    {
        .Setting = PhysicalCameraSetting::ExposureTime,
        .Minimum = Widen(exposure.MinimumExposureTimeSeconds),
        .Maximum = Widen(exposure.MaximumExposureTimeSeconds),
    };
    const MeterRange isoRange
    {
        .Setting = PhysicalCameraSetting::Iso,
        .Minimum = Widen(exposure.MinimumIso),
        .Maximum = Widen(exposure.MaximumIso),
    };
    // N_e^2 * 100 / (S * t) = 2^EV100, so each setting follows from the other two.
    const float64 ratio = math::Exp2(targetExposureValue100);
    const auto solveTime = [&]() noexcept {
        const float64 stop = inoutTriangle.FNumber * transmissionRatio;
        return ClampToRange(stop * stop * REFERENCE_ISO / (inoutTriangle.Iso * ratio),
                            timeRange,
                            inoutTriangle.ExposureTimeSeconds);
    };
    const auto solveAperture = [&]() noexcept {
        const float64 stop = math::Sqrt(inoutTriangle.ExposureTimeSeconds * inoutTriangle.Iso * ratio / REFERENCE_ISO);
        return ClampToRange(stop / transmissionRatio, apertureRange, inoutTriangle.FNumber);
    };
    const auto solveIso = [&]() noexcept {
        const float64 stop = inoutTriangle.FNumber * transmissionRatio;
        return ClampToRange(stop * stop * REFERENCE_ISO / (inoutTriangle.ExposureTimeSeconds * ratio),
                            isoRange,
                            inoutTriangle.Iso);
    };
    const bool isShutterPriority = exposure.Priority == CameraExposurePriority::Shutter;
    if ((isShutterPriority == true ? solveAperture() : solveTime()) == false)
    {
        return;
    }
    inoutReadout.SaturatedSetting = isShutterPriority == true ? apertureRange.Setting : timeRange.Setting;
    const bool isIsoPriority = exposure.Priority == CameraExposurePriority::Iso;
    if ((isIsoPriority == true ? solveAperture() : solveIso()) == true)
    {
        inoutReadout.SecondSaturatedSetting = isIsoPriority == true ? apertureRange.Setting : isoRange.Setting;
        inoutReadout.MeterErrorStops =
            Narrow(targetExposureValue100 - ComputeExposureValue100(inoutTriangle, transmissionRatio));
    }
}

/// Name the setting whose change brings an inadmissible EV100 back into range, with the range it accepts while every
/// other setting stays: ISO first, then exposure time, f-number and compensation.
[[nodiscard]] PhysicalCameraDiagnostic
MakeExposureDiagnostic(const PhysicalCameraSettings& settings, const ExposureTriangle& triangle, float64 value) noexcept
{
    // Stops by which the exposure must darken (positive EV change) to stay inside the admitted range.
    const float64 lowest = Widen(MIN_CAMERA_EXPOSURE_VALUE_100) - value;
    const float64 highest = Widen(MAX_CAMERA_EXPOSURE_VALUE_100) - value;
    if (settings.Exposure.Policy == CameraExposurePolicy::Manual)
    {
        const float64 manual = Widen(settings.Exposure.ManualExposureValue100);
        return
        {
            .Status = CameraStatus::OutOfRange,
            .Setting = PhysicalCameraSetting::ManualExposureValue100,
            .Value = manual,
            .Minimum = manual + lowest,
            .Maximum = manual + highest,
        };
    }
    struct Candidate final
    {
        MeterRange Range{};
        float64 Value = 0.0;
        /// Stops of the setting per EV100: ISO and time brighten the image, a larger f-number darkens it by two stops.
        float64 StopsPerExposureValue = 0.0;
        bool IsAuthored = true;
    };
    constexpr usize CANDIDATE_COUNT = 3;
    const StaticArray<Candidate, CANDIDATE_COUNT> candidates{{
        {{PhysicalCameraSetting::Iso, Widen(MIN_ISO_SPEED), Widen(MAX_ISO_SPEED)}, triangle.Iso, -1.0, true},
        {{PhysicalCameraSetting::ExposureTime, Widen(MIN_EXPOSURE_TIME_SECONDS), Widen(MAX_EXPOSURE_TIME_SECONDS)},
         triangle.ExposureTimeSeconds,
         -1.0,
         settings.Shutter.Authority == CameraShutterAuthority::ExposureTime},
        {{PhysicalCameraSetting::FNumber, Widen(MIN_F_NUMBER), Widen(MAX_F_NUMBER)},
         triangle.FNumber,
         0.5,
         settings.Lens.TStop == 0.0F},
    }};
    for (const Candidate& candidate : candidates)
    {
        const float64 first = candidate.Value * math::Exp2(lowest * candidate.StopsPerExposureValue);
        const float64 second = candidate.Value * math::Exp2(highest * candidate.StopsPerExposureValue);
        const float64 minimum = math::Max(math::Min(first, second), candidate.Range.Minimum);
        const float64 maximum = math::Min(math::Max(first, second), candidate.Range.Maximum);
        if (candidate.IsAuthored == true && minimum <= maximum)
        {
            return
            {
                .Status = CameraStatus::OutOfRange,
                .Setting = candidate.Range.Setting,
                .Value = candidate.Value,
                .Minimum = minimum,
                .Maximum = maximum,
            };
        }
    }
    const float64 compensation = Widen(settings.Sensitivity.CompensationStops);
    return
    {
        .Status = CameraStatus::OutOfRange,
        .Setting = PhysicalCameraSetting::ExposureCompensation,
        .Value = compensation,
        .Minimum = compensation - highest,
        .Maximum = compensation - lowest,
    };
}

[[nodiscard]] bool IsExposureValueAdmitted(float64 value) noexcept
{
    return value >= Widen(MIN_CAMERA_EXPOSURE_VALUE_100) && value <= Widen(MAX_CAMERA_EXPOSURE_VALUE_100);
}

void CheckLens(const CameraLensSettings& lens, SettingChecker& inoutChecker) noexcept
{
    using enum PhysicalCameraSetting;
    inoutChecker.RequireEnumerator(FieldOfViewAuthority, lens.Authority, CameraFieldOfViewAuthority::FocalLength);
    if (lens.Authority == CameraFieldOfViewAuthority::VerticalFov)
    {
        inoutChecker.RequireUnauthored(FocalLength, lens.FocalLengthMillimetres, VerticalFov);
        inoutChecker.RequireRange(VerticalFov, lens.VerticalFov, {MIN_VERTICAL_FOV, MAX_VERTICAL_FOV});
    }
    else
    {
        inoutChecker.RequireUnauthored(VerticalFov, lens.VerticalFov, FocalLength);
        inoutChecker.RequireRange(FocalLength,
                                  lens.FocalLengthMillimetres,
                                  {Widen(MIN_CAMERA_LENS_MILLIMETRES), Widen(MAX_CAMERA_LENS_MILLIMETRES)});
    }
    inoutChecker.RequireRange(FNumber, lens.FNumber, {Widen(MIN_F_NUMBER), Widen(MAX_F_NUMBER)});
    if (lens.TStop != 0.0F)
    {
        inoutChecker.RequireRange(TStop, lens.TStop, {Widen(MIN_F_NUMBER), Widen(MAX_F_NUMBER)});
    }
    if (lens.IsFocusedAtInfinity == true)
    {
        inoutChecker.RequireRange(FocusDistance, lens.FocusDistance, {0.0, 0.0});
    }
    else
    {
        inoutChecker.RequireRange(FocusDistance,
                                  lens.FocusDistance,
                                  {Widen(MIN_FOCUS_DISTANCE), Widen(MAX_FOCUS_DISTANCE)});
    }
    if (lens.BladeCount != 0 && (lens.BladeCount < MIN_APERTURE_BLADES || lens.BladeCount > MAX_APERTURE_BLADES))
    {
        inoutChecker.Reject(
        {
            .Status = CameraStatus::InvalidInput,
            .Setting = BladeCount,
            .Value = static_cast<float64>(lens.BladeCount),
            .Minimum = static_cast<float64>(MIN_APERTURE_BLADES),
            .Maximum = static_cast<float64>(MAX_APERTURE_BLADES),
        });
    }
    inoutChecker.RequireRange(BladeRotation, lens.BladeRotation, {-math::kTau, math::kTau});
}

void CheckShutter(const CameraShutterSettings& shutter, SettingChecker& inoutChecker) noexcept
{
    using enum PhysicalCameraSetting;
    inoutChecker.RequireEnumerator(ShutterAuthority, shutter.Authority, CameraShutterAuthority::Angle);
    if (shutter.Authority == CameraShutterAuthority::ExposureTime)
    {
        inoutChecker.RequireUnauthored(ShutterAngle, shutter.AngleDegrees, ExposureTime);
        inoutChecker.RequireRange(ExposureTime,
                                  shutter.ExposureTimeSeconds,
                                  {Widen(MIN_EXPOSURE_TIME_SECONDS), Widen(MAX_EXPOSURE_TIME_SECONDS)});
    }
    else
    {
        inoutChecker.RequireUnauthored(ExposureTime, shutter.ExposureTimeSeconds, ShutterAngle);
        inoutChecker.RequireRange(ShutterAngle,
                                  shutter.AngleDegrees,
                                  {Widen(MIN_SHUTTER_ANGLE_DEGREES), Widen(MAX_SHUTTER_ANGLE_DEGREES)});
    }
    inoutChecker.RequireRange(FrameRate,
                              shutter.FrameRate,
                              {Widen(MIN_CAPTURE_FRAME_RATE), Widen(MAX_CAPTURE_FRAME_RATE)});
    if (inoutChecker.GetStatus() == CameraStatus::Success && shutter.Authority == CameraShutterAuthority::Angle &&
        GetExposureTimeSeconds(shutter) < Widen(MIN_EXPOSURE_TIME_SECONDS))
    {
        inoutChecker.Reject(
        {
            .Status = CameraStatus::InvalidInput,
            .Setting = ShutterAngle,
            .Value = Widen(shutter.AngleDegrees),
            .Minimum = Widen(MIN_EXPOSURE_TIME_SECONDS) * Widen(shutter.FrameRate) * Widen(MAX_SHUTTER_ANGLE_DEGREES),
            .Maximum = Widen(MAX_SHUTTER_ANGLE_DEGREES),
        });
    }
    inoutChecker.RequireRange(ShutterOffset,
                              shutter.OffsetSeconds,
                              {-Widen(MAX_EXPOSURE_TIME_SECONDS), Widen(MAX_EXPOSURE_TIME_SECONDS)});
}

void CheckExposure(const PhysicalCameraSettings& settings, SettingChecker& inoutChecker) noexcept
{
    using enum PhysicalCameraSetting;
    const CameraExposureSettings& exposure = settings.Exposure;
    inoutChecker.RequireRange(Iso, settings.Sensitivity.Iso, {Widen(MIN_ISO_SPEED), Widen(MAX_ISO_SPEED)});
    inoutChecker.RequireRange(ExposureCompensation,
                              settings.Sensitivity.CompensationStops,
                              {-Widen(MAX_EXPOSURE_COMPENSATION_STOPS), Widen(MAX_EXPOSURE_COMPENSATION_STOPS)});
    inoutChecker.RequireEnumerator(ExposurePolicy, exposure.Policy, CameraExposurePolicy::Manual);
    inoutChecker.RequireEnumerator(ExposurePriority, exposure.Priority, CameraExposurePriority::Iso);
    if (exposure.Policy == CameraExposurePolicy::Manual)
    {
        inoutChecker.RequireRange(ManualExposureValue100,
                                  exposure.ManualExposureValue100,
                                  {Widen(MIN_CAMERA_EXPOSURE_VALUE_100), Widen(MAX_CAMERA_EXPOSURE_VALUE_100)});
    }
    else
    {
        inoutChecker.RequireUnauthored(ManualExposureValue100, exposure.ManualExposureValue100, ExposurePolicy);
    }
    // Each minimum accepts the admitted range up to its maximum, so an inverted pair names the minimum.
    inoutChecker.RequireRange(MaximumFNumber, exposure.MaximumFNumber, {Widen(MIN_F_NUMBER), Widen(MAX_F_NUMBER)});
    inoutChecker.RequireRange(MinimumFNumber,
                              exposure.MinimumFNumber,
                              {Widen(MIN_F_NUMBER), Widen(exposure.MaximumFNumber)});
    inoutChecker.RequireRange(MaximumExposureTime,
                              exposure.MaximumExposureTimeSeconds,
                              {Widen(MIN_EXPOSURE_TIME_SECONDS), Widen(MAX_EXPOSURE_TIME_SECONDS)});
    inoutChecker.RequireRange(MinimumExposureTime,
                              exposure.MinimumExposureTimeSeconds,
                              {Widen(MIN_EXPOSURE_TIME_SECONDS), Widen(exposure.MaximumExposureTimeSeconds)});
    inoutChecker.RequireRange(MaximumIso, exposure.MaximumIso, {Widen(MIN_ISO_SPEED), Widen(MAX_ISO_SPEED)});
    inoutChecker.RequireRange(MinimumIso, exposure.MinimumIso, {Widen(MIN_ISO_SPEED), Widen(exposure.MaximumIso)});
}

void CheckColourAndEffects(const PhysicalCameraSettings& settings, SettingChecker& inoutChecker) noexcept
{
    using enum PhysicalCameraSetting;
    const CameraWhiteBalanceSettings& white = settings.WhiteBalance;
    if (white.IsEnabled == true)
    {
        inoutChecker.RequireRange(WhiteTemperature,
                                  white.TemperatureKelvin,
                                  {Widen(MIN_WHITE_TEMPERATURE_KELVIN), Widen(MAX_WHITE_TEMPERATURE_KELVIN)});
        inoutChecker.RequireRange(WhiteTint, white.TintDuv, {-Widen(MAX_WHITE_TINT_DUV), Widen(MAX_WHITE_TINT_DUV)});
    }
    else
    {
        inoutChecker.RequireRange(WhiteTemperature, white.TemperatureKelvin, {0.0, 0.0});
        inoutChecker.RequireRange(WhiteTint, white.TintDuv, {0.0, 0.0});
    }
    const CameraEffectSettings& effects = settings.Effects;
    inoutChecker.RequireEnumerator(DepthOfField, effects.DepthOfField, CameraEffectPolicy::Override);
    inoutChecker.RequireEnumerator(MotionBlur, effects.MotionBlur, CameraEffectPolicy::Override);
    if (effects.DepthOfField == CameraEffectPolicy::Override)
    {
        inoutChecker.RequireRange(OverrideFNumber, effects.OverrideFNumber, {Widen(MIN_F_NUMBER), Widen(MAX_F_NUMBER)});
    }
    else
    {
        inoutChecker.RequireUnauthored(OverrideFNumber, effects.OverrideFNumber, DepthOfField);
    }
    if (effects.MotionBlur == CameraEffectPolicy::Override)
    {
        inoutChecker.RequireRange(OverrideExposureTime,
                                  effects.OverrideExposureTimeSeconds,
                                  {Widen(MIN_EXPOSURE_TIME_SECONDS), Widen(MAX_EXPOSURE_TIME_SECONDS)});
    }
    else
    {
        inoutChecker.RequireUnauthored(OverrideExposureTime, effects.OverrideExposureTimeSeconds, MotionBlur);
    }
}

/// Height of the sensor region the viewport images, in millimetres.
[[nodiscard]] float64 ComputeGateHeight(const CameraSensorSettings& sensor, float64 viewportAspect) noexcept
{
    const float64 height = Widen(sensor.HeightMillimetres);
    const float64 width = Widen(sensor.WidthMillimetres) * Widen(sensor.AnamorphicSqueeze);
    const bool isViewportWider = viewportAspect > width / height;
    const bool isWidthFitted = sensor.GateFit == CameraGateFit::Horizontal ||
                               (sensor.GateFit == CameraGateFit::Fill && isViewportWider == true) ||
                               (sensor.GateFit == CameraGateFit::Overscan && isViewportWider == false);
    return isWidthFitted == true ? width / viewportAspect : height;
}

/// f = h / (2 tan(fov / 2)).
[[nodiscard]] float64 ComputeFocalLength(float64 gateHeight, float64 verticalFov) noexcept
{
    return gateHeight * 0.5 * math::Cos(verticalFov * 0.5) / math::Sin(verticalFov * 0.5);
}

/// fov = 2 atan(h / (2 f)).
[[nodiscard]] float64 ComputeFieldOfView(float64 gateExtent, float64 focalLength) noexcept
{
    return 2.0 * math::Atan2(gateExtent, 2.0 * focalLength);
}

struct Chromaticity final
{
    float64 X = 0.0;
    float64 Y = 0.0;
};

/// CIE 1931 chromaticity of a Planckian radiator.
///
/// Piecewise cubics in reciprocal temperature. Thanks to Bongsoon Kang and co-authors, "Design of Advanced Color
/// Temperature Control System for HDTV Applications", Journal of the Korean Physical Society 41(6), 2002, to which the
/// widely reproduced coefficients are credited. The paper itself was not available for this implementation, so
/// physical_camera_tests.cpp checks the result against Planck's law and illuminant A instead.
[[nodiscard]] Chromaticity ComputePlanckianChromaticity(float64 kelvin) noexcept
{
    // Temperatures at which the published fits change segment, in kelvin.
    constexpr float64 WARM_SEGMENT_END = 2222.0;
    constexpr float64 MIDDLE_SEGMENT_END = 4000.0;
    struct Cubic final
    {
        float64 A = 0.0;
        float64 B = 0.0;
        float64 C = 0.0;
        float64 D = 0.0;

        [[nodiscard]] constexpr float64 Evaluate(float64 t) const noexcept
        {
            return ((A * t + B) * t + C) * t + D;
        }
    };
    constexpr Cubic X_BELOW_4000{-0.2661239, -0.2343589, 0.8776956, 0.179910};
    constexpr Cubic X_ABOVE_4000{-3.0258469, 2.1070379, 0.2226347, 0.240390};
    constexpr Cubic Y_BELOW_2222{-1.1063814, -1.34811020, 2.18555832, -0.20219683};
    constexpr Cubic Y_BELOW_4000{-0.9549476, -1.37418593, 2.09137015, -0.16748867};
    constexpr Cubic Y_ABOVE_4000{3.0817580, -5.87338670, 3.75112997, -0.37001483};
    constexpr float64 KILOKELVIN = 1000.0;
    const float64 reciprocal = KILOKELVIN / kelvin;
    const float64 x = (kelvin <= MIDDLE_SEGMENT_END ? X_BELOW_4000 : X_ABOVE_4000).Evaluate(reciprocal);
    const Cubic& fit = kelvin <= WARM_SEGMENT_END     ? Y_BELOW_2222
                       : kelvin <= MIDDLE_SEGMENT_END ? Y_BELOW_4000
                                                      : Y_ABOVE_4000;
    return {x, fit.Evaluate(x)};
}

/// CIE 1960 (u, v) of a CIE 1931 chromaticity, u = 4x / (12y - 2x + 3) and v = 6y / (12y - 2x + 3). The tint offset is
/// a distance in this space.
[[nodiscard]] Chromaticity ConvertToUv(const Chromaticity& xy) noexcept
{
    constexpr float64 U_SCALE = 4.0;
    constexpr float64 V_SCALE = 6.0;
    constexpr float64 DENOMINATOR_Y_SCALE = 12.0;
    constexpr float64 DENOMINATOR_OFFSET = 3.0;
    const float64 denominator = DENOMINATOR_Y_SCALE * xy.Y - 2.0 * xy.X + DENOMINATOR_OFFSET;
    return {U_SCALE * xy.X / denominator, V_SCALE * xy.Y / denominator};
}

/// The inverse of ConvertToUv, x = 3u / (2u - 8v + 4) and y = 2v / (2u - 8v + 4).
[[nodiscard]] Chromaticity ConvertFromUv(const Chromaticity& uv) noexcept
{
    constexpr float64 X_SCALE = 3.0;
    constexpr float64 DENOMINATOR_V_SCALE = 8.0;
    constexpr float64 DENOMINATOR_OFFSET = 4.0;
    const float64 denominator = 2.0 * uv.X - DENOMINATOR_V_SCALE * uv.Y + DENOMINATOR_OFFSET;
    return {X_SCALE * uv.X / denominator, 2.0 * uv.Y / denominator};
}

[[nodiscard]] CameraWhitePoint ComputeWhitePoint(const CameraWhiteBalanceSettings& white) noexcept
{
    if (white.IsEnabled == false)
    {
        return {};
    }
    // Relative step of the central difference along the locus; it stays far below the locus's curvature scale.
    constexpr float64 LOCUS_STEP = 1.0e-3;
    const float64 kelvin = Widen(white.TemperatureKelvin);
    const Chromaticity centre = ConvertToUv(ComputePlanckianChromaticity(kelvin));
    const Chromaticity warm = ConvertToUv(ComputePlanckianChromaticity(kelvin * (1.0 - LOCUS_STEP)));
    const Chromaticity cool = ConvertToUv(ComputePlanckianChromaticity(kelvin * (1.0 + LOCUS_STEP)));
    const float64 du = warm.X - cool.X;
    const float64 dv = warm.Y - cool.Y;
    const float64 length = math::Sqrt(du * du + dv * dv);
    // The locus runs towards larger u as it warms, so (-dv, du) points above it, towards green.
    const float64 scale = Widen(white.TintDuv) / length;
    const Chromaticity shifted = ConvertFromUv({centre.X - dv * scale, centre.Y + du * scale});
    return {Narrow(shifted.X), Narrow(shifted.Y)};
}

/// Acceptable focus range of the non-breathing blur circle c = D |d - d_f| / d * f / d_f.
void ComputeFocusLimits(const CameraLensSettings& lens,
                        float64 focalLength,
                        float64 worldPerMillimetre,
                        float64 acceptableBlur,
                        PhysicalCameraReadout& inoutReadout) noexcept
{
    // H = f^2 / (N c_max) in millimetres, then world units.
    const float64 hyperfocal =
        focalLength * Widen(inoutReadout.ApertureDiameterMillimetres) / acceptableBlur * worldPerMillimetre;
    inoutReadout.HyperfocalDistance = Narrow(hyperfocal);
    if (lens.IsFocusedAtInfinity == true)
    {
        // c = D f / d, so the blur is acceptable from H to infinity.
        inoutReadout.NearFocusLimit = Narrow(hyperfocal);
        inoutReadout.IsFarFocusLimitInfinite = true;
        return;
    }
    const float64 focus = Widen(lens.FocusDistance);
    const float64 ratio = focus / hyperfocal;
    inoutReadout.NearFocusLimit = Narrow(focus / (1.0 + ratio));
    inoutReadout.IsFarFocusLimitInfinite = ratio >= 1.0;
    inoutReadout.FarFocusLimit = inoutReadout.IsFarFocusLimitInfinite == true ? 0.0F : Narrow(focus / (1.0 - ratio));
}
} // namespace

std::string_view GetPhysicalCameraSettingName(PhysicalCameraSetting setting) noexcept
{
    const usize index = static_cast<usize>(setting);
    return index < SETTINGS.GetSize() ? SETTINGS[index].Name : std::string_view{};
}

std::string_view GetPhysicalCameraSettingUnit(PhysicalCameraSetting setting) noexcept
{
    const usize index = static_cast<usize>(setting);
    return index < SETTINGS.GetSize() ? SETTINGS[index].Unit : std::string_view{};
}

CameraStatus ValidatePhysicalCameraSettings(const PhysicalCameraSettings& settings,
                                            PhysicalCameraDiagnostic& outDiagnostic) noexcept
{
    using enum PhysicalCameraSetting;
    SettingChecker checker(outDiagnostic);
    const float64 smallest = Widen(MIN_CAMERA_LENS_MILLIMETRES);
    const float64 largest = Widen(MAX_CAMERA_LENS_MILLIMETRES);
    checker.RequireRange(SensorWidth, settings.Sensor.WidthMillimetres, {smallest, largest});
    checker.RequireRange(SensorHeight, settings.Sensor.HeightMillimetres, {smallest, largest});
    checker.RequireEnumerator(GateFit, settings.Sensor.GateFit, CameraGateFit::Vertical);
    checker.RequireRange(AnamorphicSqueeze,
                         settings.Sensor.AnamorphicSqueeze,
                         {Widen(MIN_ANAMORPHIC_SQUEEZE), Widen(MAX_ANAMORPHIC_SQUEEZE)});
    CheckLens(settings.Lens, checker);
    CheckShutter(settings.Shutter, checker);
    CheckExposure(settings, checker);
    CheckColourAndEffects(settings, checker);
    checker.RequireRange(MetresPerWorldUnit,
                         settings.MetresPerWorldUnit,
                         {Widen(MIN_METRES_PER_WORLD_UNIT), Widen(MAX_METRES_PER_WORLD_UNIT)});
    if (checker.GetStatus() != CameraStatus::Success || settings.Exposure.Policy == CameraExposurePolicy::Metered)
    {
        return checker.GetStatus();
    }
    const ExposureTriangle triangle
    {
        .FNumber = Widen(settings.Lens.FNumber),
        .ExposureTimeSeconds = GetExposureTimeSeconds(settings.Shutter),
        .Iso = Widen(settings.Sensitivity.Iso),
    };
    const float64 compensation = Widen(settings.Sensitivity.CompensationStops);
    const float64 uncompensated = settings.Exposure.Policy == CameraExposurePolicy::Manual
                                      ? Widen(settings.Exposure.ManualExposureValue100)
                                      : ComputeExposureValue100(triangle, GetTransmissionRatio(settings.Lens));
    const float64 value = uncompensated - compensation;
    if (IsExposureValueAdmitted(value) == false)
    {
        checker.Reject(MakeExposureDiagnostic(settings, triangle, value));
    }
    return checker.GetStatus();
}

CameraStatus TryResolvePhysicalCamera(const PhysicalCameraSettings& settings,
                                      const CameraLens& lens,
                                      const PhysicalCameraView& view,
                                      PhysicalCameraResolution& outResolution,
                                      PhysicalCameraDiagnostic& outDiagnostic) noexcept
{
    if (ValidatePhysicalCameraSettings(settings, outDiagnostic) != CameraStatus::Success)
    {
        return outDiagnostic.Status;
    }
    SettingChecker checker(outDiagnostic);
    // Accept the two perspective policies; an orthographic lens has no aperture or focal length.
    checker.RequireEnumerator(PhysicalCameraSetting::Projection,
                              lens.Projection,
                              CameraProjection::PerspectiveInfinite);
    checker.RequireRange(PhysicalCameraSetting::ViewportAspect,
                         view.ViewportAspect,
                         {1.0 / Widen(MAX_CAMERA_VIEWPORT_ASPECT), Widen(MAX_CAMERA_VIEWPORT_ASPECT)});
    const bool isMetered = settings.Exposure.Policy == CameraExposurePolicy::Metered && view.HasMeterReading == true;
    if (isMetered == true)
    {
        checker.RequireRange(PhysicalCameraSetting::MeterExposureValue100,
                             view.MeterExposureValue100,
                             {Widen(MIN_CAMERA_EXPOSURE_VALUE_100), Widen(MAX_CAMERA_EXPOSURE_VALUE_100)});
    }
    if (checker.GetStatus() != CameraStatus::Success)
    {
        return checker.GetStatus();
    }

    PhysicalCameraResolution result;
    result.Lens = lens;
    CameraOptics& optics = result.Optics;
    PhysicalCameraReadout& readout = result.Readout;

    const float64 aspect = Widen(view.ViewportAspect);
    const float64 gateHeight = ComputeGateHeight(settings.Sensor, aspect);
    const bool isPhysicalMode = settings.Lens.Authority == CameraFieldOfViewAuthority::FocalLength;
    const float64 verticalFov = isPhysicalMode == true
                                    ? ComputeFieldOfView(gateHeight, Widen(settings.Lens.FocalLengthMillimetres))
                                    : Widen(settings.Lens.VerticalFov);
    if (verticalFov < MIN_VERTICAL_FOV || verticalFov > MAX_VERTICAL_FOV)
    {
        // Only an extreme gate fit reaches this: the fitted gate is far larger or smaller than the lens.
        checker.Reject(
        {
            .Status = CameraStatus::OutOfRange,
            .Setting = PhysicalCameraSetting::FocalLength,
            .Value = Widen(settings.Lens.FocalLengthMillimetres),
            .Minimum = ComputeFocalLength(gateHeight, MAX_VERTICAL_FOV),
            .Maximum = ComputeFocalLength(gateHeight, MIN_VERTICAL_FOV),
        });
        return checker.GetStatus();
    }
    const float64 focalLength = isPhysicalMode == true ? Widen(settings.Lens.FocalLengthMillimetres)
                                                       : ComputeFocalLength(gateHeight, verticalFov);
    result.Lens.VerticalFov = Narrow(verticalFov);
    readout.FocalLengthMillimetres = Narrow(focalLength);
    readout.VerticalFov = Narrow(verticalFov);
    readout.HorizontalFov = Narrow(ComputeFieldOfView(gateHeight * aspect, focalLength));

    ExposureTriangle triangle
    {
        .FNumber = Widen(settings.Lens.FNumber),
        .ExposureTimeSeconds = GetExposureTimeSeconds(settings.Shutter),
        .Iso = Widen(settings.Sensitivity.Iso),
    };
    const float64 transmissionRatio = GetTransmissionRatio(settings.Lens);
    const float64 compensation = Widen(settings.Sensitivity.CompensationStops);
    if (isMetered == true)
    {
        // Compensation asks the camera to over- or underexpose the reading, so the settings aim beside it. The aim
        // stays inside the admitted range, where the renderer's exposure multiplier is defined.
        const float64 target = math::Clamp(Widen(view.MeterExposureValue100) - compensation,
                                           Widen(MIN_CAMERA_EXPOSURE_VALUE_100),
                                           Widen(MAX_CAMERA_EXPOSURE_VALUE_100));
        SolveMeteredExposure(settings, target, transmissionRatio, triangle, readout);
        // A met reading passes through unchanged; only a saturated camera departs from it.
        optics.ExposureValue100 = Narrow(target - Widen(readout.MeterErrorStops));
        optics.ExposureSource = CameraExposureSource::Camera;
    }
    else if (settings.Exposure.Policy == CameraExposurePolicy::Manual)
    {
        optics.ExposureValue100 = Narrow(Widen(settings.Exposure.ManualExposureValue100) - compensation);
        optics.ExposureSource = CameraExposureSource::Camera;
    }
    else
    {
        optics.ExposureValue100 = Narrow(ComputeExposureValue100(triangle, transmissionRatio) - compensation);
        optics.ExposureSource = settings.Exposure.Policy == CameraExposurePolicy::Physical
                                    ? CameraExposureSource::Camera
                                    : CameraExposureSource::View;
    }
    if (optics.ExposureSource == CameraExposureSource::Camera)
    {
        optics.ExposureValue100 =
            math::Clamp(optics.ExposureValue100, MIN_CAMERA_EXPOSURE_VALUE_100, MAX_CAMERA_EXPOSURE_VALUE_100);
    }
    readout.ExposureValue100 = optics.ExposureValue100;
    readout.FNumber = Narrow(triangle.FNumber);
    readout.ExposureTimeSeconds = Narrow(triangle.ExposureTimeSeconds);
    readout.ShutterAngleDegrees =
        Narrow(triangle.ExposureTimeSeconds * Widen(settings.Shutter.FrameRate) * Widen(MAX_SHUTTER_ANGLE_DEGREES));
    readout.Iso = Narrow(triangle.Iso);

    // Thanks to Matt Pharr, Wenzel Jakob and Greg Humphreys, "Physically Based Rendering: From Theory to
    // Implementation", 4th edition, section 5.2.3, "The Thin Lens Model and Depth of Field",
    // https://pbr-book.org/4ed/Cameras_and_Film/Projective_Camera_Models#TheThinLensModelandDepthofField:
    // the aperture diameter D = f / N and the focus distance fully describe their lens rays. Ludus keeps their
    // non-breathing camera, whose field of view ignores the focus distance, so focus at and inside f stays valid.
    const float64 worldPerMillimetre = 1.0 / (MILLIMETRES_PER_METRE * Widen(settings.MetresPerWorldUnit));
    readout.ApertureDiameterMillimetres = Narrow(focalLength / triangle.FNumber);
    const float64 width = Widen(settings.Sensor.WidthMillimetres) * Widen(settings.Sensor.AnamorphicSqueeze);
    const float64 height = Widen(settings.Sensor.HeightMillimetres);
    const float64 acceptableBlur = math::Sqrt(width * width + height * height) * Widen(ACCEPTABLE_BLUR_SENSOR_FRACTION);
    readout.AcceptableBlurMillimetres = Narrow(acceptableBlur);
    ComputeFocusLimits(settings.Lens, focalLength, worldPerMillimetre, acceptableBlur, readout);

    if (settings.Effects.DepthOfField != CameraEffectPolicy::Off)
    {
        const float64 defocusFNumber = settings.Effects.DepthOfField == CameraEffectPolicy::Override
                                           ? Widen(settings.Effects.OverrideFNumber)
                                           : triangle.FNumber;
        optics.ApertureDiameter = Narrow(focalLength / defocusFNumber * worldPerMillimetre);
    }
    optics.IsFocusedAtInfinity = settings.Lens.IsFocusedAtInfinity;
    optics.FocusDistance = settings.Lens.IsFocusedAtInfinity == true ? 1.0F : settings.Lens.FocusDistance;
    optics.ApertureBladeCount = settings.Lens.BladeCount;
    optics.ApertureBladeRotation = settings.Lens.BladeRotation;
    if (settings.Effects.MotionBlur != CameraEffectPolicy::Off)
    {
        optics.ShutterSeconds = settings.Effects.MotionBlur == CameraEffectPolicy::Override
                                    ? settings.Effects.OverrideExposureTimeSeconds
                                    : readout.ExposureTimeSeconds;
        optics.ShutterOffsetSeconds = settings.Shutter.OffsetSeconds;
    }
    optics.WhitePoint = ComputeWhitePoint(settings.WhiteBalance);
    optics.FocalLengthMillimetres = Narrow(focalLength);
    optics.GateWidthMillimetres = Narrow(gateHeight * aspect);
    optics.GateHeightMillimetres = Narrow(gateHeight);
    outResolution = result;
    return CameraStatus::Success;
}

CameraStatus TrySetFieldOfViewAuthority(const PhysicalCameraSettings& settings,
                                        float32 viewportAspect,
                                        CameraFieldOfViewAuthority authority,
                                        PhysicalCameraSettings& outSettings) noexcept
{
    PhysicalCameraResolution resolution;
    PhysicalCameraDiagnostic diagnostic;
    const CameraStatus status = TryResolvePhysicalCamera(settings,
                                                         { .Projection = CameraProjection::PerspectiveInfinite },
                                                         { .ViewportAspect = viewportAspect },
                                                         resolution,
                                                         diagnostic);
    if (status != CameraStatus::Success)
    {
        return status;
    }
    PhysicalCameraSettings result = settings;
    if (authority != settings.Lens.Authority)
    {
        const bool isPhysicalMode = authority == CameraFieldOfViewAuthority::FocalLength;
        result.Lens.Authority = authority;
        result.Lens.VerticalFov = isPhysicalMode == true ? 0.0F : resolution.Readout.VerticalFov;
        result.Lens.FocalLengthMillimetres = isPhysicalMode == true
                                                 ? math::Clamp(resolution.Readout.FocalLengthMillimetres,
                                                               MIN_CAMERA_LENS_MILLIMETRES,
                                                               MAX_CAMERA_LENS_MILLIMETRES)
                                                 : 0.0F;
    }
    outSettings = result;
    return CameraStatus::Success;
}

CameraStatus TrySetShutterAuthority(const PhysicalCameraSettings& settings,
                                    CameraShutterAuthority authority,
                                    PhysicalCameraSettings& outSettings) noexcept
{
    PhysicalCameraDiagnostic diagnostic;
    const CameraStatus status = ValidatePhysicalCameraSettings(settings, diagnostic);
    if (status != CameraStatus::Success)
    {
        return status;
    }
    PhysicalCameraSettings result = settings;
    if (authority != settings.Shutter.Authority)
    {
        const float64 seconds = GetExposureTimeSeconds(settings.Shutter);
        const float64 degrees = seconds * Widen(settings.Shutter.FrameRate) * Widen(MAX_SHUTTER_ANGLE_DEGREES);
        result.Shutter.Authority = authority;
        result.Shutter.ExposureTimeSeconds = authority == CameraShutterAuthority::Angle ? 0.0F : Narrow(seconds);
        result.Shutter.AngleDegrees = authority == CameraShutterAuthority::Angle ? Narrow(degrees) : 0.0F;
        if (ValidatePhysicalCameraSettings(result, diagnostic) != CameraStatus::Success)
        {
            return CameraStatus::OutOfRange;
        }
    }
    outSettings = result;
    return CameraStatus::Success;
}

CameraStatus ValidateCameraOptics(const CameraOptics& optics) noexcept
{
    const auto isNonnegative = [](float32 value) noexcept { return math::IsFinite(value) == true && value >= 0.0F; };
    const bool isValid =
        isNonnegative(optics.ApertureDiameter) == true &&
        (optics.IsFocusedAtInfinity == true ||
         (math::IsFinite(optics.FocusDistance) == true && optics.FocusDistance > 0.0F)) &&
        (optics.ApertureBladeCount == 0 ||
         (optics.ApertureBladeCount >= MIN_APERTURE_BLADES && optics.ApertureBladeCount <= MAX_APERTURE_BLADES)) &&
        math::IsFinite(optics.ApertureBladeRotation) == true && isNonnegative(optics.ShutterSeconds) == true &&
        math::IsFinite(optics.ShutterOffsetSeconds) == true &&
        static_cast<uint8>(optics.ExposureSource) <= static_cast<uint8>(CameraExposureSource::Camera) &&
        math::IsFinite(optics.ExposureValue100) == true &&
        (optics.ExposureSource == CameraExposureSource::View ||
         IsExposureValueAdmitted(Widen(optics.ExposureValue100)) == true) &&
        isNonnegative(optics.WhitePoint.X) == true && math::IsFinite(optics.WhitePoint.Y) == true &&
        optics.WhitePoint.Y > 0.0F && isNonnegative(optics.FocalLengthMillimetres) == true &&
        isNonnegative(optics.GateWidthMillimetres) == true && isNonnegative(optics.GateHeightMillimetres) == true;
    return isValid == true ? CameraStatus::Success : CameraStatus::InvalidInput;
}

float64 ComputeBlurCircleMillimetres(const CameraOptics& optics, float64 distance) noexcept
{
    const float64 focal = Widen(optics.FocalLengthMillimetres);
    const float64 aperture = Widen(optics.ApertureDiameter);
    if (optics.IsFocusedAtInfinity == true)
    {
        return aperture * focal / distance;
    }
    const float64 focus = Widen(optics.FocusDistance);
    return aperture * math::Abs(distance - focus) / distance * focal / focus;
}

float64 InterpolateStops(float64 from, float64 to, float64 alpha) noexcept
{
    if (alpha <= 0.0 || from == to)
    {
        return from;
    }
    return alpha >= 1.0 ? to : math::Exp2(math::Lerp(math::Log2(from), math::Log2(to), alpha));
}

float64 InterpolateDioptres(float64 fromReciprocal, float64 toReciprocal, float64 alpha) noexcept
{
    if (alpha <= 0.0)
    {
        return fromReciprocal;
    }
    return alpha >= 1.0 ? toReciprocal : math::Lerp(fromReciprocal, toReciprocal, alpha);
}

CameraOptics BlendCameraOptics(const CameraOptics& from, const CameraOptics& to, float64 alpha) noexcept
{
    if (alpha <= 0.0 || from == to)
    {
        return from;
    }
    if (alpha >= 1.0)
    {
        return to;
    }
    // Stops have no zero, so a blend that starts or ends at a pinhole or an instantaneous shutter is linear.
    const auto blendExtent = [alpha](float32 first, float32 second) noexcept {
        return Narrow(first > 0.0F && second > 0.0F ? InterpolateStops(Widen(first), Widen(second), alpha)
                                                    : math::Lerp(Widen(first), Widen(second), alpha));
    };
    const auto getReciprocalFocus = [](const CameraOptics& optics) noexcept {
        return optics.IsFocusedAtInfinity == true ? 0.0 : 1.0 / Widen(optics.FocusDistance);
    };
    CameraOptics result = to;
    // Equal steps in log2 of the gate and the focal length are equal steps in log projection scale, which is how the
    // director blends the lens, so the aperture, focal length and field of view agree on one f-number throughout.
    if (from.FocalLengthMillimetres > 0.0F && to.FocalLengthMillimetres > 0.0F)
    {
        result.FocalLengthMillimetres = blendExtent(from.FocalLengthMillimetres, to.FocalLengthMillimetres);
        result.GateWidthMillimetres = blendExtent(from.GateWidthMillimetres, to.GateWidthMillimetres);
        result.GateHeightMillimetres = blendExtent(from.GateHeightMillimetres, to.GateHeightMillimetres);
    }
    else if (from.FocalLengthMillimetres > 0.0F)
    {
        // Only the outgoing aperture has a focal length to be measured against.
        result.FocalLengthMillimetres = from.FocalLengthMillimetres;
        result.GateWidthMillimetres = from.GateWidthMillimetres;
        result.GateHeightMillimetres = from.GateHeightMillimetres;
    }
    result.ApertureDiameter = blendExtent(from.ApertureDiameter, to.ApertureDiameter);
    // A pinhole's focus distance has no meaning, so defocus fades in or out at the other end's focus.
    if (from.ApertureDiameter > 0.0F && to.ApertureDiameter > 0.0F)
    {
        const float64 reciprocal = InterpolateDioptres(getReciprocalFocus(from), getReciprocalFocus(to), alpha);
        result.IsFocusedAtInfinity = reciprocal <= 1.0 / Widen(MAX_FOCUS_DISTANCE);
        result.FocusDistance = result.IsFocusedAtInfinity == true ? 1.0F : Narrow(1.0 / reciprocal);
    }
    else if (from.ApertureDiameter > 0.0F)
    {
        result.IsFocusedAtInfinity = from.IsFocusedAtInfinity;
        result.FocusDistance = from.FocusDistance;
        result.ApertureBladeCount = from.ApertureBladeCount;
        result.ApertureBladeRotation = from.ApertureBladeRotation;
    }
    result.ShutterSeconds = blendExtent(from.ShutterSeconds, to.ShutterSeconds);
    result.ShutterOffsetSeconds =
        Narrow(math::Lerp(Widen(from.ShutterOffsetSeconds), Widen(to.ShutterOffsetSeconds), alpha));
    if (from.ExposureSource == CameraExposureSource::Camera && to.ExposureSource == CameraExposureSource::Camera)
    {
        result.ExposureValue100 = Narrow(math::Lerp(Widen(from.ExposureValue100), Widen(to.ExposureValue100), alpha));
    }
    result.WhitePoint.X = Narrow(math::Lerp(Widen(from.WhitePoint.X), Widen(to.WhitePoint.X), alpha));
    result.WhitePoint.Y = Narrow(math::Lerp(Widen(from.WhitePoint.Y), Widen(to.WhitePoint.Y), alpha));
    return result;
}

void RefitCameraOptics(const CameraLens& lens, CameraOptics& inoutOptics) noexcept
{
    const float64 focal = Widen(inoutOptics.FocalLengthMillimetres);
    const float64 gateHeight = Widen(inoutOptics.GateHeightMillimetres);
    if (lens.Projection == CameraProjection::OrthographicFinite || focal <= 0.0 || gateHeight <= 0.0 ||
        math::Abs(ComputeFieldOfView(gateHeight, focal) / Widen(lens.VerticalFov) - 1.0) <= FIELD_OF_VIEW_TOLERANCE)
    {
        return;
    }
    const float64 refitted = ComputeFocalLength(gateHeight, Widen(lens.VerticalFov));
    inoutOptics.ApertureDiameter = Narrow(Widen(inoutOptics.ApertureDiameter) * refitted / focal);
    inoutOptics.FocalLengthMillimetres = Narrow(refitted);
}
} // namespace ludus::gameplay::camera
