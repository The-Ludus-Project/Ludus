// Saved World viewport T2 motion-precision study (issue #3444, #1199 comment of 2026-12-01):
// Saves and reopens a WorldDocument containing two cooked terrain tiles sharing one indexed edge, a small
// marker mesh placed by an instance translation, and a baked-vertex control. Renders the close, oblique
// camera pass through the Editor's ViewportRasterCapture (LUDUS_EDITOR_FORWARD_GRAPH_FIXTURE) near zero
// and around X = 50 km, crossing one anchor boundary in each direction, and compares both landmarks and
// shared-edge coverage against the shared float64 projection oracle in terrain_motion_precision.h.

#include "internal/builtin_world.h"
#include "internal/render_graph_extraction.h"
#include "internal/render_graph_preview.h"
#include "internal/render_scene.h"
#include "internal/world_document.h"

#include "editor_default_graph.h"
#include "renderer_composite.h"
#include "terrain_motion_precision.h"

#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/rhi/rhi.h>
#include <ludus/graphics/terrain/terrain_patch_mesh.h>
#include <ludus/platform/entropy.h>

#include <QByteArray>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QSize>
#include <QString>
#include <QTemporaryDir>
#include <QThread>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::editor;
using namespace ludus::foundation;
using namespace ludus::graphics::terrain;
using namespace ludus::graphics::terrain::testing;
namespace content_terrain = ludus::content::terrain;
namespace default_graph = ludus::render_graph_packages::editor_default_graph;
namespace rhi = ludus::graphics::rhi;
namespace renderer = ludus::graphics::renderer;

constexpr uint32 WORLD_MOTION_HALF_STEPS = 12;
constexpr int32 WORLD_CAPTURE_TIMEOUT_MILLISECONDS = 30000;
constexpr unsigned long WORLD_CAPTURE_POLL_MICROSECONDS = 200;
/// Matches world_workspace.cpp SCENE_POSITION_LIMIT so saved 50 km test Worlds validate cleanly.
constexpr float64 WORLD_SCHEMA_POSITION_LIMIT_METRES = 1000000.0;
constexpr float32 CHANNEL_MAX = 255.0F;
/// Emissive scale so forward-lit tone-mapped sRGB preserves clear red/blue/green separation.
constexpr float32 EMISSIVE_INTENSITY = 2.0F;

[[nodiscard]] math::Vector3 ToLinearEmission(const MotionColor& color) noexcept
{
    return {static_cast<float32>(color[0]) / CHANNEL_MAX * EMISSIVE_INTENSITY,
            static_cast<float32>(color[1]) / CHANNEL_MAX * EMISSIVE_INTENSITY,
            static_cast<float32>(color[2]) / CHANNEL_MAX * EMISSIVE_INTENSITY};
}

/// Convert a finite reverse-Z clip matrix (near=1, far=0) to conventional depth (near=0, far=1) for
/// ViewportRasterCapture's forward-lit graph.
void ConvertReverseZToConventional(math::Matrix4& inoutMatrix) noexcept
{
    for (math::Vector4& column : inoutMatrix.Columns)
    {
        column.Z = column.W - column.Z;
    }
}

