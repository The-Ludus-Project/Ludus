#pragma once

#include "../../shaders/reference_strand_layout.h"

#include <ludus/foundation/math/cubic.hpp>
#include <ludus/foundation/math/geometry.hpp>
#include <ludus/graphics/renderer/reference_strand.hpp>

namespace ludus::graphics::renderer::internal
{
using ::ludus::graphics::renderer::ReferenceStrandSpan;
static_assert(REFERENCE_STRAND_START_CAP == LUDUS_REFERENCE_STRAND_CAP_START);
static_assert(REFERENCE_STRAND_END_CAP == LUDUS_REFERENCE_STRAND_CAP_END);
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
