#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/geometry.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/camera/tracking.hpp>

#include <QList>
#include <QSize>

class QDialog;
class QString;

namespace ludus::graphics::renderer
{
struct ViewDescription;
}

namespace ludus::editor
{
class PreviewViewport;
class RenderGraphPreview;
struct RenderScene;
class RenderPreview;
class WorldWorkspace;

/// GUI-thread presentation state for a single selected World. The caller retires it on World replacement.
class VirtualCameraReplay final
{
public:
    [[nodiscard]] bool Start(const gameplay::camera::CameraSample& primary, foundation::uint64 worldId) noexcept;
    /// Sample the trace at the owner's elapsed time immediately before extracting this view.
    [[nodiscard]] bool Prepare(const RenderScene& scene,
                               const QSize& extent,
                               foundation::uint64 elapsedUs,
                               graphics::renderer::ViewDescription& outView,
                               QString& outError,
                               const foundation::math::Aabb3* boundsWorldOrNull = nullptr);

private:
    gameplay::camera::TrackedCamera mCamera;
    foundation::uint64 mWorldId = 0;
    foundation::uint64 mLastUs = 0;
};

/// Resolve the same raster extraction for a replay or a live camera.
[[nodiscard]] bool PrepareCameraView(const RenderScene& scene,
                                     const QSize& extent,
                                     const gameplay::camera::CameraSample& shot,
                                     graphics::renderer::ViewDescription& outView,
                                     QString& outError,
                                     const foundation::math::Aabb3* boundsWorldOrNull);

/// World lines for the actual published conventional-depth shot, without a traced pixel.
[[nodiscard]] QList<QList<foundation::math::Vector3>>
MakeCameraFrustum(const graphics::renderer::ViewDescription& view);

/// Create one modeless, viewport-owned raster monitor. Its graph retires before the primary device.
[[nodiscard]] QDialog* CreateVirtualCamera(PreviewViewport& inoutViewport,
                                           RenderPreview& inoutPreview,
                                           WorldWorkspace& inoutWorld,
                                           RenderGraphPreview& inoutGraph);
} // namespace ludus::editor
