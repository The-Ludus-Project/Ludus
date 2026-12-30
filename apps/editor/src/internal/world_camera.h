#pragma once

#include "internal/render_scene.h"

#include <ludus/foundation/base/types.h>
#include <ludus/gameplay/camera/camera.hpp>
#include <ludus/gameplay/camera/physical_camera.hpp>
#include <ludus/graphics/renderer/wave_camera_aperture.hpp>

#include <QJsonObject>
#include <QString>

namespace ludus::editor
{
/// Physical settings of the World's camera resolved for one view, as a capture consumes and records them.
struct ResolvedWorldCamera final
{
    /// Whether the World's camera has physical settings; every other member is default without them.
    bool HasPhysicalSettings = false;
    /// Authored settings.
    gameplay::camera::PhysicalCameraSettings Settings{};
    /// Values derived for ViewportAspect. When the view shows another field of view than the settings give, the focal
    /// length follows the view at the same gate and the aperture scales with it, which keeps the f-number.
    gameplay::camera::PhysicalCameraResolution Resolution{};
    /// Width over height of the view the sensor was fitted to.
    foundation::float32 ViewportAspect = gameplay::camera::DEFAULT_CAMERA_VIEWPORT_ASPECT;
};

/// The shortest decimal that reads back as value, without an exponent.
[[nodiscard]] QString FormatCameraDecimal(foundation::float32 value);
/// Seconds as a camera labels them: "1/60" when that names exactly the stored time, otherwise a decimal.
[[nodiscard]] QString FormatCameraSeconds(foundation::float32 seconds);
/// Read a decimal, or a fraction such as "1/60", in the C locale.
/// @param outValue Replaced only when the result is true.
[[nodiscard]] bool TryParseCameraNumber(const QString& text, foundation::float64& outValue);

/// Whether a level `camera` has exactly `eye`, `target`, `up` and `fov`, with an optional `physical` block. The values
/// are not checked.
[[nodiscard]] bool HasStartViewMembers(const QJsonObject& camera);
/// Read the `physical` member of a level `camera` object.
/// @param camera Level camera; without the member, outView keeps its defaults and the result is true.
/// @param inoutView Its VerticalFov is the authored value, or the resolved copy when the block has a focal length.
/// @param outError Names the member to change and its accepted range on failure.
/// @return False for a malformed or invalid block; inoutView is then unchanged.
[[nodiscard]] bool TryReadPhysicalCamera(const QJsonObject& camera, PreviewStartView& inoutView, QString& outError);
/// The `physical` member for valid settings; the inverse of TryReadPhysicalCamera.
[[nodiscard]] QJsonObject MakePhysicalCameraJson(const gameplay::camera::PhysicalCameraSettings& settings);
/// Check settings and describe a rejection as "F number: 0 is outside 0.1 to 1000", with angles in degrees.
/// @return False with outError for invalid settings.
[[nodiscard]] bool CheckPhysicalCamera(const gameplay::camera::PhysicalCameraSettings& settings, QString& outError);

/// Store valid settings in a start view, with the field of view that readers without the settings use.
void SetPhysicalCamera(const gameplay::camera::PhysicalCameraSettings& settings, PreviewStartView& inoutView);

/// Vertical field of view, in radians, a start view shows at viewportAspect. A focal length is fitted to that aspect;
/// otherwise this is the stored value.
[[nodiscard]] foundation::float32 ComputeStartViewFov(const PreviewStartView& view, foundation::float32 viewportAspect);
/// Give valid settings the vertical field of view a view shows. Simple settings store it. Physical settings keep their
/// focal length when it already gives that field of view, and otherwise take the focal length that does.
/// @param verticalFov Radians in (0, pi).
[[nodiscard]] gameplay::camera::PhysicalCameraSettings
MatchPhysicalCameraFov(const gameplay::camera::PhysicalCameraSettings& settings,
                       foundation::float32 verticalFov,
                       foundation::float32 viewportAspect);
/// A World camera and the viewport it is fitted to.
struct FittedStartView final
{
    /// Start view; its settings need not be physical.
    PreviewStartView View;
    /// Viewport width over height.
    foundation::float32 ViewportAspect = 1;
};
/// Vertical field of view a viewport shows after its World camera or its aspect changed. A viewport that showed the
/// camera's own field of view shows the new one. A viewport the user zoomed keeps its field of view when the camera
/// changes, and its effective focal length when the aspect changes. Cameras without physical settings change nothing.
/// @param visibleFov Radians the viewport shows now, within the Editor's admitted range.
/// @return Radians within the Editor's admitted range.
[[nodiscard]] foundation::float32
FollowWorldCameraFov(const FittedStartView& previous, const FittedStartView& current, foundation::float32 visibleFov);
/// Resolve the World camera's settings for a view through lens.
/// @param world Start view that holds the settings.
/// @param lens Lens the view shows. An orthographic lens has no aperture, so nothing resolves.
/// @return False without physical settings, for an orthographic lens or for settings that do not resolve; outCamera is
/// then unchanged.
[[nodiscard]] bool TryResolveWorldCamera(const PreviewStartView& world,
                                         const gameplay::camera::CameraLens& lens,
                                         foundation::float32 viewportAspect,
                                         ResolvedWorldCamera& outCamera);
/// Capture metadata: the settings record with its world scale, the values resolved from it and the fitted aspect.
/// @param isLensApplied Whether the capture traced its rays through the resolved aperture.
[[nodiscard]] QJsonObject MakeCameraReport(const ResolvedWorldCamera& camera, bool isLensApplied);

/// Build camera aperture diffraction inputs from a resolved World camera for a specific capture extent.
/// Converts CameraOptics millimetres to metres without declaring separate lens fields.
/// @param camera Resolved World camera supplying pupil diameter, blades, rotation, focal length and gate size.
/// @param mode Requested sensor mode (Bypass preserves pinhole output).
/// @param sensorWavelengthMetres Physical monochromatic sensor wavelength in metres.
/// @param sceneComparisonWavelengthMetres Optional scaled scene comparison wavelength in metres (0 when unscaled).
/// @param worldMetresPerUnit World-unit scale converting CameraOptics::ApertureDiameter to metres.
[[nodiscard]] graphics::renderer::CameraApertureSettings
MakeCameraApertureSettings(const ResolvedWorldCamera& camera,
                           graphics::renderer::CameraApertureMode mode,
                           foundation::float64 sensorWavelengthMetres,
                           foundation::float64 sceneComparisonWavelengthMetres,
                           foundation::float64 worldMetresPerUnit);

/// Capture metadata for an in-focus camera aperture diffraction run beside its base camera report.
[[nodiscard]] QJsonObject MakeCameraApertureReport(const graphics::renderer::CameraApertureSettings& settings,
                                                   const graphics::renderer::CameraApertureGeometry& geometry,
                                                   const graphics::renderer::CameraApertureMetrics& metrics);
} // namespace ludus::editor
