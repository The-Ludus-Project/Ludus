#include "scene_query_oracle.h"

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/scene_query_layout.h>

namespace ludus::graphics::renderer::testing
{
using namespace foundation;
namespace
{
constexpr usize AXIS_COUNT = 3;
constexpr usize CORNER_COUNT = 3;
constexpr uint32 SOURCE_HIGH_SHIFT = 32;
// Source identity high and low words, instance and mesh-local primitive (GetSceneTriangleTieKey).
constexpr usize TIE_KEY_WORDS = 4;

float64 GetAxis(const math::Vector3d& value, usize axis) noexcept
{
    return axis == 0 ? value.X : (axis == 1 ? value.Y : value.Z);
}
float64 GetAxis(const math::Vector3& value, usize axis) noexcept
{
    return static_cast<float64>(axis == 0 ? value.X : (axis == 1 ? value.Y : value.Z));
}
struct TriangleIntersection final
{
    float64 DistanceWorld = 0;
    float64 U = 0;
    float64 V = 0;
};
// Woop, Benthin and Wald's permuted, sheared edge test in float64 over [minimum, maximum].
bool IntersectTriangle(const internal::ReferenceTriangle& triangle,
                       const SceneQueryOracleRay& ray,
                       float64 maximumWorld,
                       TriangleIntersection& outIntersection) noexcept
{
    usize z = 0;
    for (usize axis = 1; axis < AXIS_COUNT; ++axis)
    {
        if (math::Abs(GetAxis(ray.DirectionWorld, axis)) > math::Abs(GetAxis(ray.DirectionWorld, z)))
        {
            z = axis;
        }
    }
    usize x = (z + 1) % AXIS_COUNT;
    usize y = (x + 1) % AXIS_COUNT;
    if (GetAxis(ray.DirectionWorld, z) < 0)
    {
        const usize swapped = x;
        x = y;
        y = swapped;
    }
    const float64 directionZ = GetAxis(ray.DirectionWorld, z);
    const float64 shearX = GetAxis(ray.DirectionWorld, x) / directionZ;
    const float64 shearY = GetAxis(ray.DirectionWorld, y) / directionZ;
    const float64 shearZ = 1 / directionZ;
    StaticArray<float64, CORNER_COUNT> px{};
    StaticArray<float64, CORNER_COUNT> py{};
    StaticArray<float64, CORNER_COUNT> pz{};
    for (usize corner = 0; corner < CORNER_COUNT; ++corner)
    {
        const math::Vector3& position = triangle.Positions[corner];
        const float64 dz = GetAxis(position, z) - GetAxis(ray.OriginWorld, z);
        px[corner] = (GetAxis(position, x) - GetAxis(ray.OriginWorld, x)) - shearX * dz;
        py[corner] = (GetAxis(position, y) - GetAxis(ray.OriginWorld, y)) - shearY * dz;
        pz[corner] = dz * shearZ;
    }
    const float64 edge0 = px[2] * py[1] - py[2] * px[1];
    const float64 edge1 = px[0] * py[2] - py[0] * px[2];
    const float64 edge2 = px[1] * py[0] - py[1] * px[0];
    const bool hasNegative = edge0 < 0 || edge1 < 0 || edge2 < 0;
    const bool hasPositive = edge0 > 0 || edge1 > 0 || edge2 > 0;
    const float64 determinant = edge0 + edge1 + edge2;
    if ((hasNegative == true && hasPositive == true) || determinant == 0)
    {
        return false;
    }
    const float64 distanceWorld = (edge0 * pz[0] + edge1 * pz[1] + edge2 * pz[2]) / determinant;
    if (distanceWorld < ray.MinimumDistanceWorld || distanceWorld > maximumWorld)
    {
        return false;
    }
    outIntersection = {distanceWorld, edge1 / determinant, edge2 / determinant};
    return true;
}
bool IsCovered(const internal::ReferenceSceneData& scene,
               const internal::ReferenceTriangle& triangle,
               const TriangleIntersection& intersection) noexcept
{
    const float32 u32 = static_cast<float32>(intersection.U);
    const float32 v32 = static_cast<float32>(intersection.V);
    const math::Vector2 uv = triangle.Uvs[0] * (1 - u32 - v32) + triangle.Uvs[1] * u32 + triangle.Uvs[2] * v32;
    return internal::ReferenceOpacity(scene.Instances[triangle.Instance],
                                      uv,
                                      internal::InterpolateReferenceColor(triangle, u32, v32).W);
}
} // namespace

bool IsSceneQueryTieBefore(const internal::ReferenceSceneData& scene, uint32 candidate, uint32 chosen) noexcept
{
    if (chosen == SCENE_QUERY_ORACLE_NO_TRIANGLE)
    {
        return true;
    }
    const internal::ReferenceTriangle& first = scene.Triangles[candidate];
    const internal::ReferenceTriangle& second = scene.Triangles[chosen];
    const StaticArray<uint32, TIE_KEY_WORDS> firstKey{{static_cast<uint32>(first.ShaderSourceId >> SOURCE_HIGH_SHIFT),
                                                       static_cast<uint32>(first.ShaderSourceId),
                                                       first.ShaderInstance,
                                                       first.Primitive}};
    const StaticArray<uint32, TIE_KEY_WORDS> secondKey{{static_cast<uint32>(second.ShaderSourceId >> SOURCE_HIGH_SHIFT),
                                                        static_cast<uint32>(second.ShaderSourceId),
                                                        second.ShaderInstance,
                                                        second.Primitive}};
    for (usize i = 0; i < firstKey.GetSize(); ++i)
    {
        if (firstKey[i] != secondKey[i])
        {
            return firstKey[i] < secondKey[i];
        }
    }
    return candidate < chosen;
}

SceneQueryOracleHit
TraceSceneQueryOracle(const internal::ReferenceSceneData& scene,
                      const SceneQueryOracleRay& ray,
                      const StaticArray<uint32, SCENE_QUERY_ORACLE_EXCLUSION_CAPACITY>& excludedTriangles,
                      bool isVisibility) noexcept
{
    SceneQueryOracleHit result;
    float64 closestWorld = ray.MaximumDistanceWorld;
    for (usize index = 0; index < scene.Triangles.GetSize(); ++index)
    {
        const uint32 triangleIndex = static_cast<uint32>(index);
        if (triangleIndex == excludedTriangles[0] || triangleIndex == excludedTriangles[1])
        {
            continue;
        }
        const internal::ReferenceTriangle& triangle = scene.Triangles[index];
        TriangleIntersection intersection;
        if (IntersectTriangle(triangle, ray, closestWorld, intersection) == false ||
            (intersection.DistanceWorld == closestWorld &&
             IsSceneQueryTieBefore(scene, triangleIndex, result.Triangle) == false) ||
            IsCovered(scene, triangle, intersection) == false)
        {
            continue;
        }
        closestWorld = intersection.DistanceWorld;
        result.Triangle = triangleIndex;
        result.DistanceWorld = intersection.DistanceWorld;
        result.BarycentricU = intersection.U;
        result.BarycentricV = intersection.V;
        const math::Vector3& normal = triangle.GeometricNormal;
        result.IsFrontFace = -(static_cast<float64>(normal.X) * ray.DirectionWorld.X +
                               static_cast<float64>(normal.Y) * ray.DirectionWorld.Y +
                               static_cast<float64>(normal.Z) * ray.DirectionWorld.Z) > 0;
        if (isVisibility == true)
        {
            return result;
        }
    }
    return result;
}

uint32
MakeSceneHitRecordHeader(uint32 result, uint32 codec, uint32 payloadWords, bool isFrontFace, uint32 view) noexcept
{
    return LUDUS_SCENE_HIT_RECORD_REVISION | (result << LUDUS_SCENE_HIT_HEADER_RESULT_SHIFT) |
           (codec << LUDUS_SCENE_HIT_HEADER_CODEC_SHIFT) | (payloadWords << LUDUS_SCENE_HIT_HEADER_PAYLOAD_SHIFT) |
           (isFrontFace == true ? LUDUS_SCENE_HIT_HEADER_FRONT_FACE : 0U) |
           ((view & LUDUS_SCENE_HIT_HEADER_VIEW_MASK) << LUDUS_SCENE_HIT_HEADER_VIEW_SHIFT);
}
} // namespace ludus::graphics::renderer::testing
