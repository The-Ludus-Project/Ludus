#include "mixed_query_oracle.h"

#include "bounded_field_reference.h"

#include <ludus/content/scene_format/material.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/reference.hpp>
#include <ludus/graphics/renderer/voxel_query.hpp>

#include <cmath>
#include <limits>

namespace ludus::graphics::renderer::testing
{
using namespace foundation;
namespace
{
using math::Vector3d;
constexpr uint32 NO_INDEX = ~uint32{0};
constexpr float64 UNBOUNDED = std::numeric_limits<float64>::infinity();
/// Start of a ray leaving a surface, in metres: the oracle's stand-in for the GPU's conservative origin offset.
constexpr float64 LEAVING_DISTANCE = 1e-4;

Vector3d ToDouble(math::Vector3 value) noexcept
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}
math::Vector3 ToSingle(Vector3d value) noexcept
{
    return {static_cast<float32>(value.X), static_cast<float32>(value.Y), static_cast<float32>(value.Z)};
}
Vector3d Normalize(Vector3d value) noexcept
{
    return value * (1 / std::sqrt(math::Dot(value, value)));
}
Vector3d Scale(Vector3d first, math::Vector3 second) noexcept
{
    return math::Hadamard(first, ToDouble(second));
}
/// Solve ShapeToWorld * local = offsetWorld by Cramer's rule.
Vector3d SolveLocal(const math::Affine3& shapeToWorld, Vector3d offsetWorld) noexcept
{
    const Vector3d x = ToDouble(shapeToWorld.Columns[0]);
    const Vector3d y = ToDouble(shapeToWorld.Columns[1]);
    const Vector3d z = ToDouble(shapeToWorld.Columns[2]);
    const float64 determinant = math::Dot(x, math::Cross(y, z));
    return {math::Dot(offsetWorld, math::Cross(y, z)) / determinant,
            math::Dot(x, math::Cross(offsetWorld, z)) / determinant,
            math::Dot(x, math::Cross(y, offsetWorld)) / determinant};
}
bool IntersectSurface(const AnalyticSurface& surface,
                      const SceneQueryOracleRay& ray,
                      float64 maximumWorld,
                      MixedQueryOracleHit& outHit) noexcept
{
    const Vector3d origin =
        SolveLocal(surface.ShapeToWorld, ray.OriginWorld - ToDouble(surface.ShapeToWorld.Translation));
    const Vector3d direction = SolveLocal(surface.ShapeToWorld, ray.DirectionWorld);
    const auto isInside = [&ray, maximumWorld](float64 distance) noexcept {
        return distance >= ray.MinimumDistanceWorld && distance <= maximumWorld;
    };
    float64 distance = 0;
    if (surface.Kind != AnalyticSurfaceKind::Sphere)
    {
        distance = -origin.Z / direction.Z;
        if (direction.Z == 0 || isInside(distance) == false)
        {
            return false;
        }
        if (surface.Kind == AnalyticSurfaceKind::HalfPlane && origin.X + direction.X * distance < 0)
        {
            return false;
        }
    }
    else
    {
        const float64 a = math::Dot(direction, direction);
        const float64 b = 2 * math::Dot(origin, direction);
        const float64 c = math::Dot(origin, origin) - 1;
        const float64 discriminant = b * b - 4 * a * c;
        if (discriminant < 0)
        {
            return false;
        }
        distance = (-b - std::sqrt(discriminant)) / (2 * a);
        if (isInside(distance) == false)
        {
            distance = (-b + std::sqrt(discriminant)) / (2 * a);
        }
        if (isInside(distance) == false)
        {
            return false;
        }
    }
    // The outward world normal is the gradient of the local implicit function, a cofactor product up to its sign.
    const Vector3d local = origin + direction * distance;
    const Vector3d gradient = surface.Kind != AnalyticSurfaceKind::Sphere ? Vector3d{0, 0, 1} : local;
    const Vector3d x = ToDouble(surface.ShapeToWorld.Columns[0]);
    const Vector3d y = ToDouble(surface.ShapeToWorld.Columns[1]);
    const Vector3d z = ToDouble(surface.ShapeToWorld.Columns[2]);
    const float64 orientation = math::Dot(x, math::Cross(y, z)) < 0 ? -1 : 1;
    const Vector3d normal =
        math::Cross(y, z) * gradient.X + math::Cross(z, x) * gradient.Y + math::Cross(x, y) * gradient.Z;
    outHit.Kind = static_cast<uint32>(surface.Kind);
    outHit.SourceId = surface.SourceId;
    outHit.DistanceWorld = distance;
    outHit.PositionWorld = ray.OriginWorld + ray.DirectionWorld * distance;
    outHit.NormalWorld = Normalize(normal * orientation);
    outHit.IsFrontFace = math::Dot(outHit.NormalWorld, ray.DirectionWorld) < 0;
    return true;
}
/// Material and emission of a hit, read from the submitted tables.
struct ShadingInputs final
{
    ReferenceBsdf Bsdf{};
    math::Vector3 Emission{};
    uint32 Emitter = NO_INDEX;
};
ShadingInputs GetShading(const internal::ReferenceSceneData& scene,
                         const MixedQueryScene& source,
                         const MixedQueryOracleHit& hit) noexcept
{
    ShadingInputs result;
    if (hit.Kind == LUDUS_SCENE_PRIMITIVE_KIND_VOXEL)
    {
        const content::voxel::VoxelMaterial& entry =
            source.Inputs.Voxels[hit.GridIndex].AssetOrNull->GetPalette()[hit.PaletteIndex - 1];
        constexpr float32 UNORM = content::voxel_format::UNORM_MAXIMUM;
        result.Bsdf.BaseColor = {math::DecodeSrgb(static_cast<float32>(entry.Red) / UNORM),
                                 math::DecodeSrgb(static_cast<float32>(entry.Green) / UNORM),
                                 math::DecodeSrgb(static_cast<float32>(entry.Blue) / UNORM)};
        result.Bsdf.Roughness = static_cast<float32>(entry.Roughness) / UNORM;
        result.Bsdf.Metallic = static_cast<float32>(entry.Metallic) / UNORM;
        result.Emission = result.Bsdf.BaseColor * entry.EmissionNits;
        return result;
    }
    const bool isTriangle = hit.Kind == LUDUS_SCENE_PRIMITIVE_KIND_TRIANGLE;
    const uint32 index = isTriangle == true                             ? scene.Triangles[hit.Index].ShaderMaterial
                         : hit.Kind == LUDUS_SCENE_PRIMITIVE_KIND_FIELD ? source.Inputs.Fields[hit.Index].MaterialIndex
                                                                        : source.Surfaces[hit.Index].MaterialIndex;
    const SceneShaderMaterial& material = source.Materials[index];
    result.Bsdf.BaseColor = material.BaseColor;
    result.Bsdf.Metallic = material.Metallic;
    result.Bsdf.Roughness = material.Roughness;
    result.Bsdf.Scattering = material.Scattering;
    if (isTriangle == true && scene.Triangles[hit.Index].ShaderEmitter != DEFAULT_SCENE_MATERIAL)
    {
        result.Emitter = scene.Triangles[hit.Index].ShaderEmitter;
        result.Emission =
            hit.IsFrontFace == true || material.IsEmissionTwoSided == true ? material.Emission : math::Vector3{};
    }
    return result;
}
float64 GetEmitterArea(const internal::ReferenceSceneData& scene, uint32 emitter) noexcept
{
    float64 area = 0;
    for (const internal::ReferenceTriangle& triangle : scene.Triangles)
    {
        area += triangle.ShaderEmitter == emitter ? static_cast<float64>(triangle.Area) : 0;
    }
    return area;
}
/// Random draws of one path vertex.
class PathRandom final
{
public:
    PathRandom(uint32 item, const MixedPathStream& stream) noexcept : mItem(item), mStream(stream) {}
    [[nodiscard]] math::RandomAddress GetAddress(uint32 dimension) const noexcept
    {
        return {mItem, mStream.SampleIndex, static_cast<uint16>(dimension)};
    }
    [[nodiscard]] float32 Draw(uint32 dimension) const noexcept
    {
        return math::SampleFloat01(mStream.Key, GetAddress(dimension));
    }
    [[nodiscard]] bool TrySelect(uint32 dimension, uint32 count, uint32& outIndex) const noexcept
    {
        return math::TrySampleBounded(mStream.Key, GetAddress(dimension), count, outIndex) == math::MathStatus::Success;
    }

private:
    uint32 mItem = 0;
    MixedPathStream mStream;
};
/// One next-event proposal: the scene's lights are the directional light, then its one mesh lamp.
struct LightProposal final
{
    Vector3d DirectionWorld{};
    Vector3d Coefficient{};
    float64 DistanceWorld = UNBOUNDED;
    float64 Pdf = 0; ///< Selection mass times the conditional density or mass.
    bool IsDiscrete = false;
};
constexpr uint32 LIGHT_COUNT = 2;
LightProposal ProposeLight(const internal::ReferenceSceneData& scene,
                           const MixedQueryScene& source,
                           Vector3d receiverWorld,
                           uint32 light,
                           const math::Vector3& shape) noexcept
{
    LightProposal result;
    if (light == 0)
    {
        result.DirectionWorld = Normalize(ToDouble(source.Sun.Direction) * -1.0);
        result.Coefficient = ToDouble(source.Sun.Color) * static_cast<float64>(source.Sun.Intensity);
        result.Pdf = 1.0 / LIGHT_COUNT;
        result.IsDiscrete = true;
        return result;
    }
    const uint32 emitter = light - 1;
    const float64 area = GetEmitterArea(scene, emitter);
    float64 target = static_cast<float64>(shape.X) * area;
    const internal::ReferenceTriangle* chosenOrNull = nullptr;
    for (const internal::ReferenceTriangle& triangle : scene.Triangles)
    {
        if (triangle.ShaderEmitter != emitter)
        {
            continue;
        }
        chosenOrNull = &triangle;
        target -= static_cast<float64>(triangle.Area);
        if (target <= 0)
        {
            break;
        }
    }
    const float64 root = std::sqrt(static_cast<float64>(shape.Y));
    const float64 v = root * static_cast<float64>(shape.Z);
    const float64 u = root - v;
    const Vector3d position = ToDouble(chosenOrNull->Positions[0]) * (1 - u - v) +
                              ToDouble(chosenOrNull->Positions[1]) * u + ToDouble(chosenOrNull->Positions[2]) * v;
    const Vector3d offset = position - receiverWorld;
    const float64 distanceSquared = math::Dot(offset, offset);
    result.DistanceWorld = std::sqrt(distanceSquared);
    result.DirectionWorld = offset * (1 / result.DistanceWorld);
    const float64 cosine = -math::Dot(ToDouble(chosenOrNull->GeometricNormal), result.DirectionWorld);
    if (cosine > 0)
    {
        result.Coefficient = ToDouble(source.Materials[chosenOrNull->ShaderMaterial].Emission);
        result.Pdf = distanceSquared / (area * cosine) / LIGHT_COUNT;
    }
    return result;
}
} // namespace

