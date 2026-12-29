#include "internal/light_cluster_texture.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/lighting_layout.h>

#include <ludus/graphics/renderer/renderer.hpp>

#include <ludus/content/scene_format/luscn.h>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/status.hpp>
#include <ludus/foundation/math/summation.hpp>

#include "../shaders/renderer_environment_layout.h"

namespace ludus::graphics::renderer
{
using namespace foundation;
namespace math = foundation::math;
rhi::RasterStatus ResolveMeshEmissionPower(math::Vector3 color,
                                           float32 lumens,
                                           float64 areaWorld,
                                           bool isTwoSided,
                                           math::Vector3& outEmission) noexcept
{
    constexpr math::Vector3 LUMINANCE_WEIGHTS{.2126F, .7152F, .0722F};
    constexpr float32 MAX_EMISSION = 10000;
    if (math::IsFinite(color) == false || color.X < 0 || color.Y < 0 || color.Z < 0 ||
        math::IsFinite(lumens) == false || lumens < 0 || math::IsFinite(areaWorld) == false || areaWorld <= 0)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    const float32 luminance = math::Dot(color, LUMINANCE_WEIGHTS);
    if (luminance <= 0)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    const float64 divisor = static_cast<float64>(luminance) * math::kPi * areaWorld * (isTwoSided == true ? 2.0 : 1.0);
    const math::Vector3 value = color * static_cast<float32>(static_cast<float64>(lumens) / divisor);
    if (math::IsFinite(value) == false || value.X > MAX_EMISSION || value.Y > MAX_EMISSION || value.Z > MAX_EMISSION)
    {
        return rhi::RasterStatus::CapacityExceeded;
    }
    outEmission = value;
    return rhi::RasterStatus::Ready;
}
rhi::RasterStatus DecodeSurfaceParameters(math::Vector4 texel,
                                          float32 metallic,
                                          float32 roughness,
                                          float32 normalScale,
                                          SurfaceParameters& outParameters) noexcept
{
    if (math::IsFinite(texel) == false || texel.X < 0 || texel.X > 1 || texel.Y < 0 || texel.Y > 1 || texel.Z < 0 ||
        texel.Z > 1 || texel.W < 0 || texel.W > 1 || math::IsFinite(metallic) == false || metallic < 0 ||
        metallic > 1 || math::IsFinite(roughness) == false || roughness < 0.045F || roughness > 1 ||
        math::IsFinite(normalScale) == false || normalScale < 0 || normalScale > 8)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    math::Vector2 xy{texel.X * 2 - 1, texel.Y * 2 - 1};
    const float32 square = math::Dot(xy, xy);
    if (square > 1)
    {
        xy = xy / math::Sqrt(square);
    }
    math::Vector3 normalTangent{xy.X * normalScale, xy.Y * normalScale, math::Sqrt(math::Max(0.0F, 1 - square))};
    if (normalScale == 0)
    {
        normalTangent = {0, 0, 1};
    }
    SurfaceParameters parameters;
    static_cast<void>(math::TryNormalize(normalTangent, parameters.NormalTangent));
    parameters.Metallic = metallic * texel.W;
    parameters.Roughness = math::Max(0.045F, roughness * texel.Z);
    outParameters = parameters;
    return rhi::RasterStatus::Ready;
}
namespace
{
/// Smallest perceptual roughness the lit BRDF accepts; lower values alias badly.
constexpr float32 MIN_ROUGHNESS = 0.045F;
/// Accepted directional shadow map resolution, in texels per side.
constexpr uint32 MIN_SHADOW_RESOLUTION = 4;
constexpr uint32 MAX_SHADOW_RESOLUTION = 2048;
/// Minimum light-space span in metres to keep a collapsed shadow projection invertible.
constexpr float32 MIN_SHADOW_PROJECTION_EXTENT_METRES = 1e-5F;
bool Bounded(math::Vector3 value, float32 minimum, float32 maximum) noexcept
{
    return math::IsFinite(value) == true && value.X >= minimum && value.X <= maximum && value.Y >= minimum &&
           value.Y <= maximum && value.Z >= minimum && value.Z <= maximum;
}
float32 Fifth(float32 value) noexcept
{
    const auto square = value * value;
    return square * square * value;
}
bool NormalizeLight(DirectLight& inoutLight) noexcept
{
    DirectLight& light = inoutLight;
    if (math::IsFinite(light.RasterIntensityMultiplier) == false || light.RasterIntensityMultiplier < 0 ||
        light.RasterIntensityMultiplier > 1)
    {
        return false;
    }
    return light.SourceId != 0 && static_cast<uint8>(light.Kind) <= static_cast<uint8>(LightKind::AreaTwoSided) &&
           Bounded(light.Color, 0, 1) == true && math::IsFinite(light.Intensity) == true && light.Intensity >= 0 &&
           light.Intensity <= 1000000 && Bounded(light.Position, -1000000, 1000000) == true &&
           math::IsFinite(light.Direction) == true && math::IsFinite(light.Range) == true && light.Range >= 0.01F &&
           light.Range <= 1000000 && math::IsFinite(light.InnerCos) == true && math::IsFinite(light.OuterCos) == true &&
           light.OuterCos > -1 && light.OuterCos < light.InnerCos && light.InnerCos <= 1 &&
           math::IsFinite(light.AngularRadiusRadians) == true && light.AngularRadiusRadians >= 0 &&
           light.AngularRadiusRadians <= MAX_DIRECTIONAL_ANGULAR_RADIUS_RADIANS &&
           (light.Kind == LightKind::Directional || light.AngularRadiusRadians == 0) &&
           math::IsFinite(light.CoherenceWidthMeters) == true && light.CoherenceWidthMeters >= 0 &&
           light.CoherenceWidthMeters <= MAX_DISTANT_COHERENCE_WIDTH_METERS &&
           (light.Kind == LightKind::Directional || light.CoherenceWidthMeters == 0) &&
           (light.Kind == LightKind::Point ||
            math::TryNormalize(light.Direction, light.Direction) == math::MathStatus::Success);
}
} // namespace
rhi::RasterStatus BuildTriangleAreaLights(const TriangleAreaLightDescription& description,
                                          AreaLightSamples& outSamples) noexcept
{
    const uint32 sampleCount = description.Quadrature == AreaLightQuadrature::ThreePoint ? 3U : 1U;
    if (description.FirstSampleSourceId == 0 || description.FirstSampleSourceId > ~uint64{0} - (sampleCount - 1) ||
        Bounded(description.Emission, 0, 10000) == false || math::IsFinite(description.Range) == false ||
        description.Range < .01F || description.Range > 1000000 ||
        static_cast<uint8>(description.Quadrature) > static_cast<uint8>(AreaLightQuadrature::ThreePoint))
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    for (const math::Vector3& positionWorld : description.PositionsWorld)
    {
        if (Bounded(positionWorld, -1000000, 1000000) == false)
        {
            return rhi::RasterStatus::InvalidDescription;
        }
    }
    const math::Vector3 cross = math::Cross(description.PositionsWorld[1] - description.PositionsWorld[0],
                                            description.PositionsWorld[2] - description.PositionsWorld[0]);
    const float32 area = math::Length(cross) * .5F;
    math::Vector3 normalWorld;
    if (math::IsFinite(area) == false || area <= 0 ||
        math::TryNormalize(cross, normalWorld) != math::MathStatus::Success)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    // Thanks to Pharr, Jakob and Humphreys, Physically Based Rendering, 4th ed.,
    // section 12.5 Area Lights, https://pbr-book.org/4ed/Light_Sources/Area_Lights.
    // Adopt Lambertian Le*dA*cos(theta) transport and geometric sidedness.
    // This original bounded centroid/three-point raster quadrature replaces
    // stochastic continuous area sampling and approximates finite-source visibility.
    AreaLightSamples samples;
    samples.Count = sampleCount;
    const float32 maximum =
        math::Max(description.Emission.X, math::Max(description.Emission.Y, description.Emission.Z));
    const float32 intensity = maximum * area / float32(samples.Count);
    if (math::IsFinite(intensity) == false || intensity > 1000000)
    {
        return rhi::RasterStatus::CapacityExceeded;
    }
    for (usize i = 0; i < samples.Count; ++i)
    {
        DirectLight& light = samples.Lights[i];
        light.SourceId = description.FirstSampleSourceId + i;
        light.Kind = description.IsTwoSided == true ? LightKind::AreaTwoSided : LightKind::AreaOneSided;
        light.Color = maximum > 0 ? description.Emission / maximum : math::Vector3{};
        light.Intensity = intensity;
        light.Direction = normalWorld;
        light.Range = description.Range;
        if (samples.Count == 1)
        {
            light.Position = description.PositionsWorld[0] / 3.F + description.PositionsWorld[1] / 3.F +
                             description.PositionsWorld[2] / 3.F;
        }
        else
        {
            light.Position = description.PositionsWorld[i] * (2.F / 3.F) +
                             description.PositionsWorld[(i + 1) % AREA_TRIANGLE_CORNERS] * (1.F / 6.F) +
                             description.PositionsWorld[(i + 2) % AREA_TRIANGLE_CORNERS] * (1.F / 6.F);
        }
    }
    outSamples = samples;
    return rhi::RasterStatus::Ready;
}
rhi::RasterStatus BuildPlanarAreaLight(const PlanarAreaLightDescription& description, DirectLight& outLight) noexcept
{
    if (description.PositionsMesh.IsValid() == false || description.Indices.IsValid() == false ||
        description.PositionsMesh.IsEmpty() == true || description.Indices.IsEmpty() == true ||
        description.Indices.GetSize() > content::scene_format::MAX_INDICES ||
        description.Indices.GetSize() % AREA_TRIANGLE_CORNERS != 0 || description.SourceId == 0 ||
        Bounded(description.Emission, 0, 10000) == false)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    math::Matrix3 normalMeshToWorld;
    if (math::TryNormalMatrix(description.MeshToWorld, {}, normalMeshToWorld) != math::MathStatus::Success)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    math::CompensatedSum totalArea;
    StaticArray<math::CompensatedSum, AREA_TRIANGLE_CORNERS> weightedPosition;
    math::Vector3 normalWorld;
    math::Vector3 originWorld;
    float32 planeTolerance = .0001F; // Metres: 0.1 mm plus affine FP32 coordinate allowance.
    for (usize triangle = 0; triangle < description.Indices.GetSize() / AREA_TRIANGLE_CORNERS; ++triangle)
    {
        StaticArray<math::Vector3, AREA_TRIANGLE_CORNERS> positionMesh;
        StaticArray<math::Vector3, AREA_TRIANGLE_CORNERS> positionWorld;
        for (usize corner = 0; corner < AREA_TRIANGLE_CORNERS; ++corner)
        {
            const uint32 vertex = description.Indices[triangle * AREA_TRIANGLE_CORNERS + corner];
            if (vertex >= description.PositionsMesh.GetSize())
            {
                return rhi::RasterStatus::InvalidDescription;
            }
            positionMesh[corner] = description.PositionsMesh[vertex];
            positionWorld[corner] = math::TransformPoint(description.MeshToWorld, positionMesh[corner]);
            if (Bounded(positionWorld[corner], -1000000, 1000000) == false)
            {
                return rhi::RasterStatus::InvalidDescription;
            }
            planeTolerance = math::Max(planeTolerance, math::Length(positionWorld[corner]) * 2e-6F);
        }
        math::Vector3 triangleNormalWorld;
        const math::Vector3 normalMesh =
            math::Cross(positionMesh[1] - positionMesh[0], positionMesh[2] - positionMesh[0]);
        const float32 area =
            math::Length(math::Cross(positionWorld[1] - positionWorld[0], positionWorld[2] - positionWorld[0])) * .5F;
        if (math::IsFinite(area) == false || area <= 0 ||
            math::TryNormalize(normalMeshToWorld * normalMesh, triangleNormalWorld) != math::MathStatus::Success)
        {
            return rhi::RasterStatus::InvalidDescription;
        }
        if (triangle == 0)
        {
            normalWorld = triangleNormalWorld;
            originWorld = positionWorld[0];
        }
        if (math::Dot(normalWorld, triangleNormalWorld) < 1 - 1e-5F)
        {
            return rhi::RasterStatus::Unsupported;
        }
        for (const math::Vector3& position : positionWorld)
        {
            if (math::Abs(math::Dot(position - originWorld, normalWorld)) > planeTolerance)
            {
                return rhi::RasterStatus::Unsupported;
            }
        }
        totalArea.Add(float64(area));
        for (const math::Vector3& position : positionWorld)
        {
            weightedPosition[0].Add(float64(position.X) * float64(area) / 3);
            weightedPosition[1].Add(float64(position.Y) * float64(area) / 3);
            weightedPosition[2].Add(float64(position.Z) * float64(area) / 3);
        }
    }
    const float64 area = totalArea.GetResult();
    const math::Vector3 centroidWorld{float32(weightedPosition[0].GetResult() / area),
                                      float32(weightedPosition[1].GetResult() / area),
                                      float32(weightedPosition[2].GetResult() / area)};
    bool isCentroidOnPatch = false;
    for (usize triangle = 0; triangle < description.Indices.GetSize() / AREA_TRIANGLE_CORNERS; ++triangle)
    {
        const math::Vector3 a =
            math::TransformPoint(description.MeshToWorld,
                                 description.PositionsMesh[description.Indices[triangle * AREA_TRIANGLE_CORNERS]]);
        const math::Vector3 b =
            math::TransformPoint(description.MeshToWorld,
                                 description.PositionsMesh[description.Indices[triangle * AREA_TRIANGLE_CORNERS + 1]]);
        const math::Vector3 c =
            math::TransformPoint(description.MeshToWorld,
                                 description.PositionsMesh[description.Indices[triangle * AREA_TRIANGLE_CORNERS + 2]]);
        const float32 sign = math::Dot(math::Cross(b - a, c - a), normalWorld) >= 0 ? 1.F : -1.F;
        if (math::Dot(math::Cross(b - a, centroidWorld - a), normalWorld) * sign / math::Length(b - a) >=
                -planeTolerance &&
            math::Dot(math::Cross(c - b, centroidWorld - b), normalWorld) * sign / math::Length(c - b) >=
                -planeTolerance &&
            math::Dot(math::Cross(a - c, centroidWorld - c), normalWorld) * sign / math::Length(a - c) >=
                -planeTolerance)
        {
            isCentroidOnPatch = true;
            break;
        }
    }
    if (isCentroidOnPatch == false)
    {
        return rhi::RasterStatus::Unsupported;
    }
    const float32 maximum =
        math::Max(description.Emission.X, math::Max(description.Emission.Y, description.Emission.Z));
    const float64 intensity = float64(maximum) * area;
    if (math::IsFinite(intensity) == false || intensity > 1000000)
    {
        return rhi::RasterStatus::CapacityExceeded;
    }
    DirectLight light;
    light.SourceId = description.SourceId;
    light.Kind = description.IsTwoSided == true ? LightKind::AreaTwoSided : LightKind::AreaOneSided;
    light.Color = maximum > 0 ? description.Emission / maximum : math::Vector3{};
    light.Intensity = float32(intensity);
    light.Position = centroidWorld;
    light.Direction = normalWorld;
    light.Range = description.Range;
    if (NormalizeLight(light) == false)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    outLight = light;
    return rhi::RasterStatus::Ready;
}
rhi::RasterStatus BuildPointShadowMatrix(math::Vector3 positionWorld,
                                         uint32 face,
                                         float32 nearDistance,
                                         float32 farDistance,
                                         math::Matrix4& outWorldToClip) noexcept
{
    if (face >= POINT_SHADOW_FACES || Bounded(positionWorld, -1000000, 1000000) == false ||
        math::IsFinite(nearDistance) == false || math::IsFinite(farDistance) == false || nearDistance <= 0 ||
        farDistance <= nearDistance || farDistance > 1000000)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    math::Vector3 directionWorld;
    math::Vector3 upWorld{0, 1, 0};
    switch (face)
    {
        case 0:
            directionWorld = {1, 0, 0};
            break;
        case 1:
            directionWorld = {-1, 0, 0};
            break;
        case 2:
            directionWorld = {0, 1, 0};
            upWorld = {0, 0, -1};
            break;
        case 3:
            directionWorld = {0, -1, 0};
            upWorld = {0, 0, 1};
            break;
        case 4:
            directionWorld = {0, 0, 1};
            break;
        default:
            directionWorld = {0, 0, -1};
            break;
    }
    math::Matrix4 worldToView;
    math::Matrix4 viewToClip;
    if (math::TryLookAt(positionWorld, positionWorld + directionWorld, upWorld, worldToView) !=
            math::MathStatus::Success ||
        math::TryPerspectiveReverseZ(math::kPiF * .5F, 1, nearDistance, farDistance, viewToClip) !=
            math::MathStatus::Success)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    for (math::Vector4& column : viewToClip.Columns)
    {
        column.Z = column.W - column.Z;
    }
    const math::Matrix4 worldToClip = viewToClip * worldToView;
    if (math::IsFinite(worldToClip) == false)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    outWorldToClip = worldToClip;
    return rhi::RasterStatus::Ready;
}
rhi::RasterStatus NormalizeDirectLights(const DirectLight* lights, usize count, LightSelection& output) noexcept
{
    if (count > 128)
    {
        return rhi::RasterStatus::CapacityExceeded;
    }
    if (count != 0 && lights == nullptr)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    LightSelection result;
    for (usize i = 0; i < count; ++i)
    {
        auto light = lights[i];
        if (NormalizeLight(light) == false)
        {
            return rhi::RasterStatus::InvalidDescription;
        }
        usize at = 0;
        while (at < result.Count && result.Lights[at].SourceId < light.SourceId)
        {
            ++at;
        }
        if (at < result.Count && result.Lights[at].SourceId == light.SourceId)
        {
            return rhi::RasterStatus::InvalidDescription;
        }
        for (usize j = result.Count; j > at; --j)
        {
            result.Lights[j] = result.Lights[j - 1];
        }
        result.Lights[at] = light;
        ++result.Count;
    }
    output = result;
    return rhi::RasterStatus::Ready;
}
namespace
{
/// Smallest sine of the angle between a panel's tangent and bitangent; a closer pair is a degenerate frame.
constexpr float32 MIN_PANEL_FRAME_SINE = 1e-3F;
bool IsWithin(float32 value, float32 minimum, float32 maximum) noexcept
{
    return math::IsFinite(value) == true && value >= minimum && value <= maximum;
}
bool NormalizePanelLuminaire(PanelLuminaire& inoutLuminaire) noexcept
{
    PanelLuminaire& luminaire = inoutLuminaire;
    math::Vector3 tangent;
    math::Vector3 bitangent;
    if (luminaire.SourceId == 0 ||
        Bounded(luminaire.CenterWorld, -MAX_PANEL_LUMINAIRE_COORDINATE, MAX_PANEL_LUMINAIRE_COORDINATE) == false ||
        IsWithin(luminaire.HalfExtentWorld, MIN_PANEL_LUMINAIRE_HALF_EXTENT, MAX_PANEL_LUMINAIRE_HALF_EXTENT) ==
            false ||
        IsWithin(luminaire.RadianceScale, 0, MAX_PANEL_LUMINAIRE_RADIANCE_SCALE) == false ||
        IsWithin(luminaire.BeamWidth, MIN_PANEL_LUMINAIRE_BEAM_WIDTH, MAX_PANEL_LUMINAIRE_BEAM_WIDTH) == false ||
        IsWithin(luminaire.BeamSteering, 0, MAX_PANEL_LUMINAIRE_BEAM_SLOPE) == false ||
        IsWithin(luminaire.BeamSpread, 0, MAX_PANEL_LUMINAIRE_BEAM_SLOPE) == false ||
        IsWithin(luminaire.BeamTwist, 0, MAX_PANEL_LUMINAIRE_BEAM_SLOPE) == false ||
        math::TryNormalize(luminaire.TangentWorld, tangent) != math::MathStatus::Success ||
        math::TryNormalize(luminaire.BitangentWorld, bitangent) != math::MathStatus::Success)
    {
        return false;
    }
    // Gram-Schmidt: keep the tangent and remove its component from the unit bitangent.
    const math::Vector3 perpendicular = bitangent - math::Dot(bitangent, tangent) * tangent;
    if (math::TryNormalize(perpendicular, MIN_PANEL_FRAME_SINE, bitangent) != math::MathStatus::Success)
    {
        return false;
    }
    luminaire.TangentWorld = tangent;
    luminaire.BitangentWorld = bitangent;
    return true;
}
} // namespace
rhi::RasterStatus NormalizePanelLuminaires(const PanelLuminaire* luminairesOrNull,
                                           usize count,
                                           PanelLuminaireSelection& outSelection) noexcept
{
    if (count > MAX_PANEL_LUMINAIRES)
    {
        return rhi::RasterStatus::CapacityExceeded;
    }
    if (count != 0 && luminairesOrNull == nullptr)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    PanelLuminaireSelection result;
    for (usize i = 0; i < count; ++i)
    {
        PanelLuminaire luminaire = luminairesOrNull[i];
        if (NormalizePanelLuminaire(luminaire) == false)
        {
            return rhi::RasterStatus::InvalidDescription;
        }
        usize at = 0;
        while (at < result.Count && result.Luminaires[at].SourceId < luminaire.SourceId)
        {
            ++at;
        }
        if (at < result.Count && result.Luminaires[at].SourceId == luminaire.SourceId)
        {
            return rhi::RasterStatus::InvalidDescription;
        }
        for (usize j = result.Count; j > at; --j)
        {
            result.Luminaires[j] = result.Luminaires[j - 1];
        }
        result.Luminaires[at] = luminaire;
        ++result.Count;
    }
    outSelection = result;
    return rhi::RasterStatus::Ready;
}
rhi::RasterStatus SelectDirectLights(const DirectLight* lights, usize count, LightSelection& output) noexcept
{
    if (count > 128)
    {
        return rhi::RasterStatus::CapacityExceeded;
    }
    if (count != 0 && lights == nullptr)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    LightSelection result;
    for (usize i = 0; i < count; ++i)
    {
        auto light = lights[i];
        if (NormalizeLight(light) == false)
        {
            return rhi::RasterStatus::InvalidDescription;
        }
        for (usize j = 0; j < i; ++j)
        {
            if (lights[j].SourceId == light.SourceId)
            {
                return rhi::RasterStatus::InvalidDescription;
            }
        }
        usize at = 0;
        while (at < result.Count && result.Lights[at].SourceId < light.SourceId)
        {
            ++at;
        }
        if (at < 8)
        {
            if (result.Count < 8)
            {
                ++result.Count;
            }
            for (usize j = result.Count - 1; j > at; --j)
            {
                result.Lights[j] = result.Lights[j - 1];
            }
            result.Lights[at] = light;
        }
    }
    result.Dropped = static_cast<uint32>(count) - result.Count;
    output = result;
    return rhi::RasterStatus::Ready;
}
namespace
{
constexpr usize CLUSTER_CELL_COUNT = usize{CLUSTER_GRID_EXTENT} * CLUSTER_GRID_EXTENT * CLUSTER_GRID_EXTENT;
constexpr usize CLUSTER_MASK_BYTES = usize{CLUSTER_MASK_WORDS} * CLUSTER_TEXEL_BYTES;
static_assert(sizeof(LightClusters::Counts) == CLUSTER_CELL_COUNT);
static_assert(sizeof(LightClusters::Texels) == CLUSTER_CELL_COUNT * CLUSTER_CELL_BYTES);
static_assert(sizeof(LightClusters::Texels) ==
              usize{CLUSTER_TEXTURE_EXTENT} * CLUSTER_TEXTURE_EXTENT * CLUSTER_TEXEL_BYTES);
static_assert(CLUSTERED_LIGHT_COUNT <= CLUSTER_MASK_BYTES * CLUSTER_MASK_BYTE_BITS);
static_assert(CLUSTER_TEXEL_BYTES + CLUSTER_MASK_BYTES <= CLUSTER_CELL_BYTES);
static_assert(CLUSTER_OVERFLOW_MASK_TAG > CLUSTERED_LIGHT_COUNT);

// Thanks to Michal Drobot, "Improved Culling for Tiled and Clustered Rendering,"
// SIGGRAPH 2017, PDF pp. 15-18, for flat bit arrays:
// https://www.activision.com/cdn/research/2017_Sig_Improved_Culling_final.pdf
// Keep the conservative 3D cells and encode only overflowing subsets as bitsets.
// The legacy shader sees the first overflow tag and reads the complete light list.
rhi::RasterStatus BuildLightClusterData(const LightClusterDescription& description,
                                        const DirectLight* lightsOrNull,
                                        usize count,
                                        bool shouldEncodeMasks,
                                        LightClusters& outClusters) noexcept
{
    if (count > CLUSTERED_LIGHT_COUNT)
    {
        return rhi::RasterStatus::CapacityExceeded;
    }
    if ((count != 0 && lightsOrNull == nullptr) || math::IsFinite(description.WorldToGrid) == false ||
        math::IsFinite(description.Bounds) == false || math::IsEmpty(description.Bounds))
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    const auto extent = description.Bounds.Max - description.Bounds.Min;
    if (Bounded(extent, MIN_CLUSTER_EXTENT, MAX_CLUSTER_EXTENT) == false ||
        Bounded(description.Bounds.Min, -MAX_CLUSTER_COORDINATE, MAX_CLUSTER_COORDINATE) == false ||
        Bounded(description.Bounds.Max, -MAX_CLUSTER_COORDINATE, MAX_CLUSTER_COORDINATE) == false)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    const auto& columns = description.WorldToGrid.Columns;
    for (usize i = 0; i < 3; ++i)
    {
        for (usize j = 0; j < 3; ++j)
        {
            if (math::Abs(math::Dot(columns[i], columns[j]) - (i == j ? 1.0F : 0.0F)) > 1e-5F)
            {
                return rhi::RasterStatus::InvalidDescription;
            }
        }
    }
    LightClusters result;
    for (usize i = 0; i < count; ++i)
    {
        DirectLight validated = lightsOrNull[i];
        if (NormalizeLight(validated) == false)
        {
            return rhi::RasterStatus::InvalidDescription;
        }
        usize at = 0;
        while (at < result.Count && result.Lights[at].SourceId < lightsOrNull[i].SourceId)
        {
            ++at;
        }
        if (at < result.Count && result.Lights[at].SourceId == lightsOrNull[i].SourceId)
        {
            return rhi::RasterStatus::InvalidDescription;
        }
        for (usize j = result.Count; j > at; --j)
        {
            result.Lights[j] = result.Lights[j - 1];
        }
        result.Lights[at] = validated;
        ++result.Count;
    }
    // Thanks to Olsson, Billeter and Assarsson, "Clustered Deferred and Forward Shading",
    // High Performance Graphics 2012, pp. 87-96, doi:10.2312/EGGH/HPG12/087-096.
    // Adopt spatial grouping from the authors' abstract; this portable CPU grid uses
    // linear cells and conservative range spheres, without depth/normal pruning.
    // See docs/architecture/renderer-systems.md for capacity and overflow departures.
    for (usize cell = 0; cell < CLUSTER_CELL_COUNT; ++cell)
    {
        const math::Vector3 coordinate{static_cast<float32>(cell % 8),
                                       static_cast<float32>((cell / 8) % 8),
                                       static_cast<float32>((cell / 64) % 8)};
        const auto minimum =
            description.Bounds.Min +
            math::Vector3{extent.X * coordinate.X / 8, extent.Y * coordinate.Y / 8, extent.Z * coordinate.Z / 8};
        const auto maximum = minimum + extent / 8.0F;
        const usize cellStart = cell * CLUSTER_CELL_BYTES;
        StaticArray<uint8, CLUSTER_MASK_BYTES> mask{};
        usize intersections = 0;
        for (usize i = 0; i < count; ++i)
        {
            const auto& light = result.Lights[i];
            bool intersects = light.Kind == LightKind::Directional;
            if (intersects == false)
            {
                const auto center = math::TransformPoint(description.WorldToGrid, light.Position);
                if (math::IsFinite(center) == false)
                {
                    return rhi::RasterStatus::InvalidDescription;
                }
                const auto dx = math::Max(math::Max(minimum.X - center.X, center.X - maximum.X), 0.0F);
                const auto dy = math::Max(math::Max(minimum.Y - center.Y, center.Y - maximum.Y), 0.0F);
                const auto dz = math::Max(math::Max(minimum.Z - center.Z, center.Z - maximum.Z), 0.0F);
                // A conservative rounding margin protects tangencies and CPU/GPU cell boundaries.
                const auto magnitude =
                    math::Max(math::Max(math::Abs(center.X), math::Abs(center.Y)), math::Abs(center.Z));
                const auto translation = description.WorldToGrid.Translation;
                const auto shift =
                    math::Max(math::Max(math::Abs(translation.X), math::Abs(translation.Y)), math::Abs(translation.Z));
                const auto gridMagnitude = math::Max(
                    math::Max(math::Max(math::Abs(description.Bounds.Min.X), math::Abs(description.Bounds.Max.X)),
                              math::Max(math::Abs(description.Bounds.Min.Y), math::Abs(description.Bounds.Max.Y))),
                    math::Max(math::Abs(description.Bounds.Min.Z), math::Abs(description.Bounds.Max.Z)));
                const float64 radius = static_cast<float64>(light.Range) * 1.00002 + 0.001 +
                                       (static_cast<float64>(magnitude) + static_cast<float64>(shift) +
                                        static_cast<float64>(gridMagnitude)) *
                                           0.000004;
                intersects = static_cast<float64>(dx) * static_cast<float64>(dx) +
                                 static_cast<float64>(dy) * static_cast<float64>(dy) +
                                 static_cast<float64>(dz) * static_cast<float64>(dz) <=
                             radius * radius;
            }
            if (intersects == false)
            {
                continue;
            }
            if (intersections < CLUSTER_CELL_BYTES)
            {
                result.Texels[cellStart + intersections] = static_cast<uint8>(i + 1);
            }
            if (shouldEncodeMasks == true)
            {
                const usize byteIndex = i / CLUSTER_MASK_BYTE_BITS;
                mask[byteIndex] = static_cast<uint8>(mask[byteIndex] | (1U << (i % CLUSTER_MASK_BYTE_BITS)));
            }
            ++intersections;
        }
        const usize written = math::Min(intersections, static_cast<usize>(CLUSTER_CELL_BYTES));
        result.Counts[cell] = static_cast<uint8>(written);
        result.Assignments += static_cast<uint32>(written);
        if (intersections > CLUSTER_CELL_BYTES)
        {
            result.Overflow[cell] = true;
            ++result.OverflowCells;
            result.Texels[cellStart] = static_cast<uint8>(CLUSTER_OVERFLOW_TAG);
            if (shouldEncodeMasks == true && intersections < count)
            {
                result.Texels[cellStart + 1] = static_cast<uint8>(CLUSTER_OVERFLOW_MASK_TAG);
                for (usize i = 0; i < CLUSTER_MASK_BYTES; ++i)
                {
                    result.Texels[cellStart + CLUSTER_TEXEL_BYTES + i] = mask[i];
                }
            }
        }
    }
    outClusters = result;
    return rhi::RasterStatus::Ready;
}
} // namespace
rhi::RasterStatus BuildLightClusters(const LightClusterDescription& description,
                                     const DirectLight* lightsOrNull,
                                     usize count,
                                     LightClusters& outClusters) noexcept
{
    return BuildLightClusterData(description, lightsOrNull, count, false, outClusters);
}
rhi::RasterStatus internal::BuildLightClusterTexture(const LightClusterDescription& description,
                                                     const DirectLight* lightsOrNull,
                                                     usize count,
                                                     LightClusters& outClusters) noexcept
{
    return BuildLightClusterData(description, lightsOrNull, count, count > CLUSTER_CELL_BYTES, outClusters);
}
rhi::RasterStatus EvaluateLitBrdf(math::Vector3 baseColor,
                                  float32 metallic,
                                  float32 roughness,
                                  math::Vector3 normal,
                                  math::Vector3 view,
                                  math::Vector3 light,
                                  math::Vector3& output) noexcept
{
    if (Bounded(baseColor, 0, 1) == false || math::IsFinite(metallic) == false || metallic < 0 || metallic > 1 ||
        math::IsFinite(roughness) == false || roughness < MIN_ROUGHNESS || roughness > 1 ||
        math::TryNormalize(normal, normal) != math::MathStatus::Success ||
        math::TryNormalize(view, view) != math::MathStatus::Success ||
        math::TryNormalize(light, light) != math::MathStatus::Success)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    math::Vector3 result;
    const auto nv = math::Max(math::Dot(normal, view), 0.0F);
    const auto nl = math::Max(math::Dot(normal, light), 0.0F);
    math::Vector3 halfWorld;
    if (nv > 0 && nl > 0 && math::TryNormalize(view + light, halfWorld) == math::MathStatus::Success)
    {
        // Thanks to Google/Filament authors, "Physically Based Rendering in Filament",
        // sections 4.4.1-4.4.4 and 5.2.2, https://google.github.io/filament/main/filament.html.
        // Adopt GGX, correlated Smith visibility and Schlick; use Fresnel-weighted Lambert
        // diffuse and single scattering (no compensation/DFG LUT). CPU reference, not copied code.
        // Use the squared cross product from Filament section 4.4.2 to retain the angle near the highlight.
        const float32 halfCosine = math::Clamp(math::Dot(normal, halfWorld), 0.0F, 1.0F);
        const float32 halfSineSquared = halfCosine > 0 ? math::LengthSquared(math::Cross(normal, halfWorld)) : 1.0F;
        const float32 halfLightCosine = math::Clamp(math::Dot(light, halfWorld), 0.0F, 1.0F);
        const float32 alpha = roughness * roughness;
        const float32 alphaSquared = alpha * alpha;
        const float32 denominator = halfSineSquared + halfCosine * halfCosine * alphaSquared;
        const float32 distribution = alphaSquared / (math::kPiF * denominator * denominator);
        constexpr float32 MINIMUM_VISIBILITY_DENOMINATOR = 1e-6F;
        const float32 visibility = 0.5F / math::Max(nl * math::Sqrt(nv * nv * (1 - alphaSquared) + alphaSquared) +
                                                        nv * math::Sqrt(nl * nl * (1 - alphaSquared) + alphaSquared),
                                                    MINIMUM_VISIBILITY_DENOMINATOR);
        const float32 fresnelWeight = Fifth(1 - halfLightCosine);
        const float32 colors[]{baseColor.X, baseColor.Y, baseColor.Z};
        float32 channels[3]{};
        for (usize i = 0; i < 3; ++i)
        {
            const auto f0 = 0.04F * (1 - metallic) + colors[i] * metallic;
            const auto fresnel = f0 + (1 - f0) * fresnelWeight;
            channels[i] =
                nl * (distribution * visibility * fresnel + colors[i] * (1 - metallic) * (1 - fresnel) / math::kPiF);
        }
        result = {channels[0], channels[1], channels[2]};
    }
    output = result;
    return rhi::RasterStatus::Ready;
}
float32 ComputeLitDiffuseTransmission(float32 viewCosine) noexcept
{
    const float32 cosine = math::Clamp(viewCosine, 0.0F, 1.0F);
    return LUDUS_LIT_DIFFUSE_TRANSMISSION_CONSTANT +
           cosine * (LUDUS_LIT_DIFFUSE_TRANSMISSION_LINEAR + cosine * (LUDUS_LIT_DIFFUSE_TRANSMISSION_QUADRATIC +
                                                                       cosine * LUDUS_LIT_DIFFUSE_TRANSMISSION_CUBIC));
}
rhi::RasterStatus BuildDirectionalShadowMatrix(const math::Aabb3& bounds,
                                               math::Vector3 direction,
                                               uint32 resolution,
                                               math::Matrix4& output) noexcept
{
    if (math::IsFinite(bounds) == false || math::IsEmpty(bounds) || resolution < MIN_SHADOW_RESOLUTION ||
        resolution > MAX_SHADOW_RESOLUTION || math::TryNormalize(direction, direction) != math::MathStatus::Success)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    const auto up = math::Abs(direction.Y) > 0.9F ? math::Vector3{1, 0, 0} : math::Vector3{0, 1, 0};
    math::Vector3 right;
    if (math::TryNormalize(math::Cross(up, direction), right) != math::MathStatus::Success)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    const auto vertical = math::Cross(direction, right);
    auto minimum = math::Vector3{1e30F, 1e30F, 1e30F}, maximum = -minimum;
    for (usize corner = 0; corner < 8; ++corner)
    {
        const math::Vector3 p{(corner & 1) != 0 ? bounds.Max.X : bounds.Min.X,
                              (corner & 2) != 0 ? bounds.Max.Y : bounds.Min.Y,
                              (corner & 4) != 0 ? bounds.Max.Z : bounds.Min.Z};
        const math::Vector3 projected{math::Dot(p, right), math::Dot(p, vertical), math::Dot(p, direction)};
        minimum = {math::Min(minimum.X, projected.X),
                   math::Min(minimum.Y, projected.Y),
                   math::Min(minimum.Z, projected.Z)};
        maximum = {math::Max(maximum.X, projected.X),
                   math::Max(maximum.Y, projected.Y),
                   math::Max(maximum.Z, projected.Z)};
    }
    const float32 width = maximum.X - minimum.X;
    const float32 height = maximum.Y - minimum.Y;
    if (math::IsFinite(width) == false || math::IsFinite(height) == false)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    const float32 span = math::Max(math::Max(width, height), MIN_SHADOW_PROJECTION_EXTENT_METRES);
    const float32 step = span / static_cast<float32>(resolution - 2);
    const auto cx =
        static_cast<float32>(math::Floor(static_cast<float64>((minimum.X + maximum.X) * 0.5F / step) + 0.5)) * step;
    const auto cy =
        static_cast<float32>(math::Floor(static_cast<float64>((minimum.Y + maximum.Y) * 0.5F / step) + 0.5)) * step;
    // Widen a collapsed axis only in light space. A metre-scale margin on the world bounds would
    // consume the map's resolution and enlarge its world-space depth bias for small objects.
    const float32 paddedWidth = math::Max(width, step) + 2 * step;
    const float32 paddedHeight = math::Max(height, step) + 2 * step;
    const auto near = minimum.Z - step, depth = maximum.Z - minimum.Z + 2 * step;
    if (math::IsFinite(near) == false || math::IsFinite(depth) == false || depth <= 0)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    math::Matrix4 matrix{};
    constexpr usize TRANSLATION_COLUMN = 3;
    for (usize column = 0; column < TRANSLATION_COLUMN; ++column)
    {
        const float32 x[]{right.X, right.Y, right.Z};
        const float32 y[]{vertical.X, vertical.Y, vertical.Z};
        const float32 z[]{direction.X, direction.Y, direction.Z};
        matrix.Columns[column] = {2 * x[column] / paddedWidth, 2 * y[column] / paddedHeight, z[column] / depth, 0};
    }
    matrix.Columns[TRANSLATION_COLUMN] = {-2 * cx / paddedWidth, -2 * cy / paddedHeight, -near / depth, 1};
    if (math::IsFinite(matrix) == false)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    output = matrix;
    return rhi::RasterStatus::Ready;
}
math::Vector3 GetDeferredLightingViewHue(uint32 category) noexcept
{
    // The shader's GetLightingViewHue: a fully saturated, full-value HSV hue.
    constexpr float64 HUE_OFFSET = LUDUS_DEFERRED_LIGHTING_VIEW_HUE_OFFSET;
    constexpr float64 HUE_STEP = LUDUS_DEFERRED_LIGHTING_VIEW_HUE_STEP;
    constexpr float64 SEXTANTS = 6;
    constexpr float64 HALF_TURN_SEXTANTS = 3;
    constexpr usize CHANNEL_COUNT = 3;
    const float64 turns = HUE_OFFSET + static_cast<float64>(category) * HUE_STEP;
    const float64 hue = turns - math::Floor(turns);
    StaticArray<float32, CHANNEL_COUNT> channels{};
    for (usize channel = 0; channel < CHANNEL_COUNT; ++channel)
    {
        // Red, green and blue peak a third of a turn apart.
        const float64 shifted = hue + static_cast<float64>(CHANNEL_COUNT - channel) / CHANNEL_COUNT;
        const float64 phase = shifted - math::Floor(shifted);
        channels[channel] =
            static_cast<float32>(math::Clamp(math::Abs(phase * SEXTANTS - HALF_TURN_SEXTANTS) - 1, 0.0, 1.0));
    }
    return {channels[0], channels[1], channels[2]};
}
} // namespace ludus::graphics::renderer
