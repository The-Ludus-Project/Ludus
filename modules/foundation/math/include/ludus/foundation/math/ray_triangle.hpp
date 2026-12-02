#pragma once

// Where a ray from a point meets a triangle, in single precision, with the triangle's barycentrics.
//
// The plane is intersected first and the hit point is then expressed in the triangle's barycentrics through the
// unnormalized normal, so the parallel, behind-the-origin and outside-the-triangle cases reject separately. Ludus's
// polygonal-light-sampling and ris-projected-solid-angle templates map a sampled direction to a point on an emissive
// triangle with it. The shader port with the same operations and arithmetic order is shaders/ray_triangle.slang;
// tests/sdk_consumer/random_parity_corpus.h compares the two. See docs/modules/foundation/math.md.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/vector.hpp>

namespace ludus::foundation::math
{
using core::float32;

/// @brief Find where the ray origin + t direction, t > 0, meets the triangle (position0, position1, position2).
///
/// Every operation is FP32. The ray meets the triangle's plane at t = dot(n, position0 - origin) / dot(n, direction),
/// with n = cross(position1 - position0, position2 - position0); the hit is then inside the triangle when both
/// barycentrics are nonnegative and sum to at most 1. Points on an edge or vertex count as inside.
///
/// @param origin Ray origin, in any space shared with the positions.
/// @param direction Ray direction; any finite nonzero length, and outDistance is in units of it.
/// @param position0 First vertex, the barycentric origin.
/// @param position1 Second vertex; outBarycentric.X is its weight.
/// @param position2 Third vertex; outBarycentric.Y is its weight.
/// @param outDistance The ray parameter t of the hit, finite and positive; 0 on a miss.
/// @param outBarycentric Weights of position1 and position2 at the hit; zero on a miss.
/// @return False, with zero outputs, for a degenerate triangle, a direction parallel to the plane or not finite, a
/// plane at or behind the origin, a nonfinite intermediate or a point outside the triangle.
/// @note Pure function with no allocation or thread affinity.
[[nodiscard]] bool TryIntersectRayTriangle(Vector3 origin,
                                           Vector3 direction,
                                           Vector3 position0,
                                           Vector3 position1,
                                           Vector3 position2,
                                           float32& outDistance,
                                           Vector2& outBarycentric) noexcept;
} // namespace ludus::foundation::math
