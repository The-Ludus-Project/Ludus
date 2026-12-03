#include "guided_fg_image_fixture.h"

#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_test_macros.hpp>

namespace ludus::graphics::renderer::testing
{
using namespace foundation;
namespace
{
namespace source_format = content::scene_source;
using content::scene_format::MaterialModel;
constexpr usize QUAD_CORNERS = 4;
constexpr usize TRIANGLE_CORNERS = 3;
constexpr usize EMITTER_TRIANGLES = 2;
constexpr float64 ASPECT = static_cast<float64>(FG_IMAGE_WIDTH) / FG_IMAGE_HEIGHT;
constexpr float64 RAY_EPSILON_WORLD = 1e-5;
constexpr uint32 PHOTON_EVENTS = 2;
constexpr uint16 EMITTER_DIMENSION = 8;
constexpr uint16 SCATTER_DIMENSION = 12;
constexpr uint16 GATHER_DIMENSION = 48;

math::Vector3 NarrowFgVector(math::Vector3d value) noexcept
{
    return {static_cast<float32>(value.X), static_cast<float32>(value.Y), static_cast<float32>(value.Z)};
}

math::Vector3d WidenFgVector(math::Vector3 value) noexcept
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}

math::Vector3d NormalizeFgVector(math::Vector3d value) noexcept
{
    return value * (1 / math::Length(value));
}

math::Vector3 SampleFgTriple(math::RandomKey key, uint32 path, uint32 sample, uint16 dimension) noexcept
{
    return {math::SampleFloat01(key, {path, sample, dimension}),
            math::SampleFloat01(key, {path, sample, static_cast<uint16>(dimension + 1)}),
            math::SampleFloat01(key, {path, sample, static_cast<uint16>(dimension + 2)})};
}

constexpr uint32 CELL_SIDE = 4;
constexpr uint32 CELL_COUNT = CELL_SIDE * CELL_SIDE;
constexpr uint32 LOW_SCORE_CELL = 14;
// floor(1 + p * (384 - 16)) for 25/64, 13/64, zero at cell fourteen, and 2/64 elsewhere.
constexpr StaticArray<uint32, CELL_COUNT> FROZEN_QUOTAS{
    {144, 75, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 1, 12}};
struct FgImageEmissionSample final
{
    float64 SquareRadius;
    float64 UnitAzimuth;
    float64 Scale;
    uint32 Cell;
};

FgImageEmissionSample SampleFgImageEmission(math::RandomKey key, uint32 path, uint32 sample, bool shouldUseFrozenGuide)
{
    float64 squareRadius = static_cast<float64>(math::SampleFloat01(key, {path, sample, 0}));
    float64 unitAzimuth = static_cast<float64>(math::SampleFloat01(key, {path, sample, 1}));
    uint32 allocation = 0;
    if (shouldUseFrozenGuide == true)
    {
        for (uint32 cell = 0; cell < CELL_COUNT; ++cell)
        {
            const uint32 end = allocation + FROZEN_QUOTAS[cell];
            if (path >= allocation && path < end)
            {
                squareRadius = (squareRadius + (cell % CELL_SIDE)) / CELL_SIDE;
                unitAzimuth = (unitAzimuth + (cell / CELL_SIDE)) / CELL_SIDE;
            }
            allocation = end;
        }
    }
    const uint32 cell =
        static_cast<uint32>(unitAzimuth * CELL_SIDE) * CELL_SIDE + static_cast<uint32>(squareRadius * CELL_SIDE);
    const uint32 guidedQuota = shouldUseFrozenGuide == true ? FROZEN_QUOTAS[cell] : 0;
    return {squareRadius, unitAzimuth, ComputeFgOracleFluxScale(guidedQuota, FG_IMAGE_PHOTON_PATHS - allocation), cell};
}

void EmitFgImagePhotons(const FgImageFixture& fixture,
                        math::RandomKey key,
                        uint32 sample,
                        bool shouldUseFrozenGuide,
                        Array<FgOraclePhoton>& inoutPhotons,
                        uint64& inoutLowScoreEmitted)
{
    inoutPhotons.Clear();
    const BorrowedView<const FgOracleTriangle> triangles{fixture.Triangles.GetData(), fixture.Triangles.GetSize()};
    StaticArray<float64, EMITTER_TRIANGLES> areas{};
    float64 emitterArea = 0;
    for (usize emitter = 0; emitter < EMITTER_TRIANGLES; ++emitter)
    {
        const FgOracleTriangle& triangle = triangles[fixture.FirstEmitterTriangle + emitter];
        areas[emitter] =
            math::Length(math::Cross(triangle.BWorld - triangle.AWorld, triangle.CWorld - triangle.AWorld)) / 2;
        emitterArea += areas[emitter];
    }
    const math::Vector3d power = fixture.Emission * (emitterArea * math::kPi);
    for (uint32 path = 0; path < FG_IMAGE_PHOTON_PATHS; ++path)
    {
        const math::Vector3 shape = SampleFgTriple(key, path, sample, EMITTER_DIMENSION);
        const usize triangleIndex = static_cast<float64>(shape.X) * emitterArea <= areas[0] ? 0 : 1;
        const FgOracleTriangle& triangle = triangles[fixture.FirstEmitterTriangle + triangleIndex];
        const float64 root = math::Sqrt(static_cast<float64>(shape.Y));
        const float64 v = root * static_cast<float64>(shape.Z);
        const float64 u = root - v;
        const math::Vector3d originWorld = triangle.AWorld * (1 - root) + triangle.BWorld * u + triangle.CWorld * v;
        const FgImageEmissionSample emission = SampleFgImageEmission(key, path, sample, shouldUseFrozenGuide);
        inoutLowScoreEmitted += emission.Cell == LOW_SCORE_CELL ? 1 : 0;
        const float64 azimuth = 2 * math::kPi * emission.UnitAzimuth;
        const float64 radius = math::Sqrt(emission.SquareRadius);
        // The authored emitter has normal -Y and tangent +X. Area sampling and
        // cosine emission integrate to pi times emitter area before reflection.
        const math::Vector3d directionWorld{radius * math::Cos(azimuth),
                                            -math::Sqrt(1 - emission.SquareRadius),
                                            radius * math::Sin(azimuth)};
        FgOracleSamples random{};
        random[0] = SampleFgTriple(key, path, sample, SCATTER_DIMENSION);
        FgOraclePhotons traced{};
        REQUIRE(TraceFgOraclePhotons(triangles,
                                     originWorld,
                                     directionWorld,
                                     power * emission.Scale,
                                     random,
                                     traced,
                                     PHOTON_EVENTS) == true);
        for (usize event = 0; event < PHOTON_EVENTS; ++event)
        {
            if (traced[event].IsValid == true)
            {
                traced[event].DirectionCell = emission.Cell;
                REQUIRE(inoutPhotons.TryAdd(traced[event]) == true);
            }
        }
    }
}

void SplatFgImageCaustics(const FgImageFixture& fixture,
                          BorrowedView<const FgOraclePhoton> photons,
                          FgImageOracleResult& inoutResult)
{
    const BorrowedView<const FgOracleTriangle> triangles{fixture.Triangles.GetData(), fixture.Triangles.GetSize()};
    const math::Vector3d eyeWorld = WidenFgVector(fixture.Cameras[0].CameraPosition);
    const float64 focalX = fixture.FocalY / ASPECT;
    for (usize index = 0; index < photons.GetSize(); ++index)
    {
        const FgOraclePhoton& photon = photons[index];
        if (photon.IsCaustic == false)
            continue;
        const math::Vector3d offsetWorld = photon.PositionWorld - eyeWorld;
        const float64 depthWorld = -offsetWorld.Z;
        const float64 facingWorld = -math::Dot(photon.NormalWorld, offsetWorld);
        if (depthWorld <= 0 || facingWorld <= 0)
            continue;
        const float64 xPixel = (1 + focalX * offsetWorld.X / depthWorld) * FG_IMAGE_WIDTH / 2;
        const float64 yPixel = (1 - fixture.FocalY * offsetWorld.Y / depthWorld) * FG_IMAGE_HEIGHT / 2;
        if (xPixel < 0 || xPixel >= FG_IMAGE_WIDTH || yPixel < 0 || yPixel >= FG_IMAGE_HEIGHT)
            continue;
        const float64 distanceWorld = math::Length(offsetWorld);
        const math::Vector3d directionWorld = offsetWorld * (1 / distanceWorld);
        FgOracleHit blocker;
        if (TraceFgOracleClosest(triangles, eyeWorld, directionWorld, blocker) == true &&
            blocker.DistanceWorld < distanceWorld - RAY_EPSILON_WORLD)
            continue;
        const ReferenceBsdf& material = triangles[photon.TriangleIndex].Material;
        ReferenceBsdfEvaluation bsdf;
        REQUIRE(EvaluateReferenceBsdf(material,
                                      NarrowFgVector(photon.NormalWorld),
                                      NarrowFgVector(-directionWorld),
                                      NarrowFgVector(photon.IncomingWorld),
                                      bsdf) == rhi::RasterStatus::Ready);
        // Determinant of the perspective raster projection restricted to the receiving plane.
        const float64 jacobian =
            focalX * fixture.FocalY * FG_IMAGE_PHOTON_PATHS * facingWorld / (4 * depthWorld * depthWorld * depthWorld);
        const usize pixel = static_cast<usize>(yPixel) * FG_IMAGE_WIDTH + static_cast<usize>(xPixel);
        inoutResult.VisibleCaustics[pixel] =
            inoutResult.VisibleCaustics[pixel] + math::Hadamard(WidenFgVector(bsdf.Value), photon.Flux) * jacobian;
        ++inoutResult.VisibleCausticPhotons;
        if (bsdf.Value.X > 0 && photon.DirectionCell == LOW_SCORE_CELL)
            ++inoutResult.LowScoreVisible;
    }
}

void GatherFgImageIndirect(const FgImageFixture& fixture,
                           BorrowedView<const FgOraclePhoton> photons,
                           math::RandomKey key,
                           uint32 sample,
                           FgImage& inoutImage)
{
    const BorrowedView<const FgOracleTriangle> triangles{fixture.Triangles.GetData(), fixture.Triangles.GetSize()};
    const math::Vector3d eyeWorld = WidenFgVector(fixture.Cameras[0].CameraPosition);
    for (uint32 pixel = 0; pixel < FG_IMAGE_PHOTON_PATHS; ++pixel)
    {
        const float64 x = (2 * (static_cast<float64>(pixel % FG_IMAGE_WIDTH) + 0.5) / FG_IMAGE_WIDTH - 1) * ASPECT;
        const float64 y = 1 - 2 * (static_cast<float64>(pixel / FG_IMAGE_WIDTH) + 0.5) / FG_IMAGE_HEIGHT;
        const math::Vector3d directionWorld = NormalizeFgVector({x / fixture.FocalY, y / fixture.FocalY, -1});
        FgOracleHit receiver;
        if (TraceFgOracleClosest(triangles, eyeWorld, directionWorld, receiver) == false)
            continue;
        const ReferenceBsdf& receiverMaterial = triangles[receiver.TriangleIndex].Material;
        if (receiverMaterial.Scattering.Model != MaterialModel::Diffuse)
            continue;
        ReferenceBsdfSample bsdf;
        REQUIRE(SampleReferenceBsdf(receiverMaterial,
                                    NarrowFgVector(receiver.NormalWorld),
                                    NarrowFgVector(-directionWorld),
                                    SampleFgTriple(key, pixel, sample, GATHER_DIMENSION),
                                    bsdf) == rhi::RasterStatus::Ready);
        if (bsdf.Accepted == false)
            continue;
        const math::Vector3d gatheredDirectionWorld = WidenFgVector(bsdf.Direction);
        FgOracleHit gather;
        if (TraceFgOracleClosest(triangles,
                                 receiver.PositionWorld + receiver.NormalWorld * RAY_EPSILON_WORLD,
                                 gatheredDirectionWorld,
                                 gather) == false ||
            math::Dot(gather.NormalWorld, gatheredDirectionWorld) >= 0)
            continue;
        const ReferenceBsdf& gatherMaterial = triangles[gather.TriangleIndex].Material;
        if (gatherMaterial.Scattering.Model != MaterialModel::Diffuse)
            continue;
        const math::Vector3d density = GatherFgOraclePhotons(photons,
                                                             gather.PositionWorld,
                                                             gather.NormalWorld,
                                                             -gatheredDirectionWorld,
                                                             gatherMaterial,
                                                             FG_IMAGE_RADIUS_WORLD,
                                                             false);
        inoutImage[pixel] = inoutImage[pixel] + math::Hadamard(WidenFgVector(bsdf.Weight), density);
    }
}
} // namespace