[[nodiscard]] PreviewMesh BuildTilePreviewMesh(const MotionTerrainFixture& fixture,
                                               usize pageIndex,
                                               const TerrainRenderAnchor& anchor,
                                               const QString& meshId)
{
    const content_terrain::TerrainRevisionLayout& layout = fixture.Cooked.Manifest.GetLayout();
    TerrainPatchGrid grid;
    REQUIRE(TryGetTerrainPatchGrid(layout, fixture.Mesh, grid) == TerrainRenderStatus::Success);
    content_terrain::TerrainPage page;
    REQUIRE(TryReadFixturePage(fixture.Cooked, pageIndex, page) == true);
    Array<TerrainVertex> vertices;
    Array<uint16> indices;
    REQUIRE(vertices.TryResize(grid.VerticesPerPatch) == true);
    REQUIRE(indices.TryResize(grid.IndicesPerPatch) == true);
    REQUIRE(TryPrepareTerrainPatchVertices(layout, page, 0, 0, fixture.Mesh, anchor, {}, vertices.AsView()) ==
            TerrainRenderStatus::Success);
    REQUIRE(TryBuildTerrainPatchIndices(fixture.Mesh.CellsPerPatch, indices.AsView()) == TerrainRenderStatus::Success);

    PreviewMesh mesh;
    mesh.Id = meshId;
    mesh.Positions.reserve(static_cast<qsizetype>(vertices.GetSize()));
    mesh.Normals.reserve(static_cast<qsizetype>(vertices.GetSize()));
    for (const TerrainVertex& vertex : vertices)
    {
        mesh.Positions.append(vertex.PositionAnchor);
        mesh.Normals.append(vertex.NormalWorld);
    }
    mesh.Indices.reserve(static_cast<qsizetype>(indices.GetSize()));
    for (const uint16 index : indices)
    {
        mesh.Indices.append(uint32{index});
    }
    return mesh;
}

[[nodiscard]] PreviewMesh
BuildMarkerPreviewMesh(const MotionMarkerMesh& marker, const math::Vector3& meshGridSubtract, const QString& meshId)
{
    PreviewMesh mesh;
    mesh.Id = meshId;
    for (const math::Vector3& vertex : marker.Vertices)
    {
        mesh.Positions.append({static_cast<float32>(vertex.X - meshGridSubtract.X),
                               static_cast<float32>(vertex.Y - meshGridSubtract.Y),
                               static_cast<float32>(vertex.Z - meshGridSubtract.Z)});
        mesh.Normals.append({0, 0, 1});
    }
    for (const uint16 index : marker.Indices)
    {
        mesh.Indices.append(uint32{index});
    }
    return mesh;
}

