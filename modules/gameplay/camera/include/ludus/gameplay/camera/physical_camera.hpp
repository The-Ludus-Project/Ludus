#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/gameplay/camera/camera.hpp>
#include <ludus/gameplay/camera/optics.hpp>

#include <string_view>

/// @file
/// The physical camera model: one authored record of sensor, lens, shutter, sensitivity, exposure, white balance and
/// effect policies, its validation, and the derivation of the CameraLens and CameraOptics every consumer reads.
/// See docs/architecture/camera-systems.md, "Physical camera model".
///
/// A quantity with two photographic forms has one authority. The other form is derived for display and its authored
/// field must stay zero, so an edit cannot leave a stale second value behind.
namespace ludus::gameplay::camera
{
/// Smallest EV100 a camera may resolve to; equals the renderer's MIN_EXPOSURE_VALUE_100.
inline constexpr foundation::float32 MIN_CAMERA_EXPOSURE_VALUE_100 = -16.0F;
/// Largest EV100 a camera may resolve to; equals the renderer's MAX_EXPOSURE_VALUE_100.
inline constexpr foundation::float32 MAX_CAMERA_EXPOSURE_VALUE_100 = 24.0F;

/// Smallest admitted sensor width, sensor height and focal length, in millimetres.
inline constexpr foundation::float32 MIN_CAMERA_LENS_MILLIMETRES = 0.1F;
/// Largest admitted sensor width, sensor height and focal length, in millimetres.
inline constexpr foundation::float32 MAX_CAMERA_LENS_MILLIMETRES = 10000.0F;
/// Smallest admitted anamorphic desqueeze factor.
inline constexpr foundation::float32 MIN_ANAMORPHIC_SQUEEZE = 0.25F;
/// Largest admitted anamorphic desqueeze factor.
inline constexpr foundation::float32 MAX_ANAMORPHIC_SQUEEZE = 4.0F;
/// Smallest admitted f-number and T-stop.
inline constexpr foundation::float32 MIN_F_NUMBER = 0.1F;
/// Largest admitted f-number and T-stop.
inline constexpr foundation::float32 MAX_F_NUMBER = 1000.0F;
/// Smallest admitted focus distance in world units. Focus at and inside the focal length is valid.
inline constexpr foundation::float32 MIN_FOCUS_DISTANCE = 1.0e-6F;
/// Largest admitted finite focus distance in world units; focus farther away at infinity.
inline constexpr foundation::float32 MAX_FOCUS_DISTANCE = 1.0e9F;
/// Fewest blades of a polygonal aperture; zero blades mean a circle.
inline constexpr foundation::uint32 MIN_APERTURE_BLADES = 3;
/// Most blades of a polygonal aperture.
inline constexpr foundation::uint32 MAX_APERTURE_BLADES = 32;
/// Shortest admitted exposure time, in seconds.
inline constexpr foundation::float32 MIN_EXPOSURE_TIME_SECONDS = 1.0e-7F;
/// Longest admitted exposure time, in seconds.
inline constexpr foundation::float32 MAX_EXPOSURE_TIME_SECONDS = 3600.0F;
/// Smallest admitted shutter angle, in degrees.
inline constexpr foundation::float32 MIN_SHUTTER_ANGLE_DEGREES = 0.01F;
/// Shutter angle of a shutter open for the whole frame, in degrees.
inline constexpr foundation::float32 MAX_SHUTTER_ANGLE_DEGREES = 360.0F;
/// Slowest admitted capture frame rate, in frames per second.
inline constexpr foundation::float32 MIN_CAPTURE_FRAME_RATE = 0.01F;
/// Fastest admitted capture frame rate, in frames per second.
inline constexpr foundation::float32 MAX_CAPTURE_FRAME_RATE = 100000.0F;
/// Smallest admitted ISO arithmetic speed.
inline constexpr foundation::float32 MIN_ISO_SPEED = 1.0F;
/// Largest admitted ISO arithmetic speed.
inline constexpr foundation::float32 MAX_ISO_SPEED = 1.0e7F;
/// Largest admitted magnitude of exposure compensation, in stops.
inline constexpr foundation::float32 MAX_EXPOSURE_COMPENSATION_STOPS = 16.0F;
/// Lowest white-balance temperature, in kelvin.
inline constexpr foundation::float32 MIN_WHITE_TEMPERATURE_KELVIN = 1667.0F;
/// Highest white-balance temperature, in kelvin.
inline constexpr foundation::float32 MAX_WHITE_TEMPERATURE_KELVIN = 25000.0F;
/// Largest admitted magnitude of the tint offset, in CIE 1960 uv distance (Duv).
inline constexpr foundation::float32 MAX_WHITE_TINT_DUV = 0.05F;
/// Smallest admitted world unit scale, in metres per world unit.
inline constexpr foundation::float32 MIN_METRES_PER_WORLD_UNIT = 1.0e-6F;
/// Largest admitted world unit scale, in metres per world unit.
inline constexpr foundation::float32 MAX_METRES_PER_WORLD_UNIT = 1.0e6F;
/// Largest admitted viewport width divided by height, and the reciprocal of the smallest.
inline constexpr foundation::float32 MAX_CAMERA_VIEWPORT_ASPECT = 1000.0F;
/// Acceptable blur circle as a fraction of the sensor diagonal: about 0.029 mm for a 36 x 24 mm sensor.
inline constexpr foundation::float32 ACCEPTABLE_BLUR_SENSOR_FRACTION = 1.0F / 1500.0F;

/// Default sensor width: full frame, in millimetres.
inline constexpr foundation::float32 DEFAULT_SENSOR_WIDTH_MILLIMETRES = 36.0F;
/// Default sensor height: full frame, in millimetres.
inline constexpr foundation::float32 DEFAULT_SENSOR_HEIGHT_MILLIMETRES = 24.0F;
/// Default f-number.
inline constexpr foundation::float32 DEFAULT_F_NUMBER = 2.8F;
/// Default focus distance, in world units.
inline constexpr foundation::float32 DEFAULT_FOCUS_DISTANCE = 10.0F;
/// Default capture frame rate, in frames per second; the default exposure time is one frame.
inline constexpr foundation::float32 DEFAULT_CAPTURE_FRAME_RATE = 60.0F;
/// Default ISO arithmetic speed.
inline constexpr foundation::float32 DEFAULT_ISO_SPEED = 100.0F;
/// Viewport width divided by height assumed when no view supplies one.
inline constexpr foundation::float32 DEFAULT_CAMERA_VIEWPORT_ASPECT = 16.0F / 9.0F;

/// How the sensor rectangle maps to a viewport with a different aspect.
enum class CameraGateFit : foundation::uint8
{
    /// The viewport images only sensor area: the longer sensor side is cropped.
    Fill,
    /// The whole sensor is visible: the viewport shows extra image beyond one sensor side.
    Overscan,
    /// Sensor width spans the viewport width.
    Horizontal,
    /// Sensor height spans the viewport height, so the field of view ignores the viewport aspect.
    Vertical,
};

/// Which authored value decides the field of view.
enum class CameraFieldOfViewAuthority : foundation::uint8
{
    /// Simple mode: CameraLensSettings::VerticalFov; the focal length is derived from the sensor.
    VerticalFov,
    /// Physical mode: CameraLensSettings::FocalLengthMillimetres; the field of view is derived.
    FocalLength,
};

/// Which authored value decides the open shutter interval.
enum class CameraShutterAuthority : foundation::uint8
{
    /// CameraShutterSettings::ExposureTimeSeconds; the angle is derived from the frame rate.
    ExposureTime,
    /// CameraShutterSettings::AngleDegrees of the frame interval; the exposure time is derived.
    Angle,
};

/// Where the exposure value comes from.
enum class CameraExposurePolicy : foundation::uint8
{
    /// EV100 follows from aperture, shutter and ISO.
    Physical,
    /// A scene meter supplies EV100 and the camera solves its settings for it. Without a meter reading the view
    /// keeps its own exposure policy and the authored settings stay unchanged.
    Metered,
    /// EV100 is authored; aperture, shutter and ISO then shape only defocus and motion blur.
    Manual,
};

/// The setting a metered camera keeps fixed.
enum class CameraExposurePriority : foundation::uint8
{
    /// Keep the aperture: solve the exposure time, then ISO once the time saturates.
    Aperture,
    /// Keep the exposure time: solve the f-number, then ISO once the f-number saturates.
    Shutter,
    /// Keep ISO: solve the exposure time, then the f-number once the time saturates.
    Iso,
};

/// Whether a camera effect follows the exposure settings.
enum class CameraEffectPolicy : foundation::uint8
{
    /// Use the physical aperture or shutter interval.
    Physical,
    /// Resolve to a pinhole or an instantaneous shutter; exposure is unaffected.
    Off,
    /// Use the explicit override; exposure keeps the physical aperture or interval.
    Override,
};

/// Sensor gate.
struct CameraSensorSettings final
{
    /// Sensor width in millimetres, before desqueeze.
    foundation::float32 WidthMillimetres = DEFAULT_SENSOR_WIDTH_MILLIMETRES;
    /// Sensor height in millimetres.
    foundation::float32 HeightMillimetres = DEFAULT_SENSOR_HEIGHT_MILLIMETRES;
    /// Mapping from the sensor to the drawable viewport.
    CameraGateFit GateFit = CameraGateFit::Vertical;
    /// Horizontal desqueeze factor; one for a spherical lens.
    foundation::float32 AnamorphicSqueeze = 1.0F;
    /// Exact memberwise comparison.
    [[nodiscard]] friend constexpr bool operator==(const CameraSensorSettings&, const CameraSensorSettings&) = default;
};

/// Lens, focus and aperture shape.
struct CameraLensSettings final
{
    /// Selects the authored member of the VerticalFov / FocalLengthMillimetres pair.
    CameraFieldOfViewAuthority Authority = CameraFieldOfViewAuthority::VerticalFov;
    /// Simple mode: total vertical field of view in radians, in (0, pi). Zero in Physical mode.
    foundation::float32 VerticalFov = 1.0F;
    /// Physical mode: focal length in millimetres. Zero in Simple mode.
    foundation::float32 FocalLengthMillimetres = 0.0F;
    /// f-number, the focal length divided by the aperture diameter.
    foundation::float32 FNumber = DEFAULT_F_NUMBER;
    /// Transmission stop used for exposure instead of the f-number; zero when the lens is treated as lossless.
    foundation::float32 TStop = 0.0F;
    /// True to focus at infinity. FocusDistance must then be zero.
    bool IsFocusedAtInfinity = false;
    /// Distance from the eye to the plane of focus along the view axis, in world units.
    foundation::float32 FocusDistance = DEFAULT_FOCUS_DISTANCE;
    /// Zero for a circular aperture, otherwise MIN_APERTURE_BLADES..MAX_APERTURE_BLADES.
    foundation::uint32 BladeCount = 0;
    /// Finite rotation of the first blade vertex from camera +X towards +Y, in radians.
    foundation::float32 BladeRotation = 0.0F;
    /// Exact memberwise comparison.
    [[nodiscard]] friend constexpr bool operator==(const CameraLensSettings&, const CameraLensSettings&) = default;
};

/// Shutter interval.
struct CameraShutterSettings final
{
    /// Selects the authored member of the ExposureTimeSeconds / AngleDegrees pair.
    CameraShutterAuthority Authority = CameraShutterAuthority::ExposureTime;
    /// Exposure time in seconds. Zero when the angle is authored.
    foundation::float32 ExposureTimeSeconds = 1.0F / DEFAULT_CAPTURE_FRAME_RATE;
    /// Shutter angle in degrees, in (0, 360]. Zero when the exposure time is authored.
    foundation::float32 AngleDegrees = 0.0F;
    /// Capture frame rate in frames per second; converts between angle and time.
    foundation::float32 FrameRate = DEFAULT_CAPTURE_FRAME_RATE;
    /// Shutter opening relative to the frame time, in seconds.
    foundation::float32 OffsetSeconds = 0.0F;
    /// Exact memberwise comparison.
    [[nodiscard]] friend constexpr bool operator==(const CameraShutterSettings&,
                                                   const CameraShutterSettings&) = default;
};

/// Sensitivity and exposure compensation.
struct CameraSensitivitySettings final
{
    /// ISO arithmetic speed.
    foundation::float32 Iso = DEFAULT_ISO_SPEED;
    /// Exposure compensation in stops; positive brightens the image under every exposure policy.
    foundation::float32 CompensationStops = 0.0F;
    /// Exact memberwise comparison.
    [[nodiscard]] friend constexpr bool operator==(const CameraSensitivitySettings&,
                                                   const CameraSensitivitySettings&) = default;
};

/// Exposure policy and the ranges a metered camera may solve within. The default ranges are the admitted ones, so
/// a default camera's meter is never limited by lens hardware.
struct CameraExposureSettings final
{
    /// Source of EV100.
    CameraExposurePolicy Policy = CameraExposurePolicy::Metered;
    /// Setting kept fixed under the Metered policy.
    CameraExposurePriority Priority = CameraExposurePriority::Aperture;
    /// Authored EV100 of the Manual policy, before compensation. Zero under the other policies.
    foundation::float32 ManualExposureValue100 = 0.0F;
    /// Widest aperture the meter may select.
    foundation::float32 MinimumFNumber = MIN_F_NUMBER;
    /// Narrowest aperture the meter may select.
    foundation::float32 MaximumFNumber = MAX_F_NUMBER;
    /// Shortest exposure time the meter may select, in seconds.
    foundation::float32 MinimumExposureTimeSeconds = MIN_EXPOSURE_TIME_SECONDS;
    /// Longest exposure time the meter may select, in seconds.
    foundation::float32 MaximumExposureTimeSeconds = MAX_EXPOSURE_TIME_SECONDS;
    /// Lowest ISO the meter may select.
    foundation::float32 MinimumIso = MIN_ISO_SPEED;
    /// Highest ISO the meter may select.
    foundation::float32 MaximumIso = MAX_ISO_SPEED;
    /// Exact memberwise comparison.
    [[nodiscard]] friend constexpr bool operator==(const CameraExposureSettings&,
                                                   const CameraExposureSettings&) = default;
};

/// White balance: the scene white the renderer adapts to the output white.
struct CameraWhiteBalanceSettings final
{
    /// False keeps the output white, which needs no adaptation; the other members must then be zero.
    bool IsEnabled = false;
    /// Colour temperature along the Planckian locus, in kelvin.
    foundation::float32 TemperatureKelvin = 0.0F;
    /// Signed offset from the locus in CIE 1960 uv (Duv); positive is towards green, negative towards magenta.
    foundation::float32 TintDuv = 0.0F;
    /// Exact memberwise comparison.
    [[nodiscard]] friend constexpr bool operator==(const CameraWhiteBalanceSettings&,
                                                   const CameraWhiteBalanceSettings&) = default;
};

/// Artistic control over the two effects the physical settings would otherwise imply.
struct CameraEffectSettings final
{
    /// Depth of field policy.
    CameraEffectPolicy DepthOfField = CameraEffectPolicy::Off;
    /// f-number that shapes defocus under Override; zero otherwise.
    foundation::float32 OverrideFNumber = 0.0F;
    /// Motion blur policy.
    CameraEffectPolicy MotionBlur = CameraEffectPolicy::Off;
    /// Open interval of motion blur under Override, in seconds; zero otherwise.
    foundation::float32 OverrideExposureTimeSeconds = 0.0F;
    /// Exact memberwise comparison.
    [[nodiscard]] friend constexpr bool operator==(const CameraEffectSettings&, const CameraEffectSettings&) = default;
};

/// The authored physical camera. The default value is the "Game default" preset: today's default field of view, the
/// view's own metered exposure, and no defocus, motion blur or white adaptation.
struct PhysicalCameraSettings final
{
    /// Sensor gate.
    CameraSensorSettings Sensor{};
    /// Lens, focus and aperture shape.
    CameraLensSettings Lens{};
    /// Shutter interval.
    CameraShutterSettings Shutter{};
    /// Sensitivity and compensation.
    CameraSensitivitySettings Sensitivity{};
    /// Exposure policy.
    CameraExposureSettings Exposure{};
    /// White balance.
    CameraWhiteBalanceSettings WhiteBalance{};
    /// Effect policies.
    CameraEffectSettings Effects{};
    /// Metres per world unit; converts lens and sensor millimetres to scene distances.
    foundation::float32 MetresPerWorldUnit = 1.0F;
    /// Exact memberwise comparison.
    [[nodiscard]] friend constexpr bool operator==(const PhysicalCameraSettings&,
                                                   const PhysicalCameraSettings&) = default;
};

/// One authored value or resolution input, named by a diagnostic or a saturated meter.
enum class PhysicalCameraSetting : foundation::uint8
{
    /// No setting.
    None,
    /// CameraSensorSettings::WidthMillimetres.
    SensorWidth,
    /// CameraSensorSettings::HeightMillimetres.
    SensorHeight,
    /// CameraSensorSettings::GateFit.
    GateFit,
    /// CameraSensorSettings::AnamorphicSqueeze.
    AnamorphicSqueeze,
    /// CameraLensSettings::Authority.
    FieldOfViewAuthority,
    /// CameraLensSettings::VerticalFov.
    VerticalFov,
    /// CameraLensSettings::FocalLengthMillimetres.
    FocalLength,
    /// CameraLensSettings::FNumber.
    FNumber,
    /// CameraLensSettings::TStop.
    TStop,
    /// CameraLensSettings::FocusDistance.
    FocusDistance,
    /// CameraLensSettings::BladeCount.
    BladeCount,
    /// CameraLensSettings::BladeRotation.
    BladeRotation,
    /// CameraShutterSettings::Authority.
    ShutterAuthority,
    /// CameraShutterSettings::ExposureTimeSeconds.
    ExposureTime,
    /// CameraShutterSettings::AngleDegrees.
    ShutterAngle,
    /// CameraShutterSettings::FrameRate.
    FrameRate,
    /// CameraShutterSettings::OffsetSeconds.
    ShutterOffset,
    /// CameraSensitivitySettings::Iso.
    Iso,
    /// CameraSensitivitySettings::CompensationStops.
    ExposureCompensation,
    /// CameraExposureSettings::Policy.
    ExposurePolicy,
    /// CameraExposureSettings::Priority.
    ExposurePriority,
    /// CameraExposureSettings::ManualExposureValue100.
    ManualExposureValue100,
    /// CameraExposureSettings::MinimumFNumber.
    MinimumFNumber,
    /// CameraExposureSettings::MaximumFNumber.
    MaximumFNumber,
    /// CameraExposureSettings::MinimumExposureTimeSeconds.
    MinimumExposureTime,
    /// CameraExposureSettings::MaximumExposureTimeSeconds.
    MaximumExposureTime,
    /// CameraExposureSettings::MinimumIso.
    MinimumIso,
    /// CameraExposureSettings::MaximumIso.
    MaximumIso,
    /// CameraWhiteBalanceSettings::TemperatureKelvin.
    WhiteTemperature,
    /// CameraWhiteBalanceSettings::TintDuv.
    WhiteTint,
    /// CameraEffectSettings::DepthOfField.
    DepthOfField,
    /// CameraEffectSettings::OverrideFNumber.
    OverrideFNumber,
    /// CameraEffectSettings::MotionBlur.
    MotionBlur,
    /// CameraEffectSettings::OverrideExposureTimeSeconds.
    OverrideExposureTime,
    /// PhysicalCameraSettings::MetresPerWorldUnit.
    MetresPerWorldUnit,
    /// PhysicalCameraView::ViewportAspect.
    ViewportAspect,
    /// PhysicalCameraView::MeterExposureValue100.
    MeterExposureValue100,
    /// The CameraLens the field of view is written into, which must be perspective.
    Projection,
};

/// Number of PhysicalCameraSetting values.
inline constexpr foundation::usize PHYSICAL_CAMERA_SETTING_COUNT =
    static_cast<foundation::usize>(PhysicalCameraSetting::Projection) + 1;

/// Why settings were rejected, with the repair: set Setting to a value in [Minimum, Maximum].
struct PhysicalCameraDiagnostic final
{
    /// Success, InvalidInput for a bad setting, or OutOfRange for settings whose combined EV100 is not admitted.
    CameraStatus Status = CameraStatus::Success;
    /// The setting to change; None on success.
    PhysicalCameraSetting Setting = PhysicalCameraSetting::None;
    /// The authored value that Setting contradicts, or None. When present, clearing either one also repairs it.
    PhysicalCameraSetting ConflictingSetting = PhysicalCameraSetting::None;
    /// Rejected value in the setting's unit; may be nonfinite.
    foundation::float64 Value = 0.0;
    /// Smallest accepted value, given every other setting.
    foundation::float64 Minimum = 0.0;
    /// Largest accepted value, given every other setting.
    foundation::float64 Maximum = 0.0;
};

/// Stable lowercase snake_case name of a setting, matching the scene source's `physical` member names where one
/// exists. Out-of-range values return an empty view. The view refers to static storage.
[[nodiscard]] std::string_view GetPhysicalCameraSettingName(PhysicalCameraSetting setting) noexcept;
/// Unit suffix of a setting's diagnostic values, for example "mm"; empty for a dimensionless setting.
[[nodiscard]] std::string_view GetPhysicalCameraSettingUnit(PhysicalCameraSetting setting) noexcept;

/// The part of a resolution that comes from the view, not the camera.
struct PhysicalCameraView final
{
    /// Drawable viewport width divided by height.
    foundation::float32 ViewportAspect = DEFAULT_CAMERA_VIEWPORT_ASPECT;
    /// Whether MeterExposureValue100 holds a scene meter reading.
    bool HasMeterReading = false;
    /// EV100 the scene meter asks for, before exposure compensation. Read only by the Metered policy.
    foundation::float32 MeterExposureValue100 = 0.0F;
};

/// Derived values shown beside the authored ones, and the settings a metered camera selected.
struct PhysicalCameraReadout final
{
    /// Authored or derived focal length, in millimetres.
    foundation::float32 FocalLengthMillimetres = 0.0F;
    /// Authored or derived vertical field of view, in radians.
    foundation::float32 VerticalFov = 0.0F;
    /// Horizontal field of view in the viewport, in radians.
    foundation::float32 HorizontalFov = 0.0F;
    /// f-number after metering.
    foundation::float32 FNumber = 0.0F;
    /// Exposure time after metering, in seconds.
    foundation::float32 ExposureTimeSeconds = 0.0F;
    /// Shutter angle after metering, in degrees of the frame interval. Exceeds 360 for a longer exposure.
    foundation::float32 ShutterAngleDegrees = 0.0F;
    /// ISO after metering.
    foundation::float32 Iso = 0.0F;
    /// EV100 these settings expose for, after compensation. Under Manual this is the authored value instead.
    foundation::float32 ExposureValue100 = 0.0F;
    /// Physical aperture diameter in millimetres, regardless of the depth of field policy.
    foundation::float32 ApertureDiameterMillimetres = 0.0F;
    /// Acceptable blur circle on the sensor, in millimetres; see ACCEPTABLE_BLUR_SENSOR_FRACTION.
    foundation::float32 AcceptableBlurMillimetres = 0.0F;
    /// Hyperfocal distance in world units: focusing there keeps infinity acceptably sharp.
    foundation::float32 HyperfocalDistance = 0.0F;
    /// Nearest acceptably sharp distance, in world units.
    foundation::float32 NearFocusLimit = 0.0F;
    /// True when everything beyond NearFocusLimit is acceptably sharp; FarFocusLimit is then zero.
    bool IsFarFocusLimitInfinite = false;
    /// Farthest acceptably sharp distance, in world units.
    foundation::float32 FarFocusLimit = 0.0F;
    /// First setting the meter moved to the end of its allowed range, or None.
    PhysicalCameraSetting SaturatedSetting = PhysicalCameraSetting::None;
    /// Second setting that also reached its limit, or None. When set, the meter reading could not be met.
    PhysicalCameraSetting SecondSaturatedSetting = PhysicalCameraSetting::None;
    /// Stops by which the exposure misses the meter; positive is overexposed. Zero unless both settings saturated.
    foundation::float32 MeterErrorStops = 0.0F;
    /// Exact memberwise comparison.
    [[nodiscard]] friend constexpr bool operator==(const PhysicalCameraReadout&,
                                                   const PhysicalCameraReadout&) = default;
};

/// Everything resolved from one settings record.
struct PhysicalCameraResolution final
{
    /// The input lens with its vertical field of view replaced.
    CameraLens Lens{};
    /// Values for defocus, shutter, exposure and colour consumers.
    CameraOptics Optics{};
    /// Values for display and capture metadata.
    PhysicalCameraReadout Readout{};
};

/// Check every setting without resolving a view: ranges, enumerators and the one-authority rule. A Physical or Manual
/// exposure must also lie in the admitted EV100 range. No allocation or thread affinity.
/// @param settings Authored record.
/// @param outDiagnostic Replaced on every call; names the setting to change and its accepted range on failure.
/// @return Success, InvalidInput or OutOfRange, equal to outDiagnostic.Status.
[[nodiscard]] CameraStatus ValidatePhysicalCameraSettings(const PhysicalCameraSettings& settings,
                                                          PhysicalCameraDiagnostic& outDiagnostic) noexcept;

/// Derive the projection lens, optics and readout of an authored camera for one view.
///
/// The lens does not breathe: the sensor stays at the focal length, so focusing changes neither the field of view nor
/// the image scale. No allocation, state or thread affinity.
/// @param settings Authored record; validated first.
/// @param lens Supplies the perspective projection and clip planes; its VerticalFov is ignored and replaced.
/// @param view Viewport aspect and optional meter reading.
/// @param outResolution Replaced only on Success.
/// @param outDiagnostic Replaced on every call.
/// @return Success, InvalidInput or OutOfRange, equal to outDiagnostic.Status.
[[nodiscard]] CameraStatus TryResolvePhysicalCamera(const PhysicalCameraSettings& settings,
                                                    const CameraLens& lens,
                                                    const PhysicalCameraView& view,
                                                    PhysicalCameraResolution& outResolution,
                                                    PhysicalCameraDiagnostic& outDiagnostic) noexcept;

/// Switch between Simple and Physical mode without changing the image: the new authority takes the value derived from
/// the old one, clamped to its admitted range, and the old field is cleared.
/// @param settings Valid settings.
/// @param viewportAspect Aspect at which the two modes must agree.
/// @param authority New authority; the current one returns the settings unchanged.
/// @param outSettings Replaced only on Success; may alias settings.
/// @return Success, or the status TryResolvePhysicalCamera reports for the input.
[[nodiscard]] CameraStatus TrySetFieldOfViewAuthority(const PhysicalCameraSettings& settings,
                                                      foundation::float32 viewportAspect,
                                                      CameraFieldOfViewAuthority authority,
                                                      PhysicalCameraSettings& outSettings) noexcept;

/// Switch between an authored exposure time and an authored shutter angle, converting through the frame rate.
/// @param settings Valid settings.
/// @param authority New authority; the current one returns the settings unchanged.
/// @param outSettings Replaced only on Success; may alias settings.
/// @return Success; InvalidInput for invalid settings; OutOfRange when the exposure lasts longer than one frame and
/// therefore has no angle of at most 360 degrees.
[[nodiscard]] CameraStatus TrySetShutterAuthority(const PhysicalCameraSettings& settings,
                                                  CameraShutterAuthority authority,
                                                  PhysicalCameraSettings& outSettings) noexcept;

/// Check resolved optics: finite nonnegative aperture, shutter and gate, positive finite focus distance unless focused
/// at infinity, an admitted blade count and EV100, and a chromaticity with positive y. No allocation.
[[nodiscard]] CameraStatus ValidateCameraOptics(const CameraOptics& optics) noexcept;

/// Diameter of the image a point makes on the sensor, in millimetres of the gate: the cone between the point and the
/// aperture, cut by the plane of focus and projected by the non-breathing lens.
/// @param optics Valid optics; a pinhole returns zero.
/// @param distance Positive distance along the view axis, in world units.
/// @return Blur diameter in millimetres; multiply by viewport height / GateHeightMillimetres for pixels.
[[nodiscard]] foundation::float64 ComputeBlurCircleMillimetres(const CameraOptics& optics,
                                                               foundation::float64 distance) noexcept;

/// Interpolate resolved optics for a camera transition: aperture, focal length, gate and shutter in stops when both
/// ends are nonzero, focus in reciprocal distance (dioptres), EV100 and white chromaticity linearly. An aperture or
/// shutter that is zero at one end blends linearly, and a focal length and gate that only one end has come from that
/// end. Blade shape and exposure source come from `to`; the exposure value blends only when both ends expose with the
/// camera.
/// @param from Valid optics at alpha zero.
/// @param to Valid optics at alpha one.
/// @param alpha Blend position, clamped to [0, 1].
/// @return Valid optics; call RefitCameraOptics afterwards for a blended field of view.
[[nodiscard]] CameraOptics
BlendCameraOptics(const CameraOptics& from, const CameraOptics& to, foundation::float64 alpha) noexcept;

/// Match optics to a lens whose field of view changed after resolution, for example by group framing or a transition.
/// The focal length follows the new field of view at the same gate, and the aperture scales with it, which keeps the
/// f-number and therefore the exposure. Optics without a gate, and orthographic lenses, are unchanged.
/// @param lens Valid final lens.
/// @param inoutOptics Valid optics; updated in place.
void RefitCameraOptics(const CameraLens& lens, CameraOptics& inoutOptics) noexcept;

/// Interpolate two positive quantities in log2, so equal steps are equal stops.
/// @param from Positive finite value at alpha zero, returned exactly there.
/// @param to Positive finite value at alpha one, returned exactly there.
/// @param alpha Blend position in [0, 1].
[[nodiscard]] foundation::float64
InterpolateStops(foundation::float64 from, foundation::float64 to, foundation::float64 alpha) noexcept;

/// Interpolate two reciprocal distances and return the reciprocal distance: an even focus pull in dioptres that can
/// start or end at infinity, whose reciprocal is zero.
[[nodiscard]] foundation::float64 InterpolateDioptres(foundation::float64 fromReciprocal,
                                                      foundation::float64 toReciprocal,
                                                      foundation::float64 alpha) noexcept;

/// A named sensor gate.
struct CameraSensorFormat final
{
    /// Display name.
    std::string_view Name;
    /// The gate these dimensions reproduce and where they come from; manufacturers' gates differ.
    std::string_view Source;
    /// Sensor width in millimetres.
    foundation::float32 WidthMillimetres = 0.0F;
    /// Sensor height in millimetres.
    foundation::float32 HeightMillimetres = 0.0F;
};

/// A named settings record. Applying one copies Settings; later edits to the camera do not change the preset.
struct CameraPreset final
{
    /// Display name.
    std::string_view Name;
    /// One sentence on when to use it.
    std::string_view Description;
    /// Valid settings.
    PhysicalCameraSettings Settings{};
};

/// Built-in sensor formats, in display order. Static storage; the view stays valid for the program's lifetime.
[[nodiscard]] foundation::BorrowedView<const CameraSensorFormat> GetCameraSensorFormats() noexcept;
/// Built-in presets, in display order; the first is "Game default", equal to PhysicalCameraSettings{}. Static storage;
/// the view stays valid for the program's lifetime.
[[nodiscard]] foundation::BorrowedView<const CameraPreset> GetCameraPresets() noexcept;
} // namespace ludus::gameplay::camera