MixedQueryOracleHit TraceMixedQueryOracle(const internal::ReferenceSceneData& scene,
                                          const MixedQueryScene& source,
                                          const SceneQueryOracleRay& ray,
                                          bool isVisibility,
                                          uint32 excludedKind,
                                          uint32 excludedIndex) noexcept
{
    MixedQueryOracleHit result;
    const bool isTriangleExcluded = excludedKind == LUDUS_SCENE_PRIMITIVE_KIND_TRIANGLE;
    const SceneQueryOracleHit triangle = TraceSceneQueryOracle(
        scene,
        ray,
        {{isTriangleExcluded == true ? excludedIndex : SCENE_QUERY_ORACLE_NO_TRIANGLE, SCENE_QUERY_ORACLE_NO_TRIANGLE}},
        isVisibility);
    if (triangle.Triangle != SCENE_QUERY_ORACLE_NO_TRIANGLE)
    {
        result.Kind = LUDUS_SCENE_PRIMITIVE_KIND_TRIANGLE;
        result.Index = triangle.Triangle;
        result.SourceId = scene.Triangles[triangle.Triangle].ShaderSourceId;
        result.DistanceWorld = triangle.DistanceWorld;
        result.PositionWorld = ray.OriginWorld + ray.DirectionWorld * triangle.DistanceWorld;
        result.NormalWorld = ToDouble(scene.Triangles[triangle.Triangle].GeometricNormal);
        result.IsFrontFace = triangle.IsFrontFace;
    }
    for (usize index = 0; index < source.Surfaces.GetSize(); ++index)
    {
        const AnalyticSurface& surface = source.Surfaces[index];
        if (static_cast<uint32>(surface.Kind) == excludedKind && index == excludedIndex)
        {
            continue;
        }
        MixedQueryOracleHit candidate;
        if (IntersectSurface(surface, ray, ray.MaximumDistanceWorld, candidate) == false)
        {
            continue;
        }
        // Every instance of this scene has its own source, so the source alone decides an exact tie.
        if (result.Kind == LUDUS_SCENE_PRIMITIVE_KIND_NONE || candidate.DistanceWorld < result.DistanceWorld ||
            (candidate.DistanceWorld == result.DistanceWorld && candidate.SourceId < result.SourceId))
        {
            result = candidate;
            result.Index = static_cast<uint32>(index);
        }
    }
    for (usize index = 0; index < source.Inputs.Fields.GetSize(); ++index)
    {
        const BoundedField& field = source.Inputs.Fields[index];
        if (excludedKind == LUDUS_SCENE_PRIMITIVE_KIND_FIELD && index == excludedIndex)
        {
            continue;
        }
        const FieldReferenceHit crossing = IntersectFieldReference(
            field,
            {ray.OriginWorld, ray.DirectionWorld, ray.MinimumDistanceWorld, ray.MaximumDistanceWorld});
        if (crossing.IsHit == true &&
            (result.Kind == LUDUS_SCENE_PRIMITIVE_KIND_NONE || crossing.DistanceWorld < result.DistanceWorld ||
             (crossing.DistanceWorld == result.DistanceWorld && field.SourceId < result.SourceId)))
        {
            result.Kind = LUDUS_SCENE_PRIMITIVE_KIND_FIELD;
            result.Index = static_cast<uint32>(index);
            result.SourceId = field.SourceId;
            result.DistanceWorld = crossing.DistanceWorld;
            result.PositionWorld = ray.OriginWorld + ray.DirectionWorld * crossing.DistanceWorld;
            result.NormalWorld = crossing.NormalWorld;
            result.IsFrontFace = crossing.IsFrontFace;
        }
    }
    VoxelInteraction voxel;
    VoxelQueryRay voxelRay{ray.OriginWorld, ray.DirectionWorld, ray.MinimumDistanceWorld, ray.MaximumDistanceWorld};
    if (excludedKind == LUDUS_SCENE_PRIMITIVE_KIND_VOXEL)
    {
        voxelRay.FirstExcluded = {0, excludedIndex};
    }
    if (TryTraceVoxels(source.Inputs.Voxels, voxelRay, voxel) == true)
    {
        const uint64 id = source.Inputs.Voxels[voxel.InstanceIndex].SourceId;
        if (result.Kind == LUDUS_SCENE_PRIMITIVE_KIND_NONE || voxel.Hit.Distance < result.DistanceWorld ||
            (voxel.Hit.Distance == result.DistanceWorld && id < result.SourceId))
        {
            result.Kind = LUDUS_SCENE_PRIMITIVE_KIND_VOXEL;
            result.SourceId = id;
            result.Index = voxel.PrimitiveIndex;
            result.GridIndex = voxel.InstanceIndex;
            result.PaletteIndex = voxel.Hit.Material;
            result.DistanceWorld = voxel.Hit.Distance;
            result.PositionWorld = voxel.PositionWorld;
            result.NormalWorld = voxel.NormalWorld;
            result.IsFrontFace = math::Dot(result.NormalWorld, ray.DirectionWorld) < 0;
        }
    }
    return result;
}

