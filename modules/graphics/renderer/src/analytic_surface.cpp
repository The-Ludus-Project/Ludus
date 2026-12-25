#include <ludus/graphics/renderer/analytic_surface.hpp>

#include <ludus/foundation/math/scalar.hpp>

#include <cmath>

// The sphere solution follows Haines, Guenther and Akenine-Moeller, "Precision Improvements for Ray/Sphere
// Intersection", Ray Tracing Gems (2019), chapter 7, https://doi.org/10.1007/978-1-4842-4427-2_7, whose authors we
// thank: the discriminant comes from the ray's closest point and the second root is a quotient. The shader provider
// (scene_analytic.slang) uses the same method in binary32.
namespace ludus::graphics::renderer
{
using namespace foundation;
namespace
{
/// Inverse of a surface's linear map, by rows, in binary64.
struct WorldToShape final
{
    math::Vector3d RowX{};
    math::Vector3d RowY{};
    math::Vector3d RowZ{};
};
math::Vector3d ToDouble(math::Vector3 value) noexcept
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}
bool TryInvertShape(const math::Affine3& shapeToWorld, WorldToShape& outInverse) noexcept
{
    const math::Vector3d x = ToDouble(shapeToWorld.Columns[0]);
    const math::Vector3d y = ToDouble(shapeToWorld.Columns[1]);
    const math::Vector3d z = ToDouble(shapeToWorld.Columns[2]);
    const math::Vector3d yz = math::Cross(y, z);
    const float64 determinant = math::Dot(x, yz);
    if (std::isfinite(determinant) == false || determinant == 0)
    {
        return false;
    }
    const float64 scale = 1 / determinant;
    outInverse.RowX = yz * scale;
    outInverse.RowY = math::Cross(z, x) * scale;
    outInverse.RowZ = math::Cross(x, y) * scale;
    return true;
}
math::Vector3d ToShape(const WorldToShape& inverse, math::Vector3d offsetWorld) noexcept
{
    return {math::Dot(inverse.RowX, offsetWorld),
            math::Dot(inverse.RowY, offsetWorld),
            math::Dot(inverse.RowZ, offsetWorld)};
}
bool IsWithin(float64 distance, float64 minimum, float64 maximum) noexcept
{
    return distance >= minimum && distance <= maximum;
}
/// The nearest root over the interval, in units of the world direction.
bool TryIntersectShape(AnalyticSurfaceKind kind,
                       math::Vector3d originLocal,
                       math::Vector3d directionLocal,
                       float64 minimum,
                       float64 maximum,
                       float64& outDistance) noexcept
{
    if (kind != AnalyticSurfaceKind::Sphere)
    {
        if (directionLocal.Z == 0)
        {
            return false;
        }
        const float64 distance = -originLocal.Z / directionLocal.Z;
        const bool isOnShape = kind == AnalyticSurfaceKind::Plane || originLocal.X + directionLocal.X * distance >= 0;
        if (IsWithin(distance, minimum, maximum) == false || isOnShape == false)
        {
            return false;
        }
        outDistance = distance;
        return true;
    }
    const float64 quadratic = math::Dot(directionLocal, directionLocal);
    if ((quadratic > 0) == false)
    {
        return false;
    }
    const float64 halfLinear = -math::Dot(originLocal, directionLocal);
    const math::Vector3d closest = originLocal + directionLocal * (halfLinear / quadratic);
    const float64 discriminant = 1 - math::Dot(closest, closest);
    if ((discriminant >= 0) == false)
    {
        return false;
    }
    const float64 root = std::sqrt(quadratic * discriminant);
    const float64 sum = halfLinear + (halfLinear < 0 ? -root : root);
    const float64 originLength = std::sqrt(math::Dot(originLocal, originLocal));
    const float64 constant = (originLength - 1) * (originLength + 1);
    const float64 first = sum == 0 ? 0 : constant / sum;
    const float64 second = sum / quadratic;
    const float64 near = first < second ? first : second;
    const float64 far = first < second ? second : first;
    if (IsWithin(near, minimum, maximum) == true)
    {
        outDistance = near;
        return true;
    }
    if (IsWithin(far, minimum, maximum) == true)
    {
        outDistance = far;
        return true;
    }
    return false;
}
} // namespace
bool IsAnalyticSurfaceValid(const AnalyticSurface& surface) noexcept
{
    math::Matrix3 normalMatrix;
    return surface.SourceId != 0 &&
           (surface.Kind == AnalyticSurfaceKind::Sphere || surface.Kind == AnalyticSurfaceKind::Plane ||
            surface.Kind == AnalyticSurfaceKind::HalfPlane) &&
           math::IsFinite(surface.ShapeToWorld) == true &&
           math::TryNormalMatrix(surface.ShapeToWorld, {}, normalMatrix) == math::MathStatus::Success;
}
bool TryTraceAnalyticSurfaces(BorrowedView<const AnalyticSurface> surfaces,
                              math::Vector3d originWorld,
                              math::Vector3d directionWorld,
                              // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): start, then end, of one interval.
                              float64 minimumDistanceWorld,
                              float64 maximumDistanceWorld,
                              AnalyticSurfaceHit& outHit) noexcept
{
    AnalyticSurfaceHit nearest;
    nearest.DistanceWorld = maximumDistanceWorld;
    for (usize index = 0; surfaces.IsValid() == true && index < surfaces.GetSize(); ++index)
    {
        const AnalyticSurface& surface = surfaces[index];
        WorldToShape inverse;
        if (IsAnalyticSurfaceValid(surface) == false || TryInvertShape(surface.ShapeToWorld, inverse) == false)
        {
            continue;
        }
        const math::Vector3d originLocal = ToShape(inverse, originWorld - ToDouble(surface.ShapeToWorld.Translation));
        const math::Vector3d directionLocal = ToShape(inverse, directionWorld);
        float64 distance = 0;
        if (TryIntersectShape(surface.Kind,
                              originLocal,
                              directionLocal,
                              minimumDistanceWorld,
                              nearest.DistanceWorld,
                              distance) == false ||
            (nearest.Index != INVALID_ANALYTIC_SURFACE && distance == nearest.DistanceWorld &&
             surface.SourceId >= nearest.SourceId))
        {
            continue;
        }
        math::Vector3d normalLocal = {0, 0, 1};
        if (surface.Kind == AnalyticSurfaceKind::Sphere)
        {
            normalLocal = originLocal + directionLocal * distance;
        }
        // The inverse transpose keeps the front side under a mirroring transform.
        const math::Vector3d normalWorld =
            inverse.RowX * normalLocal.X + inverse.RowY * normalLocal.Y + inverse.RowZ * normalLocal.Z;
        nearest.Index = static_cast<uint32>(index);
        nearest.SourceId = surface.SourceId;
        nearest.DistanceWorld = distance;
        nearest.PositionWorld = originWorld + directionWorld * distance;
        nearest.NormalWorld = normalWorld * (1 / std::sqrt(math::Dot(normalWorld, normalWorld)));
        nearest.IsFrontFace = math::Dot(normalWorld, directionWorld) < 0;
    }
    if (nearest.Index == INVALID_ANALYTIC_SURFACE)
    {
        return false;
    }
    outHit = nearest;
    return true;
}
} // namespace ludus::graphics::renderer