/// Save a real WorldDocument with terrain and marker entities at their world coordinates, reopen it from disk,
/// and return the reopened World's persisted marker X translation (in binary64).
[[nodiscard]] float64 SaveAndReopenWorldDocument(const QDir& directory,
                                                 const QString& fileName,
                                                 float64 edgeXMetres,
                                                 const math::Vector3d& markerTranslationWorld)
{
    QByteArray rawSchema;
    QString error;
    INFO(error.toStdString());
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), rawSchema, error) == true);
    QJsonObject schemaObject = QJsonDocument::fromJson(rawSchema).object();
    QJsonArray componentsArray = schemaObject.value(QStringLiteral("components")).toArray();
    for (int32 componentIndex = 0; componentIndex < componentsArray.size(); ++componentIndex)
    {
        QJsonObject component = componentsArray[componentIndex].toObject();
        if (component.value(QStringLiteral("id")).toString() != QStringLiteral("transform"))
        {
            continue;
        }
        QJsonArray propertiesArray = component.value(QStringLiteral("properties")).toArray();
        for (int32 propertyIndex = 0; propertyIndex < propertiesArray.size(); ++propertyIndex)
        {
            QJsonObject property = propertiesArray[propertyIndex].toObject();
            const QString id = property.value(QStringLiteral("id")).toString();
            if (id == QStringLiteral("x") || id == QStringLiteral("y") || id == QStringLiteral("z"))
            {
                property.insert(QStringLiteral("min"), -WORLD_SCHEMA_POSITION_LIMIT_METRES);
                property.insert(QStringLiteral("max"), WORLD_SCHEMA_POSITION_LIMIT_METRES);
                propertiesArray[propertyIndex] = property;
            }
        }
        component.insert(QStringLiteral("properties"), propertiesArray);
        componentsArray[componentIndex] = component;
    }
    schemaObject.insert(QStringLiteral("components"), componentsArray);
    const QByteArray schema = QJsonDocument(schemaObject).toJson(QJsonDocument::Compact);

    WorldDocument world;
    REQUIRE(world.LoadSchema(schema, error) == true);
    REQUIRE(world.New(error) == true);

    const identity::EntropySource entropy = ludus::platform::GetSystemEntropySource();
    const auto addEntity = [&](const QString& label, const math::Vector3d& positionWorld) -> QString {
        QString entityId;
        REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("Cube"), entityId, error) == true);
        const QJsonObject entity = world.Entity(entityId);
        QJsonObject components = entity.value(QStringLiteral("components")).toObject();
        QJsonObject transform = components.value(QStringLiteral("transform")).toObject();
        transform.insert(QStringLiteral("x"), positionWorld.X);
        transform.insert(QStringLiteral("y"), positionWorld.Y);
        transform.insert(QStringLiteral("z"), positionWorld.Z);
        components.insert(QStringLiteral("transform"), transform);
        REQUIRE(world.Edit(entityId, components, label, error) == true);
        return entityId;
    };

    const QString westId = addEntity(QStringLiteral("TerrainWest"), {edgeXMetres - MOTION_PAGE_CELLS, 0, 0});
    const QString eastId = addEntity(QStringLiteral("TerrainEast"), {edgeXMetres, 0, 0});
    const QString markerId = addEntity(QStringLiteral("LandmarkMarker"), markerTranslationWorld);

    const QString path = directory.filePath(fileName);
    QFile output(path);
    REQUIRE(output.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    const QByteArray encoded = world.Encode();
    REQUIRE(output.write(encoded) == encoded.size());
    output.close();

    QFile input(path);
    REQUIRE(input.open(QIODevice::ReadOnly) == true);
    const QByteArray bytes = input.readAll();
    WorldDocument reopened;
    REQUIRE(reopened.LoadSchema(schema, error) == true);
    REQUIRE(reopened.Load(bytes, error) == true);
    REQUIRE(reopened.Entity(westId).isEmpty() == false);
    REQUIRE(reopened.Entity(eastId).isEmpty() == false);
    const QJsonObject reopenedMarker = reopened.Entity(markerId);
    REQUIRE(reopenedMarker.isEmpty() == false);
    const QJsonObject markerTransform =
        reopenedMarker.value(QStringLiteral("components")).toObject().value(QStringLiteral("transform")).toObject();
    CHECK(markerTransform.value(QStringLiteral("x")).toDouble() == markerTranslationWorld.X);
    CHECK(markerTransform.value(QStringLiteral("z")).toDouble() == markerTranslationWorld.Z);
    return markerTransform.value(QStringLiteral("x")).toDouble();
}

struct MarkerPlacement final
{
    math::Vector3 MeshSubtract{};
    math::Vector3 InstanceTranslation{};
};

[[nodiscard]] RenderScene MakeViewportMotionScene(const MotionTerrainFixture& fixture,
                                                  const TerrainRenderAnchor& anchor,
                                                  const MotionMarkerMesh& marker,
                                                  const MarkerPlacement& placement,
                                                  const QByteArray& identity)
{
    RenderScene scene;
    scene.Lit = true;
    scene.Meshes.append(BuildTilePreviewMesh(fixture, 0, anchor, QStringLiteral("terrain-west")));
    scene.Meshes.append(BuildTilePreviewMesh(fixture, 1, anchor, QStringLiteral("terrain-east")));
    scene.Meshes.append(BuildMarkerPreviewMesh(marker, placement.MeshSubtract, QStringLiteral("landmark-marker")));

    for (usize i = 0; i < MOTION_MATERIAL_COUNT; ++i)
    {
        PreviewSurface surface;
        surface.Tint = {0, 0, 0, 1};
        surface.FlatTint = {0, 0, 0, 1};
        surface.Emission = ToLinearEmission(MOTION_TILE_COLORS[i]);
        scene.Surfaces.append(surface);
    }
    PreviewSurface markerSurface;
    markerSurface.Tint = {0, 0, 0, 1};
    markerSurface.FlatTint = {0, 0, 0, 1};
    markerSurface.Emission = ToLinearEmission(MOTION_MARKER_COLOR);
    scene.Surfaces.append(markerSurface);

    for (int32 index = 0; index < 2; ++index)
    {
        PreviewObject tile;
        tile.Id = index == 0 ? QStringLiteral("terrain-west") : QStringLiteral("terrain-east");
        tile.Mesh = index;
        tile.Surface = index;
        scene.Objects.append(tile);
    }
    PreviewObject landmark;
    landmark.Id = QStringLiteral("landmark-marker");
    landmark.Mesh = 2;
    landmark.Surface = 2;
    landmark.Transform.Translation = placement.InstanceTranslation;
    scene.Objects.append(landmark);
    scene.Identity = identity;
    return scene;
}