void FgImageFixture::Build(const source_format::SceneSource& source)
{
    REQUIRE(source.Camera.IsPresent == true);
    REQUIRE(source.Camera.EyeWorld.X == 0);
    REQUIRE(source.Camera.EyeWorld.Y == 0);
    REQUIRE(source.Camera.TargetWorld == math::Vector3d{});
    REQUIRE(source.Camera.UpWorld == math::Vector3d{0, 1, 0});
    constexpr float32 NEAR_WORLD = 0.05F;
    constexpr float32 FAR_WORLD = 20;
    math::Matrix4 viewToClip;
    REQUIRE(math::TryPerspectiveReverseZ(static_cast<float32>(source.Camera.VerticalFovRadians),
                                         static_cast<float32>(ASPECT),
                                         NEAR_WORLD,
                                         FAR_WORLD,
                                         viewToClip) == math::MathStatus::Success);
    for (math::Vector4& column : viewToClip.Columns)
        column.Z = column.W - column.Z;
    math::Matrix4 worldToView;
    Cameras[0].CameraPosition = NarrowFgVector(source.Camera.EyeWorld);
    REQUIRE(math::TryLookAt(Cameras[0].CameraPosition, {}, {0, 1, 0}, worldToView) == math::MathStatus::Success);
    Cameras[0].WorldToClip = viewToClip * worldToView;
    FocalY = static_cast<float64>(viewToClip.Columns[1].Y);
    for (const source_format::SourceMaterial& sourceMaterial : source.Materials)
    {
        const bool isDiffuse = sourceMaterial.Model == source_format::SourceMaterialModel::Diffuse;
        REQUIRE((isDiffuse == true || sourceMaterial.Model == source_format::SourceMaterialModel::MetallicRoughness));
        SceneShaderMaterial material;
        material.Scattering.Model = isDiffuse == true ? MaterialModel::Diffuse : MaterialModel::MetallicRoughness;
        material.BaseColor = NarrowFgVector(sourceMaterial.BaseColor);
        material.Metallic = static_cast<float32>(sourceMaterial.Metallic);
        material.Roughness = static_cast<float32>(sourceMaterial.Roughness);
        material.Emission = NarrowFgVector(sourceMaterial.EmittedRadiance);
        material.IsEmissionTwoSided = sourceMaterial.IsEmissionTwoSided;
        REQUIRE(MaterialBindings.TryAdd(static_cast<uint32>(Materials.GetSize())) == true);
        REQUIRE(Materials.TryAdd(material) == true);
    }
    bool hasEmitter = false;
    for (const source_format::SourceObject& object : source.Objects)
    {
        REQUIRE(object.PositionsWorld.GetSize() == QUAD_CORNERS);
        REQUIRE(object.PolygonVertexCounts.GetSize() == 1);
        REQUIRE(object.PolygonIndices.GetSize() == QUAD_CORNERS);
        REQUIRE(object.Material < Materials.GetSize());
        const SceneShaderMaterial& material = Materials[object.Material];
        const uint32 firstVertex = static_cast<uint32>(PositionsWorld.GetSize());
        for (uint32 corner : object.PolygonIndices)
        {
            REQUIRE(corner < QUAD_CORNERS);
            REQUIRE(PositionsWorld.TryAdd(NarrowFgVector(object.PositionsWorld[corner])) == true);
        }
        if (math::Dot(material.Emission, material.Emission) > 0)
        {
            REQUIRE(hasEmitter == false);
            REQUIRE(material.IsEmissionTwoSided == false);
            hasEmitter = true;
            FirstEmitterTriangle = Triangles.GetSize();
            Emission = WidenFgVector(material.Emission);
        }
        for (uint32 corner = 1; corner + 1 < QUAD_CORNERS; ++corner)
        {
            const StaticArray<uint32, TRIANGLE_CORNERS> indices{
                {firstVertex, firstVertex + corner, firstVertex + corner + 1}};
            for (uint32 vertex : indices)
                REQUIRE(Indices.TryAdd(vertex) == true);
            REQUIRE(MaterialSlots.TryAdd(static_cast<uint32>(object.Material)) == true);
            FgOracleTriangle triangle{
                WidenFgVector(PositionsWorld[indices[0]]),
                WidenFgVector(PositionsWorld[indices[1]]),
                WidenFgVector(PositionsWorld[indices[2]]),
                {},
            };
            triangle.Material.Scattering = material.Scattering;
            triangle.Material.BaseColor = material.BaseColor;
            triangle.Material.Metallic = material.Metallic;
            triangle.Material.Roughness = material.Roughness;
            REQUIRE(Triangles.TryAdd(triangle) == true);
        }
    }
    REQUIRE(hasEmitter == true);
    const FgOracleTriangle& emitter = Triangles[FirstEmitterTriangle];
    REQUIRE(NormalizeFgVector(math::Cross(emitter.BWorld - emitter.AWorld, emitter.CWorld - emitter.AWorld)) ==
            math::Vector3d{0, -1, 0});
    Meshes[0].Geometry = {PositionsWorld.GetData(), PositionsWorld.GetSize(), Indices.GetData(), Indices.GetSize()};
    Meshes[0].MaterialSlots = {MaterialSlots.GetData(), MaterialSlots.GetSize()};
    Meshes[0].MaterialBindings = {MaterialBindings.GetData(), MaterialBindings.GetSize()};
    Items[0].SourceId = 1;
    Inputs.Materials = {Materials.GetData(), Materials.GetSize()};
}

