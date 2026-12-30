// Clicks in the World viewport with the camera far from the World origin (issue #4683). A world-to-clip matrix with the
// editor's 1 cm near plane cannot be inverted directly from about 100 m away, so every pick ray is built about the
// camera. Each case runs at four distances, either looking back at the origin or at an object that is itself far away.

#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/viewport_object_interaction.h"
#include "internal/viewport_object_overlay.h"
#include "internal/world_document.h"
#include "virtual_detector_world.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/renderer.hpp>

#include <QJsonArray>
#include <QJsonObject>
#include <QPointF>
#include <QRectF>
#include <QSignalSpy>
#include <QString>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

namespace ludus::editor
{
namespace
{
namespace math = foundation::math;
using foundation::float32;
using foundation::float64;
using foundation::int32;
using foundation::uint32;

const QRectF FRAME_PIXEL{0, 0, 800, 600};
/// Acceptance bound for a point projected to a pixel and picked back.
constexpr float64 ROUND_TRIP_TOLERANCE_PIXELS = 0.1;
/// Edge of the distant cube as a fraction of the camera distance, so it covers the same pixels at each distance.
/// At 5 km the cube reaches the largest scale that a World accepts, 1000.
constexpr float64 CUBE_SIZE_FRACTION = 0.2;
/// Edge of a cube near the camera, and that camera's distance from it, in metres.
constexpr float64 NEAR_CUBE_SIZE_METRES = 4;
constexpr float64 NEAR_CUBE_DISTANCE_METRES = 12;

/// A World with one cube, shown by a camera that looks along -Z from a given distance to the World origin.
struct FarScene final
{
    WorldDocument World = tests::MakeDefaultWorld();
    RenderPreview Preview;
    QString CubeId;
    /// The other case is a cube at the origin, seen from cameraDistance metres away.
    bool IsCubeFarAway = false;

    FarScene(float64 cameraDistance, bool isCubeFarAway) : IsCubeFarAway(isCubeFarAway)
    {
        CubeId = tests::AddPreset(World, QStringLiteral("Cube"));
        const float64 size = isCubeFarAway == true ? NEAR_CUBE_SIZE_METRES : cameraDistance * CUBE_SIZE_FRACTION;
        const QJsonObject transform{
            {QStringLiteral("x"), isCubeFarAway == true ? cameraDistance : 0.0},
            {QStringLiteral("y"), 0},
            {QStringLiteral("z"), 0},
            {QStringLiteral("sx"), size},
            {QStringLiteral("sy"), size},
            {QStringLiteral("sz"), size},
        };
        QString error;
        const bool isEdited = tests::EditComponent(World, CubeId, QStringLiteral("transform"), transform, error);
        INFO(error.toStdString());
        REQUIRE(isEdited == true);
        RenderScene scene = tests::LoadScene(World);
        PreviewCamera camera;
        camera.Id = QStringLiteral("far-camera");
        camera.Sample.Pose.Position = isCubeFarAway == true
                                          ? math::Vector3d{cameraDistance, 0, NEAR_CUBE_DISTANCE_METRES}
                                          : math::Vector3d{0, 0, cameraDistance};
        camera.Sample.Lens.Projection = gameplay::camera::CameraProjection::PerspectiveInfinite;
        camera.Sample.Lens.NearPlane = 0.01F;
        scene.Cameras = {camera};
        REQUIRE(Preview.SetScene(scene) == true);
        Preview.Navigate(0, {0, 0}, 1, false);
    }

    [[nodiscard]] graphics::renderer::ViewDescription GetView() const
    {
        graphics::renderer::ViewDescription view;
        QString error;
        REQUIRE(Preview.DescribeView(static_cast<uint32>(FRAME_PIXEL.width()),
                                     static_cast<uint32>(FRAME_PIXEL.height()),
                                     view,
                                     error) == true);
        return view;
    }

