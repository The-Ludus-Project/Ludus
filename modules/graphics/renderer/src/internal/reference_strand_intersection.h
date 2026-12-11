#pragma once

#include "../../shaders/reference_strand_layout.h"

#include <ludus/foundation/math/cubic.hpp>
#include <ludus/foundation/math/geometry.hpp>

namespace ludus::graphics::renderer::internal
{
/// One cubic sweep of normal-plane discs with linearly interpolated radius.
/// Adjacent spans of the same strand omit their caps at shared endpoints.
struct ReferenceStrandSpan final
{
    foundation::math::CubicBezier3 CurveWorld;
    foundation::float32 StartRadiusWorld = 0;
    foundation::float32 EndRadiusWorld = 0;
    foundation::uint32 Strand = 0;
    foundation::uint32 Caps = 0;
};
static_assert(sizeof(ReferenceStrandSpan) == LUDUS_REFERENCE_STRAND_SPAN_WORDS * sizeof(foundation::math::Vector4));

struct ReferenceStrandRay final
{
    foundation::math::Ray3 RayWorld;
    foundation::float32 MinimumDistanceWorld = 0;
    foundation::float32 MaximumDistanceWorld = 0;
};

enum class ReferenceStrandIntersection : foundation::uint8
{
    Miss = LUDUS_REFERENCE_STRAND_MISS,
    Hit = LUDUS_REFERENCE_STRAND_HIT,
    Unresolved = LUDUS_REFERENCE_STRAND_UNRESOLVED,
};

struct ReferenceStrandHit final
{
    foundation::math::Vector3 TangentWorld;
    foundation::math::Vector3 NormalWorld;
    foundation::float32 DistanceWorld = 0;
    foundation::float32 Parameter = 0;
    foundation::float32 SignedOffset = 0;
    foundation::uint32 Strand = 0;
    foundation::uint32 Primitive = 0;
    bool IsCap = false;
};

/// Intersect a finite, regular, admitted sweep with a unit ray. Requires positive
/// endpoint radii and finite coordinates. A continuum, fold or exhausted query
/// reports Unresolved when it could obscure the nearest hit. Sets the hit only
/// on Hit. Distance bounds include their endpoints.
[[nodiscard]] ReferenceStrandIntersection IntersectReferenceStrand(const ReferenceStrandSpan& span,
                                                                   const ReferenceStrandRay& ray,
                                                                   ReferenceStrandHit& outHit) noexcept;
} // namespace ludus::graphics::renderer::internal
