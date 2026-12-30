#include "internal/world_camera.h"

#include "internal/editor_camera_controller.h"

#include <ludus/content/camera_source/physical_camera_source.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/strings/static_string.hpp>

#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QStringList>

#include <string_view>

namespace ludus::editor
{
namespace
{
namespace camera = gameplay::camera;
namespace camera_source = content::camera_source;
namespace math = foundation::math;
using foundation::float32;
using foundation::float64;
using foundation::usize;

/// Relative difference at which two vertical fields of view show the same image; covers float32 round trips.
constexpr float32 MATCHING_FOV_TOLERANCE = 1.0e-5F;
constexpr camera::CameraLens PERSPECTIVE_LENS{ .Projection = camera::CameraProjection::PerspectiveInfinite };

QString ToText(std::string_view text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}
QString GetPhysicalMember()
{
    return ToText(camera_source::PHYSICAL_CAMERA_MEMBER);
}
QString DescribeRejection(std::string_view member, std::string_view message)
{
    return member.empty() == true ? ToText(message) : QStringLiteral("%1: %2").arg(ToText(member), ToText(message));
}
bool AreFovsEqual(float32 first, float32 second) noexcept
{
    return math::Abs(first - second) <= MATCHING_FOV_TOLERANCE * second;
}
QJsonValue ToJson(float32 value)
{
    return camera_source::GetShortestDecimal(value);
}
/// The shortest decimal of the angle, so a limit stored as binary32 radians reads as 1°, not 0.99999998°.
float64 ToDegrees(float64 radians) noexcept
{
    return camera_source::GetShortestDecimal(math::RadiansToDegrees(static_cast<float32>(radians)));
}
/// A JSON member such as "sensitivity.iso" or "lens.focal_length_mm" as the Camera tab names it: "ISO", "Focal length".
QString MakeSettingLabel(camera::PhysicalCameraSetting setting)
{
    const QString member = ToText(camera::GetPhysicalCameraSettingName(setting));
    QStringList words = member.section(QLatin1Char('.'), -1).split(QLatin1Char('_'));
    if (words.size() > 1 && words.constLast() == QLatin1String("mm"))
    {
        words.removeLast();
    }
    words.replaceInStrings(QStringLiteral("iso"), QStringLiteral("ISO"));
    QString label = words.join(QLatin1Char(' '));
    label[0] = label[0].toUpper();
    return label;
}

/// Exposures up to this many seconds are shown as a fraction of a second, as cameras label them.
constexpr float64 LONGEST_FRACTION_SECONDS = 0.5;
} // namespace

QString FormatCameraDecimal(float32 value)
{
    return QString::number(content::camera_source::GetShortestDecimal(value), 'f', QLocale::FloatingPointShortest);
}

QString FormatCameraSeconds(float32 seconds)
{
    const float64 wide = static_cast<float64>(seconds);
    if (wide > 0 && wide <= LONGEST_FRACTION_SECONDS)
    {
        const float64 denominator = math::Floor(1 / wide + 0.5);
        if (static_cast<float32>(1 / denominator) == seconds)
        {
            return QStringLiteral("1/%1").arg(denominator, 0, 'f', 0);
        }
    }
    return FormatCameraDecimal(seconds);
}

bool TryParseCameraNumber(const QString& text, float64& outValue)
{
    const QStringList parts = text.split(QLatin1Char('/'));
    bool isNumerator = false;
    bool isDenominator = true;
    const float64 numerator = parts.constFirst().trimmed().toDouble(&isNumerator);
    const float64 denominator = parts.size() == 2 ? parts.constLast().trimmed().toDouble(&isDenominator) : 1.0;
    if (parts.size() > 2 || isNumerator == false || isDenominator == false || denominator == 0 ||
        math::IsFinite(numerator / denominator) == false)
    {
        return false;
    }
    outValue = numerator / denominator;
    return true;
}

bool HasStartViewMembers(const QJsonObject& camera)
{
    QStringList expected{QStringLiteral("eye"), QStringLiteral("fov"), QStringLiteral("target"), QStringLiteral("up")};
    if (camera.contains(GetPhysicalMember()) == true)
    {
        expected.append(GetPhysicalMember());
        expected.sort();
    }
    return camera.keys() == expected;
}

bool TryReadPhysicalCamera(const QJsonObject& camera, PreviewStartView& inoutView, QString& outError)
{
    const QJsonValue block = camera.value(GetPhysicalMember());
    if (block.isUndefined() == true)
    {
        return true;
    }
    const QByteArray text = QJsonDocument(block.toObject()).toJson(QJsonDocument::Compact);
    camera::PhysicalCameraSettings settings;
    camera_source::PhysicalCameraSourceError error;
    if (block.isObject() == false ||
        camera_source::ParsePhysicalCamera({text.constData(), static_cast<usize>(text.size())},
                                           {
                                               .Role = camera_source::VerticalFovRole::Derived,
                                               .Radians = inoutView.VerticalFov,
                                           },
                                           settings,
                                           error) != camera_source::PhysicalCameraSourceStatus::Success)
    {
        outError = block.isObject() == true ? DescribeRejection(error.Member.GetView(), error.Message.GetView())
                                            : QStringLiteral("The camera's physical settings must be an object.");
        return false;
    }
    inoutView.HasPhysicalSettings = true;
    inoutView.Physical = settings;
    return true;
}

QJsonObject MakePhysicalCameraJson(const camera::PhysicalCameraSettings& settings)
{
    foundation::StaticArray<foundation::uint8, camera_source::MAX_PHYSICAL_CAMERA_JSON_BYTES> storage{};
    std::string_view text;
    if (camera_source::WritePhysicalCamera(settings, {storage.GetData(), storage.GetSize()}, text) !=
        camera_source::PhysicalCameraSourceStatus::Success)
    {
        return {};
    }
    return QJsonDocument::fromJson(QByteArray(text.data(), static_cast<qsizetype>(text.size()))).object();
}

bool CheckPhysicalCamera(const camera::PhysicalCameraSettings& settings, QString& outError)
{
    camera::PhysicalCameraDiagnostic diagnostic;
    if (camera::ValidatePhysicalCameraSettings(settings, diagnostic) == camera::CameraStatus::Success)
    {
        return true;
    }
    // The settings store this angle in radians; the Editor's controls show degrees.
    const bool isAngle = diagnostic.Setting == camera::PhysicalCameraSetting::VerticalFov &&
                         diagnostic.ConflictingSetting == camera::PhysicalCameraSetting::None;
    foundation::StaticString<camera_source::MAX_PHYSICAL_CAMERA_MESSAGE_BYTES> message;
    camera_source::DescribePhysicalCameraDiagnostic(diagnostic, message);
    const QString name = MakeSettingLabel(diagnostic.Setting);
    outError = isAngle == true ? QStringLiteral("%1: %2° is outside %3° to %4°")
                                     .arg(name)
                                     .arg(ToDegrees(diagnostic.Value))
                                     .arg(ToDegrees(diagnostic.Minimum))
                                     .arg(ToDegrees(diagnostic.Maximum))
                               : QStringLiteral("%1: %2").arg(name, ToText(message.GetView()));
    return false;
}

void SetPhysicalCamera(const camera::PhysicalCameraSettings& settings, PreviewStartView& inoutView)
{
    inoutView.HasPhysicalSettings = true;
    inoutView.Physical = settings;
    inoutView.VerticalFov = camera_source::ComputeStoredVerticalFov(settings);
}

float32 ComputeStartViewFov(const PreviewStartView& view, float32 viewportAspect)
{
    camera::PhysicalCameraResolution resolution;
    camera::PhysicalCameraDiagnostic diagnostic;
    if (view.HasPhysicalSettings == false ||
        view.Physical.Lens.Authority == camera::CameraFieldOfViewAuthority::VerticalFov ||
        camera::TryResolvePhysicalCamera(view.Physical,
                                         PERSPECTIVE_LENS,
                                         { .ViewportAspect = viewportAspect },
                                         resolution,
                                         diagnostic) != camera::CameraStatus::Success)
    {
        return view.VerticalFov;
    }
    return resolution.Lens.VerticalFov;
}

// The field of view then the aspect: angles precede the view they are measured in.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
camera::PhysicalCameraSettings
MatchPhysicalCameraFov(const camera::PhysicalCameraSettings& settings, float32 verticalFov, float32 viewportAspect)
{
    const bool hasFocalLength = settings.Lens.Authority == camera::CameraFieldOfViewAuthority::FocalLength;
    const PreviewStartView view{ .HasPhysicalSettings = true, .Physical = settings };
    if (hasFocalLength == true && AreFovsEqual(ComputeStartViewFov(view, viewportAspect), verticalFov) == true)
    {
        return settings;
    }
    camera::PhysicalCameraSettings matched = settings;
    matched.Lens.Authority = camera::CameraFieldOfViewAuthority::VerticalFov;
    matched.Lens.VerticalFov = verticalFov;
    matched.Lens.FocalLengthMillimetres = 0;
    if (hasFocalLength == true && camera::TrySetFieldOfViewAuthority(matched,
                                                                     viewportAspect,
                                                                     camera::CameraFieldOfViewAuthority::FocalLength,
                                                                     matched) != camera::CameraStatus::Success)
    {
        return settings;
    }
    return matched;
}

float32 FollowWorldCameraFov(const FittedStartView& previous, const FittedStartView& current, float32 visibleFov)
{
    if (previous.View.HasPhysicalSettings == false && current.View.HasPhysicalSettings == false)
    {
        return visibleFov;
    }
    // The viewport shows a lens outside its admitted range at the nearest limit, which is not a zoom.
    const auto getShownFov = [](const FittedStartView& fitted) {
        return math::Clamp(ComputeStartViewFov(fitted.View, fitted.ViewportAspect),
                           math::DegreesToRadians(MINIMUM_EDITOR_VERTICAL_FOV_DEGREES),
                           math::DegreesToRadians(MAXIMUM_EDITOR_VERTICAL_FOV_DEGREES));
    };
    const float32 currentFov = getShownFov(current);
    // A restored view already has the new field of view when the window reaches its saved size after the World loads.
    if (AreFovsEqual(getShownFov(previous), visibleFov) == true || AreFovsEqual(currentFov, visibleFov) == true)
    {
        return currentFov;
    }
    if (current.View.HasPhysicalSettings == false || previous.ViewportAspect == current.ViewportAspect)
    {
        return visibleFov;
    }
    FittedStartView zoomed = current;
    zoomed.View.Physical = MatchPhysicalCameraFov(current.View.Physical, visibleFov, previous.ViewportAspect);
    return zoomed.View.Physical.Lens.Authority == camera::CameraFieldOfViewAuthority::FocalLength ? getShownFov(zoomed)
                                                                                                  : visibleFov;
}

bool TryResolveWorldCamera(const PreviewStartView& world,
                           const camera::CameraLens& lens,
                           float32 viewportAspect,
                           ResolvedWorldCamera& outCamera)
{
    camera::PhysicalCameraDiagnostic diagnostic;
    ResolvedWorldCamera resolved
    {
        .HasPhysicalSettings = true,
        .Settings = world.Physical,
        .ViewportAspect = viewportAspect,
    };
    if (world.HasPhysicalSettings == false || lens.Projection == camera::CameraProjection::OrthographicFinite ||
        camera::TryResolvePhysicalCamera(world.Physical,
                                         lens,
                                         { .ViewportAspect = viewportAspect },
                                         resolved.Resolution,
                                         diagnostic) != camera::CameraStatus::Success)
    {
        return false;
    }
    if (AreFovsEqual(resolved.Resolution.Lens.VerticalFov, lens.VerticalFov) == false)
    {
        resolved.Resolution.Lens = lens;
        camera::RefitCameraOptics(lens, resolved.Resolution.Optics);
    }
    outCamera = resolved;
    return true;
}

QJsonObject MakeCameraReport(const ResolvedWorldCamera& camera, bool isLensApplied)
{
    const camera::CameraOptics& optics = camera.Resolution.Optics;
    const QJsonObject resolved{
        {QStringLiteral("vertical_fov_radians"), ToJson(camera.Resolution.Lens.VerticalFov)},
        {QStringLiteral("focal_length_mm"), ToJson(optics.FocalLengthMillimetres)},
        {QStringLiteral("gate_mm"),
         QJsonArray{ToJson(optics.GateWidthMillimetres), ToJson(optics.GateHeightMillimetres)}},
        {QStringLiteral("aperture_diameter"), ToJson(optics.ApertureDiameter)},
        {QStringLiteral("focus_distance"),
         optics.IsFocusedAtInfinity == true ? QJsonValue(QStringLiteral("infinity")) : ToJson(optics.FocusDistance)},
        {QStringLiteral("blade_count"), static_cast<qint64>(optics.ApertureBladeCount)},
        {QStringLiteral("blade_rotation_radians"), ToJson(optics.ApertureBladeRotation)},
        {QStringLiteral("shutter_seconds"), ToJson(optics.ShutterSeconds)},
        {QStringLiteral("shutter_offset_seconds"), ToJson(optics.ShutterOffsetSeconds)},
        {QStringLiteral("exposure_source"),
         optics.ExposureSource == camera::CameraExposureSource::Camera ? QStringLiteral("camera")
                                                                       : QStringLiteral("view")},
        {QStringLiteral("ev100"), ToJson(optics.ExposureValue100)},
        {QStringLiteral("white_point"), QJsonArray{ToJson(optics.WhitePoint.X), ToJson(optics.WhitePoint.Y)}},
    };
    return {
        {QStringLiteral("format"), QStringLiteral("ludus.capture_camera")},
        {QStringLiteral("version"), 1},
        {QStringLiteral("viewport_aspect"), ToJson(camera.ViewportAspect)},
        {QStringLiteral("lens_applied"), isLensApplied},
        {GetPhysicalMember(), MakePhysicalCameraJson(camera.Settings)},
        {QStringLiteral("resolved"), resolved},
    };
}

graphics::renderer::CameraApertureSettings MakeCameraApertureSettings(const ResolvedWorldCamera& camera,
                                                                      graphics::renderer::CameraApertureMode mode,
                                                                      float64 sensorWavelengthMetres,
                                                                      float64 sceneComparisonWavelengthMetres,
                                                                      float64 worldMetresPerUnit)
{
    const camera::CameraOptics& optics = camera.Resolution.Optics;
    const float64 toMetres = graphics::renderer::CAMERA_MILLIMETRES_TO_METRES;
    graphics::renderer::CameraApertureSettings settings;
    settings.Mode = mode;
    settings.ApertureDiameterMetres = static_cast<float64>(optics.ApertureDiameter) * worldMetresPerUnit;
    settings.FocalLengthMetres = static_cast<float64>(optics.FocalLengthMillimetres) * toMetres;
    settings.GateWidthMetres = static_cast<float64>(optics.GateWidthMillimetres) * toMetres;
    settings.GateHeightMetres = static_cast<float64>(optics.GateHeightMillimetres) * toMetres;
    settings.BladeCount = optics.ApertureBladeCount;
    settings.BladeRotationRadians = static_cast<float64>(optics.ApertureBladeRotation);
    settings.IsFocusedAtInfinity = optics.IsFocusedAtInfinity;
    settings.FocusDistanceMetres = static_cast<float64>(optics.FocusDistance) * worldMetresPerUnit;
    settings.SensorWavelengthMetres = sensorWavelengthMetres;
    settings.SceneComparisonWavelengthMetres = sceneComparisonWavelengthMetres;
    return settings;
}

QJsonObject MakeCameraApertureReport(const graphics::renderer::CameraApertureSettings& settings,
                                     const graphics::renderer::CameraApertureGeometry& geometry,
                                     const graphics::renderer::CameraApertureMetrics& metrics)
{
    QString modeName = QStringLiteral("bypass");
    if (settings.Mode == graphics::renderer::CameraApertureMode::IntensityMean)
    {
        modeName = QStringLiteral("intensity_mean");
    }
    else if (settings.Mode == graphics::renderer::CameraApertureMode::RandomizedPhaseEnsemble)
    {
        modeName = QStringLiteral("randomized_phase_ensemble");
    }
    else if (settings.Mode == graphics::renderer::CameraApertureMode::EqualPhaseControl)
    {
        modeName = QStringLiteral("equal_phase_control");
    }
    constexpr foundation::int32 OUTPUT_IDENTITY_BASE = 16; // ludus-style: magic-number hex base
    return {
        {QStringLiteral("format"), QStringLiteral("ludus.camera_aperture_diffraction")},
        {QStringLiteral("version"), static_cast<qint64>(graphics::renderer::CAMERA_APERTURE_PROFILE_VERSION)},
        {QStringLiteral("mode"), modeName},
        {QStringLiteral("aperture_diameter_m"), settings.ApertureDiameterMetres},
        {QStringLiteral("focal_length_m"), settings.FocalLengthMetres},
        {QStringLiteral("gate_m"), QJsonArray{settings.GateWidthMetres, settings.GateHeightMetres}},
        {QStringLiteral("f_number"), geometry.FNumber},
        {QStringLiteral("blade_count"), static_cast<qint64>(settings.BladeCount)},
        {QStringLiteral("blade_rotation_radians"), settings.BladeRotationRadians},
        {QStringLiteral("sensor_wavelength_m"), settings.SensorWavelengthMetres},
        {QStringLiteral("scene_comparison_wavelength_m"), settings.SceneComparisonWavelengthMetres},
        {QStringLiteral("extent"),
         QJsonArray{static_cast<qint64>(geometry.Width), static_cast<qint64>(geometry.Height)}},
        {QStringLiteral("pixel_pitch_m"), QJsonArray{geometry.PixelPitchXMetres, geometry.PixelPitchYMetres}},
        {QStringLiteral("airy_first_minimum_m"), geometry.AiryFirstMinimumMetres},
        {QStringLiteral("pupil_resolution"), static_cast<qint64>(settings.PupilResolution)},
        {QStringLiteral("kernel_radius_pixels"), static_cast<qint64>(settings.KernelRadiusPixels)},
        {QStringLiteral("pixel_subsamples"), static_cast<qint64>(settings.PixelSubsamples)},
        {QStringLiteral("realization_count"), static_cast<qint64>(metrics.RealizationCount)},
        {QStringLiteral("seed"), QString::number(static_cast<qulonglong>(metrics.Seed))},
        {QStringLiteral("output_identity"),
         QString::number(static_cast<qulonglong>(metrics.OutputIdentity), OUTPUT_IDENTITY_BASE)},
        {QStringLiteral("input_energy"), metrics.InputEnergy},
        {QStringLiteral("output_frame_energy"), metrics.OutputFrameEnergy},
        {QStringLiteral("frame_edge_loss_energy"), metrics.FrameEdgeLossEnergy},
        {QStringLiteral("frame_edge_loss_fraction"), metrics.FrameEdgeLossFraction},
        {QStringLiteral("kernel_retained_energy"), metrics.KernelRetainedEnergy},
        {QStringLiteral("kernel_truncated_energy"), metrics.KernelTruncatedEnergy},
        {QStringLiteral("psf_build_ns"), static_cast<qint64>(metrics.PsfBuildNanoseconds)},
        {QStringLiteral("execute_ns"), static_cast<qint64>(metrics.ExecuteNanoseconds)},
        {QStringLiteral("readback_ns"), static_cast<qint64>(metrics.ReadbackNanoseconds)},
        {QStringLiteral("peak_scratch_bytes"), static_cast<qint64>(metrics.PeakScratchBytes)},
        {QStringLiteral("device_buffer_bytes"), static_cast<qint64>(metrics.DeviceBufferBytes)},
        {QStringLiteral("host_output_bytes"), static_cast<qint64>(metrics.HostOutputBytes)},
    };
}
} // namespace ludus::editor
