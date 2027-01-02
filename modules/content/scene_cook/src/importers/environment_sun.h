#pragma once

#include "image/image_reader.h"

#include <ludus/content/content.h>
#include <ludus/foundation/math/vector.hpp>

#include <string_view>

// Separation of a dominant compact peak of a latitude/longitude environment into a directional source.
namespace ludus::content::scene_cook::importers
{
/// What SeparateEnvironmentSun did with the image.
enum class SunSeparationOutcome : uint8
{
    /// The caller did not ask for a separation.
    NotRequested,
    /// The peak left the texels and is described by the other SunSeparation fields.
    Separated,
    /// The scene has no environment image: none at all, or one constant radiance.
    NoImage,
    /// The brightest texels are not much brighter than the mean, spread over a wide area, or contribute little.
    NoDominantPeak,
    /// The brightest texels form a flat plateau, so the capture clipped the sun and its energy is unknown.
    ClippedPeak,
    /// The peak exceeds the analytic light profile (scene_format::MAX_LIGHT_INTENSITY or MAX_LIGHTS).
    OutsideLightProfile,
};
/// Result of one separation. Radiance is the cooked RGB in nits, so irradiance is in lux.
struct SunSeparation final
{
    SunSeparationOutcome Outcome = SunSeparationOutcome::NotRequested;
    /// Unit direction from the scene toward the centroid of the removed radiance.
    foundation::math::Vector3d DirectionToSunWorld{};
    /// Removed RGB integral of radiance over solid angle.
    foundation::math::Vector3d IrradianceRgb{};
    /// Angular radius of the disk with the removed texels' solid angle.
    float64 AngularRadiusRadians = 0;
    /// Removed share of the luminance-weighted irradiance of an upward horizontal plane; zero below the horizon.
    float64 HorizontalIrradianceShare = 0;
    /// Removed share of the luminance-weighted irradiance of a plane that faces the peak. Set for every measured peak.
    float64 FacingIrradianceShare = 0;
    /// Luminance of the brightest texel in nits, and its ratio to the mean over the sphere.
    float64 PeakLuminance = 0;
    float64 PeakContrast = 0;
    /// Texels of the peak region, and those that share the peak value.
    uint32 RegionTexels = 0;
    uint32 PlateauTexels = 0;
};
/// Move a dominant compact peak of image out of its texels. Rows run from +Y (north) to -Y and columns from +X
/// toward +Z; radianceScaleRgb multiplies the stored texels. The removed texels take distance-weighted values of the
/// texels around them, and the reported irradiance is exactly the energy that left the stored texels.
/// A rejected peak is a normal outcome that leaves every texel unchanged.
/// @return Invalid for an image whose texel count does not match its dimensions, or OutOfMemory; both preserve the
/// image and outSeparation.
[[nodiscard]] Status SeparateEnvironmentSun(const foundation::math::Vector3d& radianceScaleRgb,
                                            DecodedLightingImage& inoutImage,
                                            SunSeparation& outSeparation) noexcept;
/// Stable report name of an outcome, such as "separated" or "clipped_peak".
[[nodiscard]] std::string_view GetSunSeparationName(SunSeparationOutcome outcome) noexcept;
/// Sentence that explains a rejected separation and the next step; empty for NotRequested and Separated.
[[nodiscard]] std::string_view DescribeSunRejection(SunSeparationOutcome outcome) noexcept;
} // namespace ludus::content::scene_cook::importers
