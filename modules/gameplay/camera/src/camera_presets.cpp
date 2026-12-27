#include <ludus/gameplay/camera/physical_camera.hpp>

#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::gameplay::camera
{
using foundation::float32;
using foundation::StaticArray;
using foundation::usize;

namespace
{
constexpr usize SENSOR_FORMAT_COUNT = 3;
constexpr CameraSensorFormat FULL_FRAME
{
    .Name = "Full frame",
    .Source = "Nominal 36 x 24 mm still frame of 135 film (ISO 1007)",
    .WidthMillimetres = DEFAULT_SENSOR_WIDTH_MILLIMETRES,
    .HeightMillimetres = DEFAULT_SENSOR_HEIGHT_MILLIMETRES,
};
constexpr CameraSensorFormat SUPER_35
{
    .Name = "Super 35",
    .Source = "4-perforation full-aperture film gate, 0.980 x 0.735 in; digital Super 35 sensors differ",
    .WidthMillimetres = 24.89F,  // ludus-style: magic-number named by this record
    .HeightMillimetres = 18.66F, // ludus-style: magic-number named by this record
};
constexpr CameraSensorFormat MICRO_FOUR_THIRDS
{
    .Name = "Micro Four Thirds",
    .Source = "Nominal 17.3 x 13 mm imaging area of the Four Thirds system",
    .WidthMillimetres = 17.3F,  // ludus-style: magic-number named by this record
    .HeightMillimetres = 13.0F, // ludus-style: magic-number named by this record
};
constexpr StaticArray<CameraSensorFormat, SENSOR_FORMAT_COUNT> SENSOR_FORMATS{{
    FULL_FRAME,
    SUPER_35,
    MICRO_FOUR_THIRDS,
}};

[[nodiscard]] constexpr CameraSensorSettings MakeSensor(const CameraSensorFormat& format, CameraGateFit fit) noexcept
{
    return
    {
        .WidthMillimetres = format.WidthMillimetres,
        .HeightMillimetres = format.HeightMillimetres,
        .GateFit = fit,
    };
}

/// Ranges of a typical still camera and fast prime lens, within which its meter solves.
constexpr float32 STILLS_MINIMUM_F_NUMBER = 1.4F;
constexpr float32 STILLS_MAXIMUM_F_NUMBER = 22.0F;
constexpr float32 STILLS_FASTEST_SECONDS = 1.0F / 8000.0F;
constexpr float32 STILLS_SLOWEST_SECONDS = 30.0F;
constexpr float32 STILLS_MAXIMUM_ISO = 102400.0F;
constexpr float32 STILLS_FOCAL_LENGTH_MILLIMETRES = 50.0F;
constexpr float32 STILLS_F_NUMBER = 2.8F;
constexpr float32 STILLS_EXPOSURE_SECONDS = 1.0F / 125.0F;
constexpr float32 STILLS_FOCUS_DISTANCE = 5.0F;
constexpr foundation::uint32 STILLS_BLADE_COUNT = 9;

constexpr float32 CINEMA_FRAME_RATE = 24.0F;
constexpr float32 CINEMA_SHUTTER_ANGLE_DEGREES = 180.0F;
constexpr float32 CINEMA_FOCAL_LENGTH_MILLIMETRES = 35.0F;
constexpr float32 CINEMA_F_NUMBER = 2.8F;
constexpr float32 CINEMA_MINIMUM_F_NUMBER = 1.4F;
constexpr float32 CINEMA_MAXIMUM_F_NUMBER = 22.0F;
constexpr float32 CINEMA_FOCUS_DISTANCE = 5.0F;
constexpr float32 CINEMA_ISO = 800.0F;
constexpr float32 CINEMA_MINIMUM_ISO = 100.0F;
constexpr float32 CINEMA_MAXIMUM_ISO = 12800.0F;
constexpr foundation::uint32 CINEMA_BLADE_COUNT = 11;

[[nodiscard]] constexpr PhysicalCameraSettings MakeCinema() noexcept
{
    PhysicalCameraSettings settings;
    settings.Sensor = MakeSensor(SUPER_35, CameraGateFit::Fill);
    settings.Lens.Authority = CameraFieldOfViewAuthority::FocalLength;
    settings.Lens.VerticalFov = 0.0F;
    settings.Lens.FocalLengthMillimetres = CINEMA_FOCAL_LENGTH_MILLIMETRES;
    settings.Lens.FNumber = CINEMA_F_NUMBER;
    settings.Lens.FocusDistance = CINEMA_FOCUS_DISTANCE;
    settings.Lens.BladeCount = CINEMA_BLADE_COUNT;
    settings.Shutter.Authority = CameraShutterAuthority::Angle;
    settings.Shutter.ExposureTimeSeconds = 0.0F;
    settings.Shutter.AngleDegrees = CINEMA_SHUTTER_ANGLE_DEGREES;
    settings.Shutter.FrameRate = CINEMA_FRAME_RATE;
    settings.Sensitivity.Iso = CINEMA_ISO;
    settings.Exposure.Priority = CameraExposurePriority::Shutter;
    settings.Exposure.MinimumFNumber = CINEMA_MINIMUM_F_NUMBER;
    settings.Exposure.MaximumFNumber = CINEMA_MAXIMUM_F_NUMBER;
    settings.Exposure.MinimumIso = CINEMA_MINIMUM_ISO;
    settings.Exposure.MaximumIso = CINEMA_MAXIMUM_ISO;
    settings.Effects.DepthOfField = CameraEffectPolicy::Physical;
    settings.Effects.MotionBlur = CameraEffectPolicy::Physical;
    return settings;
}

[[nodiscard]] constexpr PhysicalCameraSettings MakeStills() noexcept
{
    PhysicalCameraSettings settings;
    settings.Sensor = MakeSensor(FULL_FRAME, CameraGateFit::Fill);
    settings.Lens.Authority = CameraFieldOfViewAuthority::FocalLength;
    settings.Lens.VerticalFov = 0.0F;
    settings.Lens.FocalLengthMillimetres = STILLS_FOCAL_LENGTH_MILLIMETRES;
    settings.Lens.FNumber = STILLS_F_NUMBER;
    settings.Lens.FocusDistance = STILLS_FOCUS_DISTANCE;
    settings.Lens.BladeCount = STILLS_BLADE_COUNT;
    settings.Shutter.ExposureTimeSeconds = STILLS_EXPOSURE_SECONDS;
    settings.Exposure.Priority = CameraExposurePriority::Aperture;
    settings.Exposure.MinimumFNumber = STILLS_MINIMUM_F_NUMBER;
    settings.Exposure.MaximumFNumber = STILLS_MAXIMUM_F_NUMBER;
    settings.Exposure.MinimumExposureTimeSeconds = STILLS_FASTEST_SECONDS;
    settings.Exposure.MaximumExposureTimeSeconds = STILLS_SLOWEST_SECONDS;
    settings.Exposure.MinimumIso = DEFAULT_ISO_SPEED;
    settings.Exposure.MaximumIso = STILLS_MAXIMUM_ISO;
    settings.Effects.DepthOfField = CameraEffectPolicy::Physical;
    settings.Effects.MotionBlur = CameraEffectPolicy::Physical;
    return settings;
}

constexpr usize PRESET_COUNT = 3;
constexpr StaticArray<CameraPreset, PRESET_COUNT> PRESETS{{
    {
        .Name = "Game default",
        .Description = "Vertical field of view, the view's own metered exposure, no depth of field or motion blur.",
        .Settings = {},
    },
    {
        .Name = "Cinema, Super 35, 24 fps, 180\u00B0",
        .Description = "A 35 mm lens with a film shutter; the meter moves the aperture, then ISO.",
        .Settings = MakeCinema(),
    },
    {
        .Name = "Stills, full frame, aperture priority",
        .Description = "A 50 mm lens at f/2.8; the meter moves the exposure time, then ISO.",
        .Settings = MakeStills(),
    },
}};
} // namespace

foundation::BorrowedView<const CameraSensorFormat> GetCameraSensorFormats() noexcept
{
    return {SENSOR_FORMATS.GetData(), SENSOR_FORMATS.GetSize()};
}

foundation::BorrowedView<const CameraPreset> GetCameraPresets() noexcept
{
    return {PRESETS.GetData(), PRESETS.GetSize()};
}
} // namespace ludus::gameplay::camera