[[nodiscard]] MotionFrameMeasurement CaptureViewportMotionFrame(RenderGraphPreview& inoutPreview,
                                                                uint64& inoutRevision,
                                                                const RenderScene& scene,
                                                                const renderer::ViewDescription& view)
{
    ++inoutRevision;
    RenderGraphExtraction extraction;
    QString error;
    const bool hasExtraction = MakeRenderGraphExtraction(scene, view, inoutRevision, extraction, error);
    INFO(error.toStdString());
    REQUIRE(hasExtraction == true);
    extraction.ContentRevision = inoutRevision;
    inoutPreview.SetExtraction(extraction);

    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < WORLD_CAPTURE_TIMEOUT_MILLISECONDS)
    {
        inoutPreview.Tick();
        if (inoutPreview.WasExtractionRejected(inoutRevision) == true)
        {
            FAIL(inoutPreview.GetDisplayStatus().toStdString());
        }
        if (inoutPreview.GetPresentedRevision() == inoutRevision && inoutPreview.HasPendingWork() == false &&
            inoutPreview.GetOutputTexture().IsValid() == true)
        {
            break;
        }
        QThread::usleep(WORLD_CAPTURE_POLL_MICROSECONDS);
    }
    INFO(inoutPreview.GetDisplayStatus().toStdString());
    REQUIRE(inoutPreview.GetPresentedRevision() == inoutRevision);
    REQUIRE(inoutPreview.HasPendingWork() == false);
    const InspectedTexture texture = inoutPreview.GetOutputTexture();
    REQUIRE(texture.IsValid() == true);
    REQUIRE(texture.Encoding == TexelEncoding::Rgba8Unorm);
    REQUIRE(texture.Width == MOTION_VIEW_WIDTH);
    REQUIRE(texture.Height == MOTION_VIEW_HEIGHT);
    const BorrowedView<const uint8> pixels{reinterpret_cast<const uint8*>(texture.Bytes.constData()),
                                           static_cast<usize>(texture.Bytes.size())};
    return MeasureMotionFrame(pixels, true);
}

