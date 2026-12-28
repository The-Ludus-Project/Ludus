#pragma once

// Moves extracted elements from their source's space to World space.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/transform.hpp>

#include "element_definition.hpp"

namespace ludus::runtime::world_data::internal
{
/// Largest error of a squared direction length, and of a pose's axes relative to its squared scale.
/// It admits the rounding of composed binary32 rotations.
inline constexpr float64 UNIT_TOLERANCE = 1e-4;

/// Whether unit directions can follow a pose: a rotation with a uniform positive scale.
[[nodiscard]] bool CanFollowDirections(const foundation::math::Affine3& entityToWorld) noexcept;

/// Transform the points and directions of consecutive elements in binary64. Values stay as they are.
/// @param inoutLanes Local lanes on input, World lanes on success and partial results on failure.
/// @param outFailed Element that left the range of its field type. Written on failure only.
/// @pre CanFollowDirections when the definition has a direction.
[[nodiscard]] bool PlaceElements(const ElementDefinition& definition,
                                 const foundation::math::Affine3& entityToWorld,
                                 Array<HostValue>& inoutLanes,
                                 usize& outFailed) noexcept;
} // namespace ludus::runtime::world_data::internal
