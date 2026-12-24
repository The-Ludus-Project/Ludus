#include <ludus/foundation/math/ray_triangle.hpp>
#include <ludus/foundation/math/scalar.hpp>

// shaders/ray_triangle.slang performs the same operations in the same order.
namespace ludus::foundation::math
{
bool TryIntersectRayTriangle(Vector3 origin,
                             Vector3 direction,
                             Vector3 position0,
                             Vector3 position1,
                             Vector3 position2,
                             float32& outDistance,
                             Vector2& outBarycentric) noexcept
{
    outDistance = 0;
    outBarycentric = {};
    const Vector3 edge1 = position1 - position0;
    const Vector3 edge2 = position2 - position0;
    const Vector3 normal = Cross(edge1, edge2);
    const float32 normalLengthSquared = Dot(normal, normal);
    const float32 denominator = Dot(normal, direction);
    // Both comparisons are false for NaN, so a nonfinite normal or direction is rejected here.
    if ((normalLengthSquared > 0) == false || (denominator > 0 || denominator < 0) == false)
    {
        return false;
    }
    const float32 distance = Dot(normal, position0 - origin) / denominator;
    if (IsFinite(distance) == false || (distance > 0) == false)
    {
        return false;
    }
    const Vector3 offset = origin + direction * distance - position0;
    const Vector2 barycentric{Dot(normal, Cross(offset, edge2)) / normalLengthSquared,
                              Dot(normal, Cross(edge1, offset)) / normalLengthSquared};
    if (IsFinite(barycentric.X) == false || IsFinite(barycentric.Y) == false || barycentric.X < 0 ||
        barycentric.Y < 0 || barycentric.X + barycentric.Y > 1)
    {
        return false;
    }
    outDistance = distance;
    outBarycentric = barycentric;
    return true;
}

Vector3 ComputeSegmentOffset(Vector3 begin, Vector3 end) noexcept
{
    const Vector3 edge = end - begin;
    const float32 lengthSquared = Dot(edge, edge);
    const float32 along = lengthSquared > 0 ? Clamp(-Dot(begin, edge) / lengthSquared, 0.0F, 1.0F) : 0.0F;
    return begin + edge * along;
}

Vector3 ComputeTriangleOffset(Vector3 point, Vector3 position0, Vector3 position1, Vector3 position2) noexcept
{
    const Vector3 offset0 = position0 - point;
    const Vector3 offset1 = position1 - point;
    const Vector3 offset2 = position2 - point;
    Vector3 nearest = ComputeSegmentOffset(offset0, offset1);
    Vector3 candidate = ComputeSegmentOffset(offset1, offset2);
    if (Dot(candidate, candidate) < Dot(nearest, nearest))
    {
        nearest = candidate;
    }
    candidate = ComputeSegmentOffset(offset2, offset0);
    if (Dot(candidate, candidate) < Dot(nearest, nearest))
    {
        nearest = candidate;
    }
    // The projection of point onto the plane is nearer still when it lies inside every edge.
    const Vector3 normal = Cross(offset1 - offset0, offset2 - offset0);
    const float32 normalLengthSquared = Dot(normal, normal);
    if (normalLengthSquared > 0 && Dot(normal, Cross(offset0, offset1)) >= 0 &&
        Dot(normal, Cross(offset1, offset2)) >= 0 && Dot(normal, Cross(offset2, offset0)) >= 0)
    {
        candidate = normal * (Dot(normal, offset0) / normalLengthSquared);
        if (Dot(candidate, candidate) < Dot(nearest, nearest))
        {
            nearest = candidate;
        }
    }
    return nearest;
}
} // namespace ludus::foundation::math