[[nodiscard]] renderer::ViewDescription BuildViewportView(const MotionTerrainFixture& fixture,
                                                          const TerrainRenderAnchor& anchor,
                                                          bool shouldUseCheckedFloat64,
                                                          const TerrainCameraDescription& camera)
{
    const content_terrain::TerrainRevisionLayout& layout = fixture.Cooked.Manifest.GetLayout();
    const float64 spacing = static_cast<float64>(layout.SpacingMetres);
    const math::Vector3d anchorWorld{static_cast<float64>(anchor.Sample.X) * spacing,
                                     anchor.HeightMetres,
                                     static_cast<float64>(anchor.Sample.Z) * spacing};
    renderer::ViewDescription view;
    const math::Vector3d eyeLocal = camera.EyeWorld - anchorWorld;
    const math::Vector3d forwardRaw = camera.TargetWorld - camera.EyeWorld;
    const float64 forwardLength = math::Length(forwardRaw);
    REQUIRE(forwardLength > 0);
    const math::Vector3d forward = forwardRaw * (1 / forwardLength);
    view.CameraPosition = {static_cast<float32>(eyeLocal.X),
                           static_cast<float32>(eyeLocal.Y),
                           static_cast<float32>(eyeLocal.Z)};
    view.CameraForward = {static_cast<float32>(forward.X),
                          static_cast<float32>(forward.Y),
                          static_cast<float32>(forward.Z)};

    if (shouldUseCheckedFloat64 == true)
    {
        REQUIRE(TryBuildTerrainAnchorToClip(layout, anchor, {}, camera, view.WorldToClip) ==
                TerrainRenderStatus::Success);
    }
    else
    {
        const math::Vector3 eyeFloat{static_cast<float32>(camera.EyeWorld.X),
                                     static_cast<float32>(camera.EyeWorld.Y),
                                     static_cast<float32>(camera.EyeWorld.Z)};
        const math::Vector3 targetFloat{static_cast<float32>(camera.TargetWorld.X),
                                        static_cast<float32>(camera.TargetWorld.Y),
                                        static_cast<float32>(camera.TargetWorld.Z)};
        math::Matrix4 lookAt;
        math::Matrix4 projection;
        REQUIRE(math::TryLookAt(eyeFloat, targetFloat, {0, 1, 0}, lookAt) == math::MathStatus::Success);
        REQUIRE(math::TryPerspectiveReverseZ(static_cast<float32>(camera.VerticalFovRadians),
                                             static_cast<float32>(camera.AspectRatio),
                                             static_cast<float32>(camera.NearPlaneMetres),
                                             static_cast<float32>(camera.FarPlaneMetres),
                                             projection) == math::MathStatus::Success);
        view.WorldToClip = projection * lookAt;
    }
    ConvertReverseZToConventional(view.WorldToClip);
    view.Depth = renderer::DepthConvention::Conventional;
    view.InfiniteFar = false;
    return view;
}
} // namespace

