#pragma once

#include "reference_bvh.h"
#include "reference_strand_intersection.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/graphics/rhi/lifetime.h>

namespace ludus::graphics::renderer::internal
{
struct ReferenceStrandScene final
{
    foundation::Array<ReferenceStrandSpan> Spans;
    foundation::Array<foundation::math::Aabb3> PrimitiveBounds;
    foundation::Array<ReferenceBvhNode> Nodes;
    foundation::Array<foundation::uint32> Order;
    foundation::math::Aabb3 Bounds;
    foundation::usize ResidentBytes = 0;
    foundation::usize PeakBuildBytes = 0;
};

/// Validates a finite world-space span and encloses its radius-expanded control hull.
[[nodiscard]] bool TryBoundReferenceStrand(const ReferenceStrandSpan& span,
                                           foundation::math::Aabb3& outBounds) noexcept;

/// Builds a transactionally published compact scene. The byte limit covers the
/// accepted host scene, candidate host storage and the hierarchy build's scratch.
[[nodiscard]] rhi::RasterStatus BuildReferenceStrandScene(foundation::BorrowedView<const ReferenceStrandSpan> spans,
                                                          foundation::usize byteBudget,
                                                          ReferenceStrandScene& inoutScene) noexcept;

/// Internal SAH builder shared with the triangle scene's preparation route.
[[nodiscard]] rhi::RasterStatus BuildReferenceStrandBvh(ReferenceStrandScene& inoutScene) noexcept;

/// Count and encode the compact scene in the shared word layout for compute traversal.
[[nodiscard]] foundation::usize GetReferenceStrandSceneWordCount(const ReferenceStrandScene& scene) noexcept;
[[nodiscard]] bool PackReferenceStrandScene(const ReferenceStrandScene& scene,
                                            foundation::BorrowedView<foundation::math::Vector4> outWords) noexcept;

/// The closest hit in the finite ray interval. A potentially closer ambiguous
/// primitive reports Unresolved, with no hit published. Strand and primitive
/// identities remain stable when the hierarchy partitions its index array.
[[nodiscard]] ReferenceStrandIntersection
TraceReferenceStrandScene(const ReferenceStrandScene& scene,
                          const ReferenceStrandRay& ray,
                          ReferenceStrandHit& outHit,
                          foundation::uint32 excludedPrimitive = LUDUS_REFERENCE_STRAND_NO_PRIMITIVE) noexcept;
} // namespace ludus::graphics::renderer::internal