MixedPathOracleSample TraceMixedPathOracle(const internal::ReferenceSceneData& scene,
                                           const MixedQueryScene& source,
                                           uint32 item,
                                           const MixedPathStream& stream) noexcept
{
    MixedPathOracleSample result;
    const PathRandom random(item, stream);
    const float64 column = item % MIXED_PATH_GRID_X;
    const uint32 rowIndex = item / MIXED_PATH_GRID_X;
    const float64 row = rowIndex;
    const float64 screenX = (column + static_cast<float64>(random.Draw(0))) / MIXED_PATH_GRID_X * 2 - 1;
    const float64 screenY = (row + static_cast<float64>(random.Draw(1))) / MIXED_PATH_GRID_Y * 2 - 1;
    const float64 directionX = screenX * MIXED_PATH_HALF_WIDTH;
    const float64 directionZ = -screenY * MIXED_PATH_HALF_HEIGHT;
    SceneQueryOracleRay ray{{0, MIXED_PATH_CAMERA_Y, MIXED_PATH_CAMERA_Z},
                            Normalize({directionX, 1, directionZ}),
                            0,
                            MIXED_PATH_MAXIMUM_DISTANCE};
    Vector3d throughput{1, 1, 1};
    Vector3d previousWorld = ray.OriginWorld;
    float64 continuationPdf = 0;
    const auto trace = [&scene, &source](const SceneQueryOracleRay& query, bool isVisibility) noexcept {
        return TraceMixedQueryOracle(scene, source, query, isVisibility, LUDUS_SCENE_PRIMITIVE_KIND_NONE, NO_INDEX);
    };
    for (uint32 vertex = 0; vertex < MIXED_PATH_VERTICES; ++vertex)
    {
        const MixedQueryOracleHit hit = trace(ray, false);
        if (hit.Kind == LUDUS_SCENE_PRIMITIVE_KIND_NONE)
        {
            return result;
        }
        const ShadingInputs shading = GetShading(scene, source, hit);
        if (hit.Kind == LUDUS_SCENE_PRIMITIVE_KIND_VOXEL)
        {
            // No area proposal competes with BSDF continuation to a voxel.
            result.Radiance = result.Radiance + Scale(throughput, shading.Emission);
        }
        if (shading.Emitter != NO_INDEX)
        {
            const Vector3d offset = hit.PositionWorld - previousWorld;
            const float64 cosine = math::Abs(math::Dot(hit.NormalWorld, ray.DirectionWorld));
            const float64 lightPdf =
                math::Dot(offset, offset) / (GetEmitterArea(scene, shading.Emitter) * cosine) / LIGHT_COUNT;
            const float64 weight = vertex == 0 ? 1 : continuationPdf / (continuationPdf + lightPdf);
            result.Radiance = result.Radiance + Scale(throughput, shading.Emission) * weight;
        }
        result.Vertices[vertex] = (hit.Kind << MIXED_PATH_KIND_SHIFT) | hit.Index;
        result.VertexCount += 1;
        const math::Vector3 view = ToSingle(ray.DirectionWorld * -1.0);
        const Vector3d normalWorld = hit.IsFrontFace == true ? hit.NormalWorld : hit.NormalWorld * -1.0;
        const math::Vector3 normal = ToSingle(normalWorld);
        const uint32 first = MIXED_PATH_CAMERA_DIMENSIONS + vertex * MIXED_PATH_VERTEX_DIMENSIONS;
        const uint32 shape = first + MIXED_PATH_LIGHT_SHAPE_OFFSET;
        uint32 light = 0;
        if (random.TrySelect(first, LIGHT_COUNT, light) == false)
        {
            result.IsValid = false;
            return result;
        }
        const LightProposal proposal =
            ProposeLight(scene,
                         source,
                         hit.PositionWorld,
                         light,
                         {random.Draw(shape), random.Draw(shape + 1), random.Draw(shape + 2)});
        const float64 cosine = math::Dot(normalWorld, proposal.DirectionWorld);
        if (proposal.Pdf > 0 && cosine > 0)
        {
            ReferenceBsdfEvaluation evaluated;
            if (EvaluateReferenceBsdf(shading.Bsdf, normal, view, ToSingle(proposal.DirectionWorld), evaluated) !=
                rhi::RasterStatus::Ready)
            {
                result.IsValid = false;
                return result;
            }
            const SceneQueryOracleRay shadow{hit.PositionWorld,
                                             proposal.DirectionWorld,
                                             LEAVING_DISTANCE,
                                             proposal.DistanceWorld - LEAVING_DISTANCE};
            const bool hasValue = evaluated.Value.X > 0 || evaluated.Value.Y > 0 || evaluated.Value.Z > 0;
            if (hasValue == true && trace(shadow, true).Kind == LUDUS_SCENE_PRIMITIVE_KIND_NONE)
            {
                const float64 weight = proposal.IsDiscrete == true
                                           ? 1
                                           : proposal.Pdf / (proposal.Pdf + static_cast<float64>(evaluated.Pdf));
                const Vector3d contribution = Scale(math::Hadamard(throughput, proposal.Coefficient), evaluated.Value) *
                                              (cosine * weight / proposal.Pdf);
                result.DirectLight = result.DirectLight + contribution;
                result.Radiance = result.Radiance + contribution;
                result.LightCount += 1;
            }
        }
        const uint32 continuation = first + MIXED_PATH_CONTINUATION_OFFSET;
        ReferenceBsdfSample sampled;
        if (SampleReferenceBsdf(
                shading.Bsdf,
                normal,
                view,
                {random.Draw(continuation), random.Draw(continuation + 1), random.Draw(continuation + 2)},
                sampled) != rhi::RasterStatus::Ready)
        {
            result.IsValid = false;
            return result;
        }
        if (sampled.Accepted == false)
        {
            return result;
        }
        throughput = Scale(throughput, sampled.Weight);
        continuationPdf = static_cast<float64>(sampled.Evaluation.Pdf);
        previousWorld = hit.PositionWorld;
        ray = {hit.PositionWorld, ToDouble(sampled.Direction), LEAVING_DISTANCE, MIXED_PATH_MAXIMUM_DISTANCE};
    }
    return result;
}
} // namespace ludus::graphics::renderer::testing
