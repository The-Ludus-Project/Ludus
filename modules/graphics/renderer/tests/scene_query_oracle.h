#pragma once

// Independent CPU oracle of scene query interface v2 (scene_query.slang) for the triangle provider: a float64 full
// scan of the packed triangles, with no hierarchy, over the closed interval [MinimumDistance, MaximumDistance], the
// renderer's fixed-mip alpha-mask policy, primitive exclusions and the v2 exact-tie order (stable source identity,
// instance, mesh-local primitive, packed index). It also spells the expected hit record header. Test-only.
// Thanks to Sven Woop, Carsten Benthin and Ingo Wald, "Watertight Ray/Triangle Intersection", JCGT 2(1), 2013,
// section 3, https://jcgt.org/published/0002/01/05/paper.pdf, for the sheared edge test, evaluated here in float64.

#include "../src/internal/reference_data.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::graphics::renderer::testing
{
/// Primitives one oracle query may exclude, as ScenePrimitiveExclusions holds.
inline constexpr foundation::usize SCENE_QUERY_ORACLE_EXCLUSION_CAPACITY = 2;
/// Packed triangle index of no triangle (SCENE_INVALID_INDEX).
inline constexpr foundation::uint32 SCENE_QUERY_ORACLE_NO_TRIANGLE = ~foundation::uint32{0};

/// A ray of the oracle: a unit direction and the closed distance interval, in metres.
struct SceneQueryOracleRay final
{
    foundation::math::Vector3d OriginWorld{};
    foundation::math::Vector3d DirectionWorld{};
    foundation::float64 MinimumDistanceWorld = 0;
    foundation::float64 MaximumDistanceWorld = 0;
};

/// The oracle's answer: the accepted triangle, or SCENE_QUERY_ORACLE_NO_TRIANGLE for a miss or a clear segment.
struct SceneQueryOracleHit final
{
    foundation::uint32 Triangle = SCENE_QUERY_ORACLE_NO_TRIANGLE;
    foundation::float64 DistanceWorld = 0;
    foundation::float64 BarycentricU = 0; ///< Weight of the triangle's second corner.
    foundation::float64 BarycentricV = 0; ///< Weight of the triangle's third corner.
    bool IsFrontFace = false;             ///< The geometric normal faces against the ray.
};

/// True when packed triangle candidate precedes chosen in the v2 exact-distance order: lower source identity, then
/// instance, then mesh-local primitive, then packed index. Any triangle precedes SCENE_QUERY_ORACLE_NO_TRIANGLE.
[[nodiscard]] bool IsSceneQueryTieBefore(const internal::ReferenceSceneData& scene,
                                         foundation::uint32 candidate,
                                         foundation::uint32 chosen) noexcept;

/// Closest accepted triangle over the closed interval, or the first certified blocker for isVisibility, skipping the
/// excluded packed indices (SCENE_QUERY_ORACLE_NO_TRIANGLE for an unused slot). Masked triangles whose alpha falls
/// below the cutoff are transparent, exactly as for the renderer's traversal.
[[nodiscard]] SceneQueryOracleHit TraceSceneQueryOracle(
    const internal::ReferenceSceneData& scene,
    const SceneQueryOracleRay& ray,
    const foundation::StaticArray<foundation::uint32, SCENE_QUERY_ORACLE_EXCLUSION_CAPACITY>& excludedTriangles,
    bool isVisibility) noexcept;

/// The header bits EncodeSceneHitRecord writes (scene_query_layout.h) for a result (SceneQuery value), codec,
/// payload word count, sidedness and the producing view's representation bits.
[[nodiscard]] foundation::uint32 MakeSceneHitRecordHeader(foundation::uint32 result,
                                                          foundation::uint32 codec,
                                                          foundation::uint32 payloadWords,
                                                          bool isFrontFace,
                                                          foundation::uint32 view) noexcept;
} // namespace ludus::graphics::renderer::testing
