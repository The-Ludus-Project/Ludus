#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/vector.hpp>

#include <cmath>

namespace ludus::renderer_tests
{
using foundation::float32;
using foundation::float64;
using foundation::usize;
namespace math = foundation::math;

struct DistributionWidths final
{
    float64 X;
    float64 Y;
};
inline math::Vector3d NormalizeAnisotropyProbe(math::Vector3d directionWorld)
{
    return directionWorld * (1 / std::sqrt(math::Dot(directionWorld, directionWorld)));
}

inline math::Vector3 ConvertAnisotropyProbe(math::Vector3d directionWorld)
{
    return {static_cast<float32>(directionWorld.X),
            static_cast<float32>(directionWorld.Y),
            static_cast<float32>(directionWorld.Z)};
}

inline float64
EvaluateVisibleNormalDensity(DistributionWidths widths, math::Vector3d viewTangent, math::Vector3d halfTangent)
{
    const float64 viewHalfCosine = math::Dot(viewTangent, halfTangent);
    if (halfTangent.Z <= 0 || viewHalfCosine <= 0)
    {
        return 0;
    }
    const float64 slopeX = halfTangent.X / widths.X;
    const float64 slopeY = halfTangent.Y / widths.Y;
    const float64 scaledLength = slopeX * slopeX + slopeY * slopeY + halfTangent.Z * halfTangent.Z;
    const float64 distribution = 1 / (math::kPi * widths.X * widths.Y * scaledLength * scaledLength);
    const float64 viewSlopeX = widths.X * viewTangent.X / viewTangent.Z;
    const float64 viewSlopeY = widths.Y * viewTangent.Y / viewTangent.Z;
    const float64 masking = 2 / (1 + std::sqrt(1 + viewSlopeX * viewSlopeX + viewSlopeY * viewSlopeY));
    return distribution * masking * viewHalfCosine / viewTangent.Z;
}

// Walter et al., "Microfacet Models for Refraction through Rough Surfaces", Eq. 14,
// https://www.graphics.cornell.edu/~bjw/microfacetbsdf.pdf. Independently recover the
// reflection solid-angle conversion by differentiating h(l) along two unit tangents at l.
inline float64 MeasureReflectionJacobian(math::Vector3d viewWorld, math::Vector3d lightWorld)
{
    constexpr float64 STEP_RADIANS = 1e-5;
    const math::Vector3d firstWorld = NormalizeAnisotropyProbe(math::Cross(math::Vector3d{0, 0, 1}, lightWorld));
    const math::Vector3d secondWorld = math::Cross(lightWorld, firstWorld);
    const auto derivative = [viewWorld, lightWorld](math::Vector3d tangentWorld) {
        const math::Vector3d plusWorld = lightWorld * std::cos(STEP_RADIANS) + tangentWorld * std::sin(STEP_RADIANS);
        const math::Vector3d minusWorld = lightWorld * std::cos(STEP_RADIANS) - tangentWorld * std::sin(STEP_RADIANS);
        return (NormalizeAnisotropyProbe(viewWorld + plusWorld) - NormalizeAnisotropyProbe(viewWorld + minusWorld)) *
               (1 / (2 * STEP_RADIANS));
    };
    return math::Length(math::Cross(derivative(firstWorld), derivative(secondWorld)));
}

/// Independent binary64 single-scattering BRDF with unit Fresnel. Heitz (2014), sections 3.5 and 5.4:
/// correlated Smith masking-shadowing is 1 / (1 + Lambda(view) + Lambda(light)).
inline float64
EvaluateWhiteDirectionalBrdf(DistributionWidths widths, math::Vector3d viewTangent, math::Vector3d lightTangent)
{
    const auto computeLambda = [widths](math::Vector3d directionTangent) {
        const float64 slopeX = widths.X * directionTangent.X / directionTangent.Z;
        const float64 slopeY = widths.Y * directionTangent.Y / directionTangent.Z;
        return 0.5 * (std::sqrt(1 + slopeX * slopeX + slopeY * slopeY) - 1);
    };
    const math::Vector3d halfTangent = NormalizeAnisotropyProbe(viewTangent + lightTangent);
    const float64 slopeX = halfTangent.X / widths.X;
    const float64 slopeY = halfTangent.Y / widths.Y;
    const float64 scaledLength = slopeX * slopeX + slopeY * slopeY + halfTangent.Z * halfTangent.Z;
    const float64 distribution = 1 / (math::kPi * widths.X * widths.Y * scaledLength * scaledLength);
    const float64 maskingShadowing = 1 / (1 + computeLambda(viewTangent) + computeLambda(lightTangent));
    return distribution * maskingShadowing / (4 * viewTangent.Z * lightTangent.Z);
}

struct ReflectionHemisphereMass final
{
    float64 Upper = 0;
    float64 Lower = 0;
};

/// Closed-form upper-hemisphere acceptance probability at exact normal view for unbounded GGX VNDF proposals.
/// With uniform squared disk radius u and azimuth phi, the stretched normal reflects into the upper hemisphere when
/// u < 1 / (1 + alphaX^2 cos^2 phi + alphaY^2 sin^2 phi); averaging over phi gives 1 / sqrt((1 + alphaX^2)(1 +
/// alphaY^2)). Thanks to Henrik Engstad, "Elliptic Stretch", https://engstad.github.io/elliptic-stretch.html.
inline float64 EvaluateAnalyticNormalViewAcceptance(DistributionWidths widths)
{
    return 1 / std::sqrt((1 + widths.X * widths.X) * (1 + widths.Y * widths.Y));
}

/// Integrate the full-sphere weak white furnace of Heitz, JCGT 3(2), 2014, section 3.4,
/// https://jcgt.org/published/0003/02/03/paper.pdf, by midpoint azimuth and cosine quadrature.
inline ReflectionHemisphereMass IntegrateReflectionMass(DistributionWidths widths, math::Vector3d viewTangent)
{
    constexpr usize COSINE_INTERVALS = 384;
    constexpr usize AZIMUTH_INTERVALS = 512;
    constexpr float64 SOLID_ANGLE_PER_CELL = 2 * math::kTau / (AZIMUTH_INTERVALS * COSINE_INTERVALS);
    ReflectionHemisphereMass mass;
    for (usize row = 0; row < COSINE_INTERVALS; ++row)
    {
        const float64 cosine = 2 * (static_cast<float64>(row) + 0.5) / COSINE_INTERVALS - 1;
        const float64 radius = std::sqrt(1 - cosine * cosine);
        for (usize column = 0; column < AZIMUTH_INTERVALS; ++column)
        {
            const float64 angle = math::kTau * (static_cast<float64>(column) + 0.5) / AZIMUTH_INTERVALS;
            const math::Vector3d lightTangent{radius * std::cos(angle), radius * std::sin(angle), cosine};
            const math::Vector3d halfTangent = NormalizeAnisotropyProbe(viewTangent + lightTangent);
            const float64 jacobian = 1 / (4 * math::Dot(viewTangent, halfTangent));
            const float64 density = EvaluateVisibleNormalDensity(widths, viewTangent, halfTangent) * jacobian;
            (cosine > 0 ? mass.Upper : mass.Lower) += density;
        }
    }
    return {mass.Upper * SOLID_ANGLE_PER_CELL, mass.Lower * SOLID_ANGLE_PER_CELL};
}

/// Integrate the visible-normal reflection mass over the stretched half-vector hemisphere in binary64.
/// Because D(h) d(omega_h) = (|A h_s| / pi) d(omega_hs) for h = normalize(A h_s), A = diag(alphaX, alphaY, 1),
/// the integrand has no sharp ridge for elongated lobes such as (0.05, 0.95) at grazing views.
inline ReflectionHemisphereMass IntegrateReflectionMassStretched(DistributionWidths widths, math::Vector3d viewTangent)
{
    constexpr usize COSINE_INTERVALS = 384;
    constexpr usize AZIMUTH_INTERVALS = 512;
    const math::Vector3d unitView = NormalizeAnisotropyProbe(viewTangent);
    const float64 viewSlopeX = widths.X * unitView.X / unitView.Z;
    const float64 viewSlopeY = widths.Y * unitView.Y / unitView.Z;
    const float64 masking = 2 / (1 + std::sqrt(1 + viewSlopeX * viewSlopeX + viewSlopeY * viewSlopeY));
    const float64 scale = 2 * masking / (unitView.Z * COSINE_INTERVALS * AZIMUTH_INTERVALS);
    ReflectionHemisphereMass mass;
    for (usize row = 0; row < COSINE_INTERVALS; ++row)
    {
        const float64 stretchedZ = (static_cast<float64>(row) + 0.5) / COSINE_INTERVALS;
        const float64 radius = std::sqrt(1 - stretchedZ * stretchedZ);
        for (usize column = 0; column < AZIMUTH_INTERVALS; ++column)
        {
            const float64 angle = math::kTau * (static_cast<float64>(column) + 0.5) / AZIMUTH_INTERVALS;
            const math::Vector3d unnormalizedHalf{
                widths.X * radius * std::cos(angle),
                widths.Y * radius * std::sin(angle),
                stretchedZ,
            };
            const float64 stretchedLength = math::Length(unnormalizedHalf);
            const math::Vector3d halfTangent = unnormalizedHalf * (1 / stretchedLength);
            const float64 viewHalfCosine = math::Dot(unitView, halfTangent);
            if (viewHalfCosine <= 0)
            {
                continue;
            }
            const float64 weight = viewHalfCosine * stretchedLength;
            const float64 reflectedZ = 2 * viewHalfCosine * halfTangent.Z - unitView.Z;
            (reflectedZ > 0 ? mass.Upper : mass.Lower) += weight;
        }
    }
    return {mass.Upper * scale, mass.Lower * scale};
}

} // namespace ludus::renderer_tests
