#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/world_grid.hpp>

namespace ludus::graphics::renderer
{
/// Maximum number of depth-tested rain ribbons per view. Each drop can produce a streak or one impact.
inline constexpr foundation::uint32 MAX_RAIN_PARTICLES = 1024;
/// Duration in seconds of one rain cycle through the near-view volume.
inline constexpr foundation::float32 RAIN_PERIOD_SECONDS = 2;
/// Seconds for a slower snowflake to cross the same volume.
inline constexpr foundation::float32 SNOW_PERIOD_SECONDS = 8;

/// Presentation inputs to clustered deferred raster. No member is fed back into gameplay.
/// Coordinates are World metres, with +Y up. Fractional inputs are in [0,1].
struct RainDescription final
{
    /// Total water-equivalent rate relative to heavy precipitation. Zero stops particles and surface motion.
    foundation::float32 Intensity = 0;
    /// Retained film on an exposed stationary receiver. Zero bypasses wet shading.
    foundation::float32 Wetness = 0;
    /// How much the film darkens the porous substrate. Zero for a hard substrate.
    foundation::float32 Porosity = 1;
    /// Fixed-tick time modulo RAIN_PERIOD_SECONDS.
    foundation::float32 PhaseSeconds = 0;
    /// Horizontal wind (X,Z) in metres per second.
    foundation::math::Vector2 WindWorld{};
    /// Western, northern, eastern and southern roof edges (X,Z,X,Z), half open. Zero disables shelter.
    foundation::math::Vector4 RoofBoundsWorld{};
    /// Exposed top of the roof.
    foundation::float32 RoofYWorld = 0;
    /// Plane receiving outdoor splashes.
    foundation::float32 GroundYWorld = 0;
    /// Requested maximum streaks and impacts. Zero leaves wet surfaces enabled.
    foundation::uint32 ParticleBudget = MAX_RAIN_PARTICLES;
    /// Use the point-sampled top-down height field instead of the exact roof footprint for particles only.
    bool ShouldSampleHeightMap = false;
    /// Optional moving receiver's inclusive bounds, minimum corner. Empty bounds disable the receiver.
    foundation::math::Vector3 ReceiverMinimumWorld{};
    /// Maximum corner of the moving receiver in World metres.
    foundation::math::Vector3 ReceiverMaximumWorld{};
    /// Film carried by this object, including when below a roof.
    foundation::float32 ReceiverWetness = 0;
    /// Fraction of incoming precipitation drawn as wind-driven flakes instead of drops.
    foundation::float32 SnowFraction = 0;
    /// Fraction of an exposed upward-facing surface covered in snow. Independent of current snowfall.
    foundation::float32 SnowCover = 0;
    /// Fixed-tick time modulo SNOW_PERIOD_SECONDS.
    foundation::float32 SnowPhaseSeconds = 0;

    /// Compare all rendering inputs for preview invalidation.
    [[nodiscard]] friend constexpr bool operator==(const RainDescription&, const RainDescription&) noexcept = default;
};

/// Unit blend weights for the deferred material. The substrate and film share one wetness history.
struct WetSurfaceResponse final
{
    /// Blend linear albedo toward its square.
    foundation::float32 Darkening = 0;
    /// Blend roughness toward the water interface.
    foundation::float32 Smoothing = 0;
    /// Blend dielectric reflectance toward water.
    foundation::float32 WaterInterface = 0;
    /// Blend shading normal toward the face normal.
    foundation::float32 NormalFade = 0;
    /// Flatten a saturated, upward-facing surface into a horizontal film.
    foundation::float32 Puddle = 0;
};

/// Resolve the material weights once per receiver, independent of the particle count and light sources.
/// @param wetness Stored fractional film coverage in [0, 1].
/// @param porosity Fractional darkening of the substrate in [0, 1].
[[nodiscard]] WetSurfaceResponse ComputeWetSurfaceResponse(foundation::float32 wetness,
                                                           foundation::float32 porosity) noexcept;

/// True when the presentation inputs are finite and in range, and any roof is above the ground.
[[nodiscard]] bool IsValidRain(const RainDescription& rain) noexcept;

/// Number of seeded drop and flake candidates, before ground, shelter and depth rejection.
[[nodiscard]] foundation::uint32 GetRainParticleCount(const RainDescription& rain) noexcept;

/// Generate premultiplied ribbons in caller-owned scratch. The same view and weather tick always reproduce them.
/// A short output view reduces the budget. Each ribbon is tested against scene depth at draw time.
/// @return Ribbons written, zero on invalid input.
[[nodiscard]] foundation::usize BuildRainRibbons(const RainDescription& rain,
                                                 foundation::math::Vector3 eyeWorld,
                                                 foundation::BorrowedView<WorldGridLine> outLines) noexcept;
} // namespace ludus::graphics::renderer
