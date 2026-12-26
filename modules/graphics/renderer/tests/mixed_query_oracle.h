#pragma once

// Independent CPU oracle of mixed mesh, analytic sphere and unbounded plane queries and of the fixture's path tracer
// (mixed_path_tracer.slang). Triangles use the float64 scan of scene_query_oracle.h; analytic surfaces are solved here
// in float64 by the textbook quadratic in the unscaled ray parameter, not by the provider's method. Distance fields use
// the closed-form rounded box of bounded_field_reference.h, which marches nothing. BSDF values come
// from the renderer's CPU reference functions. Test-only.

#include "../src/internal/reference_data.h"
#include "mixed_query_scene.h"
#include "scene_query_oracle.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::graphics::renderer::testing
{
/// A hit of the mixed oracle.
struct MixedQueryOracleHit final
{
    foundation::uint32 Kind = LUDUS_SCENE_PRIMITIVE_KIND_NONE; ///< NONE for a miss.
    foundation::uint32 Index = 0; ///< Packed triangle, analytic surface, linear cell or field.
    foundation::uint64 SourceId = 0;
    foundation::uint32 GridIndex = 0;
    foundation::uint32 PaletteIndex = 0;
    foundation::float64 DistanceWorld = 0;
    foundation::math::Vector3d PositionWorld{};
    foundation::math::Vector3d NormalWorld{}; ///< Unit front-side geometric normal.
    bool IsFrontFace = false;
};
/// The closest hit over the closed interval with stable ties, or any hit for visibility. excludedKind and excludedIndex
/// name one primitive to skip; NONE skips nothing.
[[nodiscard]] MixedQueryOracleHit TraceMixedQueryOracle(const internal::ReferenceSceneData& scene,
                                                        const MixedQueryScene& source,
                                                        const SceneQueryOracleRay& ray,
                                                        bool isVisibility,
                                                        foundation::uint32 excludedKind,
                                                        foundation::uint32 excludedIndex) noexcept;
/// Random stream of one path, as the GPU recorded it.
struct MixedPathStream final
{
    foundation::math::RandomKey Key{};
    foundation::uint32 SampleIndex = 0;
};
/// One CPU path sample, in the layout of the fixture's MixedPathRecord.
struct MixedPathOracleSample final
{
    foundation::math::Vector3d Radiance{};
    foundation::math::Vector3d DirectLight{};
    foundation::uint32 VertexCount = 0;
    foundation::uint32 LightCount = 0;
    foundation::StaticArray<foundation::uint32, MIXED_PATH_VERTICES> Vertices{};
    bool IsValid = true; ///< False when a reference function rejected its input.
};
/// Trace path item with the fixture's estimator and random addresses.
[[nodiscard]] MixedPathOracleSample TraceMixedPathOracle(const internal::ReferenceSceneData& scene,
                                                         const MixedQueryScene& source,
                                                         foundation::uint32 item,
                                                         const MixedPathStream& stream) noexcept;
} // namespace ludus::graphics::renderer::testing
