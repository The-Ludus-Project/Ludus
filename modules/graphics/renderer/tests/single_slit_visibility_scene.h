#pragma once

// Loads tests/scenes/diffraction/single-slit.luscene.json directly through SceneSource and builds the
// matching RenderGraphSceneDescription, ViewDescription, ReferenceSceneData, and binary64 CPU oracle for
// issue 3943. Optional narrow blocker triangles independently occlude the direct path or a single edge leg.
// Test-only.

#include "../src/internal/reference_data.h"
#include "../src/internal/render_graph_ray_scene.h"
#include "../src/internal/scene_edge_hit.h"
#include "../src/internal/scene_edge_visibility.h"
#include "../src/internal/wave_edge_diffraction.h"
#include "scene_query_oracle.h"
#include "single_slit_cases.luslh"

#include <ludus/content/scene_source/scene_source.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/reference.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>
#include <ludus/graphics/renderer/scene_shader_layout.h>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

namespace ludus::graphics::renderer::testing
{
/// Independent leg-occlusion variants layered on top of single-slit.luscene.json.
enum class SingleSlitOcclusion : foundation::uint8
{
    None,
    DirectOnly,
    LeftIncident,
    LeftSensor,
    RightIncident,
    RightSensor,
    Count,
};

inline constexpr foundation::usize SINGLE_SLIT_OCCLUSION_COUNT =
    static_cast<foundation::usize>(SingleSlitOcclusion::Count);

[[nodiscard]] constexpr std::string_view GetSingleSlitOcclusionName(SingleSlitOcclusion occlusion) noexcept
{
    switch (occlusion)
    {
        case SingleSlitOcclusion::None:
            return "unoccluded";
        case SingleSlitOcclusion::DirectOnly:
            return "direct-blocked";
        case SingleSlitOcclusion::LeftIncident:
            return "left-incident-blocked";
        case SingleSlitOcclusion::LeftSensor:
            return "left-sensor-blocked";
        case SingleSlitOcclusion::RightIncident:
            return "right-incident-blocked";
        case SingleSlitOcclusion::RightSensor:
            return "right-sensor-blocked";
        case SingleSlitOcclusion::Count:
            return "invalid";
    }
    return "invalid";
}

/// CPU-side scene representation loaded from the shipped single-slit.luscene.json file.
struct SingleSlitScene final
{
    static constexpr foundation::usize QUAD_VERTICES = 4;
    static constexpr foundation::usize QUAD_INDICES = 6;
    static constexpr foundation::usize TRIANGLE_VERTICES = 3;
    static constexpr foundation::usize MAX_PARTS = 6;

    content::scene_source::SceneSource Source;
    foundation::math::Vector3 LightPositionWorld{};
    foundation::math::Vector3 CameraEyeWorld{};
    foundation::math::Vector3 CameraTargetWorld{};
    foundation::math::Vector3 CameraUpWorld{};
    foundation::float32 CameraVerticalFovRadians = 0;

    foundation::StaticArray<foundation::Array<foundation::math::Vector3>, MAX_PARTS> Positions{};
    foundation::StaticArray<foundation::Array<foundation::uint32>, MAX_PARTS> Indices{};
    foundation::StaticArray<RenderGraphMesh, MAX_PARTS> Meshes{};
    foundation::StaticArray<RenderGraphItem, MAX_PARTS> Items{};
    foundation::usize PartCount = 0;
    SceneShaderInputs Inputs;
    ViewDescription Camera{};

