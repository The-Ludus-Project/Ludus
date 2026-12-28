#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/vector.hpp>

// Offline study code for the character's distant mesh level; no engine or SDK target contains it.
//
// Quadric edge collapse after Garland and Heckbert, "Surface Simplification Using Quadric Error Metrics", SIGGRAPH
// 1997. Thanks to Christopher DeCoro and Szymon Rusinkiewicz for "Pose-independent Simplification of Articulated
// Meshes", I3D 2005, https://doi.org/10.1145/1053427.1053430, whose idea of adding the error of representative poses is
// adopted here. Departures: collapses keep one endpoint, so every surviving vertex keeps its authored influences and
// the paper's weight averaging and its transformation of quadrics into one pose are unnecessary; each pose keeps its
// own quadrics.
namespace ludus::character_demo::testing
{
/// Vertex positions of one mesh in one pose.
using PosedPositions = foundation::Array<foundation::math::Vector3>;

/// Collapse edges of a closed manifold until at most triangleBudget triangles remain.
/// @param poses The mesh in every training pose, equally weighted; the bind pose alone gives bind-pose simplification.
/// @param indices Triangle list over the pose vertices.
/// @param outIndices Surviving triangles over the same vertices; no vertex moves and no influence changes.
/// @return False when no valid collapse is left above the budget, an input is empty or storage cannot grow.
[[nodiscard]] bool TrySimplify(foundation::BorrowedView<const PosedPositions> poses,
                               foundation::BorrowedView<const foundation::uint32> indices,
                               foundation::usize triangleBudget,
                               foundation::Array<foundation::uint32>& outIndices) noexcept;
} // namespace ludus::character_demo::testing