TEST_CASE("Saved World viewport reproduces T2 shared-edge and small-mesh motion precision near zero and at 50 km",
          "[editor][gpu][terrain][motion-precision]")
{
    rhi::Shutdown();
    rhi::DeviceHandle device;
    rhi::SurfaceHandle target;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    rhi::StartupInfo failure;
    if (rhi::CreateDevice({},
                          { .Width = MOTION_VIEW_WIDTH, .Height = MOTION_VIEW_HEIGHT },
                          description,
                          device,
                          target,
                          &failure) != rhi::DeviceStatus::Ready)
    {
        REQUIRE(failure.Error == rhi::StartupError::AdapterUnavailable);
        SKIP("[capability-unavailable:portable-raster] no native raster adapter");
    }

    QTemporaryDir tempDir;
    REQUIRE(tempDir.isValid() == true);

    MotionTerrainFixture nearFixture;
    MotionTerrainFixture farFixture;
    REQUIRE(TryBuildMotionTerrainFixture(false, nearFixture) == true);
    REQUIRE(TryBuildMotionTerrainFixture(true, farFixture) == true);

    MotionMarkerMesh nearInstanced;
    MotionMarkerMesh farInstanced;
    MotionMarkerMesh farBaked;
    BuildMotionMarkerMesh(nearFixture.EdgeXMetres, false, nearInstanced, nearFixture.Cooking);
    BuildMotionMarkerMesh(farFixture.EdgeXMetres, false, farInstanced, farFixture.Cooking);
    BuildMotionMarkerMesh(farFixture.EdgeXMetres, true, farBaked, farFixture.Cooking);

    // Persist and reopen real WorldDocument JSON files for both origins.
    const float64 reopenedNearMarkerX = SaveAndReopenWorldDocument(QDir(tempDir.path()),
                                                                   QStringLiteral("near.world.json"),
                                                                   nearFixture.EdgeXMetres,
                                                                   nearInstanced.InstanceTranslationWorld);
    const float64 reopenedFarMarkerX = SaveAndReopenWorldDocument(QDir(tempDir.path()),
                                                                  QStringLiteral("far.world.json"),
                                                                  farFixture.EdgeXMetres,
                                                                  farInstanced.InstanceTranslationWorld);
    CHECK(reopenedNearMarkerX == nearInstanced.InstanceTranslationWorld.X);
    CHECK(reopenedFarMarkerX == farInstanced.InstanceTranslationWorld.X);

    Array<MotionCameraStep> nearSteps;
    Array<MotionCameraStep> farInstancedSteps;
    Array<MotionCameraStep> farBakedSteps;
    REQUIRE(TryBuildMotionCameraPass(nearFixture, nearInstanced, WORLD_MOTION_HALF_STEPS, nearSteps) == true);
    REQUIRE(TryBuildMotionCameraPass(farFixture, farInstanced, WORLD_MOTION_HALF_STEPS, farInstancedSteps) == true);
    REQUIRE(TryBuildMotionCameraPass(farFixture, farBaked, WORLD_MOTION_HALF_STEPS, farBakedSteps) == true);

    RenderGraphPreview preview(
        {default_graph::INTERFACE_IDENTITY.GetData(), default_graph::INTERFACE_IDENTITY.GetSize()},
        ludus::shaders::renderer_composite::Vertex(),
        ludus::shaders::renderer_composite::Fragment());
    REQUIRE(preview.AdmitNamedUniforms({default_graph::VERTEX_INTERFACE_IDENTITY.GetData(),
                                        default_graph::VERTEX_INTERFACE_IDENTITY.GetSize()}) == true);
    REQUIRE(preview.Attach(device, target) == true);
    const RenderGraphPreviewLoad loadStatus = preview.Load(QStringLiteral(LUDUS_EDITOR_FORWARD_GRAPH_FIXTURE));
    INFO(preview.GetDisplayStatus().toStdString());
    REQUIRE((loadStatus == RenderGraphPreviewLoad::Staged || loadStatus == RenderGraphPreviewLoad::Waiting));
    const QSize requested(static_cast<int>(MOTION_VIEW_WIDTH), static_cast<int>(MOTION_VIEW_HEIGHT));
    preview.SetReferenceSize(requested);
    REQUIRE(preview.GetTargetSize() == requested);
    uint64 extractionRevision = 0;

    constexpr uint32 EXPECTED_EDGE_ROWS = MOTION_EDGE_BAND_BOTTOM - MOTION_EDGE_BAND_TOP;
    constexpr uint32 EXPECTED_MARKER_ROWS = MOTION_MARKER_BAND_BOTTOM - MOTION_MARKER_BAND_TOP;

    const auto runAnchoredPass = [&](const char* label,
                                     const MotionTerrainFixture& fixture,
                                     bool isFarOrigin,
                                     const MotionMarkerMesh& marker,
                                     bool isBakedControl,
                                     BorrowedView<const MotionCameraStep> steps,
                                     MotionPassSummary& outEdgeSummary,
                                     MotionPassSummary& outMarkerSummary) {
        Array<MotionFrameMeasurement> frames;
        REQUIRE(frames.TryResize(steps.GetSize()) == true);
        RenderScene activeScene;
        TerrainRenderAnchor activeAnchor{};
        bool hasScene = false;
        for (usize i = 0; i < steps.GetSize(); ++i)
        {
            const MotionCameraStep& step = steps[i];
            const TerrainRenderAnchor desiredAnchor = GetMotionBoundaryAnchor(isFarOrigin, step.IsEastOfBoundary);
            if (hasScene == false || desiredAnchor.Sample.X != activeAnchor.Sample.X)
            {
                const float64 spacing = static_cast<float64>(fixture.Cooked.Manifest.GetLayout().SpacingMetres);
                const float64 anchorX = static_cast<float64>(desiredAnchor.Sample.X) * spacing;
                const math::Vector3 meshSubtract =
                    isBakedControl == true ? math::Vector3{static_cast<float32>(anchorX), 0, 0} : math::Vector3{};
                const math::Vector3 instanceRel =
                    isBakedControl == true
                        ? math::Vector3{}
                        : math::Vector3{static_cast<float32>(marker.InstanceTranslationWorld.X - anchorX),
                                        static_cast<float32>(marker.InstanceTranslationWorld.Y),
                                        static_cast<float32>(marker.InstanceTranslationWorld.Z)};
                const QByteArray identity = QByteArray(label) + (step.IsEastOfBoundary == true ? "-east" : "-west");
                const MarkerPlacement placement
                {
                    .MeshSubtract = meshSubtract,
                    .InstanceTranslation = instanceRel,
                };
                activeScene = MakeViewportMotionScene(fixture, desiredAnchor, marker, placement, identity);
                activeAnchor = desiredAnchor;
                hasScene = true;
            }
            const renderer::ViewDescription view = BuildViewportView(fixture, activeAnchor, true, step.Camera);
            frames[i] = CaptureViewportMotionFrame(preview, extractionRevision, activeScene, view);
        }
        outEdgeSummary = SummarizeMotionPass(steps, frames.AsView(), false);
        outMarkerSummary = SummarizeMotionPass(steps, frames.AsView(), true);
        UNSCOPED_INFO("[World-Viewport-Motion] " << label << " edge: held=" << outEdgeSummary.HeldIntervals
                                                 << " crossings=" << outEdgeSummary.BoundaryCrossings
                                                 << " maxPosRaster=" << outEdgeSummary.MaxPositionErrorRasterPixels
                                                 << " maxStepRaster=" << outEdgeSummary.MaxStepErrorRasterPixels
                                                 << " maxStepCont=" << outEdgeSummary.MaxStepErrorContinuousPixels
                                                 << " gaps=" << outEdgeSummary.TotalSharedEdgeGapPixels
                                                 << " minRows=" << outEdgeSummary.MinimumCheckedRows
                                                 << " | marker: held=" << outMarkerSummary.HeldIntervals
                                                 << " maxPosRaster=" << outMarkerSummary.MaxPositionErrorRasterPixels
                                                 << " maxStepRaster=" << outMarkerSummary.MaxStepErrorRasterPixels
                                                 << " maxStepCont=" << outMarkerSummary.MaxStepErrorContinuousPixels
                                                 << " minRows=" << outMarkerSummary.MinimumCheckedRows);
    };

    // 1. Near zero: saved World viewport baseline (two cooked tiles + small instanced marker).
    MotionPassSummary nearEdge;
    MotionPassSummary nearMarker;
    runAnchoredPass("near-zero-instanced",
                    nearFixture,
                    false,
                    nearInstanced,
                    false,
                    nearSteps.AsView(),
                    nearEdge,
                    nearMarker);
    CHECK(nearEdge.BoundaryCrossings == 2);
    CHECK(nearEdge.TotalSharedEdgeGapPixels == 0);
    CHECK(nearEdge.TotalInteriorMissingPixels == 0);
    CHECK(nearEdge.MinimumCheckedRows == EXPECTED_EDGE_ROWS);
    CHECK(nearEdge.MaxStepErrorRasterPixels <= MOTION_GPU_STEP_TOLERANCE_PIXELS);
    CHECK(nearMarker.MinimumCheckedRows == EXPECTED_MARKER_ROWS);
    CHECK(nearMarker.MaxStepErrorRasterPixels <= MOTION_GPU_STEP_TOLERANCE_PIXELS);

    // 2. X = 50 km, anchor-relative saved World viewport (instanced marker subtracted in float64).
    MotionPassSummary farInstancedEdge;
    MotionPassSummary farInstancedMarker;
    runAnchoredPass("50km-anchored-instanced",
                    farFixture,
                    true,
                    farInstanced,
                    false,
                    farInstancedSteps.AsView(),
                    farInstancedEdge,
                    farInstancedMarker);
    CHECK(farInstancedEdge.BoundaryCrossings == 2);
    CHECK(farInstancedEdge.TotalSharedEdgeGapPixels == 0);
    CHECK(farInstancedEdge.TotalInteriorMissingPixels == 0);
    CHECK(farInstancedEdge.MinimumCheckedRows == EXPECTED_EDGE_ROWS);
    CHECK(farInstancedEdge.MaxStepErrorRasterPixels <= MOTION_GPU_STEP_TOLERANCE_PIXELS);
    CHECK(farInstancedMarker.MinimumCheckedRows == EXPECTED_MARKER_ROWS);
    CHECK(farInstancedMarker.MaxStepErrorRasterPixels <= MOTION_GPU_STEP_TOLERANCE_PIXELS);

    // 3. X = 50 km, baked-vertex control with mesh-space grid anchor subtracted before rotation + float64 view.
    MotionPassSummary farBakedEdge;
    MotionPassSummary farBakedMarker;
    runAnchoredPass("50km-grid-anchor-baked",
                    farFixture,
                    true,
                    farBaked,
                    true,
                    farBakedSteps.AsView(),
                    farBakedEdge,
                    farBakedMarker);
    CHECK(farBakedEdge.BoundaryCrossings == 2);
    CHECK(farBakedEdge.TotalSharedEdgeGapPixels == 0);
    CHECK(farBakedEdge.MinimumCheckedRows == EXPECTED_EDGE_ROWS);
    CHECK(farBakedEdge.MaxStepErrorRasterPixels <= MOTION_GPU_STEP_TOLERANCE_PIXELS);
    CHECK(farBakedMarker.MinimumCheckedRows == EXPECTED_MARKER_ROWS);
    CHECK(farBakedMarker.MaxStepErrorRasterPixels <= MOTION_GPU_STEP_TOLERANCE_PIXELS);

    // 4. X = 50 km, unanchored saved World control: ordinary WorldToClip * Matrix(Transform) in binary32
    // exposes camera shake on the instanced small mesh (confirming why anchor subtraction is required).
    {
        RenderScene unanchoredScene;
        unanchoredScene.Lit = true;
        unanchoredScene.Meshes.append(BuildMarkerPreviewMesh(farInstanced, {}, QStringLiteral("unanchored-marker")));
        PreviewSurface markerSurface;
        markerSurface.Tint = {0, 0, 0, 1};
        markerSurface.FlatTint = {0, 0, 0, 1};
        markerSurface.Emission = ToLinearEmission(MOTION_MARKER_COLOR);
        unanchoredScene.Surfaces.append(markerSurface);
        PreviewObject landmark;
        landmark.Id = QStringLiteral("unanchored-marker");
        landmark.Mesh = 0;
        landmark.Surface = 0;
        landmark.Transform.Translation = {static_cast<float32>(farInstanced.InstanceTranslationWorld.X),
                                          static_cast<float32>(farInstanced.InstanceTranslationWorld.Y),
                                          static_cast<float32>(farInstanced.InstanceTranslationWorld.Z)};
        unanchoredScene.Objects.append(landmark);
        unanchoredScene.Identity = "50km-unanchored-instanced";

        Array<MotionFrameMeasurement> frames;
        REQUIRE(frames.TryResize(farInstancedSteps.GetSize()) == true);
        for (usize i = 0; i < farInstancedSteps.GetSize(); ++i)
        {
            const renderer::ViewDescription view =
                BuildViewportView(farFixture, {}, false, farInstancedSteps[i].Camera);
            frames[i] = CaptureViewportMotionFrame(preview, extractionRevision, unanchoredScene, view);
        }
        const MotionPassSummary unanchoredMarker =
            SummarizeMotionPass(farInstancedSteps.AsView(), frames.AsView(), true);
        UNSCOPED_INFO("[World-Viewport-Motion] 50km-unanchored-instanced marker: held="
                      << unanchoredMarker.HeldIntervals
                      << " maxPosRaster=" << unanchoredMarker.MaxPositionErrorRasterPixels
                      << " maxStepRaster=" << unanchoredMarker.MaxStepErrorRasterPixels
                      << " maxStepCont=" << unanchoredMarker.MaxStepErrorContinuousPixels
                      << " minRows=" << unanchoredMarker.MinimumCheckedRows);
        CHECK(unanchoredMarker.MinimumCheckedRows == EXPECTED_MARKER_ROWS);
        CHECK(unanchoredMarker.MaxStepErrorRasterPixels > 0.5);
    }

    preview.Detach();
    REQUIRE(rhi::DestroyDevice(device) == rhi::DeviceStatus::Ready);
    rhi::Shutdown();
}
