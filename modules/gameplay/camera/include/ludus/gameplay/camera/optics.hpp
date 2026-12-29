#pragma once

#include <ludus/foundation/base/core.h>

namespace ludus::gameplay::camera
{
/// CIE 1931 x of the D65 output white; dimensionless.
inline constexpr foundation::float32 OUTPUT_WHITE_X = 0.3127F;
/// CIE 1931 y of the D65 output white; dimensionless.
inline constexpr foundation::float32 OUTPUT_WHITE_Y = 0.3290F;

/// Which exposure a view applies to this camera's image.
enum class CameraExposureSource : foundation::uint8
{
    /// The view keeps its existing exposure policy; CameraOptics::ExposureValue100 is not applied.
    View,
    /// The view exposes with CameraOptics::ExposureValue100.
    Camera,
};

/// CIE 1931 chromaticity the scene's white is adapted from; the output white needs no adaptation.
struct CameraWhitePoint final
{
    /// CIE 1931 x, dimensionless.
    foundation::float32 X = OUTPUT_WHITE_X;
    /// CIE 1931 y, dimensionless and positive.
    foundation::float32 Y = OUTPUT_WHITE_Y;
    /// Exact memberwise comparison.
    [[nodiscard]] friend constexpr bool operator==(const CameraWhitePoint&, const CameraWhitePoint&) = default;
};

/// Resolved imaging values of one camera: what defocus, shutter, exposure and colour consumers read.
///
/// The default is a pinhole with an instantaneous shutter, the view's own exposure policy and the output white,
/// so a camera without physical settings renders as if this record were absent. Camera evaluation carries it as
/// metadata and never reads it for placement, framing or collision. TryResolvePhysicalCamera produces it from
/// authored settings; consumers must not declare their own aperture, shutter or exposure parameters beside it.
struct CameraOptics final
{
    /// Aperture (entrance pupil) diameter in world units; zero is a pinhole without defocus.
    foundation::float32 ApertureDiameter = 0.0F;
    /// True when the plane of focus is at infinity; FocusDistance is then ignored.
    bool IsFocusedAtInfinity = true;
    /// Distance from the eye to the plane of focus along the view axis, in world units; positive.
    foundation::float32 FocusDistance = 1.0F;
    /// Aperture blade count; zero is a circular aperture, otherwise a regular polygon inscribed in the pupil.
    foundation::uint32 ApertureBladeCount = 0;
    /// Rotation of the first polygon vertex from camera +X towards +Y, in radians.
    foundation::float32 ApertureBladeRotation = 0.0F;
    /// Open shutter interval in seconds; zero is instantaneous.
    foundation::float32 ShutterSeconds = 0.0F;
    /// Shutter opening relative to the frame time, in seconds; negative opens before it.
    foundation::float32 ShutterOffsetSeconds = 0.0F;
    /// Whether the view applies ExposureValue100.
    CameraExposureSource ExposureSource = CameraExposureSource::View;
    /// EV100 after exposure compensation, applied only when ExposureSource is Camera.
    foundation::float32 ExposureValue100 = 0.0F;
    /// Chromaticity adapted to the output white before the colour grade.
    CameraWhitePoint WhitePoint{};
    /// Physical focal length in millimetres; zero for a pinhole without physical settings.
    foundation::float32 FocalLengthMillimetres = 0.0F;
    /// Width of the sensor region the viewport images, after desqueeze, in millimetres; zero without settings.
    foundation::float32 GateWidthMillimetres = 0.0F;
    /// Height of the sensor region the viewport images, in millimetres; zero without settings.
    foundation::float32 GateHeightMillimetres = 0.0F;
    /// Exact memberwise comparison.
    [[nodiscard]] friend constexpr bool operator==(const CameraOptics&, const CameraOptics&) = default;
};
} // namespace ludus::gameplay::camera
