#pragma once

// Closed-form intersection of a rounded box, independent of the field march it checks (issue 3686). The solid is the
// union of three boxes, twelve edge cylinders and eight corner spheres, and it is convex, so a ray enters it at the
// smallest entry and leaves it at the largest exit of the pieces it meets. No distance field is evaluated. Test-only.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/bounded_field.hpp>

#include <cmath>
#include <limits>

namespace ludus::graphics::renderer::testing
{
inline constexpr foundation::usize FIELD_AXES = 3;
using FieldAxes = foundation::StaticArray<foundation::float64, FIELD_AXES>;

/// Closed range of ray parameters inside a convex solid; empty when Near exceeds Far.
struct FieldChord final
{
    foundation::float64 Near = std::numeric_limits<foundation::float64>::infinity();
    foundation::float64 Far = -std::numeric_limits<foundation::float64>::infinity();
};
[[nodiscard]] inline foundation::math::Vector3d ToFieldDouble(foundation::math::Vector3 value) noexcept
{
    return {static_cast<foundation::float64>(value.X),
            static_cast<foundation::float64>(value.Y),
            static_cast<foundation::float64>(value.Z)};
}
/// Solve FieldToWorld's linear part times local = offsetWorld by Cramer's rule.
[[nodiscard]] inline foundation::math::Vector3d SolveFieldLocal(const BoundedField& field,
                                                                foundation::math::Vector3d offsetWorld) noexcept
{
    namespace math = foundation::math;
    const math::Vector3d x = ToFieldDouble(field.FieldToWorld.Columns[0]);
    const math::Vector3d y = ToFieldDouble(field.FieldToWorld.Columns[1]);
    const math::Vector3d z = ToFieldDouble(field.FieldToWorld.Columns[2]);
    const foundation::float64 determinant = math::Dot(x, math::Cross(y, z));
    return {math::Dot(offsetWorld, math::Cross(y, z)) / determinant,
            math::Dot(x, math::Cross(offsetWorld, z)) / determinant,
            math::Dot(x, math::Cross(y, offsetWorld)) / determinant};
}
/// Clip a chord to |origin + t * direction| <= half on one axis.
inline void ClipFieldSlab(foundation::float64 origin,
                          foundation::float64 direction,
                          foundation::float64 half,
                          FieldChord& inoutChord) noexcept
{
    namespace math = foundation::math;
    if (direction == 0)
    {
        inoutChord = math::Abs(origin) <= half ? inoutChord : FieldChord{};
        return;
    }
    const foundation::float64 first = (-half - origin) / direction;
    const foundation::float64 second = (half - origin) / direction;
    inoutChord.Near = math::Max(inoutChord.Near, math::Min(first, second));
    inoutChord.Far = math::Min(inoutChord.Far, math::Max(first, second));
}
/// Extend a union's chord by one convex piece's.
inline void MergeFieldChord(const FieldChord& piece, FieldChord& inoutUnion) noexcept
{
    namespace math = foundation::math;
    if (piece.Near <= piece.Far)
    {
        inoutUnion.Near = math::Min(inoutUnion.Near, piece.Near);
        inoutUnion.Far = math::Max(inoutUnion.Far, piece.Far);
    }
}
/// Chord of a quadratic a t^2 + 2 b t + c <= 0.
[[nodiscard]] inline FieldChord
SolveFieldQuadratic(foundation::float64 a, foundation::float64 b, foundation::float64 c) noexcept
{
    constexpr foundation::float64 UNBOUNDED = std::numeric_limits<foundation::float64>::infinity();
    if (a == 0)
    {
        return c <= 0 ? FieldChord{-UNBOUNDED, UNBOUNDED} : FieldChord{};
    }
    const foundation::float64 discriminant = b * b - a * c;
    if (discriminant < 0)
    {
        return {};
    }
    const foundation::float64 root = std::sqrt(discriminant);
    return {(-b - root) / a, (-b + root) / a};
}
/// Chord of the whole line through the ray in a field, in world metres.
[[nodiscard]] inline FieldChord IntersectFieldLine(const BoundedField& field, const BoundedFieldRay& ray) noexcept
{
    namespace math = foundation::math;
    using foundation::float64;
    using foundation::usize;
    constexpr float64 UNBOUNDED = std::numeric_limits<float64>::infinity();
    const math::Vector3d originLocal =
        SolveFieldLocal(field, ray.OriginWorld - ToFieldDouble(field.FieldToWorld.Translation));
    const math::Vector3d directionLocal = SolveFieldLocal(field, ray.DirectionWorld);
    const FieldAxes origin{{originLocal.X, originLocal.Y, originLocal.Z}};
    const FieldAxes direction{{directionLocal.X, directionLocal.Y, directionLocal.Z}};
    const FieldAxes half{{static_cast<float64>(field.HalfExtent.X),
                          static_cast<float64>(field.HalfExtent.Y),
                          static_cast<float64>(field.HalfExtent.Z)}};
    const float64 radius = static_cast<float64>(field.Radius);
    FieldChord result;
    for (usize grown = 0; grown < FIELD_AXES; ++grown)
    {
        FieldChord box{-UNBOUNDED, UNBOUNDED};
        for (usize axis = 0; axis < FIELD_AXES; ++axis)
        {
            ClipFieldSlab(origin[axis], direction[axis], half[axis] + (axis == grown ? radius : 0), box);
        }
        MergeFieldChord(box, result);
    }
    for (const float64 signFirst : {-1.0, 1.0})
    {
        for (const float64 signSecond : {-1.0, 1.0})
        {
            for (usize along = 0; along < FIELD_AXES; ++along)
            {
                const usize first = (along + 1) % FIELD_AXES;
                const usize second = (along + 2) % FIELD_AXES;
                const float64 offsetFirst = origin[first] - signFirst * half[first];
                const float64 offsetSecond = origin[second] - signSecond * half[second];
                FieldChord cylinder =
                    SolveFieldQuadratic(direction[first] * direction[first] + direction[second] * direction[second],
                                        offsetFirst * direction[first] + offsetSecond * direction[second],
                                        offsetFirst * offsetFirst + offsetSecond * offsetSecond - radius * radius);
                ClipFieldSlab(origin[along], direction[along], half[along], cylinder);
                MergeFieldChord(cylinder, result);
            }
            for (const float64 signThird : {-1.0, 1.0})
            {
                const math::Vector3d offset{origin[0] - signFirst * half[0],
                                            origin[1] - signSecond * half[1],
                                            origin[2] - signThird * half[2]};
                MergeFieldChord(SolveFieldQuadratic(math::Dot(directionLocal, directionLocal),
                                                    math::Dot(offset, directionLocal),
                                                    math::Dot(offset, offset) - radius * radius),
                                result);
            }
        }
    }
    return result;
}
/// Exact first boundary crossing of a ray with a field.
struct FieldReferenceHit final
{
    bool IsHit = false;
    foundation::float64 DistanceWorld = 0;
    foundation::math::Vector3d NormalWorld{}; ///< Outward unit normal.
    bool IsFrontFace = false;
};
/// Outward world normal at a local surface position: the offset from the nearest point of the unrounded box, or the
/// nearest face where the position lies on that box.
[[nodiscard]] inline foundation::math::Vector3d GetFieldReferenceNormal(const BoundedField& field,
                                                                        foundation::math::Vector3d position) noexcept
{
    namespace math = foundation::math;
    using foundation::float64;
    using foundation::usize;
    const FieldAxes value{{position.X, position.Y, position.Z}};
    const FieldAxes half{{static_cast<float64>(field.HalfExtent.X),
                          static_cast<float64>(field.HalfExtent.Y),
                          static_cast<float64>(field.HalfExtent.Z)}};
    FieldAxes offset{};
    float64 squared = 0;
    usize nearest = 0;
    for (usize axis = 0; axis < FIELD_AXES; ++axis)
    {
        offset[axis] = value[axis] - math::Clamp(value[axis], -half[axis], half[axis]);
        squared += offset[axis] * offset[axis];
        nearest = half[axis] - math::Abs(value[axis]) < half[nearest] - math::Abs(value[nearest]) ? axis : nearest;
    }
    // A sharp box has no offset; anything this short is rounding.
    constexpr float64 ROUNDING_SQUARED = 1e-18;
    if (squared < ROUNDING_SQUARED)
    {
        offset = {};
        offset[nearest] = value[nearest] < 0 ? -1 : 1;
    }
    const math::Vector3d x = ToFieldDouble(field.FieldToWorld.Columns[0]);
    const math::Vector3d y = ToFieldDouble(field.FieldToWorld.Columns[1]);
    const math::Vector3d z = ToFieldDouble(field.FieldToWorld.Columns[2]);
    // Cofactors transform normals; the determinant's sign keeps them outward under a mirroring transform.
    const float64 orientation = math::Dot(x, math::Cross(y, z)) < 0 ? -1 : 1;
    const math::Vector3d normal =
        (math::Cross(y, z) * offset[0] + math::Cross(z, x) * offset[1] + math::Cross(x, y) * offset[2]) * orientation;
    return normal * (1 / std::sqrt(math::Dot(normal, normal)));
}
[[nodiscard]] inline FieldReferenceHit IntersectFieldReference(const BoundedField& field,
                                                               const BoundedFieldRay& ray) noexcept
{
    namespace math = foundation::math;
    const FieldChord chord = IntersectFieldLine(field, ray);
    FieldReferenceHit result;
    if ((chord.Near <= chord.Far) == false)
    {
        return result;
    }
    result.IsFrontFace = chord.Near >= ray.MinimumDistanceWorld;
    result.DistanceWorld = result.IsFrontFace == true ? chord.Near : chord.Far;
    result.IsHit = result.DistanceWorld >= ray.MinimumDistanceWorld && result.DistanceWorld <= ray.MaximumDistanceWorld;
    result.NormalWorld =
        GetFieldReferenceNormal(field,
                                SolveFieldLocal(field,
                                                ray.OriginWorld + ray.DirectionWorld * result.DistanceWorld -
                                                    ToFieldDouble(field.FieldToWorld.Translation)));
    return result;
}
} // namespace ludus::graphics::renderer::testing
