#include "internal/element_placement.hpp"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::runtime::world_data::internal
{
namespace
{
using foundation::math::Affine3;
using foundation::math::Vector3;
using foundation::math::Vector3d;

[[nodiscard]] Vector3d Widen(Vector3 value) noexcept
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}

/// Binary64 copy of a pose.
struct Placement final
{
    Vector3d AxisX;
    Vector3d AxisY;
    Vector3d AxisZ;
    Vector3d Origin;

    explicit Placement(const Affine3& entityToWorld) noexcept
        : AxisX(Widen(entityToWorld.Columns[0])), AxisY(Widen(entityToWorld.Columns[1])),
          AxisZ(Widen(entityToWorld.Columns[2])), Origin(Widen(entityToWorld.Translation))
    {
    }

    [[nodiscard]] Vector3d ToWorldVector(Vector3d vectorLocal) const noexcept
    {
        return AxisX * vectorLocal.X + AxisY * vectorLocal.Y + AxisZ * vectorLocal.Z;
    }
};

/// Store a World vector in the field's type. False when it does not fit.
[[nodiscard]] bool StoreVector(Vector3d vectorWorld, HostType type, HostValue* outLanes) noexcept
{
    const StaticArray<float64, SPATIAL_LANES> numbers{{vectorWorld.X, vectorWorld.Y, vectorWorld.Z}};
    for (usize lane = 0; lane < numbers.GetSize(); ++lane)
    {
        float64 number = numbers[lane];
        if (type == HostType::Float32)
        {
            foundation::float32 rounded = 0;
            if (foundation::math::TryConvertToFloat32(number, rounded) == false)
            {
                return false;
            }
            number = static_cast<float64>(rounded);
        }
        if (foundation::math::IsFinite(number) == false)
        {
            return false;
        }
        outLanes[lane].Number = number;
    }
    return true;
}
} // namespace

bool CanFollowDirections(const Affine3& entityToWorld) noexcept
{
    const Placement placement(entityToWorld);
    const float64 x = foundation::math::LengthSquared(placement.AxisX);
    const float64 y = foundation::math::LengthSquared(placement.AxisY);
    const float64 z = foundation::math::LengthSquared(placement.AxisZ);
    const float64 tolerance = x * UNIT_TOLERANCE;
    return x > 0 && foundation::math::Abs(x - y) <= tolerance && foundation::math::Abs(x - z) <= tolerance &&
           foundation::math::Abs(foundation::math::Dot(placement.AxisX, placement.AxisY)) <= tolerance &&
           foundation::math::Abs(foundation::math::Dot(placement.AxisY, placement.AxisZ)) <= tolerance &&
           foundation::math::Abs(foundation::math::Dot(placement.AxisZ, placement.AxisX)) <= tolerance &&
           foundation::math::Dot(foundation::math::Cross(placement.AxisX, placement.AxisY), placement.AxisZ) > 0;
}

bool PlaceElements(const ElementDefinition& definition,
                   const Affine3& entityToWorld,
                   Array<HostValue>& inoutLanes,
                   usize& outFailed) noexcept
{
    const Placement placement(entityToWorld);
    for (usize first = 0; first < inoutLanes.GetSize(); first += definition.LaneCount)
    {
        for (usize i = 0; i < definition.FieldCount; ++i)
        {
            const ElementField& field = definition.Fields[i];
            if (field.Kind == WorldElementFieldKind::Value)
            {
                continue;
            }
            HostValue* lanes = inoutLanes.GetData() + first + field.FirstLane;
            const Vector3d vectorWorld = placement.ToWorldVector({lanes[0].Number, lanes[1].Number, lanes[2].Number});
            const Vector3d placed = field.Kind == WorldElementFieldKind::Point
                                        ? vectorWorld + placement.Origin
                                        : vectorWorld * (1 / foundation::math::Length(vectorWorld));
            if (StoreVector(placed, field.Type, lanes) == false)
            {
                outFailed = first / definition.LaneCount;
                return false;
            }
        }
    }
    return true;
}
} // namespace ludus::runtime::world_data::internal
