#include "internal/render_scene.h"
#include "internal/virtual_camera.h"

#include <ludus/foundation/base/types.h>
#include <ludus/gameplay/camera/camera.hpp>
#include <ludus/graphics/renderer/renderer.hpp>

#include <catch2/catch_test_macros.hpp>

namespace ludus::editor
{
TEST_CASE("Virtual camera samples the applied World independently before raster extraction",
          "[editor][viewport][virtual-camera]")
{
    RenderScene scene;
    scene.Identity = QByteArrayLiteral("applied-world");
    PreviewMesh mesh;
    mesh.Positions = {{-1, -1, 0}, {1, -1, 0}, {0, 1, 0}};
    mesh.Indices = {0, 1, 2};
    scene.Meshes.append(mesh);
    PreviewObject object;
    object.Id = QStringLiteral("subject");
    scene.Objects.append(object);
    gameplay::camera::CameraSample primary;
    primary.Pose.Position = {0, 0, 5};
    primary.Lens.Projection = gameplay::camera::CameraProjection::PerspectiveInfinite;
    primary.Lens.NearPlane = 0.1F;
    const gameplay::camera::CameraSample original = primary;
    VirtualCameraReplay replay;
    REQUIRE(replay.Start(primary, 1) == true);
    QString error;
    graphics::renderer::ViewDescription view;
    const QSize extent(640, 360);
    const auto prepare = [&](foundation::uint64 elapsedUs) {
        gameplay::camera::CameraSample shot;
        return replay.Present(elapsedUs, shot) == true && PrepareCameraView(scene, extent, shot, view, error) == true;
    };
    REQUIRE(prepare(0) == true);
    const foundation::math::Matrix4 initial = view.WorldToClip;
    CHECK(view.CameraPosition.X == 0);
    CHECK(view.Depth == graphics::renderer::DepthConvention::Conventional);
    const QList<QList<foundation::math::Vector3>> lines = MakeCameraFrustum(view);
    REQUIRE(lines.size() == 12);
    REQUIRE(prepare(2000000) == true);
    CHECK(view.CameraPosition.X == 1.5F);
    CHECK(view.CameraForward.X < 0);
    CHECK(MakeCameraFrustum(view) != lines);
    CHECK(primary == original);
    CHECK(scene.Objects.front().Transform == object.Transform);
    CHECK(scene.Cameras.isEmpty() == true);
    REQUIRE(prepare(8000000) == true);
    CHECK(view.WorldToClip == initial);
    scene.Objects.front().Transform.Translation.Z = -50;
    REQUIRE(prepare(8000000) == true);
    CHECK(view.WorldToClip != initial);
    const foundation::math::Matrix4 accepted = view.WorldToClip;
    CHECK(prepare(0) == false);
    CHECK(view.WorldToClip == accepted);
}
} // namespace ludus::editor