void ComputeFgImageOracle(const FgImageFixture& fixture,
                          uint64 seed,
                          uint32 sampleCount,
                          FgImageOracleResult& outResult,
                          bool shouldUseFrozenGuide)
{
    REQUIRE(sampleCount > 0);
    outResult = {};
    Array<FgOraclePhoton> photons;
    const math::RandomKey key{seed};
    for (uint32 sample = 0; sample < sampleCount; ++sample)
    {
        EmitFgImagePhotons(fixture, key, sample, shouldUseFrozenGuide, photons, outResult.LowScoreEmitted);
        const BorrowedView<const FgOraclePhoton> stored{photons.GetData(), photons.GetSize()};
        outResult.StoredPhotons += stored.GetSize();
        GatherFgImageIndirect(fixture, stored, key, sample, outResult.Indirect);
        SplatFgImageCaustics(fixture, stored, outResult);
    }
    for (usize pixel = 0; pixel < FG_IMAGE_PHOTON_PATHS; ++pixel)
    {
        outResult.Indirect[pixel] = outResult.Indirect[pixel] * (1 / static_cast<float64>(sampleCount));
        outResult.VisibleCaustics[pixel] = outResult.VisibleCaustics[pixel] * (1 / static_cast<float64>(sampleCount));
    }
}
} // namespace ludus::graphics::renderer::testing
