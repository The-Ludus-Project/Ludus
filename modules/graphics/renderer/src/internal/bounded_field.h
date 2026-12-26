#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/math/matrix.hpp>
#include <ludus/graphics/renderer/bounded_field.hpp>

namespace ludus::graphics::renderer::internal
{
/// The derived march constants of one admitted field, shared by the CPU trace and the packed scene.
struct BoundedFieldMarch final
{
    /// Columns are the rows of the linear world-to-field map, as a normal matrix.
    foundation::math::Matrix3 WorldToFieldRows;
    foundation::float32 Tolerance = 0;       ///< Base convergence tolerance in field units, before the ray's rounding.
    foundation::float32 UnitLengthWorld = 0; ///< Upper bound of the world length of a unit field vector, in metres.
};
/// Derive the march constants of a valid field.
/// @param outMarch Unchanged on failure.
/// @return False for an invalid field or one whose constants are not finite and positive.
[[nodiscard]] bool TryPrepareBoundedField(const BoundedField& field, BoundedFieldMarch& outMarch) noexcept;
} // namespace ludus::graphics::renderer::internal
