#pragma once

#include <ludus/foundation/math/geometry.hpp>

namespace ludus::graphics::renderer::internal
{
/// Largest primitive count a BVH leaf may hold; larger ranges always split.
inline constexpr foundation::uint32 REFERENCE_BVH_MAX_LEAF_PRIMITIVES = 4;
/// Deepest leaf. Traversal keeps at most one deferred sibling per level.
inline constexpr foundation::uint32 REFERENCE_BVH_MAX_DEPTH = 48;

struct ReferenceBvhNode final
{
    foundation::math::Aabb3 Bounds;
    foundation::uint32 Left = 0;
    foundation::uint32 Right = 0;
    foundation::uint32 First = 0;
    foundation::uint32 Count = 0;
    /// For interior nodes, lower centroids went to Left along this axis (0–2).
    foundation::uint32 SplitAxis = 0;
};
} // namespace ludus::graphics::renderer::internal
