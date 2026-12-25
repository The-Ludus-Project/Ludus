#include "internal/bounded_field.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <cmath>
#include <limits>

// Bounded field queries in binary64, step for step the method of the shader provider (scene_field.lusl).
//
// Thanks to John C. Hart, "Sphere Tracing: A Geometric Method for the Antialiased Ray Tracing of Implicit Surfaces",
// The Visual Computer 12 (1996), pp. 527-545, https://doi.org/10.1007/s003710050084, for bounding each step by the
// field's Lipschitz constant, and to Inigo Quilez, "Distance functions",
// https://iquilezles.org/articles/distfunctions/, for the exact rounded-box distance. Ludus steps farther than Hart: a
// rounded box is convex, so the field along a ray is convex and its tangent reaches zero no later than the field does.
// That tangent step is never shorter than the Lipschitz step, converges on a tangent ray, and a rising field proves a
// miss. An evaluator that is not convex must use the Lipschitz step alone.
namespace ludus::graphics::renderer
{
using namespace foundation;
namespace
{
constexpr usize AXES = 3;
constexpr float64 ROUNDING = static_cast<float64>(LUDUS_FIELD_RELATIVE_ROUNDING);
using Coordinates = StaticArray<float64, AXES>;

math::Vector3d ToDouble(math::Vector3 value) noexcept
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}
/// The field in the units its evaluation needs.
struct RoundedBox final
{
    math::Vector3d HalfExtent{};
    float64 Radius = 0;
};
struct FieldSample final
{
    float64 Distance = 0;
    math::Vector3d Gradient{}; ///< Unit outward gradient; one of the candidates where the field has several.
};
FieldSample EvaluateRoundedBox(const RoundedBox& box, math::Vector3d position) noexcept
{
    const math::Vector3d offset{math::Abs(position.X) - box.HalfExtent.X,
                                math::Abs(position.Y) - box.HalfExtent.Y,
                                math::Abs(position.Z) - box.HalfExtent.Z};
    const math::Vector3d outside{math::Max(offset.X, 0.0), math::Max(offset.Y, 0.0), math::Max(offset.Z, 0.0)};
    const float64 outsideLength = std::sqrt(math::Dot(outside, outside));
    const float64 nearest = math::Max(offset.X, math::Max(offset.Y, offset.Z));
    FieldSample result;
    result.Distance = outsideLength + math::Min(nearest, 0.0) - box.Radius;
    math::Vector3d magnitude;
    if (outsideLength > 0)
    {
        magnitude = outside * (1 / outsideLength);
    }
    else
    {
        magnitude = offset.X == nearest   ? math::Vector3d{1, 0, 0}
                    : offset.Y == nearest ? math::Vector3d{0, 1, 0}
                                          : math::Vector3d{0, 0, 1};
    }
    result.Gradient = {position.X < 0 ? -magnitude.X : magnitude.X,
                       position.Y < 0 ? -magnitude.Y : magnitude.Y,
                       position.Z < 0 ? -magnitude.Z : magnitude.Z};
    return result;
}
/// One ray in field space. Its parameter stays the world distance, so the direction is not unit there.
struct LocalRay final
{
    math::Vector3d Origin{};
    math::Vector3d Direction{};
    float64 Minimum = 0;
    float64 Maximum = 0;
};
struct MarchResult final
{
    BoundedFieldStatus Status = BoundedFieldStatus::Miss;
    float64 DistanceWorld = 0;
    math::Vector3d PositionLocal{};
    math::Vector3d GradientLocal{};
    uint32 Steps = 0;
};
/// Part of a ray inside the bounds.
struct RayRange final
{
    float64 Near = 0;
    float64 Far = 0;
};
/// Clip the ray's interval to the box of half extents extent. False when nothing is left.
bool TryClipToBounds(const LocalRay& ray, math::Vector3d extent, RayRange& outRange) noexcept
{
    const Coordinates origin{{ray.Origin.X, ray.Origin.Y, ray.Origin.Z}};
    const Coordinates direction{{ray.Direction.X, ray.Direction.Y, ray.Direction.Z}};
    const Coordinates half{{extent.X, extent.Y, extent.Z}};
    float64 near = ray.Minimum;
    float64 far = std::numeric_limits<float64>::infinity();
    for (usize axis = 0; axis < AXES; ++axis)
    {
        if (direction[axis] == 0)
        {
            if (math::Abs(origin[axis]) > half[axis])
            {
                return false;
            }
            continue;
        }
        const float64 lower = (-half[axis] - origin[axis]) / direction[axis];
        const float64 upper = (half[axis] - origin[axis]) / direction[axis];
        near = math::Max(near, math::Min(lower, upper));
        far = math::Min(far, math::Max(lower, upper));
    }
    outRange = {near, far};
    return near <= far && near <= ray.Maximum;
}
/// March one field to its first intersection of the interval. baseTolerance is the field's own convergence tolerance.
MarchResult March(const RoundedBox& box, float64 baseTolerance, const LocalRay& ray, uint32 maximumSteps) noexcept
{
    MarchResult result;
    const math::Vector3d extent = box.HalfExtent + math::Vector3d{box.Radius, box.Radius, box.Radius};
    const float64 speed = math::Length(ray.Direction);
    // Coordinates on the ray inside the bounds are at most this large, which bounds the rounding of every evaluation.
    const float64 reach = 2 * math::Length(ray.Origin) + math::Length(extent);
    const float64 tolerance = math::Max(baseTolerance, ROUNDING * reach);
    RayRange range;
    if ((speed > 0) == false ||
        TryClipToBounds(ray, extent + math::Vector3d{tolerance, tolerance, tolerance}, range) == false)
    {
        return result;
    }
    const auto evaluate = [&box, &ray](float64 distance) noexcept {
        return EvaluateRoundedBox(box, ray.Origin + ray.Direction * distance);
    };
    float64 distance = range.Near;
    // Everything on the ray before this distance is certified to hold no surface.
    float64 clear = range.Near;
    float64 side = 1;
    FieldSample sample = evaluate(distance);
    result.Steps = 1;
    if (sample.Distance < -tolerance)
    {
        // From inside, the surface ahead is the far one. March back to it from the bounds, where the field is positive.
        clear = range.Near - sample.Distance / speed;
        distance = range.Far;
        side = -1;
    }
    bool isEvaluated = side > 0;
    for (;;)
    {
        if (isEvaluated == false)
        {
            if (result.Steps >= maximumSteps)
            {
                result.Status = BoundedFieldStatus::StepBudget;
                result.DistanceWorld = clear;
                result.PositionLocal = ray.Origin + ray.Direction * clear;
                return result;
            }
            sample = evaluate(distance);
            ++result.Steps;
        }
        isEvaluated = false;
        const float64 slope = math::Dot(sample.Gradient, ray.Direction) * side;
        if (sample.Distance > 0 && slope >= 0)
        {
            // The field along the ray is convex and already rising, so it never returns to zero. Marching back from
            // the bounds cannot get here, because the ray starts inside; only lost precision could, and it decides
            // nothing.
            if (side < 0)
            {
                result.Status = BoundedFieldStatus::StepBudget;
                result.DistanceWorld = clear;
                result.PositionLocal = ray.Origin + ray.Direction * clear;
            }
            return result;
        }
        if (sample.Distance <= tolerance)
        {
            break;
        }
        distance -= side * sample.Distance / slope;
        clear = side > 0 ? distance : clear;
        if (side > 0 && (distance > range.Far || distance > ray.Maximum))
        {
            return result;
        }
    }
    // One more tangent step moves a converged hit from the tolerance band to the surface, unless the ray only grazes
    // it.
    const float64 slope = math::Dot(sample.Gradient, ray.Direction) * side;
    if (slope < 0)
    {
        const float64 polished = distance - side * sample.Distance / slope;
        const FieldSample refined = evaluate(polished);
        if (polished >= ray.Minimum && math::Abs(refined.Distance) < math::Abs(sample.Distance))
        {
            distance = polished;
            sample = refined;
        }
    }
    if (distance > ray.Maximum)
    {
        return result;
    }
    result.Status = BoundedFieldStatus::Hit;
    result.DistanceWorld = distance;
    result.PositionLocal = ray.Origin + ray.Direction * distance - sample.Gradient * sample.Distance;
    result.GradientLocal = sample.Gradient;
    return result;
}
/// Whether the field crosses zero along its gradient: a symmetric difference must confirm at least half of the slope.
bool IsGradientConfirmed(const RoundedBox& box, const MarchResult& hit, float64 baseTolerance) noexcept
{
    const float64 probe = baseTolerance * static_cast<float64>(LUDUS_FIELD_NORMAL_PROBE_TOLERANCES);
    const float64 change = EvaluateRoundedBox(box, hit.PositionLocal + hit.GradientLocal * probe).Distance -
                           EvaluateRoundedBox(box, hit.PositionLocal - hit.GradientLocal * probe).Distance;
    return change >= probe;
}
RoundedBox GetRoundedBox(const BoundedField& field) noexcept
{
    return {ToDouble(field.HalfExtent), static_cast<float64>(field.Radius)};
}
MarchResult
TraceField(const BoundedField& field, const internal::BoundedFieldMarch& march, const BoundedFieldRay& ray) noexcept
{
    const math::Matrix3& rows = march.WorldToFieldRows;
    const auto toLocal = [&rows](math::Vector3d offsetWorld) noexcept {
        return math::Vector3d{math::Dot(ToDouble(rows.Columns[0]), offsetWorld),
                              math::Dot(ToDouble(rows.Columns[1]), offsetWorld),
                              math::Dot(ToDouble(rows.Columns[2]), offsetWorld)};
    };
    const LocalRay local{toLocal(ray.OriginWorld - ToDouble(field.FieldToWorld.Translation)),
                         toLocal(ray.DirectionWorld),
                         ray.MinimumDistanceWorld,
                         ray.MaximumDistanceWorld};
    return March(GetRoundedBox(field), static_cast<float64>(march.Tolerance), local, field.MaximumSteps);
}
BoundedFieldHit MakeHit(const BoundedField& field,
                        usize index,
                        const internal::BoundedFieldMarch& march,
                        const BoundedFieldRay& ray,
                        const MarchResult& result) noexcept
{
    BoundedFieldHit hit;
    hit.Index = static_cast<uint32>(index);
    hit.SourceId = field.SourceId;
    hit.DistanceWorld = result.DistanceWorld;
    hit.PositionWorld = ray.OriginWorld + ray.DirectionWorld * result.DistanceWorld;
    hit.Steps = result.Steps;
    if (result.Status == BoundedFieldStatus::Hit &&
        IsGradientConfirmed(GetRoundedBox(field), result, static_cast<float64>(march.Tolerance)) == true)
    {
        // The inverse transpose keeps the outside in front under a mirroring transform.
        const math::Matrix3& rows = march.WorldToFieldRows;
        const math::Vector3d normal = ToDouble(rows.Columns[0]) * result.GradientLocal.X +
                                      ToDouble(rows.Columns[1]) * result.GradientLocal.Y +
                                      ToDouble(rows.Columns[2]) * result.GradientLocal.Z;
        hit.NormalWorld = normal * (1 / math::Length(normal));
        hit.IsFrontFace = math::Dot(normal, ray.DirectionWorld) < 0;
    }
    return hit;
}
} // namespace
bool internal::TryPrepareBoundedField(const BoundedField& field, BoundedFieldMarch& outMarch) noexcept
{
    BoundedFieldMarch march;
    if (IsBoundedFieldValid(field) == false ||
        math::TryNormalMatrix(field.FieldToWorld, {}, march.WorldToFieldRows) != math::MathStatus::Success)
    {
        return false;
    }
    float32 squared = 0;
    for (const math::Vector3 column : field.FieldToWorld.Columns)
    {
        squared += math::Dot(column, column);
    }
    march.UnitLengthWorld = std::sqrt(squared);
    march.Tolerance = math::Max(LUDUS_FIELD_TOLERANCE_WORLD / march.UnitLengthWorld,
                                LUDUS_FIELD_RELATIVE_ROUNDING * math::Length(GetBoundedFieldExtent(field)));
    if (math::IsFinite(march.UnitLengthWorld) == false || (march.UnitLengthWorld > 0) == false ||
        math::IsFinite(march.Tolerance) == false || (march.Tolerance > 0) == false)
    {
        return false;
    }
    outMarch = march;
    return true;
}
bool IsBoundedFieldValid(const BoundedField& field) noexcept
{
    math::Matrix3 normalMatrix;
    const math::Vector3 extent = GetBoundedFieldExtent(field);
    return field.SourceId != 0 && math::IsFinite(extent) == true && field.HalfExtent.X >= 0 &&
           field.HalfExtent.Y >= 0 && field.HalfExtent.Z >= 0 && field.Radius >= 0 &&
           (extent.X > 0 || extent.Y > 0 || extent.Z > 0) && field.MaximumSteps >= 1 &&
           field.MaximumSteps <= MAX_BOUNDED_FIELD_STEPS && math::IsFinite(field.FieldToWorld) == true &&
           math::TryNormalMatrix(field.FieldToWorld, {}, normalMatrix) == math::MathStatus::Success;
}
math::Vector3 GetBoundedFieldExtent(const BoundedField& field) noexcept
{
    return {field.HalfExtent.X + field.Radius, field.HalfExtent.Y + field.Radius, field.HalfExtent.Z + field.Radius};
}
float64 EvaluateBoundedField(const BoundedField& field, math::Vector3d positionLocal) noexcept
{
    return EvaluateRoundedBox(GetRoundedBox(field), positionLocal).Distance;
}
BoundedFieldStatus TraceBoundedFields(BorrowedView<const BoundedField> fields,
                                      const BoundedFieldRay& ray,
                                      BoundedFieldHit& outHit) noexcept
{
    BoundedFieldHit nearest;
    BoundedFieldHit undecided;
    BoundedFieldRay remaining = ray;
    for (usize index = 0; fields.IsValid() == true && index < fields.GetSize(); ++index)
    {
        const BoundedField& field = fields[index];
        internal::BoundedFieldMarch march;
        if (internal::TryPrepareBoundedField(field, march) == false)
        {
            continue;
        }
        const MarchResult result = TraceField(field, march, remaining);
        if (result.Status == BoundedFieldStatus::StepBudget &&
            (undecided.Index == INVALID_BOUNDED_FIELD || result.DistanceWorld < undecided.DistanceWorld))
        {
            undecided = MakeHit(field, index, march, ray, result);
        }
        if (result.Status != BoundedFieldStatus::Hit ||
            (nearest.Index != INVALID_BOUNDED_FIELD && result.DistanceWorld == nearest.DistanceWorld &&
             field.SourceId >= nearest.SourceId))
        {
            continue;
        }
        nearest = MakeHit(field, index, march, ray, result);
        remaining.MaximumDistanceWorld = nearest.DistanceWorld;
    }
    if (undecided.Index != INVALID_BOUNDED_FIELD &&
        (nearest.Index == INVALID_BOUNDED_FIELD || undecided.DistanceWorld <= nearest.DistanceWorld))
    {
        outHit = undecided;
        return BoundedFieldStatus::StepBudget;
    }
    if (nearest.Index == INVALID_BOUNDED_FIELD)
    {
        return BoundedFieldStatus::Miss;
    }
    outHit = nearest;
    return math::Dot(nearest.NormalWorld, nearest.NormalWorld) > 0 ? BoundedFieldStatus::Hit
                                                                   : BoundedFieldStatus::DegenerateNormal;
}
BoundedFieldStatus TestBoundedFieldVisibility(BorrowedView<const BoundedField> fields,
                                              const BoundedFieldRay& ray) noexcept
{
    bool isDecided = true;
    for (usize index = 0; fields.IsValid() == true && index < fields.GetSize(); ++index)
    {
        internal::BoundedFieldMarch march;
        if (internal::TryPrepareBoundedField(fields[index], march) == false)
        {
            continue;
        }
        const MarchResult result = TraceField(fields[index], march, ray);
        if (result.Status == BoundedFieldStatus::Hit)
        {
            return BoundedFieldStatus::Hit;
        }
        isDecided = isDecided == true && result.Status != BoundedFieldStatus::StepBudget;
    }
    return isDecided == true ? BoundedFieldStatus::Miss : BoundedFieldStatus::StepBudget;
}
} // namespace ludus::graphics::renderer