    explicit SingleSlitScene(SingleSlitOcclusion occlusion = SingleSlitOcclusion::None)
    {
        const std::string path = std::string(LUDUS_TEST_SCENES_DIR) + "/diffraction/single-slit.luscene.json";
        std::ifstream stream(path, std::ios::binary);
        REQUIRE(stream.good() == true);
        const std::string text{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
        content::scene_source::SceneSourceError error;
        REQUIRE(content::scene_source::ParseSceneSource(text, Source, error) ==
                content::scene_source::SceneSourceStatus::Success);
        REQUIRE(Source.Camera.IsPresent == true);
        REQUIRE(Source.Lights.GetSize() == 1);
        REQUIRE(Source.Lights[0].Kind == content::scene_source::SourceLightKind::Point);
        REQUIRE(Source.Objects.GetSize() == 2);

        LightPositionWorld = narrow(Source.Lights[0].PositionWorld);
        CameraEyeWorld = narrow(Source.Camera.EyeWorld);
        CameraTargetWorld = narrow(Source.Camera.TargetWorld);
        CameraUpWorld = narrow(Source.Camera.UpWorld);
        CameraVerticalFovRadians = static_cast<foundation::float32>(Source.Camera.VerticalFovRadians);

        REQUIRE(static_cast<foundation::float64>(LightPositionWorld.X) == SINGLE_SLIT_LIGHT_X);
        REQUIRE(static_cast<foundation::float64>(LightPositionWorld.Y) == SINGLE_SLIT_LIGHT_Y);
        REQUIRE(static_cast<foundation::float64>(LightPositionWorld.Z) == SINGLE_SLIT_LIGHT_Z);

        // Object 0 is the white wall quad at z = -1.
        const content::scene_source::SourceObject& wall = Source.Objects[0];
        REQUIRE(wall.PositionsWorld.GetSize() == QUAD_VERTICES);
        REQUIRE(wall.PolygonIndices.GetSize() == QUAD_VERTICES);
        foundation::StaticArray<foundation::math::Vector3, QUAD_VERTICES> wallCorners{};
        for (foundation::usize index = 0; index < QUAD_VERTICES; ++index)
        {
            wallCorners[index] = narrow(wall.PositionsWorld[wall.PolygonIndices[index]]);
        }
        addQuad(0, SINGLE_SLIT_SOURCE_WALL, wallCorners, {0.8F, 0.8F, 0.8F, 1.0F});

        // Object 1 is the aperture screen at z = 0; BuildApertureQuads produces:
        // [0] left sheet, [1] right sheet, [2] top bridge, [3] bottom bridge.
        const content::scene_source::SourceObject& screen = Source.Objects[1];
        REQUIRE(screen.Aperture.IsPresent == true);
        REQUIRE(screen.Aperture.Shape.Opening == 2.0 * SINGLE_SLIT_HALF_OPENING_WORLD);
        content::scene_source::ApertureQuads quads;
        REQUIRE(content::scene_source::BuildApertureQuads(screen.Aperture.Shape, quads) == true);
        REQUIRE(quads.Count == 4);
        const foundation::StaticArray<foundation::uint64, 4> screenSourceIds{{
            SINGLE_SLIT_SOURCE_LEFT_SCREEN,
            SINGLE_SLIT_SOURCE_RIGHT_SCREEN,
            SINGLE_SLIT_SOURCE_TOP_BRIDGE,
            SINGLE_SLIT_SOURCE_BOTTOM_BRIDGE,
        }};
        for (foundation::usize quadIndex = 0; quadIndex < quads.Count; ++quadIndex)
        {
            foundation::StaticArray<foundation::math::Vector3, QUAD_VERTICES> corners{};
            for (foundation::usize corner = 0; corner < QUAD_VERTICES; ++corner)
            {
                const foundation::math::Vector3d local = quads.Quads[quadIndex][corner];
                corners[corner] = narrow(screen.Aperture.CenterWorld + local);
            }
            addQuad(quadIndex + 1, screenSourceIds[quadIndex], corners, {0.0F, 0.0F, 0.0F, 1.0F});
        }
        PartCount = 5;

        if (occlusion != SingleSlitOcclusion::None)
        {
            addBlocker(occlusion);
        }

        buildCamera();
    }

    SingleSlitScene(const SingleSlitScene&) = delete;
    SingleSlitScene& operator=(const SingleSlitScene&) = delete;

    [[nodiscard]] foundation::BorrowedView<const RenderGraphMesh> GetMeshes() const noexcept
    {
        return {Meshes.GetData(), PartCount};
    }

    [[nodiscard]] foundation::BorrowedView<const RenderGraphItem> GetItems() const noexcept
    {
        return {Items.GetData(), PartCount};
    }

    [[nodiscard]] foundation::core::UniquePtr<internal::ReferenceJob> BuildReferenceScene() const
    {
        constexpr foundation::usize CPU_SCENE_BYTES = foundation::usize{4} * 1024 * 1024;
        RenderGraphSceneDescription description;
        description.Meshes = GetMeshes();
        description.Items = GetItems();
        description.Inputs = Inputs;
        description.HasMaterialInterface = true;
        ReferenceCaptureDescription capture;
        capture.OrthographicCamera = true;
        foundation::core::UniquePtr<internal::ReferenceJob> job;
        REQUIRE(internal::BuildMaterialGraphRayScene(description, capture, CPU_SCENE_BYTES, job) ==
                rhi::RasterStatus::Ready);
        REQUIRE(job.Get() != nullptr);
        return job;
    }

private:
    static foundation::math::Vector3 narrow(foundation::math::Vector3d value) noexcept
    {
        return {static_cast<foundation::float32>(value.X),
                static_cast<foundation::float32>(value.Y),
                static_cast<foundation::float32>(value.Z)};
    }

    void addQuad(foundation::usize partIndex,
                 foundation::uint64 sourceId,
                 const foundation::StaticArray<foundation::math::Vector3, QUAD_VERTICES>& corners,
                 foundation::math::Vector4 color)
    {
        REQUIRE(Positions[partIndex].TryResize(QUAD_VERTICES) == true);
        REQUIRE(Indices[partIndex].TryResize(QUAD_INDICES) == true);
        for (foundation::usize index = 0; index < QUAD_VERTICES; ++index)
        {
            Positions[partIndex][index] = corners[index];
        }
        Indices[partIndex][0] = 0;
        Indices[partIndex][1] = 1;
        Indices[partIndex][2] = 2;
        Indices[partIndex][3] = 0;
        Indices[partIndex][4] = 2;
        Indices[partIndex][5] = 3;
        Meshes[partIndex].Geometry = {Positions[partIndex].GetData(),
                                      Positions[partIndex].GetSize(),
                                      Indices[partIndex].GetData(),
                                      Indices[partIndex].GetSize()};
        Items[partIndex].SourceId = sourceId;
        Items[partIndex].MeshIndex = static_cast<foundation::uint32>(partIndex);
        Items[partIndex].Material.Color = color;
    }

    void addBlocker(SingleSlitOcclusion occlusion)
    {
        // Narrow opaque blocker strip spanning y in [-0.05, +0.05] to isolate one leg cleanly.
        constexpr foundation::float32 HALF_HEIGHT = 0.05F;
        foundation::float32 centerX = 0.0F;
        foundation::float32 planeZ = -0.5F;
        foundation::float32 halfWidth = 0.004F;
        switch (occlusion)
        {
            case SingleSlitOcclusion::DirectOnly:
                // Place between light (z = +0.5) and slit (z = 0) so the camera (z = -0.1) still sees the wall.
                centerX = 0.0F;
                planeZ = 0.25F;
                halfWidth = 0.005F;
                break;
            case SingleSlitOcclusion::LeftIncident:
                centerX = -0.0125F;
                planeZ = 0.25F;
                halfWidth = 0.004F;
                break;
            case SingleSlitOcclusion::LeftSensor:
                centerX = -0.0125F;
                planeZ = -0.5F;
                halfWidth = 0.004F;
                break;
            case SingleSlitOcclusion::RightIncident:
                centerX = 0.0125F;
                planeZ = 0.25F;
                halfWidth = 0.004F;
                break;
            case SingleSlitOcclusion::RightSensor:
                centerX = 0.0125F;
                planeZ = -0.5F;
                halfWidth = 0.004F;
                break;
            case SingleSlitOcclusion::None:
            case SingleSlitOcclusion::Count:
                return;
        }
        const foundation::StaticArray<foundation::math::Vector3, QUAD_VERTICES> corners{{
            {centerX - halfWidth, -HALF_HEIGHT, planeZ},
            {centerX + halfWidth, -HALF_HEIGHT, planeZ},
            {centerX + halfWidth, HALF_HEIGHT, planeZ},
            {centerX - halfWidth, HALF_HEIGHT, planeZ},
        }};
        addQuad(PartCount, SINGLE_SLIT_SOURCE_BLOCKER, corners, {0.2F, 0.2F, 0.2F, 1.0F});
        ++PartCount;
    }

    void buildCamera()
    {
        foundation::math::Matrix4 look;
        foundation::math::Matrix4 projection;
        constexpr foundation::float32 NEAR_PLANE = 0.1F;
        constexpr foundation::float32 FAR_PLANE = 10.0F;
        REQUIRE(foundation::math::TryLookAt(CameraEyeWorld, CameraTargetWorld, CameraUpWorld, look) ==
                foundation::math::MathStatus::Success);
        const foundation::float32 aspect =
            static_cast<foundation::float32>(SINGLE_SLIT_WIDTH) / static_cast<foundation::float32>(SINGLE_SLIT_HEIGHT);
        REQUIRE(foundation::math::TryPerspectiveReverseZ(CameraVerticalFovRadians,
                                                         aspect,
                                                         NEAR_PLANE,
                                                         FAR_PLANE,
                                                         projection) == foundation::math::MathStatus::Success);
        Camera.WorldToClip = projection * look;
        Camera.Depth = DepthConvention::ReverseZ;
        Camera.CameraPosition = CameraEyeWorld;
        const foundation::math::Vector3 forward = CameraTargetWorld - CameraEyeWorld;
        const foundation::float32 length =
            std::sqrt(forward.X * forward.X + forward.Y * forward.Y + forward.Z * forward.Z);
        Camera.CameraForward = {forward.X / length, forward.Y / length, forward.Z / length};
        Camera.OrthographicCamera = false;
    }
};

struct SingleSlitKnifeEdgeInfo final
{
    foundation::uint32 SeedTriangleIndex = 0;
    foundation::uint32 BeginCorner = 0;
    foundation::uint32 EndCorner = 0;
    foundation::uint32 OppositeCorner = 0;
    bool IsFound = false;
};

struct SingleSlitKnifeEdgeSpec final
{
    foundation::uint64 SourceId = 0;
    foundation::float32 ExpectedXWorld = 0;
};

[[nodiscard]] inline SingleSlitKnifeEdgeInfo FindSingleSlitKnifeEdge(const internal::ReferenceSceneData& scene,
                                                                     const SingleSlitKnifeEdgeSpec& spec) noexcept
{
    SingleSlitKnifeEdgeInfo result;
    constexpr foundation::float32 EDGE_X_TOLERANCE_WORLD = 0.0001F;
    constexpr foundation::float32 EDGE_SPAN_MIN_WORLD = 2.0F;
    for (foundation::usize index = 0; index < scene.Triangles.GetSize(); ++index)
    {
        const internal::ReferenceTriangle& triangle = scene.Triangles[index];
        if (triangle.ShaderSourceId != spec.SourceId)
        {
            continue;
        }
        foundation::StaticArray<foundation::uint32, 3> onLine{};
        foundation::uint32 onLineCount = 0;
        foundation::uint32 opposite = 0;
        for (foundation::uint32 corner = 0; corner < 3; ++corner)
        {
            if (foundation::math::Abs(triangle.Positions[corner].X - spec.ExpectedXWorld) < EDGE_X_TOLERANCE_WORLD)
            {
                onLine[onLineCount] = corner;
                ++onLineCount;
            }
            else
            {
                opposite = corner;
            }
        }
        if (onLineCount == 2)
        {
            const foundation::float32 span =
                foundation::math::Abs(triangle.Positions[onLine[1]].Y - triangle.Positions[onLine[0]].Y);
            if (span > EDGE_SPAN_MIN_WORLD)
            {
                result.SeedTriangleIndex = static_cast<foundation::uint32>(index);
                result.BeginCorner = onLine[0];
                result.EndCorner = onLine[1];
                result.OppositeCorner = opposite;
                result.IsFound = true;
                return result;
            }
        }
    }
    return result;
}

[[nodiscard]] inline foundation::uint32 FindSingleSlitWallTriangle(const internal::ReferenceSceneData& scene,
                                                                   foundation::math::Vector3 pointWorld) noexcept
{
    for (foundation::usize index = 0; index < scene.Triangles.GetSize(); ++index)
    {
        const internal::ReferenceTriangle& triangle = scene.Triangles[index];
        if (triangle.ShaderSourceId != SINGLE_SLIT_SOURCE_WALL)
        {
            continue;
        }
        const foundation::math::Vector3d a{static_cast<foundation::float64>(triangle.Positions[0].X),
                                           static_cast<foundation::float64>(triangle.Positions[0].Y),
                                           static_cast<foundation::float64>(triangle.Positions[0].Z)};
        const foundation::math::Vector3d b{static_cast<foundation::float64>(triangle.Positions[1].X),
                                           static_cast<foundation::float64>(triangle.Positions[1].Y),
                                           static_cast<foundation::float64>(triangle.Positions[1].Z)};
        const foundation::math::Vector3d c{static_cast<foundation::float64>(triangle.Positions[2].X),
                                           static_cast<foundation::float64>(triangle.Positions[2].Y),
                                           static_cast<foundation::float64>(triangle.Positions[2].Z)};
        const foundation::math::Vector3d p{static_cast<foundation::float64>(pointWorld.X),
                                           static_cast<foundation::float64>(pointWorld.Y),
                                           static_cast<foundation::float64>(pointWorld.Z)};
        const foundation::math::Vector3d v0 = b - a;
        const foundation::math::Vector3d v1 = c - a;
        const foundation::math::Vector3d v2 = p - a;
        const foundation::float64 d00 = foundation::math::Dot(v0, v0);
        const foundation::float64 d01 = foundation::math::Dot(v0, v1);
        const foundation::float64 d11 = foundation::math::Dot(v1, v1);
        const foundation::float64 d20 = foundation::math::Dot(v2, v0);
        const foundation::float64 d21 = foundation::math::Dot(v2, v1);
        const foundation::float64 denom = d00 * d11 - d01 * d01;
        if (denom == 0)
        {
            continue;
        }
        const foundation::float64 u = (d11 * d20 - d01 * d21) / denom;
        const foundation::float64 v = (d00 * d21 - d01 * d20) / denom;
        constexpr foundation::float64 EDGE_EPSILON = -1e-6;
        if (u >= EDGE_EPSILON && v >= EDGE_EPSILON && u + v <= 1.0 - EDGE_EPSILON)
        {
            return static_cast<foundation::uint32>(index);
        }
    }
    return internal::EDGE_HIT_NO_TRIANGLE;
}

/// Independent brute-force scan classifying whether `segment` hits any covered triangle not in `excluded`.
[[nodiscard]] inline foundation::uint32 TraceSingleSlitOracleSegment(const internal::ReferenceSceneData& scene,
                                                                     const internal::EdgeVisibilitySegment& segment)
{
    const foundation::math::Vector3d origin{static_cast<foundation::float64>(segment.OriginWorld.X),
                                            static_cast<foundation::float64>(segment.OriginWorld.Y),
                                            static_cast<foundation::float64>(segment.OriginWorld.Z)};
    for (foundation::usize index = 0; index < scene.Triangles.GetSize(); ++index)
    {
        if (index == segment.ExcludedTriangles[0] || index == segment.ExcludedTriangles[1])
        {
            continue;
        }
        const internal::ReferenceTriangle& triangle = scene.Triangles[index];
        const foundation::math::Vector3d v0{static_cast<foundation::float64>(triangle.Positions[0].X),
                                            static_cast<foundation::float64>(triangle.Positions[0].Y),
                                            static_cast<foundation::float64>(triangle.Positions[0].Z)};
        const foundation::math::Vector3d v1{static_cast<foundation::float64>(triangle.Positions[1].X),
                                            static_cast<foundation::float64>(triangle.Positions[1].Y),
                                            static_cast<foundation::float64>(triangle.Positions[1].Z)};
        const foundation::math::Vector3d v2{static_cast<foundation::float64>(triangle.Positions[2].X),
                                            static_cast<foundation::float64>(triangle.Positions[2].Y),
                                            static_cast<foundation::float64>(triangle.Positions[2].Z)};
        const foundation::math::Vector3d e1 = v1 - v0;
        const foundation::math::Vector3d e2 = v2 - v0;
        const foundation::math::Vector3d pvec = foundation::math::Cross(segment.DirectionWorld, e2);
        const foundation::float64 det = foundation::math::Dot(e1, pvec);
        constexpr foundation::float64 DET_EPSILON = 1e-12;
        if (foundation::math::Abs(det) < DET_EPSILON)
        {
            continue;
        }
        const foundation::float64 invDet = 1.0 / det;
        const foundation::math::Vector3d tvec = origin - v0;
        const foundation::float64 u = foundation::math::Dot(tvec, pvec) * invDet;
        if (u < 0.0 || u > 1.0)
        {
            continue;
        }
        const foundation::math::Vector3d qvec = foundation::math::Cross(tvec, e1);
        const foundation::float64 v = foundation::math::Dot(segment.DirectionWorld, qvec) * invDet;
        if (v < 0.0 || u + v > 1.0)
        {
            continue;
        }
        const foundation::float64 distance = foundation::math::Dot(e2, qvec) * invDet;
        if (distance > 0.0 && distance <= segment.MaximumDistanceWorld)
        {
            return SINGLE_SLIT_QUERY_SURFACE;
        }
    }
    return SINGLE_SLIT_QUERY_MISS;
}

/// CPU oracle evaluation of all 5 legs, UTD fields, and total power at one wall receiver point.
struct SingleSlitOracleResult final
{
    foundation::uint32 DirectQuery = SINGLE_SLIT_QUERY_FAILURE;
    foundation::uint32 LeftIncidentQuery = SINGLE_SLIT_QUERY_FAILURE;
    foundation::uint32 LeftSensorQuery = SINGLE_SLIT_QUERY_FAILURE;
    foundation::uint32 RightIncidentQuery = SINGLE_SLIT_QUERY_FAILURE;
    foundation::uint32 RightSensorQuery = SINGLE_SLIT_QUERY_FAILURE;
    internal::EdgeHitStatus LeftMakeStatus = internal::EdgeHitStatus::Invalid;
    internal::EdgeHitStatus RightMakeStatus = internal::EdgeHitStatus::Invalid;
    bool IsLeftDiffracting = false;
    bool IsRightDiffracting = false;
    bool HasFailed = false;
    WaveField LeftField{};
    WaveField RightField{};
    WaveField TotalField{};
    foundation::float64 TotalPower = 0;
    foundation::math::Vector3 LeftPointWorld{};
    foundation::math::Vector3 RightPointWorld{};
};

[[nodiscard]] inline SingleSlitOracleResult EvaluateSingleSlitOracle(const internal::ReferenceSceneData& scene,
                                                                     const internal::EdgeHitGeneration& generation,
                                                                     foundation::math::Vector3 lightWorld,
                                                                     foundation::math::Vector3 receiverWorld) noexcept
{
    SingleSlitOracleResult result;
    const foundation::uint32 wallTriangle = FindSingleSlitWallTriangle(scene, receiverWorld);
    if (wallTriangle == internal::EDGE_HIT_NO_TRIANGLE)
    {
        result.HasFailed = true;
        return result;
    }

    // Direct S-R ray (excluding the wall triangle itself, matching SpawnSurfaceRay semantics).
    const foundation::math::Vector3d sourceDouble{static_cast<foundation::float64>(lightWorld.X),
                                                  static_cast<foundation::float64>(lightWorld.Y),
                                                  static_cast<foundation::float64>(lightWorld.Z)};
    const foundation::math::Vector3d receiverDouble{static_cast<foundation::float64>(receiverWorld.X),
                                                    static_cast<foundation::float64>(receiverWorld.Y),
                                                    static_cast<foundation::float64>(receiverWorld.Z)};
    const foundation::math::Vector3d directDelta = sourceDouble - receiverDouble;
    const foundation::float64 directDistance = foundation::math::Sqrt(foundation::math::Dot(directDelta, directDelta));
    internal::EdgeVisibilitySegment directSegment;
    directSegment.OriginWorld = receiverWorld;
    directSegment.DirectionWorld = directDelta * (1.0 / directDistance);
    directSegment.MaximumDistanceWorld = directDistance * (1.0 - 1e-5);
    directSegment.ExcludedTriangles = {{wallTriangle, internal::EDGE_HIT_NO_TRIANGLE}};
    result.DirectQuery = TraceSingleSlitOracleSegment(scene, directSegment);

    internal::EdgeVisibilityLight light;
    light.PositionWorld = lightWorld;
    light.TriangleIndex = internal::EDGE_HIT_NO_TRIANGLE;
    light.HasFiniteEndpoint = true;

    internal::EdgeVisibilityReceiver receiver;
    receiver.PositionWorld = receiverWorld;
    receiver.TriangleIndex = wallTriangle;

    struct EdgeEvaluation final
    {
        internal::EdgeHitStatus MakeStatus = internal::EdgeHitStatus::Invalid;
        bool IsDiffracting = false;
        WaveField Field{};
        foundation::math::Vector3 PointWorld{};
        foundation::uint32 IncidentQuery = SINGLE_SLIT_QUERY_FAILURE;
        foundation::uint32 SensorQuery = SINGLE_SLIT_QUERY_FAILURE;
    };

    const auto evaluateEdge = [&](const SingleSlitKnifeEdgeSpec& spec, EdgeEvaluation& outEvaluation) noexcept {
        const SingleSlitKnifeEdgeInfo knife = FindSingleSlitKnifeEdge(scene, spec);
        if (knife.IsFound == false)
        {
            outEvaluation.MakeStatus = internal::EdgeHitStatus::Invalid;
            return;
        }
        const internal::ReferenceTriangle& triangle = scene.Triangles[knife.SeedTriangleIndex];
        const foundation::math::Vector3 begin = triangle.Positions[knife.BeginCorner];
        const foundation::math::Vector3 end = triangle.Positions[knife.EndCorner];
        const foundation::math::Vector3 opposite = triangle.Positions[knife.OppositeCorner];
        internal::UtdEdge edge;
        if (internal::TryMakeUtdEdge({static_cast<foundation::float64>(begin.X),
                                      static_cast<foundation::float64>(begin.Y),
                                      static_cast<foundation::float64>(begin.Z)},
                                     {static_cast<foundation::float64>(end.X),
                                      static_cast<foundation::float64>(end.Y),
                                      static_cast<foundation::float64>(end.Z)},
                                     {static_cast<foundation::float64>(opposite.X),
                                      static_cast<foundation::float64>(opposite.Y),
                                      static_cast<foundation::float64>(opposite.Z)},
                                     {},
                                     1,
                                     edge) == false)
        {
            outEvaluation.MakeStatus = internal::EdgeHitStatus::Invalid;
            return;
        }
        const internal::UtdEdgeField field =
            internal::EvaluateUtdEdgeField(edge, sourceDouble, receiverDouble, SINGLE_SLIT_WAVELENGTH_WORLD);
        outEvaluation.IsDiffracting = field.IsDiffracting;
        outEvaluation.Field = field.Field;
        outEvaluation.PointWorld = {static_cast<foundation::float32>(field.PointWorld.X),
                                    static_cast<foundation::float32>(field.PointWorld.Y),
                                    static_cast<foundation::float32>(field.PointWorld.Z)};
        if (field.IsDiffracting == false)
        {
            outEvaluation.MakeStatus = internal::EdgeHitStatus::Invalid;
            return;
        }
        internal::EdgeHit edgeHit;
        internal::EdgeHitSearchCost cost;
        internal::EdgeHitRequest request;
        request.Generation = generation;
        request.TriangleIndex = knife.SeedTriangleIndex;
        request.BeginCorner = knife.BeginCorner;
        request.EndCorner = knife.EndCorner;
        request.PointWorld = outEvaluation.PointWorld;
        outEvaluation.MakeStatus = internal::MakeEdgeHit(scene, request, edgeHit, cost);
        if (outEvaluation.MakeStatus != internal::EdgeHitStatus::Ready)
        {
            return;
        }
        internal::EdgeVisibilitySegment incidentSegment;
        if (internal::MakeEdgeLightSegment(scene, generation, edgeHit, light, incidentSegment) ==
            internal::EdgeVisibilityStatus::Ready)
        {
            outEvaluation.IncidentQuery = TraceSingleSlitOracleSegment(scene, incidentSegment);
        }
        else
        {
            outEvaluation.IncidentQuery = SINGLE_SLIT_QUERY_FAILURE;
            result.HasFailed = true;
        }
        internal::EdgeVisibilitySegment sensorSegment;
        if (internal::MakeEdgeReceiverSegment(scene, generation, receiver, edgeHit, sensorSegment) ==
            internal::EdgeVisibilityStatus::Ready)
        {
            outEvaluation.SensorQuery = TraceSingleSlitOracleSegment(scene, sensorSegment);
        }
        else
        {
            outEvaluation.SensorQuery = SINGLE_SLIT_QUERY_FAILURE;
            result.HasFailed = true;
        }
    };

    EdgeEvaluation leftEvaluation;
    evaluateEdge(
        {
            .SourceId = SINGLE_SLIT_SOURCE_LEFT_SCREEN,
            .ExpectedXWorld = -static_cast<foundation::float32>(SINGLE_SLIT_HALF_OPENING_WORLD),
        },
        leftEvaluation);
    result.LeftMakeStatus = leftEvaluation.MakeStatus;
    result.IsLeftDiffracting = leftEvaluation.IsDiffracting;
    result.LeftField = leftEvaluation.Field;
    result.LeftPointWorld = leftEvaluation.PointWorld;
    result.LeftIncidentQuery = leftEvaluation.IncidentQuery;
    result.LeftSensorQuery = leftEvaluation.SensorQuery;

    EdgeEvaluation rightEvaluation;
    evaluateEdge(
        {
            .SourceId = SINGLE_SLIT_SOURCE_RIGHT_SCREEN,
            .ExpectedXWorld = static_cast<foundation::float32>(SINGLE_SLIT_HALF_OPENING_WORLD),
        },
        rightEvaluation);
    result.RightMakeStatus = rightEvaluation.MakeStatus;
    result.IsRightDiffracting = rightEvaluation.IsDiffracting;
    result.RightField = rightEvaluation.Field;
    result.RightPointWorld = rightEvaluation.PointWorld;
    result.RightIncidentQuery = rightEvaluation.IncidentQuery;
    result.RightSensorQuery = rightEvaluation.SensorQuery;

    if (result.HasFailed == false)
    {
        internal::WaveConnectionField connection =
            internal::BeginWaveConnectionField(sourceDouble,
                                               receiverDouble,
                                               SINGLE_SLIT_WAVELENGTH_WORLD,
                                               result.DirectQuery == SINGLE_SLIT_QUERY_MISS);
        if (result.IsLeftDiffracting == true && result.LeftMakeStatus == internal::EdgeHitStatus::Ready &&
            result.LeftIncidentQuery == SINGLE_SLIT_QUERY_MISS && result.LeftSensorQuery == SINGLE_SLIT_QUERY_MISS)
        {
            connection.Field.Real += result.LeftField.Real;
            connection.Field.Imaginary += result.LeftField.Imaginary;
        }
        if (result.IsRightDiffracting == true && result.RightMakeStatus == internal::EdgeHitStatus::Ready &&
            result.RightIncidentQuery == SINGLE_SLIT_QUERY_MISS && result.RightSensorQuery == SINGLE_SLIT_QUERY_MISS)
        {
            connection.Field.Real += result.RightField.Real;
            connection.Field.Imaginary += result.RightField.Imaginary;
        }
        result.TotalField = connection.Field;
        result.TotalPower = internal::GetWaveConnectionPower(connection);
    }
    return result;
}
} // namespace ludus::graphics::renderer::testing