    /// Project in float64, so that only the picked position's error is measured.
    [[nodiscard]] QPointF Project(math::Vector3d positionWorld) const
    {
        const math::Matrix4 worldToClip = GetView().WorldToClip;
        const auto transformRow = [&](foundation::usize row) {
            return static_cast<float64>(worldToClip.At(row, 0)) * positionWorld.X +
                   static_cast<float64>(worldToClip.At(row, 1)) * positionWorld.Y +
                   static_cast<float64>(worldToClip.At(row, 2)) * positionWorld.Z +
                   static_cast<float64>(worldToClip.At(row, 3));
        };
        const float64 w = transformRow(3);
        return {FRAME_PIXEL.left() + (transformRow(0) / w + 1) * FRAME_PIXEL.width() * 0.5,
                FRAME_PIXEL.top() + (1 - transformRow(1) / w) * FRAME_PIXEL.height() * 0.5};
    }
};

float64 MeasureDistance(QPointF first, QPointF second)
{
    const QPointF difference = first - second;
    return math::Sqrt(QPointF::dotProduct(difference, difference));
}

/// Every pixel of a small grid around the cube's centre must pick the cube and project back to itself.
void CheckRoundTrip(const FarScene& scene, ViewportObjectInteraction& inoutInteraction)
{
    const math::Affine3 cubeToWorld = scene.Preview.Scene().Objects.first().Transform;
    const math::Vector3 centerWorld = cubeToWorld.Translation;
    const QPointF centerPixel = scene.Project({static_cast<float64>(centerWorld.X),
                                               static_cast<float64>(centerWorld.Y),
                                               static_cast<float64>(centerWorld.Z)});
    float64 worst = 0;
    for (int32 row = -2; row <= 2; ++row)
    {
        for (int32 column = -2; column <= 2; ++column)
        {
            constexpr float64 GRID_STEP_PIXELS = 13.3;
            const QPointF pixel = centerPixel + QPointF(column, row) * GRID_STEP_PIXELS;
            CAPTURE(pixel.x(), pixel.y());
            CHECK(inoutInteraction.PickMesh(pixel, FRAME_PIXEL) == scene.CubeId);
            math::Vector3d hitWorld;
            REQUIRE(inoutInteraction.TryPickSurfacePoint(pixel, FRAME_PIXEL, hitWorld) == true);
            worst = math::Max(worst, MeasureDistance(scene.Project(hitWorld), pixel));
        }
    }
    CAPTURE(worst);
    CHECK(worst <= ROUND_TRIP_TOLERANCE_PIXELS);
}
} // namespace

TEST_CASE("Selection, a terrain brush and a gizmo drag work with the camera far from the World origin",
          "[editor][object-interaction][far-camera]")
{
    const float64 cameraDistance = GENERATE(30.0, 120.0, 1000.0, 5000.0);
    const bool isCubeFarAway = GENERATE(false, true);
    CAPTURE(cameraDistance, isCubeFarAway);
    FarScene scene(cameraDistance, isCubeFarAway);
    REQUIRE(math::Length(scene.GetView().CameraPosition) >= static_cast<float32>(cameraDistance));
    ViewportObjectInteraction interaction(scene.Preview, nullptr);
    const QPointF centerPixel = FRAME_PIXEL.center();

    SECTION("Click to select")
    {
        interaction.SetWorld(scene.World, {}, true);
        interaction.SetTool(ViewportObjectInteraction::Tool::Select);
        QSignalSpy selected(&interaction, &ViewportObjectInteraction::SelectionRequested);
        REQUIRE(interaction.Press(centerPixel, FRAME_PIXEL) == true);
        REQUIRE(selected.count() == 1);
        CHECK(selected[0][0].toString() == scene.CubeId);
    }
    SECTION("Click with a terrain brush")
    {
        interaction.SetWorld(scene.World, scene.CubeId, true);
        interaction.SetTerrainBrush(scene.CubeId, 1, false, false, true);
        QSignalSpy strokes(&interaction, &ViewportObjectInteraction::TerrainStrokeChanged);
        REQUIRE(interaction.Press(centerPixel, FRAME_PIXEL) == true);
        CHECK(strokes.count() == 1);
        REQUIRE(interaction.Release() == true);

        interaction.SetTerrainBrush(scene.CubeId, 1, true, false, true);
        math::Vector3 pointMesh;
        QObject::connect(&interaction,
                         &ViewportObjectInteraction::TerrainPointPicked,
                         &interaction,
                         [&pointMesh](math::Vector3 positionMesh) { pointMesh = positionMesh; });
        const QPointF pressPixel = centerPixel + QPointF(17, -23);
        REQUIRE(interaction.Press(pressPixel, FRAME_PIXEL) == true);
        const math::Vector3 pointWorld =
            math::TransformPoint(scene.Preview.Scene().Objects.first().Transform, pointMesh);
        const QPointF pointPixel = scene.Project({static_cast<float64>(pointWorld.X),
                                                  static_cast<float64>(pointWorld.Y),
                                                  static_cast<float64>(pointWorld.Z)});
        CHECK(MeasureDistance(pointPixel, pressPixel) <= ROUND_TRIP_TOLERANCE_PIXELS);
    }
    SECTION("Drag a plane handle")
    {
        interaction.SetWorld(scene.World, scene.CubeId, true);
        interaction.SetTool(ViewportObjectInteraction::Tool::Move);
        QSignalSpy committed(&interaction, &ViewportObjectInteraction::PlacementCommitted);
        // The XY plane's handle lies up and to the right of the pivot; the view looks along its normal.
        const QPointF handlePixel = centerPixel + QPointF(30, -30);
        REQUIRE(interaction.Hover(handlePixel, FRAME_PIXEL) == true);
        REQUIRE(interaction.GetHoveredHandle().Kind == ViewportObjectInteraction::HandleKind::Plane);
        const QPointF dragPixel(40, -25);
        REQUIRE(interaction.Press(handlePixel, FRAME_PIXEL) == true);
        REQUIRE(interaction.IsDragging() == true);
        REQUIRE(interaction.Move(handlePixel + dragPixel, false) == true);
        REQUIRE(interaction.Release() == true);
        REQUIRE(committed.count() == 1);
        const QJsonArray position = committed[0][1].toJsonObject().value(QStringLiteral("position")).toArray();
        // The plane is parallel to the image, so the pivot moves by exactly the drag.
        const QPointF movedPixel =
            scene.Project({position[0].toDouble(), position[1].toDouble(), position[2].toDouble()});
        CHECK(MeasureDistance(movedPixel, centerPixel + dragPixel) <= ROUND_TRIP_TOLERANCE_PIXELS);
        CHECK(position[2].toDouble() == 0);
    }
    SECTION("Drag an axis handle")
    {
        interaction.SetWorld(scene.World, scene.CubeId, true);
        interaction.SetTool(ViewportObjectInteraction::Tool::Move);
        QSignalSpy committed(&interaction, &ViewportObjectInteraction::PlacementCommitted);
        const QPointF handlePixel = centerPixel + QPointF(70, 0);
        REQUIRE(interaction.Press(handlePixel, FRAME_PIXEL) == true);
        REQUIRE(interaction.GetDraggedHandle().Kind == ViewportObjectInteraction::HandleKind::Axis);
        REQUIRE(interaction.Move(handlePixel + QPointF(40, 0), false) == true);
        REQUIRE(interaction.Release() == true);
        REQUIRE(committed.count() == 1);
    }
}

TEST_CASE("A picked point returns to its pixel at every camera distance and projection",
          "[editor][object-interaction][far-camera]")
{
    const float64 cameraDistance = GENERATE(30.0, 120.0, 1000.0, 5000.0);
    const bool isCubeFarAway = GENERATE(false, true);
    CAPTURE(cameraDistance, isCubeFarAway);
    FarScene scene(cameraDistance, isCubeFarAway);
    ViewportObjectInteraction interaction(scene.Preview, nullptr);
    interaction.SetWorld(scene.World, {}, true);
    SECTION("Looking along an axis")
    {
        CheckRoundTrip(scene, interaction);
    }
    SECTION("Orbited to an oblique view")
    {
        REQUIRE(scene.Preview.FrameEntity(scene.CubeId) == true);
        scene.Preview.Orbit(130, 70);
        if (isCubeFarAway == false)
        {
            scene.Preview.SetOrbitDistance(static_cast<float32>(cameraDistance));
        }
        CheckRoundTrip(scene, interaction);
        // The graph image can show an earlier camera than the live one.
        const graphics::renderer::ViewDescription view = scene.GetView();
        interaction.SetPresentedView(view.WorldToClip, view.CameraPosition);
        CheckRoundTrip(scene, interaction);
    }
    SECTION("Orthographic")
    {
        REQUIRE(scene.Preview.FrameEntity(scene.CubeId) == true);
        scene.Preview.SetAxisView(EditorAxisView::Top);
        REQUIRE(scene.GetView().OrthographicCamera == true);
        CheckRoundTrip(scene, interaction);
    }
}

TEST_CASE("A click says when the camera gives it no pick ray and keeps the selection",
          "[editor][object-interaction][far-camera]")
{
    constexpr float64 CAMERA_DISTANCE = 30;
    FarScene scene(CAMERA_DISTANCE, false);
    ViewportObjectInteraction interaction(scene.Preview, nullptr);
    const QPointF pressPixel = FRAME_PIXEL.center() + QPointF(120, 40);
    const bool isBrushing = GENERATE(false, true);
    CAPTURE(isBrushing);
    interaction.SetWorld(scene.World, scene.CubeId, true);
    interaction.SetTool(ViewportObjectInteraction::Tool::Select);
    if (isBrushing == true)
    {
        interaction.SetTerrainBrush(scene.CubeId, 1, false, false, true);
    }
    // A matrix of zeros projects every point to the same undefined place.
    interaction.SetPresentedView(math::Matrix4{}, {});
    QSignalSpy selected(&interaction, &ViewportObjectInteraction::SelectionRequested);
    ViewportObjectOverlay overlay;
    interaction.BuildOverlay(FRAME_PIXEL, overlay);
    CHECK(overlay.ReadoutText.isEmpty() == true);
    REQUIRE(interaction.Press(pressPixel, FRAME_PIXEL) == true);
    CHECK(selected.isEmpty() == true);
    interaction.BuildOverlay(FRAME_PIXEL, overlay);
    CHECK(overlay.ReadoutText.contains(QStringLiteral("Press Home")) == true);
    CHECK(overlay.ReadoutAnchorPixel == pressPixel);
    CHECK(overlay.FramePixel == FRAME_PIXEL);

    // A camera that can pick answers the message.
    interaction.ClearPresentedView();
    interaction.BuildOverlay(FRAME_PIXEL, overlay);
    CHECK(overlay.ReadoutText.isEmpty() == true);
}
} // namespace ludus::editor
