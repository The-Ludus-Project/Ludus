#pragma once

#include "anisotropic_ggx_oracle.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <cmath>

// Independent binary64 frames and lobe moments of the controlled brushed-metal surfaces (issue 3139). Nothing here
// calls the renderer. docs/architecture/renderer-systems.md, "Controlled anisotropic surfaces", owns the contract.
namespace ludus::renderer_tests
{
inline constexpr float64 DEGREES_PER_RADIAN = 180 / math::kPi;

/// A right- or left-handed orthonormal shading frame in world space. The wide GGX axis need not be the tangent.
struct BrushFrame final
{
    math::Vector3d TangentWorld{};
    math::Vector3d BitangentWorld{};
    math::Vector3d NormalWorld{};
};

inline math::Vector3d ProjectToFrame(const BrushFrame& frame, math::Vector3d directionWorld)
{
    return {math::Dot(directionWorld, frame.TangentWorld),
            math::Dot(directionWorld, frame.BitangentWorld),
            math::Dot(directionWorld, frame.NormalWorld)};
}

/// Turn the frame's tangent toward its bitangent, whatever the handedness.
inline BrushFrame RotateBrush(const BrushFrame& frame, float64 radians)
{
    const float64 cosine = std::cos(radians);
    const float64 sine = std::sin(radians);
    return {frame.TangentWorld * cosine + frame.BitangentWorld * sine,
            frame.BitangentWorld * cosine - frame.TangentWorld * sine,
            frame.NormalWorld};
}

/// Smallest angle between two undirected axes, in degrees within [0, 90].
inline float64 MeasureAxisAngleDegrees(math::Vector3d firstWorld, math::Vector3d secondWorld)
{
    const float64 sine = math::Length(math::Cross(firstWorld, secondWorld));
    return std::atan2(sine, std::abs(math::Dot(firstWorld, secondWorld))) * DEGREES_PER_RADIAN;
}

/// Thanks to Song De Ma and Andre Gagalowicz, "Determination of Local Coordinate Systems for Texture Synthesis on 3-D
/// Surfaces", Eurographics '85, section 3(a), https://diglib.eg.org/items/559d548b-55bf-4474-a137-315a8029d61d, for
/// separating a surface's parametric directions from its orthonormal local frame. The frame of a cylinder about +Y
/// follows from the azimuth alone, so no texture chart can enter it.
inline BrushFrame MakeAxialCylinderFrame(float64 azimuthRadians)
{
    const math::Vector3d normalWorld{std::sin(azimuthRadians), 0, std::cos(azimuthRadians)};
    return {{0, 1, 0}, {-std::cos(azimuthRadians), 0, std::sin(azimuthRadians)}, normalWorld};
}

/// Thanks to Jan Kautz and Hans-Peter Seidel, "Towards Interactive Bump Mapping with Anisotropic Shift-Variant BRDFs",
/// Graphics Hardware 2000, sections 3 and 6, https://jankautz.com/publications/towardsHWWS00.pdf, for varying the local
/// frame per pixel. The bumped normal is expressed in the authored frame; the brush is the authored tangent projected
/// into the plane of the bumped normal.
inline BrushFrame PerturbFrame(const BrushFrame& authored, math::Vector3d normalTangent)
{
    const math::Vector3d normalWorld =
        NormalizeAnisotropyProbe(authored.TangentWorld * normalTangent.X + authored.BitangentWorld * normalTangent.Y +
                                 authored.NormalWorld * normalTangent.Z);
    const math::Vector3d tangentWorld =
        NormalizeAnisotropyProbe(authored.TangentWorld - normalWorld * math::Dot(normalWorld, authored.TangentWorld));
    const float64 handedness =
        math::Dot(math::Cross(authored.NormalWorld, authored.TangentWorld), authored.BitangentWorld) < 0 ? -1 : 1;
    return {tangentWorld, math::Cross(normalWorld, tangentWorld) * handedness, normalWorld};
}

struct DirectionPair final
{
    math::Vector3d ViewWorld{};
    math::Vector3d LightWorld{};
};

/// BRDF with unit Fresnel times the light cosine; zero below the shading plane.
inline float64 EvaluateWhiteLobe(DistributionWidths widths, const BrushFrame& frame, const DirectionPair& directions)
{
    const math::Vector3d viewTangent = ProjectToFrame(frame, directions.ViewWorld);
    const math::Vector3d lightTangent = ProjectToFrame(frame, directions.LightWorld);
    if (viewTangent.Z <= 0 || lightTangent.Z <= 0)
    {
        return 0;
    }
    return EvaluateWhiteDirectionalBrdf(widths, viewTangent, lightTangent) * lightTangent.Z;
}

/// One view of a surface point whose lobe is integrated.
struct SurfaceView final
{
    math::Vector3d GeometricNormalWorld{};
    math::Vector3d ViewWorld{};
};

/// The two world axes that moments are taken along.
struct MomentAxes final
{
    math::Vector3d FirstWorld{1, 0, 0};
    math::Vector3d SecondWorld{0, 1, 0};
};

/// Response of a lobe to a constant, two linear and three second-order gradients about a mirror direction. The first
/// and second axes and the mirror direction are orthonormal.
struct LobeMoments final
{
    float64 Energy = 0;
    /// First moment along the two axes, divided by the energy.
    float64 MeanFirst = 0;
    float64 MeanSecond = 0;
    /// Second moment about the mirror direction, divided by the energy.
    float64 FirstFirst = 0;
    float64 SecondSecond = 0;
    float64 FirstSecond = 0;
};

/// Principal axes of a symmetric 2 x 2 second moment.
struct MomentEllipse final
{
    /// Root of the larger and smaller eigenvalues: moment widths in projected-direction units, not GGX alpha.
    float64 MajorWidth = 0;
    float64 MinorWidth = 0;
    /// Larger eigenvalue over the smaller.
    float64 Ratio = 0;
    /// Major axis from the first axis toward the second, in radians modulo pi.
    float64 AxisRadians = 0;
};

inline MomentEllipse DecomposeMoments(float64 firstFirst, float64 secondSecond, float64 firstSecond)
{
    const float64 center = 0.5 * (firstFirst + secondSecond);
    const float64 radius = std::hypot(0.5 * (firstFirst - secondSecond), firstSecond);
    return {std::sqrt(center + radius),
            std::sqrt(center - radius),
            (center + radius) / (center - radius),
            0.5 * std::atan2(2 * firstSecond, firstFirst - secondSecond)};
}

/// Difference of two undirected axes in degrees, within [-90, 90).
inline float64 MeasureAxisDifferenceDegrees(float64 firstRadians, float64 secondRadians)
{
    const float64 turns = (firstRadians - secondRadians) / math::kPi;
    return (turns - std::floor(turns + 0.5)) * 180;
}

/// Thanks to Abhijeet Ghosh, Tongbo Chen, Pieter Peers, Cyrus A. Wilson and Paul Debevec, "Estimating Specular
/// Roughness and Anisotropy from Second Order Spherical Gradient Illumination", EGSR 2009, sections 4 and 5,
/// https://vgl.ict.usc.edu/Research/SpecularRoughness/egsr2009-final.pdf: gradients through second order measure a
/// specular lobe's energy, mean and second moment. This is the dense quadrature those measurements are compared with:
/// midpoints in azimuth and cosine about the shading normal. Light below the geometric surface contributes nothing.
inline LobeMoments IntegrateLobeMoments(DistributionWidths widths,
                                        const BrushFrame& frame,
                                        const SurfaceView& surface,
                                        const MomentAxes& axes)
{
    constexpr usize COSINE_INTERVALS = 256;
    constexpr usize AZIMUTH_INTERVALS = 256;
    constexpr float64 SOLID_ANGLE_PER_CELL = math::kTau / (COSINE_INTERVALS * AZIMUTH_INTERVALS);
    LobeMoments moments;
    for (usize row = 0; row < COSINE_INTERVALS; ++row)
    {
        const float64 cosine = (static_cast<float64>(row) + 0.5) / COSINE_INTERVALS;
        const float64 radius = std::sqrt(1 - cosine * cosine);
        for (usize column = 0; column < AZIMUTH_INTERVALS; ++column)
        {
            const float64 angle = math::kTau * (static_cast<float64>(column) + 0.5) / AZIMUTH_INTERVALS;
            const math::Vector3d lightWorld = frame.TangentWorld * (radius * std::cos(angle)) +
                                              frame.BitangentWorld * (radius * std::sin(angle)) +
                                              frame.NormalWorld * cosine;
            if (math::Dot(lightWorld, surface.GeometricNormalWorld) <= 0)
            {
                continue;
            }
            const float64 weight =
                EvaluateWhiteLobe(widths, frame, {surface.ViewWorld, lightWorld}) * SOLID_ANGLE_PER_CELL;
            const float64 first = math::Dot(lightWorld, axes.FirstWorld);
            const float64 second = math::Dot(lightWorld, axes.SecondWorld);
            moments.Energy += weight;
            moments.MeanFirst += weight * first;
            moments.MeanSecond += weight * second;
            moments.FirstFirst += weight * first * first;
            moments.SecondSecond += weight * second * second;
            moments.FirstSecond += weight * first * second;
        }
    }
    moments.MeanFirst /= moments.Energy;
    moments.MeanSecond /= moments.Energy;
    moments.FirstFirst /= moments.Energy;
    moments.SecondSecond /= moments.Energy;
    moments.FirstSecond /= moments.Energy;
    return moments;
}
} // namespace ludus::renderer_tests
