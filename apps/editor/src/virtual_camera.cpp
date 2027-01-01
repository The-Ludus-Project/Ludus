#include "internal/virtual_camera.h"

#include "internal/ray_path_overlay.h"
#include "internal/render_scene.h"

#include <ludus/gameplay/camera/camera.hpp>
#include <ludus/graphics/renderer/renderer.hpp>

#include <QString>

namespace ludus::editor
{
namespace camera = gameplay::camera;
using foundation::uint32;
using foundation::uint64;

bool VirtualCameraReplay::Start(const camera::CameraSample& primary, uint64 worldId) noexcept
{
    const camera::TrackingBinding binding
    {
        .WorldId = worldId,
        .OutputId = primary.OutputId == 1 ? 2U : 1U,
        .Start = primary,
    };
    if (mCamera.Start(binding, camera::MakeTrackingReplaySample({}, 0)) != camera::CameraStatus::Success)
    {
        return false;
    }
    mWorldId = worldId;
    mLastUs = 0;
    return true;
}

bool VirtualCameraReplay::Present(uint64 elapsedUs, camera::CameraSample& outTracked) noexcept
{
    if (elapsedUs < mLastUs ||
        (elapsedUs != mLastUs &&
         mCamera.Submit(camera::MakeTrackingReplaySample({}, elapsedUs)) != camera::CameraStatus::Success) ||
        mCamera.Present({mWorldId, elapsedUs}, outTracked) != camera::CameraStatus::Success)
    {
        return false;
    }
    mLastUs = elapsedUs;
    return true;
}

bool PrepareCameraView(const RenderScene& scene,
                       const QSize& extent,
                       const camera::CameraSample& shot,
                       graphics::renderer::ViewDescription& outView,
                       QString& outError,
                       const foundation::math::Aabb3* boundsWorldOrNull)
{
    if (extent.isEmpty() == true)
    {
        outError = QStringLiteral("The camera view has no size. Enlarge its window.");
        return false;
    }
    const PreviewViewOptions options
    {
        .Width = static_cast<uint32>(extent.width()),
        .Height = static_cast<uint32>(extent.height()),
        .EditorCameraOrNull = &shot,
        .ShouldUseConventionalDepth = true,
        .BoundsWorldOrNull = boundsWorldOrNull,
    };
    if (scene.View(options, outView, outError) == false)
    {
        return false;
    }
    outView.Atmosphere = scene.GetAtmosphereForView();
    outView.Rain = scene.Rain;
    outView.FoliageWind = scene.FoliageWind;
    return true;
}

QList<QList<foundation::math::Vector3>> MakeCameraFrustum(const graphics::renderer::ViewDescription& view)
{
    RayPathCamera camera;
    camera.WorldToClip = view.WorldToClip;
    camera.CameraPositionWorld = view.CameraPosition;
    const RayPathOverlay overlay = BuildRayPathOverlay(camera, {}, {}, {});
    QList<QList<foundation::math::Vector3>> lines;
    for (const RayPathLine& line : overlay.Lines)
    {
        lines.append({line.StartWorld, line.EndWorld});
    }
    return lines;
}
} // namespace ludus::editor
