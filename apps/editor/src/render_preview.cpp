#include "internal/render_preview.h"
#include "internal/gpu_fault_message.h"

#include "internal/preview_gpu_generation.h"
#include "internal/preview_lighting.h"
#include "internal/preview_shading.h"
#include "internal/render_scene_limits.h"
#include "internal/viewport_device_description.h"
#include "internal/viewport_tone_curve.h"
#include "internal/viewport_walk_collision.h"
#include "internal/world_camera.h"
#if defined(LUDUS_EDITOR_BROWSER_PREVIEW)
#    include "internal/browser_render_graph.h"
#endif
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
#    include "renderer_overlay.h"
#endif
#include <ludus/foundation/profiling/profiling.hpp>
#include <ludus/foundation/time/time.hpp>

#include <ludus/foundation/base/assert.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/memory/shared_ptr.hpp>

#include <ludus/content/scene_format/luscn.h>

#include <ludus/gameplay/traversal/walking_controller.h>
#include <ludus/graphics/renderer/lighting.hpp>
#include <ludus/graphics/renderer/overlays.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/world_grid.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/graphics_capture.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/measurement.h>
#include <ludus/graphics/rhi/raster.h>
#include <ludus/graphics/rhi/rhi.h>

#include <new>

#include <QElapsedTimer>
#include <QLocale>

namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace rhi = graphics::rhi;
namespace rr = graphics::renderer;
constexpr int32 NAVIGATION_STATE_VERSION = 2;
/// Smallest orbit radius divisor, in World units, used by compatibility navigation fields.
constexpr float32 MINIMUM_ORBIT_RADIUS_WORLD = 0.000001F;
/// Minimum interval between statistics overlay refreshes, so the text stays readable.
constexpr int64 STATISTICS_REFRESH_MILLISECONDS = 250;
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
/// Extent of the surface that the RHI requires of a device shared with Qt. Nothing draws to it.
constexpr uint32 SHARED_SURFACE_PIXELS = 8;
#endif
/// Nanoseconds per millisecond, for GPU timestamp durations.
constexpr float64 NANOSECONDS_PER_MILLISECOND = 1000000.0;
constexpr float64 METRES_PER_KILOMETRE = 1000.0;
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
bool Accepted(rhi::RasterStatus s) noexcept
{
    return s == rhi::RasterStatus::Ready || s == rhi::RasterStatus::Pending;
}

#endif
#if defined(LUDUS_EDITOR_BROWSER_PREVIEW)
/// Why one browser API could not start, in words a viewport message can quote.
QString DescribeBrowserStartupFailure(const rhi::StartupInfo& startup, BrowserViewportApi api)
{
    const rhi::AttemptInfo& attempt = api == BrowserViewportApi::WebGl2 ? startup.WebGL2 : startup.WebGpu;
    const rhi::StartupError error = attempt.Error != rhi::StartupError::None ? attempt.Error : startup.Error;
    switch (error)
    {
        case rhi::StartupError::InstanceUnavailable:
        case rhi::StartupError::BackendUnavailable:
            return QStringLiteral("not provided by this browser");
        case rhi::StartupError::AdapterUnavailable:
            return QStringLiteral("no compatible GPU adapter");
        case rhi::StartupError::DeviceUnavailable:
            return QStringLiteral("the GPU device could not be created");
        case rhi::StartupError::SurfaceUnavailable:
        case rhi::StartupError::InvalidWindow:
            return QStringLiteral("the viewport canvas could not be configured");
        case rhi::StartupError::RenderingUnavailable:
            return QStringLiteral("rendering failed during startup");
        case rhi::StartupError::RequirementsUnsatisfied:
            return QStringLiteral("the GPU does not meet the viewport's limits");
        case rhi::StartupError::DeviceLost:
            return QStringLiteral("the GPU device was lost during startup");
        case rhi::StartupError::Validation:
        case rhi::StartupError::GenerationExhausted:
        case rhi::StartupError::None:
            break;
    }
    return QStringLiteral("startup failed");
}
/// Why CreateDevice refused a browser attempt before any backend startup ran (every status but Failed).
QString DescribeBrowserAdmissionFailure(rhi::DeviceStatus status)
{
    switch (status)
    {
        case rhi::DeviceStatus::Unsupported:
            return QStringLiteral("not supported by this editor build");
        case rhi::DeviceStatus::InvalidState:
            return QStringLiteral("another editor surface is using the GPU session");
        case rhi::DeviceStatus::IdentityExhausted:
            return QStringLiteral("no GPU session identities remain; reload the page");
        case rhi::DeviceStatus::DeviceLost:
            return QStringLiteral("the GPU device was lost during startup");
        case rhi::DeviceStatus::Ready:
        case rhi::DeviceStatus::Pending:
        case rhi::DeviceStatus::Skipped:
        case rhi::DeviceStatus::NotReady:
        case rhi::DeviceStatus::InvalidHandle:
        case rhi::DeviceStatus::InvalidDescription:
        case rhi::DeviceStatus::Failed:
        case rhi::DeviceStatus::SurfaceLost:
        case rhi::DeviceStatus::CapacityExceeded:
            break;
    }
    return QStringLiteral("startup failed");
}
#endif
} // namespace
struct RenderPreview::Residency final
{
    foundation::SharedPtr<const resources::SceneDefinition> Definition;
    resources::SceneDefinitionAdapter Adapter;
    resources::Manager Manager;
    resources::Lease Lease;
    ~Residency() noexcept
    {
        (void)Lease.Release();
        auto status = Manager.Shutdown();
        // CPU-only retirement is immediate. Cover the complete coordinator cursor,
        // including scope closure, before destroying the borrowed provider context.
        for (uint32 i = 0; i < 4 && status == resources::Status::Pending; ++i)
        {
            Manager.Service(64);
            status = Manager.Shutdown();
        }
        LUDUS_REQUIRE(status == resources::Status::Ok);
    }
    bool Initialize(const RenderScene& scene) noexcept
    {
        Definition = scene.Definition;
        content::Resource resource;
        const auto id = scene.LogicalId.toUtf8();
        const auto path = QByteArray("revisions/") + scene.Identity.toHex() + QByteArray(".luscn");
        if (resource.Id.Set({id.constData(), static_cast<usize>(id.size())}) == false ||
            resource.Path.Set({path.constData(), static_cast<usize>(path.size())}) == false)
        {
            return false;
        }
        resource.Type = content::Kind::CookedScene;
        content::Catalog catalog;
        if (Adapter.Initialize(resource, *Definition) != resources::Status::Ok ||
            catalog.Put(resource) != content::Status::Ok)
        {
            return false;
        }
        const auto adapter = Adapter.Descriptor();
        resources::AssetHandle asset;
        resources::ScopeHandle scope;
        content::ResourceId name;
        resources::RequestHandle request;
        (void)name.Set("editor-level");
        if (Manager.Initialize(catalog, &adapter, 1) != resources::Status::Ok ||
            Manager.Resolve(resource.Id, resource.Type, asset) != resources::Status::Ok ||
            Manager.OpenScope(name, scope) != resources::Status::Ok ||
            Manager.BeginAcquire(scope, asset, request) != resources::Status::Ok)
        {
            return false;
        }
        Manager.Service();
        Manager.Service();
        Manager.Service();
        const void* payload = nullptr;
        return Manager.TakeLease(request, Lease) == resources::Status::Ok &&
               Manager.Borrow(Lease.Token(), content::Kind::CookedScene, payload) == resources::Status::Ok &&
               payload == Definition.Get();
    }
};
struct RenderPreview::RayPathOverlayResources final
{
    rr::OverlayRenderer Renderer;
    rr::OverlayList List;
    rr::PreparedOverlay Active{};
    rr::PreparedOverlay Pending{};
    bool IsInitialized = false;
    bool HasFailed = false;
    bool HasActive = false;
    bool HasPending = false;
    /// Inputs of the most recently prepared version; a change prepares a new one.
    math::Matrix4 PreparedWorldToClip = math::Matrix4::Identity();
    uint64 PreparedRevision = 0;
    uint32 PreparedWidth = 0;
    uint32 PreparedHeight = 0;
    bool HasPrepared = false;
    usize PendingLines = 0;
    usize ActiveLines = 0;
};
RenderPreview::RenderPreview(QObject* parent) : ViewportFrameSource(parent)
{
    connect(&mFramePump, &ViewportFramePump::WorkRequested, this, &RenderPreview::Tick);
    connect(this, &RenderPreview::Changed, this, &RenderPreview::notifyProbeBakeChanged);
    connect(this, &RenderPreview::Stopped, this, &RenderPreview::notifyProbeBakeChanged);
}
RenderPreview::~RenderPreview()
{
    Stop();
}
void RenderPreview::SetRayPathInspection(bool isInspecting)
{
    if (mIsInspectingRayPaths == isInspecting)
    {
        return;
    }
    mIsInspectingRayPaths = isInspecting;
    if (isInspecting == false)
    {
        releaseRayPathOverlay(false);
        mRayPathOverlay = {};
        clearBuiltInViewFailure();
    }
    if (OwnsDevice_ == true)
    {
        // The scene target's format follows inspection (linear RGBA8 admits the overlay).
        if (mHasViewport == true)
        {
            resetFrames();
        }
        if (Scene_.Sprites.IsPresent() == true)
        {
            restartResources();
        }
        ViewDirty_ = true;
        mFramePump.Start();
        mFramePump.Wake();
    }
    Q_EMIT Changed();
}
void RenderPreview::ShowBuiltInView(PreviewShading shading)
{
    if (mIsBuiltInViewShown == false)
    {
        mShadingBeforeBuiltInView = mShading;
        mIsBuiltInViewShown = true;
        if (OwnsDevice_ == true && mIsProjectGraphEnabled == true)
        {
            ViewDirty_ = true;
            mFramePump.Start();
            mFramePump.Wake();
        }
        Q_EMIT Changed();
    }
    SetShading(shading);
}
void RenderPreview::HideBuiltInView()
{
    if (mIsBuiltInViewShown == false)
    {
        return;
    }
    // Cleared first, so the restoring shading change saves the restored mode.
    mIsBuiltInViewShown = false;
    SetShading(mShadingBeforeBuiltInView);
    // An unchanged shading restarts nothing; a failed built-in view must still be retried next time.
    clearBuiltInViewFailure();
    Q_EMIT Changed();
}
void RenderPreview::SetRayPathOverlay(const RayPathOverlay& overlay)
{
    mRayPathOverlay = overlay;
    ++mRayPathOverlayRevision;
    if (OwnsDevice_ == true && mIsInspectingRayPaths == true)
    {
        mFramePump.Wake();
    }
}
usize RenderPreview::GetPresentedRayPathLines() const noexcept
{
    return mRayPathOverlayResources.Get() != nullptr && mRayPathOverlayResources->HasActive == true
               ? mRayPathOverlayResources->ActiveLines
               : 0;
}
void RenderPreview::releaseRayPathOverlay(bool shouldResetRenderer) noexcept
{
    RayPathOverlayResources* resourcesOrNull = mRayPathOverlayResources.Get();
    if (resourcesOrNull == nullptr)
    {
        return;
    }
    if (mResources.Get() != nullptr)
    {
        static_cast<void>(mResources->Viewport.SetOverlay(nullptr, {}));
    }
    if (resourcesOrNull->HasActive == true)
    {
        static_cast<void>(resourcesOrNull->Renderer.Release(resourcesOrNull->Active));
    }
    if (resourcesOrNull->HasPending == true)
    {
        static_cast<void>(resourcesOrNull->Renderer.Release(resourcesOrNull->Pending));
    }
    resourcesOrNull->HasActive = false;
    resourcesOrNull->HasPending = false;
    resourcesOrNull->HasPrepared = false;
    resourcesOrNull->ActiveLines = 0;
    if (shouldResetRenderer == true)
    {
        mRayPathOverlayResources.Reset();
    }
}
void RenderPreview::serviceRayPathOverlay() noexcept
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mIsInspectingRayPaths == false || mResources.Get() == nullptr)
    {
        return;
    }
    if (mRayPathOverlayResources.Get() == nullptr)
    {
        mRayPathOverlayResources.Reset(new (std::nothrow) RayPathOverlayResources);
        if (mRayPathOverlayResources.Get() == nullptr)
        {
            return;
        }
    }
    RayPathOverlayResources& overlay = *mRayPathOverlayResources;
    if (overlay.HasFailed == true)
    {
        return;
    }
    if (overlay.IsInitialized == false)
    {
        const rhi::RasterStatus initialized = overlay.Renderer.Initialize(Device_,
                                                                          ludus::shaders::renderer_overlay::Vertex(),
                                                                          ludus::shaders::renderer_overlay::Fragment());
        overlay.IsInitialized = Accepted(initialized) == true && overlay.List.Initialize() == rhi::RasterStatus::Ready;
        overlay.HasFailed = overlay.IsInitialized == false;
        if (overlay.HasFailed == true)
        {
            return;
        }
    }
    if (overlay.Renderer.Poll() != rhi::RasterStatus::Ready)
    {
        return;
    }
    if (overlay.HasPending == true)
    {
        const rhi::RasterStatus prepared = overlay.Renderer.GetStatus(overlay.Pending);
        if (prepared == rhi::RasterStatus::Ready)
        {
            // Accepted frames retain the replaced version's resources, so it may go at once.
            if (overlay.HasActive == true)
            {
                static_cast<void>(overlay.Renderer.Release(overlay.Active));
            }
            overlay.Active = overlay.Pending;
            overlay.Pending = {};
            overlay.HasActive = true;
            overlay.HasPending = false;
            overlay.ActiveLines = overlay.PendingLines;
        }
        else if (prepared != rhi::RasterStatus::Pending)
        {
            static_cast<void>(overlay.Renderer.Release(overlay.Pending));
            overlay.HasPending = false;
        }
    }
    const bool hasChanged = overlay.HasPrepared == false || overlay.PreparedRevision != mRayPathOverlayRevision ||
                            overlay.PreparedWidth != Width_ || overlay.PreparedHeight != Height_ ||
                            (overlay.PreparedWorldToClip == Description_.WorldToClip) == false;
    if (overlay.HasPending == false && hasChanged == true && Width_ != 0 && Height_ != 0)
    {
        overlay.List.Clear();
        rr::OverlayStyle style;
        style.Depth = mRayPathOverlay.IsXRay == true                        ? rr::OverlayDepth::Always
                      : Description_.Depth == rr::DepthConvention::ReverseZ ? rr::OverlayDepth::ReverseZ
                                                                            : rr::OverlayDepth::Conventional;
        const rr::OverlayStrokeFilter filter = mRayPathOverlay.ShouldPrefilterStrokes == true
                                                   ? rr::OverlayStrokeFilter::Tent
                                                   : rr::OverlayStrokeFilter::Hard;
        usize lines = 0;
        const QVector<RayPathLine>& worldLines = mRayPathOverlay.Lines;
        for (const RayPathLine& line : worldLines)
        {
            const math::Vector4 start =
                Description_.WorldToClip * math::Vector4{line.StartWorld.X, line.StartWorld.Y, line.StartWorld.Z, 1};
            const math::Vector4 end =
                Description_.WorldToClip * math::Vector4{line.EndWorld.X, line.EndWorld.Y, line.EndWorld.Z, 1};
            if (overlay.List.Line(start, end, line.Color, line.WidthPixels, Width_, Height_, style, filter) ==
                rhi::RasterStatus::Ready)
            {
                ++lines;
            }
        }
        overlay.HasPrepared = true;
        overlay.PreparedRevision = mRayPathOverlayRevision;
        overlay.PreparedWidth = Width_;
        overlay.PreparedHeight = Height_;
        overlay.PreparedWorldToClip = Description_.WorldToClip;
        if (overlay.List.VertexCount() == 0)
        {
            if (overlay.HasActive == true)
            {
                static_cast<void>(mResources->Viewport.SetOverlay(nullptr, {}));
                static_cast<void>(overlay.Renderer.Release(overlay.Active));
                overlay.HasActive = false;
                overlay.ActiveLines = 0;
            }
        }
        else if (Accepted(overlay.Renderer.Prepare(overlay.List, {}, overlay.Pending)) == true)
        {
            overlay.HasPending = true;
            overlay.PendingLines = lines;
        }
    }
    // A resized or restarted viewport lost its attachment; attaching again is cheap.
    if (overlay.HasActive == true)
    {
        static_cast<void>(mResources->Viewport.SetOverlay(&overlay.Renderer, overlay.Active));
    }
#endif
}
platform::NativeWindowInfo RenderPreview::WindowInfo() const noexcept
{
    return { .Width = RequestedWidth_, .Height = RequestedHeight_ };
}
QSize RenderPreview::GetDrawableSize() const noexcept
{
    return mDrawableSize;
}
void RenderPreview::SetProbeGrid(const rr::GiProbeGrid& grid) noexcept
{
    if (preview_lighting::AreProbeGridsEqual(Scene_.ProbeGrid, grid) == false)
    {
        ++mWorldRevision;
        Scene_.ProbeGrid = grid;
        mSurfaceBake.SetProbeGrid(grid);
        notifyProbeBakeChanged();
        mFramePump.Wake();
    }
}
void RenderPreview::SetSurfaceBakeWorldPath(const QString& path)
{
    mSurfaceBake.SetWorldPath(path);
    notifyProbeBakeChanged();
}

void RenderPreview::SetSurfaceBakeMode(WorldSurfaceBakeMode mode)
{
    mSurfaceBake.SetMode(mode);
    notifyProbeBakeChanged();
    mFramePump.Wake();
}

bool RenderPreview::SaveSurfaceBake()
{
    return mSurfaceBake.Save();
}

QSharedPointer<const WorldSurfaceBake> RenderPreview::GetSurfaceBake() const
{
    return mSurfaceBake.GetReady();
}

QString RenderPreview::GetSurfaceBakeFailure() const
{
    return mSurfaceBake.GetFailure();
}

WorldProbeBakeStatus RenderPreview::GetProbeBakeStatus() const
{
    const WorldProbeBakeStatus status = mSurfaceBake.GetProbeStatus(Scene_);
    if (status == WorldProbeBakeStatus::Queued || status == WorldProbeBakeStatus::Baking)
    {
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
        if (OwnsDevice_ == false || mFramePump.IsActive() == false ||
            (mIsProjectGraphEnabled == false && IsPreviewRasterComparison(mShading) == false))
        {
            return WorldProbeBakeStatus::WaitingForViewport;
        }
#else
        return WorldProbeBakeStatus::NeedsNativeViewport;
#endif
    }
    return status;
}

void RenderPreview::RetryProbeBake()
{
    if (mSurfaceBake.RetryProbeBake(Scene_) == true)
    {
        notifyProbeBakeChanged();
        mFramePump.Wake();
    }
}

void RenderPreview::notifyProbeBakeChanged()
{
    const WorldProbeBakeStatus status = GetProbeBakeStatus();
    if (status != mReportedProbeBakeStatus)
    {
        mReportedProbeBakeStatus = status;
        Q_EMIT ProbeBakeChanged();
    }
}

const WorldSurfaceBakeState& RenderPreview::GetSurfaceBakeState() const noexcept
{
    return mSurfaceBake;
}

uint64 RenderPreview::GetCameraRevision() const noexcept
{
    return mCameraRevision;
}

WorldLightingFrame RenderPreview::GetPendingWorldLightingFrame() const
{
    return mHasPendingFrame == true ? mPendingWorldLighting : WorldLightingFrame{};
}

void RenderPreview::SetSequencePreview(const SequencePreviewSample& sample)
{
    if (mSequencePreview == sample)
    {
        return;
    }
    const bool hasMovedCamera = mSequencePreview.HasCamera != sample.HasCamera ||
                                (sample.HasCamera == true && mSequencePreview.Camera != sample.Camera);
    mSequencePreview = sample;
    ++mSequencePreviewRevision;
    if (hasMovedCamera == true)
    {
        ++mCameraRevision;
        Q_EMIT NavigationChanged();
    }
    ViewDirty_ = true;
    if (Running() == true && mFramePump.IsActive() == false)
    {
        mFramePump.Start();
    }
    Q_EMIT SequencePreviewChanged();
}

bool RenderPreview::HasSequencePreview() const
{
    return mSequencePreview != SequencePreviewSample{};
}
bool RenderPreview::IsHiddenBySequence(const QString& id) const
{
    return mSequencePreview.HiddenObjects.contains(id);
}

bool RenderPreview::IsShowingSequenceCamera() const noexcept
{
    return mSequencePreview.HasCamera == true && mIsExploringFirstPerson == false &&
           mHasCameraCompositionPreview == false && mIsViewHeld == false;
}

RenderPreview::NavigationView RenderPreview::GetNavigationView() const
{
    return { .Controller = mCameraController, .Camera = Camera_, .CameraId = CameraId_ };
}

void RenderPreview::RestoreNavigationView(const NavigationView& view)
{
    mCameraController = view.Controller;
    CameraId_ = view.CameraId;
    // The scene may have changed under the temporary view, so trust the index only while it names the same camera.
    const bool isSameCamera =
        view.Camera >= 0 && view.Camera < Scene_.Cameras.size() && Scene_.Cameras.at(view.Camera).Id == view.CameraId;
    Camera_ = isSameCamera == true ? view.Camera : -1;
    navigationChanged();
}

bool RenderPreview::TryAdoptView(const gameplay::camera::CameraSample& sample)
{
    if (mCameraController.TryAdopt(sample, GetOrbitDistance()) == false)
    {
        return false;
    }
    Camera_ = -1;
    CameraId_.clear();
    navigationChanged();
    return true;
}

uint64 RenderPreview::GetSequencePreviewRevision() const noexcept
{
    return mSequencePreviewRevision;
}

void SequencePreviewSample::ApplyToScene(RenderScene& inoutScene) const
{
    if (Transforms.isEmpty() == false || HiddenObjects.isEmpty() == false)
    {
        for (PreviewObject& object : inoutScene.Objects)
        {
            object.Transform = Transforms.value(object.Id, object.Transform);
            object.IsSequenceHidden = HiddenObjects.contains(object.Id);
        }
        for (PreviewFoliagePart& part : inoutScene.FoliageParts)
        {
            part.Draw.IsSequenceHidden = HiddenObjects.contains(part.Draw.Id);
        }
    }
    if (HiddenLights.isEmpty() == false)
    {
        rr::LightSelection& lights = inoutScene.AuthoredLights;
        uint32 count = 0;
        for (uint32 i = 0; i < lights.Count; ++i)
        {
            if (HiddenLights.contains(lights.Lights[i].SourceId) == false)
            {
                lights.Lights[count++] = lights.Lights[i];
            }
        }
        lights.Count = count;
    }
}

RenderScene RenderPreview::MakeSequencePreviewScene() const
{
    RenderScene scene = makeShownScene();
    mSequencePreview.ApplyToScene(scene);
    return scene;
}

RenderScene RenderPreview::makeShownScene() const
{
    RenderScene scene = Scene_;
    if (mHasEnvironmentPreview == true)
    {
        scene.ApplyEnvironment(mEnvironmentPreview);
    }
    return scene;
}

rr::AtmosphereDescription RenderPreview::makeShownAtmosphere() const
{
    return mHasEnvironmentPreview == true ? makeShownScene().GetAtmosphereForView() : Scene_.GetAtmosphereForView();
}

void RenderPreview::SetEnvironmentPreview(const PreviewEnvironment& environment)
{
    if (mHasEnvironmentPreview == true && mEnvironmentPreview == environment)
    {
        return;
    }
    mEnvironmentPreview = environment;
    mHasEnvironmentPreview = true;
    ++mSequencePreviewRevision;
    Q_EMIT SequencePreviewChanged();
}

void RenderPreview::ClearEnvironmentPreview()
{
    if (mHasEnvironmentPreview == true)
    {
        mHasEnvironmentPreview = false;
        ++mSequencePreviewRevision;
        Q_EMIT SequencePreviewChanged();
    }
}

bool RenderPreview::HoldView(const PreviewStartView& view)
{
    EditorCameraController camera;
    if (camera.TrySetLookAt(view.EyeWorld, view.TargetWorld, view.UpWorld, view.VerticalFov) == false)
    {
        return false;
    }
    if (mIsViewHeld == false || mHeldViewSample != camera.GetSample())
    {
        mHeldViewSample = camera.GetSample();
        mIsViewHeld = true;
        ++mCameraRevision;
        invalidateView();
    }
    return true;
}

void RenderPreview::ReleaseView()
{
    if (mIsViewHeld == true)
    {
        mIsViewHeld = false;
        ++mCameraRevision;
        invalidateView();
    }
}

foundation::math::Affine3 RenderPreview::GetObjectPreviewTransform(const PreviewObject& object) const
{
    const QHash<QString, math::Affine3>::const_iterator transform = mSequencePreview.Transforms.constFind(object.Id);
    return transform != mSequencePreview.Transforms.cend() ? *transform : object.Transform;
}

bool RenderPreview::SetScene(const RenderScene& scene, bool isVoxelEdit)
{
    bool isValid = scene.Identity.isEmpty()
                       ? (scene.Meshes.isEmpty() && scene.Textures.isEmpty() && scene.Surfaces.isEmpty() &&
                          scene.Objects.isEmpty() && scene.Cameras.isEmpty())
                       : ((scene.Meshes.isEmpty() == false || scene.Objects.isEmpty() == true) &&
                          static_cast<usize>(scene.Meshes.size()) <= MAX_PREVIEW_MESHES &&
                          static_cast<usize>(scene.Textures.size()) <= MAX_PREVIEW_TEXTURES &&
                          static_cast<usize>(scene.Surfaces.size()) <= MAX_PREVIEW_SURFACES &&
                          static_cast<usize>(scene.Objects.size() + scene.FoliageParts.size()) <= MAX_PREVIEW_OBJECTS &&
                          static_cast<usize>(scene.Cameras.size()) <= MAX_PREVIEW_CAMERAS);
    for (const auto& surface : scene.Surfaces)
    {
        isValid = isValid && surface.Texture >= (scene.Lit ? -1 : 0) && surface.Texture < scene.Textures.size();
    }
    for (const auto& object : scene.Objects)
    {
        isValid = isValid && object.Mesh >= 0 && object.Mesh < scene.Meshes.size() && object.Texture >= -1 &&
                  object.Texture < scene.Textures.size() &&
                  (scene.Lit || object.Texture >= 0 ? object.Surface >= 0 && object.Surface < scene.Surfaces.size()
                                                    : object.Surface == -1);
    }
    for (const PreviewFoliagePart& part : scene.FoliageParts)
    {
        isValid = isValid == true && part.Draw.Mesh >= 0 && part.Draw.Mesh < scene.Meshes.size() &&
                  part.Draw.Surface >= 0 && part.Draw.Surface < scene.Surfaces.size() &&
                  part.Draw.FoliageOrNull.Get() != nullptr;
    }
    if (isValid == false)
    {
        Status_ = QStringLiteral(
            "Preview snapshot exceeds its validated asset/object/material bounds. Previous data retained.");
        Q_EMIT Changed();
        return false;
    }
    if (scene.Identity.isEmpty())
    {
        Stop();
        EndFirstPerson();
        ClearEnvironmentPreview();
        mIsViewHeld = false;
        ++mWorldRevision;
        Scene_ = {};
        mSurfaceBake.SetScene(Scene_);
        notifyProbeBakeChanged();
        mHasSceneBounds = false;
        Residency_.Reset();
        OrbitCenter_ = {};
        OrbitRadius_ = 1;
        mCameraController = EditorCameraController{};
        RestoredOrbit_ = false;
        Camera_ = -1;
        CameraId_.clear();
        mSelectedId.clear();
        Status_.clear();
        Q_EMIT SourceWorldChanged();
        return true;
    }
    if (Scene_.Identity == scene.Identity)
    {
        // The start view is level metadata outside Identity; take a changed one without reloading. Undo and redo of a
        // camera edit arrive here, so the visible lens follows the settings.
        const FittedStartView previous{ .View = Scene_.StartView, .ViewportAspect = GetViewportAspect() };
        const bool isReplacingStartView = Scene_.HasStartView;
        Scene_.StartView = scene.StartView;
        Scene_.HasStartView = scene.HasStartView;
        if (isReplacingStartView == true)
        {
            followWorldCamera(previous);
        }
        SetProbeGrid(scene.ProbeGrid);
        SetSourceWorld(scene.SourceWorld);
        return true;
    }
    // One vertex pass per published scene; per-frame conventional views and framing reuse it.
    math::Aabb3 sceneBoundsWorld;
    const bool hasSceneBounds = scene.TryGetBounds({}, sceneBoundsWorld);
    if (Scene_.Identity.isEmpty() && RestoredOrbit_ == false)
    {
        OrbitCenter_ = scene.Center;
        OrbitRadius_ = scene.Radius;
        // An imported scene opens at its level start view; other scenes frame their bounds.
        const PreviewStartView& start = scene.StartView;
        const bool isAtStartView =
            scene.HasStartView == true &&
            mCameraController.TrySetLookAt(start.EyeWorld,
                                           start.TargetWorld,
                                           start.UpWorld,
                                           ComputeStartViewFov(start, GetViewportAspect())) == true;
        if (isAtStartView == false && hasSceneBounds == true)
        {
            static_cast<void>(mCameraController.TryFrame(sceneBoundsWorld,
                                                         static_cast<float32>(RequestedWidth_) /
                                                             static_cast<float32>(RequestedHeight_)));
        }
    }
    foundation::UniquePtr<Residency> residency;
    if (scene.Lit)
    {
        residency.Reset(new (std::nothrow) Residency);
        if (residency.Get() == nullptr || scene.Definition == nullptr || residency->Initialize(scene) == false)
        {
            Status_ = QStringLiteral("Resource-manager admission failed; previous scene retained.");
            Q_EMIT Changed();
            return false;
        }
    }
    if (isVoxelEdit == true && mIsExploringFirstPerson == true)
    {
        using StartStatus = gameplay::traversal::WalkingController::StartStatus;
        const StartStatus refreshed = StageWorldWalk(scene, mFirstPersonCollision);
        if (refreshed != StartStatus::Ready)
        {
            Status_ = refreshed == StartStatus::SpawnObstructed
                          ? QStringLiteral("Voxel edit overlaps the player or spawn. Move the player or clear the "
                                           "occupied cells. Previous view and collision kept.")
                          : QStringLiteral("Cannot cook edited collision. Reduce the grid or move it closer to the "
                                           "origin. Previous view and collision kept.");
            Q_EMIT Changed();
            return false;
        }
        mHasPendingWalkGeometry = OwnsDevice_;
        if (mHasPendingWalkGeometry == false)
        {
            // A CPU-only preview has no asynchronous frame producer.
            mFirstPersonCollision.PublishStaticGeometry();
        }
    }
    else
    {
        EndFirstPerson();
    }
    // Retire the previous lease and provider through the local owner.
    Residency_.Swap(residency);
    ++mWorldRevision;
    const FittedStartView previous{ .View = Scene_.StartView, .ViewportAspect = GetViewportAspect() };
    const bool isReplacingStartView = Scene_.HasStartView;
    Scene_ = scene;
    if (isReplacingStartView == true)
    {
        // A history jump can change the camera together with the scene's content.
        followWorldCamera(previous);
    }
    mSurfaceBake.SetScene(Scene_);
    mSceneBoundsWorld = sceneBoundsWorld;
    mHasSceneBounds = hasSceneBounds;
    if (CameraId_.isEmpty() == false)
    {
        Camera_ = -1;
        for (int32 i = 0; i < Scene_.Cameras.size(); ++i)
        {
            if (Scene_.Cameras[i].Id == CameraId_)
            {
                Camera_ = i;
            }
        }
    }
    Status_ = QStringLiteral("World preview snapshot updated; preparing the renderer.");
    if (Camera_ >= Scene_.Cameras.size())
    {
        Camera_ = -1;
    }
    if (mHasPendingFrame == true)
    {
        static_cast<void>(mResources->Viewport.Release(mPendingFrame));
        mHasPendingFrame = false;
    }
    Frames_ = 0;
    if (OwnsDevice_)
    {
        // MakeKey hashes every mesh and texture byte, so it runs only when a prepared generation could be
        // kept. Raster shadow eligibility is compared separately because the bake key describes physical lighting.
        // A project graph draws the World without creating a generation, and skips the hash.
        const bool canKeepResources =
            mResources.Get() != nullptr && mResources->IsPrepared() == true && mHasPreparationFailed == false;
        if (canKeepResources == true && mResources->Source.RasterUnshadowedLightIds == scene.RasterUnshadowedLightIds &&
            mResources->Source.Sprites.Identity == scene.Sprites.Identity &&
            mResources->LightingKey == preview_lighting::MakeKey(scene))
        {
            ViewDirty_ = true;
        }
        else
        {
            restartResources();
        }
    }
    Q_EMIT SourceWorldChanged();
    Q_EMIT Changed();
    return true;
}
void RenderPreview::SetSourceWorld(const QSharedPointer<const WorldDocument>& world)
{
    Scene_.SourceWorld = world;
    Q_EMIT SourceWorldChanged();
}
void RenderPreview::restartResources() noexcept
{
    mNeedsResourceRestart = true;
    mHasPreparationFailed = false;
    mFramePump.Start();
}
bool RenderPreview::beginResourceRestart() noexcept
{
    // Bound staging to two generations. If Qt still samples both, keep the
    // latest requested scene/mode queued until the oldest consumer retires.
    if (mRetiredResources.Get() != nullptr && mResources.Get() != nullptr && mResources->ExternalLeases != 0)
    {
        return false;
    }
    foundation::UniquePtr<PreviewGpuGeneration> candidate;
    candidate.Reset(new (std::nothrow) PreviewGpuGeneration(Device_, Scene_, mShading, mShaders));
    if (candidate.Get() == nullptr)
    {
        fail(QStringLiteral("GPU preview staging allocation failed. Previous view retained."));
        return false;
    }
    // Ray path inspection puts its own overlay over the scene, so the objects show as meshes there.
    candidate->CanDrawSprites = mIsInspectingRayPaths == false;
    if (mHasPendingFrame == true)
    {
        static_cast<void>(mResources->Viewport.Release(mPendingFrame));
    }
    mPendingFrame = {};
    mPendingImage = {};
    mHasPendingFrame = false;
    if (mResources.Get() != nullptr && mResources->ExternalLeases != 0)
    {
        mRetiredResources.Swap(mResources);
    }
    mResources.Swap(candidate);
    mHasViewport = false;
    mHasPreparedView = false;
    mProducer = {};
    mPreparedFrameIdentity = {};
    mSubmittedFrameIdentity = {};
    mIsAwaitingProducer = false;
    mFramePump.SetProducerPending(false);
    mNeedsResourceRestart = false;
    mPreparationFailure.clear();
    Report_ = {};
    Frames_ = 0;
    ViewDirty_ = true;
    return true;
}
void RenderPreview::SetShaders(const PreviewShaderSet& shaders)
{
    mShaders = shaders;
    if (OwnsDevice_ == true)
    {
        restartResources();
    }
}
bool RenderPreview::rejectShaders()
{
    if (mResources.Get() == nullptr || mResources->Shaders.GetRevision() == mPresentedShaders.GetRevision())
    {
        return false;
    }
    const uint64 rejected = mResources->Shaders.GetRevision();
    const QString reason = mPreparationFailure.isEmpty() == false ? mPreparationFailure
                                                                  : QStringLiteral("GPU pipeline preparation failed.");
    mShaders = mPresentedShaders;
    restartResources();
    Q_EMIT ShadersRejected(rejected, reason);
    return true;
}
bool RenderPreview::Start()
{
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
    if (mIsProjectGraphEnabled == true && mProjectGraphProblem.isEmpty() == false)
    {
        Status_ = mProjectGraphProblem;
        Q_EMIT Changed();
        return false;
    }
    if (Scene_.Identity.isEmpty())
    {
        Status_ = QStringLiteral("Load and validate a World preview first.");
        Q_EMIT Changed();
        return false;
    }
    if (Running())
    {
        mFramePump.Start();
        return true;
    }
    if (rhi::GetStartup().State != rhi::StartupState::Idle)
    {
        Status_ = QStringLiteral("Another authoring surface owns rendering. Close it before opening the 3D preview.");
        Q_EMIT Changed();
        return false;
    }
    mIsStarting = true;
    Status_ = mIsProjectGraphEnabled == true ? QStringLiteral("Preparing the project renderer…")
                                             : QStringLiteral("Preparing the shared Qt GPU device…");
    Q_EMIT DeviceRequested();
    // A synchronous failure may already have reported its cause and rolled the scene back.
    if (Running() == true)
    {
        Q_EMIT Changed();
    }
    return Running();
#else
    Status_ = QStringLiteral("3D preview requires the native editor built with LUDUS_EDITOR_RENDER_PREVIEW and pinned "
                             "shader tools. World data remains editable.");
    Q_EMIT Changed();
    return false;
#endif
}
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
void RenderPreview::disableSurfacePresentation(const rhi::FrameTarget& extent) noexcept
{
    rhi::FrameTarget target = extent;
    target.ShouldPresentToSurface = false;
    const rhi::DeviceStatus targeted = rhi::SetFrameTarget(Device_, Surface_, target);
    LUDUS_ASSERT(targeted == rhi::DeviceStatus::Ready, "The device was just admitted at this extent");
    static_cast<void>(targeted);
}
#endif
bool RenderPreview::AdmitDevice(const rhi::NativeDeviceDescription& native)
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mIsStarting == false || OwnsDevice_ == true)
    {
        return false;
    }
    const rhi::DeviceDescription description = MakeViewportDeviceDescription();
    const rhi::DeviceStatus started = rhi::CreateNativeDevice({ .Name = "Ludus shared editor viewport", .Version = 1 },
                                                              native,
                                                              description,
                                                              SHARED_SURFACE_PIXELS,
                                                              SHARED_SURFACE_PIXELS,
                                                              Device_,
                                                              Surface_);
    if (started != rhi::DeviceStatus::Ready)
    {
        Status_ =
            QStringLiteral("The Qt GPU context does not support native viewport sharing. Editing remains available.");
        Q_EMIT Changed();
        Q_EMIT Failed(Status_);
        return false;
    }
    disableSurfacePresentation({ .Width = SHARED_SURFACE_PIXELS, .Height = SHARED_SURFACE_PIXELS });
    mIsStarting = false;
    OwnsDevice_ = true;
    ++mDeviceSerial;
    resetStatistics();
    Width_ = Height_ = 0;
    Frames_ = 0;
    restartResources();
    mFramePump.Start();
    Q_EMIT Changed();
    return true;
#else
    static_cast<void>(native);
    return false;
#endif
}
bool RenderPreview::AdmitOffscreenDevice()
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mIsStarting == false || OwnsDevice_ == true)
    {
        return false;
    }
    const rhi::DeviceDescription description = MakeViewportDeviceDescription();
    // Headless target: the viewport reads the display image back, so no window surface is needed.
    const platform::NativeWindowInfo headless{ .Width = 1, .Height = 1 };
    const rhi::DeviceStatus started = rhi::CreateDevice({ .Name = "Ludus offscreen editor viewport", .Version = 1 },
                                                        headless,
                                                        description,
                                                        Device_,
                                                        Surface_);
    if (started != rhi::DeviceStatus::Ready && started != rhi::DeviceStatus::Pending)
    {
        Status_ = QStringLiteral("No GPU device meets the offscreen viewport's raster profile and budgets. "
                                 "Editing remains available.");
        Q_EMIT Changed();
        Q_EMIT Failed(Status_);
        return false;
    }
    disableSurfacePresentation({ .Width = headless.Width, .Height = headless.Height });
    mIsStarting = false;
    OwnsDevice_ = true;
    ++mDeviceSerial;
    resetStatistics();
    Width_ = Height_ = 0;
    Frames_ = 0;
    restartResources();
    mFramePump.Start();
    return true;
#else
    return false;
#endif
}
bool RenderPreview::AdmitBrowserDevice(const BrowserDeviceRequest& request)
{
#if defined(LUDUS_EDITOR_BROWSER_PREVIEW)
    if (mIsStarting == false || OwnsDevice_ == true || request.CanvasSelectorOrNull == nullptr)
    {
        return false;
    }
    rhi::DeviceDescription description = MakeViewportDeviceDescription();
    // The viewport owns its canvas and chooses the API: WebGL 2 needs a canvas WebGPU never claimed,
    // so the viewport retries on a fresh canvas rather than through the RHI's Platform canvas swap.
    description.Selection =
        request.Api == BrowserViewportApi::WebGl2 ? rhi::BackendSelection::WebGL2 : rhi::BackendSelection::WebGPU;
    const platform::NativeWindowInfo window
    {
        .System = platform::WindowSystem::WebCanvas,
        .Width = RequestedWidth_,
        .Height = RequestedHeight_,
        .CanvasSelector = request.CanvasSelectorOrNull,
    };
    // Written only when startup itself fails (Failed); other outcomes keep these defaults.
    rhi::StartupInfo failure{};
    const rhi::DeviceStatus started = rhi::CreateDevice({ .Name = "Ludus browser editor viewport", .Version = 1 },
                                                        window,
                                                        description,
                                                        Device_,
                                                        Surface_,
                                                        &failure);
    if (started != rhi::DeviceStatus::Ready && started != rhi::DeviceStatus::Pending)
    {
        // Keep the start pending: the viewport may try another API or report the final failure.
        mBrowserStartupFailure = started == rhi::DeviceStatus::Failed
                                     ? DescribeBrowserStartupFailure(failure, request.Api)
                                     : DescribeBrowserAdmissionFailure(started);
        return false;
    }
    mBrowserApi = request.Api;
    mBrowserApiNote = request.ApiNote;
    mHasBrowserDeviceStarted = false;
    mBrowserStartupFailure.clear();
    mIsStarting = false;
    OwnsDevice_ = true;
    ++mDeviceSerial;
    resetStatistics();
    Width_ = 0;
    Height_ = 0;
    Frames_ = 0;
    restartResources();
    mFramePump.Start();
    return true;
#else
    static_cast<void>(request);
    return false;
#endif
}
void RenderPreview::ReportBrowserUnavailable(const QString& message)
{
    mIsStarting = false;
    Status_ = message;
    Q_EMIT Changed();
    Q_EMIT Failed(Status_);
}
void RenderPreview::SetCompositorAttached(bool isAttached) noexcept
{
    if (isAttached == false && mIsCompositorFrameOpen == true)
    {
        EndCompositorFrame(false);
    }
    mIsCompositorAttached = isAttached;
}

bool RenderPreview::IsCompositorAttached() const noexcept
{
    return mIsCompositorAttached;
}

void RenderPreview::BeginCompositorFrame() noexcept
{
    if (OwnsDevice_ == false || mIsCompositorAttached == false || mIsCompositorFrameOpen == true)
    {
        return;
    }
    mIsCompositorFrameOpen = rhi::BeginExternalCaptureFrame(Device_) == rhi::GraphicsCaptureError::None;
}

void RenderPreview::EndCompositorFrame(bool isSubmitted) noexcept
{
    if (mIsCompositorFrameOpen == false)
    {
        return;
    }
    mIsCompositorFrameOpen = false;
    static_cast<void>(rhi::EndExternalCaptureFrame(Device_, isSubmitted));
}

void RenderPreview::RequestCompositorFrame()
{
    Q_EMIT CompositorFrameRequested();
}

void RenderPreview::Stop() noexcept
{
    const bool wasRunning = Running();
    mIsStarting = false;
    mFramePump.Stop();
    if (OwnsDevice_)
    {
        // An open compositor frame ends with the device; the capture owner abandons its capture.
        mIsCompositorFrameOpen = false;
        // Borrowers such as the render-graph preview release their resources first.
        Q_EMIT DeviceStopping();
#if defined(LUDUS_EDITOR_BROWSER_PREVIEW)
        mBrowserGraph.Reset();
#endif
        releaseRayPathOverlay(true);
        mHasTimingAssociation = false;
        mIsTimingArmed = false;
        mHasPassTimingAssociation = false;
        mIsPassTimingArmed = false;
        resetFrames();
        mResources.Reset();
        mRetiredResources.Reset();
        (void)rhi::DestroyDevice(Device_);
    }
    OwnsDevice_ = false;
    Device_ = {};
    Surface_ = {};
    Width_ = Height_ = 0;
    Frames_ = 0;
    if (wasRunning)
    {
        Q_EMIT Stopped();
    }
}
void RenderPreview::SetForceRaster(bool shouldForceRaster)
{
    if (mShouldForceRaster == shouldForceRaster)
    {
        return;
    }
    mShouldForceRaster = shouldForceRaster;
    Q_EMIT RendererPreferenceChanged(shouldForceRaster);
    Q_EMIT NavigationChanged();
}
void RenderPreview::SetGraphExecution(rr::RenderGraphExecution execution)
{
    if (mGraphExecution == execution)
    {
        return;
    }
    mGraphExecution = execution;
    Q_EMIT GraphExecutionChanged(execution);
}
void RenderPreview::SetAntialiasing(rr::SpatialAntialiasing antialiasing)
{
    if (antialiasing == mAntialiasing || antialiasing > rr::SpatialAntialiasing::Balanced)
    {
        return;
    }
    mAntialiasing = antialiasing;
    if (mHasViewport == true)
    {
        mIsViewportStale = true;
        if (Running() == true && mFramePump.IsActive() == false)
        {
            mFramePump.Start();
        }
    }
    Q_EMIT NavigationChanged();
}
QString GetViewportAntialiasingKey(rr::SpatialAntialiasing antialiasing)
{
    switch (antialiasing)
    {
        case rr::SpatialAntialiasing::Off:
            return QStringLiteral("off");
        case rr::SpatialAntialiasing::Fast:
            return QStringLiteral("fast");
        case rr::SpatialAntialiasing::Balanced:
            return QStringLiteral("balanced");
    }
    return QStringLiteral("fast");
}
bool TryParseViewportAntialiasing(const QString& key, rr::SpatialAntialiasing& outAntialiasing)
{
    for (const rr::SpatialAntialiasing candidate :
         {rr::SpatialAntialiasing::Off, rr::SpatialAntialiasing::Fast, rr::SpatialAntialiasing::Balanced})
    {
        if (key == GetViewportAntialiasingKey(candidate))
        {
            outAntialiasing = candidate;
            return true;
        }
    }
    return false;
}
QString GetViewportAntialiasingLabel(rr::SpatialAntialiasing antialiasing)
{
    switch (antialiasing)
    {
        case rr::SpatialAntialiasing::Off:
            return QStringLiteral("AA off");
        case rr::SpatialAntialiasing::Fast:
            return QStringLiteral("AA fast");
        case rr::SpatialAntialiasing::Balanced:
            return QStringLiteral("AA balanced");
    }
    return QStringLiteral("AA fast");
}
void RenderPreview::SetStatisticsVisible(bool isVisible)
{
    if (isVisible == mIsStatisticsVisible)
    {
        return;
    }
    mIsStatisticsVisible = isVisible;
    resetStatistics();
    Q_EMIT NavigationChanged();
    Q_EMIT StatisticsChanged();
}
void RenderPreview::resetStatistics() noexcept
{
    mStatistics.GpuMilliseconds.Reset();
    mStatistics.CpuMilliseconds.Reset();
    mStatistics.GpuState = ViewportGpuTimeState::Waiting;
    mStatistics.Passes.Reset();
    mStatistics.PassState = ViewportPassTimeState::Waiting;
    mStatisticsRefresh.invalidate();
}
bool RenderPreview::CanProfileGpu() const noexcept
{
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
    return OwnsDevice_ == true && mStatistics.GpuState != ViewportGpuTimeState::Unavailable;
#else
    return false;
#endif
}
bool RenderPreview::SetGpuProfilingEnabled(bool isEnabled) noexcept
{
    mIsGpuProfilingEnabled = isEnabled;
    if (isEnabled == true)
    {
        if (CanProfileGpu() == false)
        {
            mIsGpuProfilingEnabled = false;
            return false;
        }
        serviceGpuTiming(true);
        if (mStatistics.GpuState == ViewportGpuTimeState::Unavailable ||
            (mIsTimingArmed == false && mHasTimingAssociation == false))
        {
            mIsGpuProfilingEnabled = false;
            return false;
        }
    }
    return true;
}
bool RenderPreview::HasGpuProfilingPending(uint64 throughTicks) const noexcept
{
    return HasGpuFrameProfilingPending(throughTicks) == true || HasGpuPassProfilingPending(throughTicks) == true;
}
void RenderPreview::PollGpuProfiling() noexcept
{
    serviceGpuTiming(false);
}
void RenderPreview::PrepareGpuProfileFrame() noexcept
{
    serviceGpuTiming(true);
    mPassTimingCandidateTicks = mIsPassTimingArmed == true ? foundation::time::NowTicks() : 0;
    mTimingCandidateTicks = mIsTimingArmed == true ? foundation::time::NowTicks() : 0;
}
void RenderPreview::NotifyGpuProfileSubmission(const QByteArray& runtimeIdentity,
                                               const QJsonObject& timingPlan,
                                               const QJsonArray& mergedScopes) noexcept
{
    ++mSubmittedFrameSequence;
    if (mIsGpuProfilingEnabled == true)
    {
        Q_EMIT GpuProfileSubmission(mSubmittedFrameSequence, mDeviceSerial, runtimeIdentity, timingPlan, mergedScopes);
    }
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
    rhi::GpuPassTimings passes;
    if (mIsPassTimingArmed == true && rhi::GetGpuPassTimings(Device_, passes) == rhi::RasterStatus::Ready &&
        passes.State != rhi::GpuTimingState::Armed && passes.State != rhi::GpuTimingState::Empty &&
        passes.State != rhi::GpuTimingState::Unavailable)
    {
        mPassTimingFrameId = mSubmittedFrameSequence;
        mPassTimingSubmissionTicks = mPassTimingCandidateTicks;
        mPassTimingDeviceSession = mDeviceSerial;
        mHasPassTimingAssociation = true;
        mIsPassTimingArmed = false;
        serviceGpuPassTimings(false);
    }
    rhi::GpuTiming timing;
    if (mIsTimingArmed == true && rhi::GetGpuTiming(Device_, timing) == rhi::RasterStatus::Ready &&
        timing.State != rhi::GpuTimingState::Armed && timing.State != rhi::GpuTimingState::Empty &&
        timing.State != rhi::GpuTimingState::Unavailable)
    {
        mTimingFrameId = mSubmittedFrameSequence;
        mTimingSubmissionTicks = mTimingCandidateTicks;
        mTimingDeviceSession = mDeviceSerial;
        mHasTimingAssociation = true;
        mIsTimingArmed = false;
        serviceGpuTiming(false);
    }
#endif
}
bool RenderPreview::CanProfileGpuPasses() const noexcept
{
    return mIsPassTimingSupported;
}
bool RenderPreview::HasGpuFrameProfilingPending(uint64 throughTicks) const noexcept
{
    return mHasTimingAssociation == true && mTimingSubmissionTicks <= throughTicks;
}
bool RenderPreview::HasGpuPassProfilingPending(uint64 throughTicks) const noexcept
{
    return mHasPassTimingAssociation == true && mPassTimingSubmissionTicks <= throughTicks;
}
void RenderPreview::serviceGpuPassTimings(bool shouldArm) noexcept
{
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
    // Per-pass queries cost a few timestamp writes per frame, so they run only while something reads
    // them: the statistics overlay or a profiling recording. Hidden and idle, nothing is armed or polled.
    const bool isMeasuring = mIsGpuProfilingEnabled == true || mIsStatisticsVisible == true;
    if (OwnsDevice_ == false ||
        (isMeasuring == false && mHasPassTimingAssociation == false && mIsPassTimingArmed == false))
    {
        return;
    }
    rhi::GpuPassTimings batch;
    if (rhi::GetGpuPassTimings(Device_, batch) != rhi::RasterStatus::Ready ||
        batch.State == rhi::GpuTimingState::Pending || batch.State == rhi::GpuTimingState::Armed)
    {
        return;
    }
    if (mHasPassTimingAssociation == true)
    {
        mHasPassTimingAssociation = false;
        if (mIsStatisticsVisible == true)
        {
            recordPassStatistics(batch);
        }
        Q_EMIT GpuPassProfileBatch(mPassTimingFrameId, mPassTimingDeviceSession, mPassTimingSubmissionTicks, batch);
    }
    if (shouldArm == true && isMeasuring == true)
    {
        const rhi::RasterStatus status = rhi::ArmGpuPassTimings(Device_, mIsGpuProfilingEnabled);
        mIsPassTimingArmed = status == rhi::RasterStatus::Ready;
        mIsPassTimingSupported = mIsPassTimingArmed;
        if (status == rhi::RasterStatus::Unsupported)
        {
            mStatistics.PassState = ViewportPassTimeState::Unavailable;
        }
    }
#else
    static_cast<void>(shouldArm);
#endif
}
void RenderPreview::recordPassStatistics(const rhi::GpuPassTimings& batch)
{
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
    if (batch.State == rhi::GpuTimingState::Unavailable)
    {
        mStatistics.Passes.Reset();
        mStatistics.PassState = ViewportPassTimeState::Unavailable;
        return;
    }
    constexpr float64 MAX_DURATION_NANOSECONDS = 60'000'000'000;
    bool hasSample = false;
    for (usize index = 0; index < batch.Count; ++index)
    {
        const rhi::GpuPassTiming& pass = batch.Passes[index];
        const float64 duration = pass.Timing.DurationNanoseconds;
        if (pass.Timing.State != rhi::GpuTimingState::Available ||
            (duration >= 0 && duration < MAX_DURATION_NANOSECONDS) == false)
        {
            continue;
        }
        // A graph pass that records renderer sub-passes, such as the deferred G-buffer, sky visibility, lighting
        // and overlays of a raster draw, is listed by sub-pass, so one slow sub-pass is not hidden in its total.
        // Rows stay keyed by the graph pass's identity, so equal sub-pass names of two graph passes stay apart.
        const rhi::GpuScopeDescription& label = pass.InnerScope.Identity != 0 ? pass.InnerScope : pass.Scope;
        mStatistics.Passes.AddSample(pass.Scope.Identity,
                                     QString::fromUtf8(label.Name.GetData()),
                                     duration / NANOSECONDS_PER_MILLISECOND);
        hasSample = true;
    }
    if (hasSample == true)
    {
        mStatistics.Passes.CommitBatch();
        mStatistics.PassState = ViewportPassTimeState::Available;
    }
#else
    static_cast<void>(batch);
#endif
}
void RenderPreview::serviceGpuTiming(bool shouldArm) noexcept
{
    serviceGpuPassTimings(shouldArm);
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
    if (mIsStatisticsVisible == false && mIsGpuProfilingEnabled == false && mHasTimingAssociation == false &&
        mIsTimingArmed == false)
    {
        return;
    }
    if (OwnsDevice_ == false)
    {
        mHasTimingAssociation = false;
        mIsTimingArmed = false;
        mHasPassTimingAssociation = false;
        mIsPassTimingArmed = false;
        return;
    }
    rhi::GpuTiming timing;
    if (rhi::GetGpuTiming(Device_, timing) != rhi::RasterStatus::Ready)
    {
        return;
    }
    if (timing.State == rhi::GpuTimingState::Pending || timing.State == rhi::GpuTimingState::Armed)
    {
        return;
    }
    if (mHasTimingAssociation == true)
    {
        constexpr float64 MAX_DURATION_NANOSECONDS = 60'000'000'000;
        const bool isValid = timing.State == rhi::GpuTimingState::Available && timing.DurationNanoseconds >= 0 &&
                             timing.DurationNanoseconds < MAX_DURATION_NANOSECONDS;
        if (isValid == true && mIsStatisticsVisible == true)
        {
            mStatistics.GpuMilliseconds.Add(timing.DurationNanoseconds / NANOSECONDS_PER_MILLISECOND);
            mStatistics.GpuState = ViewportGpuTimeState::Available;
        }
        const uint64 duration =
            isValid == true ? static_cast<uint64>(math::Floor(timing.DurationNanoseconds + 0.5)) : 0;
        mHasTimingAssociation = false;
        Q_EMIT GpuProfileSample(mTimingFrameId, mTimingDeviceSession, mTimingSubmissionTicks, duration, isValid);
    }
    if (timing.State == rhi::GpuTimingState::Unavailable)
    {
        mStatistics.GpuState = ViewportGpuTimeState::Unavailable;
        return;
    }
    if (shouldArm == true && (mIsStatisticsVisible == true || mIsGpuProfilingEnabled == true))
    {
        const rhi::RasterStatus armed = rhi::ArmGpuTiming(Device_);
        mIsTimingArmed = armed == rhi::RasterStatus::Ready;
        if (armed == rhi::RasterStatus::Unsupported)
        {
            mStatistics.GpuState = ViewportGpuTimeState::Unavailable;
        }
    }
#else
    static_cast<void>(shouldArm);
    mStatistics.GpuState = ViewportGpuTimeState::Unavailable;
    mStatistics.PassState = ViewportPassTimeState::Unavailable;
#endif
}
void RenderPreview::recordFrameStatistics(const QElapsedTimer& frameTimer)
{
    if (mIsStatisticsVisible == false)
    {
        return;
    }
    mStatistics.CpuMilliseconds.Add(static_cast<float64>(frameTimer.nsecsElapsed()) / NANOSECONDS_PER_MILLISECOND);
    mStatistics.Width = Width_;
    mStatistics.Height = Height_;
    mStatistics.Draws = Report_.Draws;
    if (mStatisticsRefresh.isValid() == false || mStatisticsRefresh.elapsed() >= STATISTICS_REFRESH_MILLISECONDS)
    {
        mStatisticsRefresh.start();
        Q_EMIT StatisticsChanged();
    }
}
void RenderPreview::SetShading(PreviewShading shading)
{
    if (static_cast<usize>(shading) >= PREVIEW_SHADING_COUNT || shading == mShading)
    {
        return;
    }
    mShading = shading;
    if (OwnsDevice_ == true)
    {
        restartResources();
        Frames_ = 0;
        mFramePump.Start();
    }
    Q_EMIT NavigationChanged();
    Q_EMIT Changed();
}
bool RenderPreview::beginNavigation()
{
    if (mIsViewHeld == true || IsShowingSequenceCamera() == true)
    {
        return false;
    }
    if (Camera_ >= 0 && Camera_ < Scene_.Cameras.size())
    {
        const gameplay::camera::CameraSample& sample = Scene_.Cameras[Camera_].Sample;
        const float32 distance = GetOrbitDistance();
        if (mCameraController.TryAdopt(sample, distance) == false)
        {
            return false;
        }
    }
    Camera_ = -1;
    CameraId_.clear();
    return true;
}
void RenderPreview::navigationChanged()
{
    ++mCameraRevision;
    const math::Vector3d pivotWorld = mCameraController.GetPivotWorld();
    OrbitCenter_ = {static_cast<float32>(pivotWorld.X),
                    static_cast<float32>(pivotWorld.Y),
                    static_cast<float32>(pivotWorld.Z)};
    Yaw_ = mCameraController.GetYawDegrees();
    Pitch_ = mCameraController.GetPitchDegrees();
    Zoom_ = mCameraController.GetDistance() / math::Max(OrbitRadius_, MINIMUM_ORBIT_RADIUS_WORLD);
    RestoredOrbit_ = true;
    invalidateView();
}
void RenderPreview::followWorldCamera(const FittedStartView& previous)
{
    if (Scene_.HasStartView == false)
    {
        return;
    }
    const float32 visibleFov = mCameraController.GetSample().Lens.VerticalFov;
    const float32 fov =
        FollowWorldCameraFov(previous, { .View = Scene_.StartView, .ViewportAspect = GetViewportAspect() }, visibleFov);
    if (fov != visibleFov && mCameraController.TrySetVerticalFov(fov) == true)
    {
        ++mCameraRevision;
        invalidateView();
    }
}
void RenderPreview::invalidateView()
{
    ViewDirty_ = true;
    // Thanks to The Qt Company, "QTimer Class", start() documentation:
    // https://doc.qt.io/qt-6/qtimer.html#start
    // QTimer::start restarts an active timer. Preserve its deadline so continuous
    // mouse/fly input cannot postpone every frame until navigation stops.
    if (Running() == true && mFramePump.IsActive() == false)
    {
        mFramePump.Start();
    }
    Q_EMIT NavigationChanged();
}
void RenderPreview::SetSelection(const QString& id)
{
    mSelectedId = id;
}
bool RenderPreview::FrameSelection() noexcept
{
    return FrameEntity(mSelectedId);
}
bool RenderPreview::FrameEntity(const QString& id) noexcept
{
    math::Aabb3 boundsWorld;
    return id.isEmpty() == false && Scene_.TryGetBounds(id, boundsWorld) == true && FrameBounds(boundsWorld) == true;
}
bool RenderPreview::FrameBounds(const math::Aabb3& boundsWorld) noexcept
{
    if (beginNavigation() == false || mCameraController.TryFrame(boundsWorld,
                                                                 static_cast<float32>(RequestedWidth_) /
                                                                     static_cast<float32>(RequestedHeight_)) == false)
    {
        return false;
    }
    navigationChanged();
    return true;
}
void RenderPreview::FrameAll() noexcept
{
    math::Aabb3 boundsWorld;
    if (TryGetSceneBounds(boundsWorld) == false || beginNavigation() == false ||
        mCameraController.TryFrame(boundsWorld,
                                   static_cast<float32>(RequestedWidth_) / static_cast<float32>(RequestedHeight_)) ==
            false)
    {
        return;
    }
    OrbitRadius_ = Scene_.Radius;
    navigationChanged();
}
bool RenderPreview::GoToStartView()
{
    const PreviewStartView& start = Scene_.StartView;
    if (Scene_.HasStartView == false || beginNavigation() == false ||
        mCameraController.TrySetLookAt(start.EyeWorld,
                                       start.TargetWorld,
                                       start.UpWorld,
                                       ComputeStartViewFov(start, GetViewportAspect())) == false)
    {
        return false;
    }
    navigationChanged();
    return true;
}
float32 RenderPreview::GetViewportAspect() const noexcept
{
    return static_cast<float32>(RequestedWidth_) / static_cast<float32>(RequestedHeight_);
}
bool RenderPreview::TryResolveCamera(ResolvedWorldCamera& outCamera) const
{
    // An authored camera entity or a sequence camera has its own lens; the World camera's settings do not describe it.
    const bool isShowingAuthoredCamera = Camera_ >= 0 && Camera_ < Scene_.Cameras.size();
    return Scene_.HasStartView == true && isShowingAuthoredCamera == false && IsShowingSequenceCamera() == false &&
           TryResolveWorldCamera(Scene_.StartView, GetVisibleCameraSample().Lens, GetViewportAspect(), outCamera) ==
               true;
}
bool RenderPreview::TryDescribeStartView(PreviewStartView& outView) const noexcept
{
    const gameplay::camera::CameraSample& sample = GetVisibleCameraSample();
    if (sample.Lens.Projection == gameplay::camera::CameraProjection::OrthographicFinite)
    {
        return false;
    }
    const math::Vector3 forwardWorld = math::Rotate(sample.Pose.Orientation, {0, 0, -1});
    const float64 distance = static_cast<float64>(GetOrbitDistance());
    outView =
    {
        .EyeWorld = sample.Pose.Position,
        .TargetWorld = sample.Pose.Position + math::Vector3d{static_cast<float64>(forwardWorld.X),
                                                             static_cast<float64>(forwardWorld.Y),
                                                             static_cast<float64>(forwardWorld.Z)} *
                                                  distance,
        .UpWorld = math::Rotate(sample.Pose.Orientation, {0, 1, 0}),
        .VerticalFov = sample.Lens.VerticalFov,
    };
    return true;
}
void RenderPreview::Navigate(int32 camera, math::Vector2 orbitDegrees, float32 zoom, bool isReference)
{
    if (camera < -1 || camera >= Scene_.Cameras.size() || mIsViewHeld == true || IsShowingSequenceCamera() == true)
    {
        return;
    }
    const bool isDetaching = Camera_ >= 0 && camera == -1;
    if (camera == -1)
    {
        if (beginNavigation() == false)
        {
            return;
        }
        // Detaching adopts the visible pose/lens, including roll; stale orbit sliders never move it.
        if (isDetaching == false && (Yaw_ != orbitDegrees.X || Pitch_ != orbitDegrees.Y || Zoom_ != zoom))
        {
            if (mCameraController.TrySetOrbit(mCameraController.GetPivotWorld(), orbitDegrees, zoom * OrbitRadius_) ==
                false)
            {
                return;
            }
        }
    }
    Camera_ = camera;
    CameraId_ = camera >= 0 ? Scene_.Cameras[camera].Id : QString();
    Reference_ = isReference;
    navigationChanged();
}
void RenderPreview::SetPresentationVisible(bool isVisible) noexcept
{
    if (mIsPresentationVisible != isVisible)
    {
        mIsPresentationVisible = isVisible;
        mFramePump.Wake();
        Q_EMIT RenderAdmissionChanged();
    }
}
bool RenderPreview::ShouldRenderPresentation() const noexcept
{
    return mIsPresentationVisible == true || mIsValidationFrameNeeded == true;
}
void RenderPreview::SetNeedsValidationFrame(bool isNeeded) noexcept
{
    if (isNeeded == false)
    {
        mActiveValidationRequest = 0;
    }
    if (mIsValidationFrameNeeded != isNeeded)
    {
        mIsValidationFrameNeeded = isNeeded;
        mFramePump.Wake();
        Q_EMIT RenderAdmissionChanged();
    }
}
foundation::uint64 RenderPreview::BeginValidationFrame() noexcept
{
    ++mValidationRequestSerial;
    mActiveValidationRequest = mValidationRequestSerial;
    ViewDirty_ = true;
    const bool wasNeeded = mIsValidationFrameNeeded;
    mIsValidationFrameNeeded = true;
    mFramePump.Wake();
    if (wasNeeded == false)
    {
        Q_EMIT RenderAdmissionChanged();
    }
    return mActiveValidationRequest;
}
void RenderPreview::EndValidationFrame(foundation::uint64 request) noexcept
{
    if (request != 0 && mActiveValidationRequest == request)
    {
        SetNeedsValidationFrame(false);
    }
}
void RenderPreview::BeginGpuCapture() noexcept
{
    ++mActiveGpuCaptures;
    if (mActiveGpuCaptures == 1)
    {
        mFramePump.Wake();
        Q_EMIT RenderAdmissionChanged();
    }
}
void RenderPreview::EndGpuCapture() noexcept
{
    LUDUS_REQUIRE(mActiveGpuCaptures != 0);
    --mActiveGpuCaptures;
    if (HasActiveGpuCapture() == false)
    {
        mFramePump.Wake();
        Q_EMIT RenderAdmissionChanged();
    }
}
bool RenderPreview::HasActiveGpuCapture() const noexcept
{
    return mActiveGpuCaptures != 0;
}
void RenderPreview::SetHostingPlay(bool isHosting) noexcept
{
    if (mIsHostingPlay != isHosting)
    {
        mIsHostingPlay = isHosting;
        mFramePump.Wake();
        Q_EMIT RenderAdmissionChanged();
    }
}
void RenderPreview::SetPlayingElsewhere(bool isPlayingElsewhere) noexcept
{
    if (mIsPlayingElsewhere != isPlayingElsewhere)
    {
        mIsPlayingElsewhere = isPlayingElsewhere;
        mFramePump.Wake();
        Q_EMIT RenderAdmissionChanged();
    }
}
bool RenderPreview::IsPausedForPlay() const noexcept
{
    return mIsHostingPlay == true || mIsPlayingElsewhere == true;
}
void RenderPreview::SetMonitorSubmissionOpen(bool isOpen) noexcept
{
    if (mIsMonitorSubmissionOpen == isOpen)
    {
        return;
    }
    mIsMonitorSubmissionOpen = isOpen;
    if (isOpen == true)
    {
        BeginGpuCapture();
    }
    else
    {
        EndGpuCapture();
    }
}
bool RenderPreview::HasOpenViewportSubmission() const noexcept
{
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
    return mIsMonitorSubmissionOpen == true ||
           (mResources.Get() != nullptr &&
            (mResources->Viewport.HasOpenFrame() == true || mResources->ShadowFrame.IsOpen() == true));
#else
    return false;
#endif
}
void RenderPreview::Resize(int32 width, int32 height, float32)
{
    const QSize size(width, height);
    const bool hasNewSize = mDrawableSize != size;
    const bool hasArea = width > 0 && height > 0;
    const float32 previousAspect = GetViewportAspect();
    mDrawableSize = size;
    if (hasArea == true)
    {
        const float32 scale = math::Min(1.0F, 1024.0F / static_cast<float32>(math::Max(width, height)));
        RequestedWidth_ = math::Max(uint32{1}, static_cast<uint32>(static_cast<float32>(width) * scale));
        RequestedHeight_ = math::Max(uint32{1}, static_cast<uint32>(static_cast<float32>(height) * scale));
        if (GetViewportAspect() != previousAspect)
        {
            followWorldCamera({ .View = Scene_.StartView, .ViewportAspect = previousAspect });
        }
    }
    if (hasNewSize == true)
    {
        // Receivers read GetViewportAspect, so the new extent is stored first.
        Q_EMIT DrawableSizeChanged(size);
    }
    if (hasArea == true && Running() == true && mFramePump.IsActive() == false)
    {
        mFramePump.Start();
    }
}
float32 RenderPreview::GetOrbitDistance() const noexcept
{
    if (mIsExploringFirstPerson == true)
    {
        return mFirstPersonCamera.GetDistance();
    }
    if (Camera_ >= 0 && Camera_ < Scene_.Cameras.size())
    {
        // Selection never retargets an authored view. Only explicit framing adopts object bounds.
        constexpr float32 MINIMUM_DETACH_DISTANCE_METRES = 0.01F;
        constexpr float32 MAXIMUM_DETACH_DISTANCE_METRES = 10;
        return math::Clamp(mCameraController.GetDistance(),
                           MINIMUM_DETACH_DISTANCE_METRES,
                           MAXIMUM_DETACH_DISTANCE_METRES);
    }
    return mCameraController.GetDistance();
}
void RenderPreview::SetLookSensitivity(float32 sensitivity)
{
    if (math::IsFinite(sensitivity) == false || sensitivity < MINIMUM_LOOK_SENSITIVITY ||
        sensitivity > MAXIMUM_LOOK_SENSITIVITY || sensitivity == mLookSensitivity)
    {
        return;
    }
    mLookSensitivity = sensitivity;
    Q_EMIT NavigationChanged();
}
void RenderPreview::SetFlySpeed(float32 multiplier)
{
    if (math::IsFinite(multiplier) == false || multiplier < MINIMUM_FLY_SPEED || multiplier > MAXIMUM_FLY_SPEED ||
        multiplier == mFlySpeed)
    {
        return;
    }
    mFlySpeed = multiplier;
    Q_EMIT NavigationChanged();
}
bool RenderPreview::ScaleFlySpeed(float32 notches)
{
    if (math::IsFinite(notches) == false || notches == 0)
    {
        return false;
    }
    // A geometric step keeps one notch forward and one back a round trip, whatever the speed.
    const float64 scaled = static_cast<float64>(mFlySpeed) *
                           math::Pow(static_cast<float64>(FLY_SPEED_NOTCH_FACTOR), static_cast<float64>(notches));
    const float32 clamped = math::Clamp(static_cast<float32>(scaled), MINIMUM_FLY_SPEED, MAXIMUM_FLY_SPEED);
    if (clamped == mFlySpeed)
    {
        return false;
    }
    mFlySpeed = clamped;
    Q_EMIT NavigationChanged();
    return true;
}
void RenderPreview::SetRasterExposureStops(float32 stops)
{
    if (math::IsFinite(stops) == false ||
        math::Abs(stops) > graphics::renderer::ViewDescription::MAXIMUM_RASTER_EXPOSURE_STOPS ||
        stops == mRasterExposureStops)
    {
        return;
    }
    mRasterExposureStops = stops;
    Q_EMIT RasterExposureChanged();
}
void RenderPreview::SetExposureMode(ViewportExposureMode mode)
{
    if (static_cast<uint32>(mode) > static_cast<uint32>(ViewportExposureMode::Graph) || mode == mExposureMode)
    {
        return;
    }
    mExposureMode = mode;
    Q_EMIT RasterExposureChanged();
}
void RenderPreview::SetManualExposureValue100(float32 exposureValue100)
{
    if (rr::ComputeExposureMultiplier(exposureValue100) == 0 || exposureValue100 == mManualExposureValue100)
    {
        return;
    }
    mManualExposureValue100 = exposureValue100;
    Q_EMIT RasterExposureChanged();
}
ViewportExposure RenderPreview::ResolveExposure()
{
    if (mExposureMode == ViewportExposureMode::Graph)
    {
        return {};
    }
    if (mExposureMode == ViewportExposureMode::Manual)
    {
        return { .Mode = rr::ExposureMode::Physical, .ExposureValue100 = mManualExposureValue100 };
    }
    const rr::AtmosphereDescription atmosphere = makeShownAtmosphere();
    if (atmosphere.IsEnabled == false)
    {
        return {};
    }
    // Only these fields change the reading; the night-sky boundary does not light the ground.
    const bool isCached = mHasMeteredAtmosphere == true &&
                          mMeteredAtmosphere.ShouldLightScene == atmosphere.ShouldLightScene &&
                          mMeteredAtmosphere.SurfaceAnchorWorld == atmosphere.SurfaceAnchorWorld &&
                          mMeteredAtmosphere.SurfaceUpWorld == atmosphere.SurfaceUpWorld &&
                          mMeteredAtmosphere.DirectionToSunWorld == atmosphere.DirectionToSunWorld &&
                          mMeteredAtmosphere.SolarIlluminance == atmosphere.SolarIlluminance;
    if (isCached == false)
    {
        float64 illuminance = 0;
        if (rr::MeterAtmosphereIlluminance(atmosphere, illuminance) != rr::AtmosphereEnvironmentStatus::Ready)
        {
            mHasMeteredAtmosphere = false;
            return {};
        }
        mMeteredAtmosphere = atmosphere;
        mMeteredAtmosphereLux = illuminance;
        mHasMeteredAtmosphere = true;
    }
    math::Vector3 upWorld;
    if (math::TryNormalize(atmosphere.SurfaceUpWorld, upWorld) != math::MathStatus::Success)
    {
        return {};
    }
    const float64 directionalLux = mHasEnvironmentPreview == true
                                       ? makeShownScene().MeterDirectionalIlluminance(upWorld)
                                       : Scene_.MeterDirectionalIlluminance(upWorld);
    const float64 illuminance = mMeteredAtmosphereLux + directionalLux;
    return { .Mode = rr::ExposureMode::Physical, .ExposureValue100 = rr::ComputeIncidentExposureValue100(illuminance) };
}
void RenderPreview::SetLightingView(graphics::renderer::DeferredLightingView view, uint64 sourceId)
{
    if (static_cast<uint32>(view) > graphics::renderer::DEFERRED_LIGHTING_VIEW_LAST ||
        (view == mLightingView && sourceId == mLightingViewSourceId))
    {
        return;
    }
    mLightingView = view;
    mLightingViewSourceId = sourceId;
    Q_EMIT LightingViewChanged();
}
void RenderPreview::SetViewportSize(usize presetIndex)
{
    if (presetIndex >= VIEWPORT_SIZE_PRESET_COUNT || presetIndex == mViewportSizeIndex)
    {
        return;
    }
    mViewportSizeIndex = presetIndex;
    Q_EMIT NavigationChanged();
}
void RenderPreview::Orbit(float32 deltaX, float32 deltaY)
{
    if ((deltaX == 0 && deltaY == 0) || beginNavigation() == false)
    {
        return;
    }
    if (mCameraController.TryRotate(deltaX * mLookSensitivity, deltaY * mLookSensitivity, true) == true)
    {
        navigationChanged();
    }
}
bool RenderPreview::BeginFirstPerson(const gameplay::camera::CameraSample& spawn, QString& outError)
{
    EditorCameraController camera;
    if (camera.TryAdopt(spawn, 1) == false)
    {
        outError = QStringLiteral("Set a valid Transform on the First Person Player and try again.");
        return false;
    }
    using StartStatus = gameplay::traversal::WalkingController::StartStatus;
    switch (StartWorldWalk(Scene_, spawn.Pose.Position, mFirstPersonCollision))
    {
        case StartStatus::NoGeometry:
            outError = QStringLiteral("Add Static Collider to a visible terrain or mesh floor before exploring.");
            return false;
        case StartStatus::GeometryUnavailable:
            outError = QStringLiteral("Could not prepare the World's collision geometry. Remove Static Collider from "
                                      "unneeded surfaces or reimport invalid geometry, then try again.");
            return false;
        case StartStatus::GeometryTooLarge:
            outError = QStringLiteral("The Static Collider surfaces have more than %1 triangles. Remove Static "
                                      "Collider from surfaces the player never touches, then try again.")
                           .arg(QLocale().toString(physics::collision::MAX_TRIANGLE_MESH_TRIANGLES));
            return false;
        case StartStatus::GeometryOutOfRange:
            outError = QStringLiteral("Static Collider geometry must lie within %1 km of the World origin. Move "
                                      "distant collider entities closer or remove their Static Collider, then try "
                                      "again.")
                           .arg(static_cast<float64>(physics::collision::MAX_COORDINATE_METERS) / METRES_PER_KILOMETRE);
            return false;
        case StartStatus::SpawnOutOfRange:
            outError = QStringLiteral("Move the First Person Player within %1 km of the World origin before exploring.")
                           .arg(static_cast<float64>(physics::collision::MAX_COORDINATE_METERS) / METRES_PER_KILOMETRE);
            return false;
        case StartStatus::SpawnObstructed:
            outError = QStringLiteral("Move the First Person Player's eye above the floor and clear of walls "
                                      "before exploring.");
            return false;
        case StartStatus::InvalidDimensions:
            outError = QStringLiteral("Set valid standing and crouched player dimensions before exploring.");
            return false;
        case StartStatus::InvalidJumpSettings:
            outError = QStringLiteral("Set a jump takeoff speed from 0 to %1 m/s and a ledge grace from 0 to %2 s "
                                      "before exploring.")
                           .arg(gameplay::traversal::WalkingJumpSettings::MAX_TAKEOFF_SPEED_METRES_PER_SECOND)
                           .arg(gameplay::traversal::WalkingJumpSettings::MAX_LEDGE_GRACE_SECONDS);
            return false;
        case StartStatus::BodyObstructed:
            // Only ReplaceGroups reports this. Exploring replaces collision through StageStaticGeometry.
        case StartStatus::Ready:
            break;
    }
    mFirstPersonCamera = camera;
    mHasPendingWalkGeometry = false;
    mIsExploringFirstPerson = true;
    outError.clear();
    invalidateView();
    return true;
}
void RenderPreview::EndFirstPerson()
{
    if (mIsExploringFirstPerson == true)
    {
        mIsExploringFirstPerson = false;
        mHasPendingWalkGeometry = false;
        mFirstPersonCollision.Reset();
        invalidateView();
    }
}
void RenderPreview::Look(float32 deltaX, float32 deltaY)
{
    if (deltaX == 0 && deltaY == 0)
    {
        return;
    }
    if (mIsExploringFirstPerson == true)
    {
        if (mFirstPersonCamera.TryRotate(deltaX * mLookSensitivity, deltaY * mLookSensitivity, false) == true)
        {
            invalidateView();
        }
    }
    else if (beginNavigation() == true &&
             mCameraController.TryRotate(deltaX * mLookSensitivity, deltaY * mLookSensitivity, false) == true)
    {
        navigationChanged();
    }
}
void RenderPreview::Pan(float32 deltaX, float32 deltaY, float32 heightLogical)
{
    if ((deltaX == 0 && deltaY == 0) || beginNavigation() == false)
    {
        return;
    }
    if (mCameraController.TryPan(deltaX,
                                 deltaY,
                                 heightLogical,
                                 static_cast<float32>(RequestedWidth_) / static_cast<float32>(RequestedHeight_)) ==
        true)
    {
        navigationChanged();
    }
}
// NOLINTBEGIN(bugprone-easily-swappable-parameters): elapsed seconds then speed, as in Fly; the units differ.
void RenderPreview::AdvanceFirstPerson(math::Vector3 movementControls,
                                       float32 deltaSeconds,
                                       float32 speed,
                                       bool shouldJump)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    // The candidate was admitted at the current pose. Keep it fixed while the last image is retained.
    if (mIsExploringFirstPerson == false || mHasPendingWalkGeometry == true || math::IsFinite(speed) == false ||
        speed <= 0)
    {
        return;
    }
    movementControls.Y = 0;
    math::Vector3d velocityWorld{};
    math::Quaternion heading;
    if (math::TryNormalize(movementControls, movementControls) == math::MathStatus::Success &&
        math::TryFromAxisAngle({0, 1, 0}, math::DegreesToRadians(mFirstPersonCamera.GetYawDegrees()), heading) ==
            math::MathStatus::Success)
    {
        const math::Vector3 directionWorld = math::Rotate(heading, movementControls);
        velocityWorld =
            math::Vector3d{static_cast<float64>(directionWorld.X), 0, static_cast<float64>(directionWorld.Z)} *
            static_cast<float64>(speed);
    }
    gameplay::camera::CameraSample camera = mFirstPersonCamera.GetSample();
    const math::Vector3d positionWorld =
        mFirstPersonCollision.Advance(velocityWorld, static_cast<float64>(deltaSeconds), shouldJump);
    if (positionWorld != camera.Pose.Position)
    {
        camera.Pose.Position = positionWorld;
        if (mFirstPersonCamera.TryAdopt(camera, 1) == true)
        {
            invalidateView();
        }
    }
}

void RenderPreview::Fly(math::Vector3 movementControls, float32 deltaSeconds, float32 speed)
{
    if (mIsExploringFirstPerson == true || math::IsFinite(deltaSeconds) == false || deltaSeconds <= 0 ||
        math::IsFinite(speed) == false || speed <= 0 || math::LengthSquared(movementControls) == 0)
    {
        return;
    }
    if (math::TryNormalize(movementControls, movementControls) != math::MathStatus::Success)
    {
        return;
    }
    constexpr float32 MAXIMUM_FLY_STEP_SECONDS = 0.1F;
    const float32 distance = math::Min(deltaSeconds, MAXIMUM_FLY_STEP_SECONDS) * speed;
    if (beginNavigation() == false)
    {
        return;
    }
    const math::Quaternion orientation = mCameraController.GetSample().Pose.Orientation;
    math::Vector3 movementWorld = math::Rotate(orientation, {movementControls.X, 0, movementControls.Z}) +
                                  math::Vector3{0, movementControls.Y, 0};
    if (math::TryNormalize(movementWorld, movementWorld) != math::MathStatus::Success)
    {
        return;
    }
    if (mCameraController.TryFly(math::Rotate(math::Conjugate(orientation), movementWorld), distance) == true)
    {
        navigationChanged();
    }
}
void RenderPreview::SetAxisView(EditorAxisView view)
{
    math::Aabb3 boundsWorld;
    const bool hasBounds = TryGetSceneBounds(boundsWorld);
    if (beginNavigation() == true &&
        mCameraController.TrySetAxisView(view, hasBounds == true ? &boundsWorld : nullptr) == true)
    {
        navigationChanged();
    }
}
void RenderPreview::SetOrthographic(bool isOrthographic)
{
    math::Aabb3 boundsWorld;
    const bool hasBounds = TryGetSceneBounds(boundsWorld);
    if (beginNavigation() == true &&
        mCameraController.TrySetOrthographic(isOrthographic, hasBounds == true ? &boundsWorld : nullptr) == true)
    {
        navigationChanged();
    }
}
void RenderPreview::SetVerticalFovDegrees(float32 degrees)
{
    if (math::IsFinite(degrees) == false ||
        math::DegreesToRadians(degrees) == GetVisibleCameraSample().Lens.VerticalFov || beginNavigation() == false)
    {
        return;
    }
    if (mCameraController.TrySetVerticalFov(math::DegreesToRadians(degrees)) == true)
    {
        navigationChanged();
    }
}
void RenderPreview::SetCameraCompositionPreview(const gameplay::camera::CameraSample& sample)
{
    if (mHasCameraCompositionPreview == true && mCameraCompositionSample == sample)
    {
        return;
    }
    if (mHasCameraCompositionPreview == false)
    {
        ++mCameraRevision;
    }
    mCameraCompositionSample = sample;
    mHasCameraCompositionPreview = true;
    invalidateView();
}

void RenderPreview::ClearCameraCompositionPreview()
{
    if (mHasCameraCompositionPreview == true)
    {
        mHasCameraCompositionPreview = false;
        ++mCameraRevision;
        invalidateView();
    }
}

const gameplay::camera::CameraSample& RenderPreview::GetVisibleCameraSample() const noexcept
{
    if (mIsExploringFirstPerson == true)
    {
        return mFirstPersonCamera.GetSample();
    }
    if (mHasCameraCompositionPreview == true)
    {
        return mCameraCompositionSample;
    }
    if (mIsViewHeld == true)
    {
        return mHeldViewSample;
    }
    if (mSequencePreview.HasCamera == true)
    {
        return mSequencePreview.Camera;
    }
    if (Camera_ >= 0 && Camera_ < Scene_.Cameras.size())
    {
        return Scene_.Cameras[Camera_].Sample;
    }
    return mCameraController.GetSample();
}
void RenderPreview::Zoom(float32 steps)
{
    if (steps == 0 || beginNavigation() == false)
    {
        return;
    }
    if (mCameraController.TryDolly(steps) == true)
    {
        navigationChanged();
    }
}
void RenderPreview::SetOrbitDistance(float32 distance)
{
    if (beginNavigation() == true && mCameraController.TrySetDistance(distance) == true)
    {
        navigationChanged();
    }
}
QJsonObject RenderPreview::Navigation() const
{
    // Derive compatibility fields from the authoritative pose even before the first navigation edit.
    // Cached orbit defaults need not exactly equal the controller's trigonometric reconstruction.
    const math::Vector3d pivotWorld = mCameraController.GetPivotWorld();
    return {
        {QStringLiteral("yaw"), mCameraController.GetYawDegrees()},
        {QStringLiteral("pitch"), mCameraController.GetPitchDegrees()},
        {QStringLiteral("zoom"), mCameraController.GetDistance() / math::Max(OrbitRadius_, MINIMUM_ORBIT_RADIUS_WORLD)},
        {QStringLiteral("camera"), CameraId_},
        {QStringLiteral("reference"), Reference_},
        {QStringLiteral("shading"),
         GetPreviewShadingKey(mIsBuiltInViewShown == true ? mShadingBeforeBuiltInView : mShading)},
        {QStringLiteral("statistics"), mIsStatisticsVisible},
        {QStringLiteral("forceRaster"), mShouldForceRaster},
        {QStringLiteral("antialiasing"), GetViewportAntialiasingKey(mAntialiasing)},
        {QStringLiteral("x"), static_cast<float32>(pivotWorld.X)},
        {QStringLiteral("y"), static_cast<float32>(pivotWorld.Y)},
        {QStringLiteral("z"), static_cast<float32>(pivotWorld.Z)},
        {QStringLiteral("radius"), OrbitRadius_},
        {QStringLiteral("navigationVersion"), NAVIGATION_STATE_VERSION},
        {QStringLiteral("lookSensitivity"), mLookSensitivity},
        {QStringLiteral("flySpeed"), mFlySpeed},
        {QStringLiteral("viewportSize"), GetViewportSizeKey(mViewportSizeIndex)},
        {QStringLiteral("distance"), mCameraController.GetDistance()},
        {QStringLiteral("eyeX"), mCameraController.GetSample().Pose.Position.X},
        {QStringLiteral("eyeY"), mCameraController.GetSample().Pose.Position.Y},
        {QStringLiteral("eyeZ"), mCameraController.GetSample().Pose.Position.Z},
        {QStringLiteral("rotationX"), mCameraController.GetSample().Pose.Orientation.X},
        {QStringLiteral("rotationY"), mCameraController.GetSample().Pose.Orientation.Y},
        {QStringLiteral("rotationZ"), mCameraController.GetSample().Pose.Orientation.Z},
        {QStringLiteral("rotationW"), mCameraController.GetSample().Pose.Orientation.W},
        {QStringLiteral("projection"), static_cast<int32>(mCameraController.GetSample().Lens.Projection)},
        {QStringLiteral("fov"), mCameraController.GetSample().Lens.VerticalFov},
        {QStringLiteral("span"), mCameraController.GetSample().Lens.VerticalSpan},
        {QStringLiteral("minimumWidth"), mCameraController.GetSample().Lens.MinimumVisibleWidth},
        {QStringLiteral("near"), mCameraController.GetSample().Lens.NearPlane},
        {QStringLiteral("far"), mCameraController.GetSample().Lens.FarPlane}};
}
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters) — width then height matches ViewDescription.
PreviewViewOptions RenderPreview::makeViewOptions(uint32 width, uint32 height) const noexcept
{
    PreviewViewOptions options;
    const bool hasTemporaryCamera = mIsExploringFirstPerson == true || mHasCameraCompositionPreview == true ||
                                    mIsViewHeld == true || mSequencePreview.HasCamera == true;
    options.Camera = hasTemporaryCamera == true ? -1 : Camera_;
    options.OrbitDegrees = {Yaw_, Pitch_};
    options.Distance = OrbitRadius_ * Zoom_;
    options.Width = width;
    options.Height = height;
    options.Reference = Reference_;
    options.OrbitCenter = &OrbitCenter_;
    options.OrbitRadius = OrbitRadius_;
    options.EditorCameraOrNull = &GetVisibleCameraSample();
    options.BoundsWorldOrNull = mHasSceneBounds == true ? &mSceneBoundsWorld : nullptr;
    return options;
}
bool RenderPreview::TryGetSceneBounds(math::Aabb3& outBoundsWorld) const noexcept
{
    if (mHasSceneBounds == false)
    {
        return false;
    }
    outBoundsWorld = mSceneBoundsWorld;
    return true;
}
namespace
{
rr::WorldGridDescription
MakeViewportGrid(const rr::ViewDescription& view, float32 focusDistance, const PreviewViewOptions& options) noexcept
{
    // Perspective looks onto XZ. Estimate the visible ground depth from the eye, even when the
    // orbit pivot is on a small elevated object. Limit the reach near the horizon.
    constexpr float32 MINIMUM_VERTICAL_COMPONENT = 0.25F;
    constexpr float32 MINIMUM_GRID_DEPTH_METRES = 1;
    const float32 groundDepth =
        math::Abs(view.CameraPosition.Y) / math::Max(math::Abs(view.CameraForward.Y), MINIMUM_VERTICAL_COMPONENT);
    const float32 distance =
        view.OrthographicCamera == true
            ? focusDistance
            : math::Clamp(groundDepth, MINIMUM_GRID_DEPTH_METRES, rr::WorldGridDescription::MAXIMUM_FOCUS_DISTANCE);
    return { .IsVisible = true, .FocusDistance = distance, .Width = options.Width, .Height = options.Height };
}
} // namespace
bool RenderPreview::DescribeView(uint32 width, uint32 height, rr::ViewDescription& outView, QString& outError) const
{
    rr::ViewDescription view;
    const PreviewViewOptions options = makeViewOptions(width, height);
    if (Scene_.View(options, view, outError) == false)
    {
        return false;
    }
    view.WorldGrid = MakeViewportGrid(view, GetOrbitDistance(), options);
    outView = foundation::Move(view);
    return true;
}
bool RenderPreview::DescribeGraphView(uint32 width,
                                      uint32 height,
                                      rr::ViewDescription& outView,
                                      QString& outError) const
{
    return describeFiniteView(width, height, false, outView, outError);
}
bool RenderPreview::DescribeConventionalView(uint32 width,
                                             uint32 height,
                                             rr::ViewDescription& outView,
                                             QString& outError) const
{
    return describeFiniteView(width, height, true, outView, outError);
}
bool RenderPreview::describeFiniteView(uint32 width,
                                       uint32 height,
                                       bool shouldUseConventionalDepth,
                                       rr::ViewDescription& outView,
                                       QString& outError) const
{
    PreviewViewOptions options = makeViewOptions(width, height);
    options.ShouldUseFiniteFar = true;
    options.ShouldUseConventionalDepth = shouldUseConventionalDepth;
    rr::ViewDescription view;
    if (Scene_.View(options, view, outError) == false)
    {
        return false;
    }
    view.WorldGrid = MakeViewportGrid(view, GetOrbitDistance(), options);
    view.Atmosphere = makeShownAtmosphere();
    view.Rain = mHasEnvironmentPreview == true && mEnvironmentPreview.HasWeather == true ? mEnvironmentPreview.Rain
                                                                                         : Scene_.Rain;
    view.FoliageWind = mHasEnvironmentPreview == true && mEnvironmentPreview.HasWeather == true
                           ? mEnvironmentPreview.FoliageWind
                           : Scene_.FoliageWind;
    outView = foundation::Move(view);
    return true;
}
void RenderPreview::RestoreNavigation(const QJsonObject& state)
{
    const auto number = [&state](const QString& key, float64 fallback) {
        const float64 value = state.value(key).toDouble(fallback);
        return math::IsFinite(value) == true ? value : fallback;
    };
    const math::Vector3d pivotWorld{number(QStringLiteral("x"), static_cast<float64>(Scene_.Center.X)),
                                    number(QStringLiteral("y"), static_cast<float64>(Scene_.Center.Y)),
                                    number(QStringLiteral("z"), static_cast<float64>(Scene_.Center.Z))};
    float32 orbitRadius = static_cast<float32>(number(QStringLiteral("radius"), static_cast<float64>(Scene_.Radius)));
    EditorCameraController controller = mCameraController;
    if (orbitRadius <= 0 || math::IsFinite(orbitRadius) == false)
    {
        orbitRadius = 1;
    }
    if (state.value(QStringLiteral("navigationVersion")).toInt() == NAVIGATION_STATE_VERSION)
    {
        gameplay::camera::CameraSample sample;
        sample.Pose.Position = {number(QStringLiteral("eyeX"), 0),
                                number(QStringLiteral("eyeY"), 0),
                                number(QStringLiteral("eyeZ"), 3)};
        sample.Pose.Orientation = {static_cast<float32>(number(QStringLiteral("rotationX"), 0)),
                                   static_cast<float32>(number(QStringLiteral("rotationY"), 0)),
                                   static_cast<float32>(number(QStringLiteral("rotationZ"), 0)),
                                   static_cast<float32>(number(QStringLiteral("rotationW"), 1))};
        const int32 projection = state.value(QStringLiteral("projection")).toInt(-1);
        if (projection < static_cast<int32>(gameplay::camera::CameraProjection::PerspectiveFinite) ||
            projection > static_cast<int32>(gameplay::camera::CameraProjection::OrthographicFinite))
        {
            return;
        }
        sample.Lens.Projection = static_cast<gameplay::camera::CameraProjection>(projection);
        sample.Lens.VerticalFov = static_cast<float32>(number(QStringLiteral("fov"), 1));
        sample.Lens.VerticalSpan = static_cast<float32>(number(QStringLiteral("span"), 14));
        sample.Lens.MinimumVisibleWidth = static_cast<float32>(number(QStringLiteral("minimumWidth"), 0));
        sample.Lens.NearPlane = static_cast<float32>(number(QStringLiteral("near"), 0.01));
        sample.Lens.FarPlane = static_cast<float32>(number(QStringLiteral("far"), 100));
        if (controller.TryAdopt(sample, static_cast<float32>(number(QStringLiteral("distance"), 3))) == false)
        {
            return;
        }
    }
    else
    {
        if (controller.TrySetOrbit(pivotWorld,
                                   {static_cast<float32>(number(QStringLiteral("yaw"), 25)),
                                    static_cast<float32>(number(QStringLiteral("pitch"), 20))},
                                   static_cast<float32>(number(QStringLiteral("zoom"), 3)) * orbitRadius) == false)
        {
            return;
        }
    }
    mCameraController = controller;
    OrbitRadius_ = orbitRadius;
    Camera_ = -1;
    CameraId_ = state.value(QStringLiteral("camera")).toString().left(256);
    Reference_ = state.value(QStringLiteral("reference")).toBool();
    PreviewShading shading = PreviewShading::Solid;
    static_cast<void>(TryParsePreviewShading(state.value(QStringLiteral("shading")).toString(), shading));
    SetShading(shading);
    SetStatisticsVisible(state.value(QStringLiteral("statistics")).toBool(false));
    SetForceRaster(state.value(QStringLiteral("forceRaster")).toBool(false));
    rr::SpatialAntialiasing antialiasing = DEFAULT_VIEWPORT_ANTIALIASING;
    static_cast<void>(
        TryParseViewportAntialiasing(state.value(QStringLiteral("antialiasing")).toString(), antialiasing));
    SetAntialiasing(antialiasing);
    SetLookSensitivity(static_cast<float32>(number(QStringLiteral("lookSensitivity"), 1)));
    SetFlySpeed(static_cast<float32>(number(QStringLiteral("flySpeed"), 1)));
    usize viewportSize = 0;
    static_cast<void>(TryParseViewportSizeKey(state.value(QStringLiteral("viewportSize")).toString(), viewportSize));
    SetViewportSize(viewportSize);
    navigationChanged();
    // An empty project reset supplies no saved pose to preserve when the first scene arrives.
    RestoredOrbit_ = state.isEmpty() == false;
}
void RenderPreview::resetFrames() noexcept
{
    Q_EMIT ResettingFrames();
    if (mHasPendingFrame == true)
    {
        static_cast<void>(mResources->Viewport.Release(mPendingFrame));
    }
    mPendingFrame = {};
    mPendingImage = {};
    mHasPendingFrame = false;
    mHasFrame = false;
    if (mResources.Get() != nullptr)
    {
        mResources->Viewport.Reset();
    }
    mRetiredResources.Reset();
    mHasViewport = false;
    mHasPreparedView = false;
    mProducer = {};
    mPreparedFrameIdentity = {};
    mSubmittedFrameIdentity = {};
    mCompletedFrameIdentity = {};
    mIsAwaitingProducer = false;
    mFramePump.SetProducerPending(false);
}
bool RenderPreview::TakeFrame(rr::ViewportFrame& outFrame, rr::ViewportImage& outImage) noexcept
{
    if (mHasPendingFrame == false)
    {
        return false;
    }
    ++mResources->ExternalLeases;
    outFrame = mPendingFrame;
    outImage = mPendingImage;
    mPendingFrame = {};
    mPendingImage = {};
    mHasPendingFrame = false;
    return true;
}
void RenderPreview::ReleaseFrame(rr::ViewportFrame& inoutFrame) noexcept
{
    if (mResources.Get() != nullptr && mResources->Viewport.Release(inoutFrame) == rhi::RasterStatus::Ready)
    {
        LUDUS_REQUIRE(mResources->ExternalLeases != 0);
        --mResources->ExternalLeases;
        mFramePump.Wake();
    }
    else if (mRetiredResources.Get() != nullptr &&
             mRetiredResources->Viewport.Release(inoutFrame) == rhi::RasterStatus::Ready)
    {
        LUDUS_REQUIRE(mRetiredResources->ExternalLeases != 0);
        --mRetiredResources->ExternalLeases;
        mFramePump.Wake();
        if (mRetiredResources->ExternalLeases == 0)
        {
            mRetiredResources.Reset();
        }
    }
}
rhi::RasterStatus RenderPreview::PinDevice(rhi::NativeDeviceLease& outLease) noexcept
{
    return rhi::AcquireNativeDevice(Device_, outLease);
}
void RenderPreview::fail(const QString& message)
{
    const QString failure = AppendGpuFaultPass(message, Device_);
    if ((mRetiredResources.Get() != nullptr && mRetiredResources->ExternalLeases != 0) ||
        (mResources.Get() != nullptr && mResources->ExternalLeases != 0))
    {
        mFramePump.Stop();
        mHasPreparationFailed = true;
        mNeedsResourceRestart = false;
    }
    else
    {
        Stop();
    }
    Status_ = failure;
    Q_EMIT Changed();
    Q_EMIT Failed(failure);
}
void RenderPreview::failGeneration(const QString& message)
{
    if (mIsProjectGraphEnabled == false || isDelegatingToProjectGraph() == true)
    {
        fail(message);
        return;
    }
    // The built-in view is a secondary view: the project graph shares this device and keeps its last
    // image, so stopping the device here would erase the graph's output as well.
    mHasPreparationFailed = true;
    mNeedsResourceRestart = false;
    const QString failure = AppendGpuFaultPass(message, Device_);
    Status_ = failure;
    Q_EMIT Changed();
    Q_EMIT BuiltInViewFailed(failure);
}
void RenderPreview::clearBuiltInViewFailure() noexcept
{
    if (mHasPreparationFailed == true && mIsProjectGraphEnabled == true && OwnsDevice_ == true &&
        isDelegatingToProjectGraph() == true)
    {
        restartResources();
    }
}
bool RenderPreview::prepare()
{
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
    const uint64 bakePublication = mResources->GetBakePublication();
    const QString previousBakeStatus = mResources->DescribeBake();
    // Tick services the replacement generation before this call. A reused generation has
    // matching lighting inputs, even when a camera edit changed the extraction identity.
    const bool hasChangedProbeGrid = mResources->SetProbeGrid(Scene_.ProbeGrid);
    mResources->SetSurfaceBake(mSurfaceBake.GetReady(), mSurfaceBake.GetFailure());
    const PreviewPreparationStatus status = mResources->Prepare(Surface_, mPreparationFailure);
    if (status == PreviewPreparationStatus::Failed)
    {
        return false;
    }
    if (status == PreviewPreparationStatus::Pending)
    {
        return true;
    }
    ViewDirty_ =
        ViewDirty_ == true || bakePublication != mResources->GetBakePublication() || hasChangedProbeGrid == true;
    FreshReport_ = FreshReport_ == true || previousBakeStatus != mResources->DescribeBake();
    if (Width_ == 0 || Height_ == 0 || mHasViewport == false)
    {
        return true;
    }
    const rhi::RasterStatus viewportStatus = mResources->Viewport.Poll();
    if (viewportStatus == rhi::RasterStatus::Pending)
    {
        return true;
    }
    if (viewportStatus != rhi::RasterStatus::Ready)
    {
        mPreparationFailure = QStringLiteral("GPU viewport image preparation failed.");
        return false;
    }
    if (ViewDirty_ == true)
    {
        const rhi::RasterStatus posed = mResources->PoseObjects(mSequencePreviewRevision,
                                                                mSequencePreview.Transforms,
                                                                mSequencePreview.HiddenObjects);
        if (posed == rhi::RasterStatus::Pending)
        {
            return true;
        }
        if (posed != rhi::RasterStatus::Ready)
        {
            mPreparationFailure = QStringLiteral("GPU upload of the sequence pose failed.");
            return false;
        }
        rr::ViewDescription description;
        if (DescribeView(Width_, Height_, description, mPreparationFailure) == false)
        {
            return false;
        }
        if (mShading == PreviewShading::Depth)
        {
            const gameplay::camera::CameraLens& lens = GetVisibleCameraSample().Lens;
            math::Aabb3 boundsWorld;
            const bool hasBounds = TryGetSceneBounds(boundsWorld);
            description.DebugDepthRange = ComputeDebugDepthRange(description,
                                                                 lens.NearPlane,
                                                                 lens.FarPlane,
                                                                 hasBounds == true ? &boundsWorld : nullptr);
        }
        const rhi::RasterStatus updated = mResources->UpdateView(description, Width_, Height_, Report_);
        if (updated == rhi::RasterStatus::NotReady)
        {
            // An earlier view is still uploading. The view stays dirty, so a later tick shows the latest camera.
            return true;
        }
        if (Accepted(updated) == false)
        {
            return false;
        }
        Description_ = foundation::Move(description);
        mPreparedFrameIdentity =
        {
            .ValidationRequest = mActiveValidationRequest,
            .WorldRevision = mWorldRevision,
            .DeviceSerial = mDeviceSerial,
            .SceneIdentity = Scene_.Identity,
        };
#    if defined(LUDUS_EDITOR_BROWSER_PREVIEW)
        mBrowserPreparedSceneIdentity = Scene_.Identity;
#    elif defined(LUDUS_EDITOR_NATIVE_PREVIEW)
        const WorldSurfaceBake* bakeOrNull = mResources->GetPublishedBakeOrNull();
        mPreparedWorldLighting =
        {
            .WorldRevision = mWorldRevision,
            .CameraRevision = mCameraRevision,
            .BakeKey = bakeOrNull != nullptr ? bakeOrNull->LightingKey : QByteArray{},
            .BakeMode = bakeOrNull != nullptr ? bakeOrNull->Mode : WorldSurfaceBakeMode{},
            .ProbeReceiverDraws = mResources->GetPublishedProbeReceiverDraws(),
            .HasProbeLightingOutput = IsPreviewRasterComparison(mShading),
            .SequenceRevision = mSequencePreviewRevision,
        };
#    endif
        ViewDirty_ = false;
        FreshReport_ = true;
        mHasPreparedView = true;
    }
    return Accepted(mResources->Viewport.Poll());
#else
    return false;
#endif
}
void RenderPreview::UseProjectGraph() noexcept
{
    mIsProjectGraphEnabled = true;
}
void RenderPreview::SetProjectGraphProblem(const QString& problem)
{
    if (mIsProjectGraphEnabled == false || mProjectGraphProblem == problem)
    {
        return;
    }
    mProjectGraphProblem = problem;
    if (problem.isEmpty() == false)
    {
        Status_ = problem;
        Q_EMIT Changed();
        if (Running() == true)
        {
            Q_EMIT Failed(problem);
        }
    }
}
void RenderPreview::publishWalkGeometryForFrame() noexcept
{
    if (mHasPendingWalkGeometry == true && HasCurrentSceneFrame() == true &&
        mCompletedFrameIdentity.DeviceSerial == mDeviceSerial)
    {
        mFirstPersonCollision.PublishStaticGeometry();
        mHasPendingWalkGeometry = false;
    }
}

void RenderPreview::NotifyProjectFrame(const PreviewFrameIdentity& frame)
{
    if (isDelegatingToProjectGraph() == true && OwnsDevice_ == true)
    {
        // Reject delayed frames from an earlier device, scene revision or validation request.
        if (frame.DeviceSerial != mDeviceSerial || frame.WorldRevision != mWorldRevision ||
            frame.SceneIdentity != Scene_.Identity ||
            (mActiveValidationRequest != 0 && frame.ValidationRequest != mActiveValidationRequest))
        {
            return;
        }
        mCompletedFrameIdentity = frame;
        mHasFrame = true;
        ++Frames_;
        Status_ = QStringLiteral("World viewport updated.");
        const uint64 presentedFrame = Frames_;
        publishWalkGeometryForFrame();
        Q_EMIT FrameReady();
        if (OwnsDevice_ == true && Frames_ == presentedFrame)
        {
            Q_EMIT Changed();
        }
    }
}
#if defined(LUDUS_EDITOR_BROWSER_PREVIEW)
const BrowserRenderGraph* RenderPreview::GetBrowserGraphOrNull() const noexcept
{
    return mBrowserGraph.Get();
}
#endif
void RenderPreview::Tick()
{
    LUDUS_PROFILE_SCOPE(EditorViewportTick);
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
    if (OwnsDevice_ == false)
    {
        return;
    }
#    if !defined(LUDUS_EDITOR_BROWSER_PREVIEW)
    if (IsPreviewRasterComparison(mShading) == true || mIsProjectGraphEnabled == true)
    {
        mSurfaceBake.Poll(Scene_, mWorldRevision);
        notifyProbeBakeChanged();
    }
#    endif
    // A failed built-in view leaves the device to the project graph, which still retires its resources.
    if ((isDelegatingToProjectGraph() == true || (mHasPreparationFailed == true && mIsProjectGraphEnabled == true)) &&
        HasOpenViewportSubmission() == false)
    {
        static_cast<void>(rhi::PollLifetime(Device_));
        return;
    }
    if (mHasPreparationFailed == true)
    {
        return;
    }
    QElapsedTimer frameTimer;
    frameTimer.start();
    rhi::DeviceInfo device;
    const rhi::DeviceStatus ready = rhi::GetDeviceInfo(Device_, device);
    if (ready == rhi::DeviceStatus::Pending)
    {
        return;
    }
    if (ready == rhi::DeviceStatus::Ready && mResources.Get() != nullptr && mResources->ShadowFrame.IsOpen() == true)
    {
        // The shadow producer owns the open frame: retry its close before any other device work.
        if (mResources->RetryShadowFrame() == PreviewPreparationStatus::Failed)
        {
            fail(QStringLiteral("Shadow submission failed; previous frame retained."));
        }
        return;
    }
    if (ready == rhi::DeviceStatus::Ready && mResources.Get() != nullptr && mResources->Viewport.HasOpenFrame() == true)
    {
        // The viewport owns the open frame: retry its close before lifetime service or new setup work.
        mProducer = {};
        const rhi::RasterStatus retried = mResources->Viewport.Render(Surface_, mProducer);
        if (mResources->Viewport.HasOpenFrame() == true)
        {
            return;
        }
        if (retried == rhi::RasterStatus::CapacityExceeded)
        {
            // The refusal that left the frame open also refused its draws, so the closed frame published
            // nothing. Keep the last image and draw the view again on the next tick.
            mFramePump.SetProducerPending(false);
            mFramePump.Wake();
            return;
        }
        if (retried != rhi::RasterStatus::Ready)
        {
            fail(QStringLiteral("GPU viewport submission failed. World edits are preserved."));
            return;
        }
        NotifyGpuProfileSubmission();
        mIsAwaitingProducer = true;
        mFramePump.SetProducerPending(true);
        return;
    }
    if (ready == rhi::DeviceStatus::Ready && device.FrameOpen == true)
    {
        // Another producer on this device owns the open frame and retries it.
        return;
    }
#    if defined(LUDUS_EDITOR_BROWSER_PREVIEW)
    if (ready != rhi::DeviceStatus::Ready && mHasBrowserDeviceStarted == false)
    {
        // A startup failure is the viewport's to retry or report; failures after Ready are not concealed.
        mBrowserStartupFailure = DescribeBrowserStartupFailure(device.Startup, mBrowserApi);
        const BrowserViewportApi api = mBrowserApi;
        const QString reason = mBrowserStartupFailure;
        Stop();
        // As after a synchronous failure, the start stays pending until the viewport admits another API
        // or calls ReportBrowserUnavailable. Operations that wait for a first frame check Running() after
        // Stopped; the retry must not read to them as a stopped viewport.
        mIsStarting = true;
        Q_EMIT BrowserApiFailed(api, reason);
        return;
    }
    if (ready == rhi::DeviceStatus::Ready && mHasBrowserDeviceStarted == false)
    {
        mHasBrowserDeviceStarted = true;
        mStatistics.Api = mBrowserApiNote;
    }
#    endif
    if (ready != rhi::DeviceStatus::Ready || rhi::PollLifetime(Device_) != rhi::RasterStatus::Ready)
    {
        fail(QStringLiteral("GPU device is unavailable. World edits are preserved."));
        return;
    }
    if (mIsAwaitingProducer == true)
    {
        const rhi::RasterStatus completion = rhi::GetStatus(Device_, mProducer);
        if (completion == rhi::RasterStatus::Pending)
        {
            return;
        }
        if (completion != rhi::RasterStatus::Ready)
        {
            fail(QStringLiteral("GPU viewport submission failed. World edits are preserved."));
            return;
        }
        if (mHasPendingFrame == true)
        {
            static_cast<void>(mResources->Viewport.Release(mPendingFrame));
            mHasPendingFrame = false;
        }
        if (mResources->Viewport.Acquire(mPendingFrame, mPendingImage) != rhi::RasterStatus::Ready)
        {
            fail(QStringLiteral("GPU viewport image is unavailable. World edits are preserved."));
            return;
        }
        mCompletedFrameIdentity = mSubmittedFrameIdentity;
#    if defined(LUDUS_EDITOR_BROWSER_PREVIEW)
        mBrowserCompletedSceneIdentity = mBrowserSubmittedSceneIdentity;
#    elif defined(LUDUS_EDITOR_NATIVE_PREVIEW)
        mPendingWorldLighting = mSubmittedWorldLighting;
#    endif
        mHasPendingFrame = true;
        mHasFrame = true;
        mIsAwaitingProducer = false;
        mFramePump.SetProducerPending(false);
        ++Frames_;
        const uint64 ownerFrame = Frames_;
        const bool hasNewShaders = mResources->Shaders.GetRevision() != mPresentedShaders.GetRevision();
        if (hasNewShaders == true)
        {
            mPresentedShaders = mResources->Shaders;
        }
        publishWalkGeometryForFrame();
        Q_EMIT FrameReady();
        // A receiver can stop/replace the preview at this transaction boundary.
        if (OwnsDevice_ == false || Frames_ != ownerFrame)
        {
            return;
        }
        if (hasNewShaders == true)
        {
            Q_EMIT ShadersApplied(mPresentedShaders.GetRevision());
            if (OwnsDevice_ == false || Frames_ != ownerFrame)
            {
                return;
            }
        }
        if (mNeedsResourceRestart == true || ViewDirty_ == true)
        {
            // A pending replacement scene waited for this producer to finish; restart promptly.
            mFramePump.Wake();
        }
        // Completion polling only publishes this image. The consumer returns an old
        // image to wake the next submission; an absent consumer stays on fallback cadence.
        return;
    }
    if (HasActiveGpuCapture() == true)
    {
        return;
    }
#    if defined(LUDUS_EDITOR_BROWSER_PREVIEW)
    if (mBrowserGraph.Get() == nullptr &&
        (Scene_.BrowserGraphChoices.isEmpty() == false || Scene_.BrowserGraphProblem.isEmpty() == false))
    {
        mBrowserGraph.Reset(new (std::nothrow) BrowserRenderGraph(Device_, Surface_));
    }
    if (mBrowserGraph.Get() != nullptr)
    {
        const uint64 previousImage = mBrowserGraph->GetImageSerial();
        if (mBrowserGraph->Tick(*this,
                                QSize(static_cast<int32>(RequestedWidth_), static_cast<int32>(RequestedHeight_))) ==
            true)
        {
            if (mBrowserGraph->GetImageSerial() != previousImage)
            {
                mBrowserCompletedSceneIdentity = mBrowserGraph->GetImageWorld();
                mCompletedFrameIdentity =
                {
                    .ValidationRequest = mBrowserGraph->GetImageValidationRequest(),
                    .WorldRevision = mBrowserGraph->GetImageWorldRevision(),
                    .DeviceSerial = mDeviceSerial,
                    .SceneIdentity = mBrowserCompletedSceneIdentity,
                };
                mHasFrame = true;
                ++Frames_;
                publishWalkGeometryForFrame();
                Q_EMIT FrameReady();
            }
            return;
        }
    }
#    endif
#    if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (ShouldRenderPresentation() == false)
    {
        return;
    }
#    endif
#    if defined(LUDUS_EDITOR_BROWSER_PREVIEW)
    if (rhi::SetFrameTarget(Device_, Surface_, { .Width = RequestedWidth_, .Height = RequestedHeight_ }) !=
        rhi::DeviceStatus::Ready)
    {
        fail(QStringLiteral("GPU viewport resize failed. World edits are preserved."));
        return;
    }
#    endif
    if (mNeedsResourceRestart == true && beginResourceRestart() == false)
    {
        return;
    }
    if (mResources->IsPrepared() == true &&
        (mHasViewport == false || mIsViewportStale == true || Width_ != RequestedWidth_ || Height_ != RequestedHeight_))
    {
        if (mHasViewport == true)
        {
            resetFrames();
        }
        Width_ = RequestedWidth_;
        Height_ = RequestedHeight_;
        const rhi::RasterStatus created = mResources->Viewport.Initialize(
            mResources->Renderer,
            Device_,
            Width_,
            Height_,
            1,
            usesLitMaterials() == true && mIsInspectingRayPaths == false ? rr::ViewportColorMode::PreferHdr
                                                                         : rr::ViewportColorMode::Linear8,
#    if defined(LUDUS_EDITOR_BROWSER_PREVIEW)
            true,
#    else
            false,
#    endif
            mShading == PreviewShading::Albedo ? mResources->Source.DisplayCurve : VIEWPORT_TONE_CURVE,
            // Solid and Albedo show the backdrop; Lit keeps the scene's own background.
            usesLitMaterials() == false,
            // Sprites show whole source texels, as in the game; the edge filter would blend them.
            mResources->ShouldDrawSprites() == true ? rr::SpatialAntialiasing::Off : mAntialiasing);
        mIsViewportStale = false;
        if (Accepted(created) == false)
        {
            failGeneration(QStringLiteral("GPU viewport allocation failed. World edits are preserved."));
            return;
        }
        mHasViewport = true;
        ViewDirty_ = true;
    }
    if (prepare() == false)
    {
        // A replacement shader set that cannot build pipelines falls back to the presented set.
        if (rejectShaders() == true)
        {
            return;
        }
        // Keep a stage's specific reason; the generic text covers unexplained failures.
        failGeneration(
            mPreparationFailure.isEmpty() == false
                ? mPreparationFailure + QStringLiteral(" World edits are preserved.")
                : QStringLiteral("GPU renderer stopped or exceeded its supported profile. World edits are preserved."));
        return;
    }
    if (mHasPreparedView == false || mHasViewport == false)
    {
        return;
    }
    const rhi::RasterStatus configured = mResources->Viewport.Poll();
    if (configured == rhi::RasterStatus::Pending)
    {
        return;
    }
    if (configured != rhi::RasterStatus::Ready)
    {
        failGeneration(QStringLiteral("GPU viewport setup failed. World edits are preserved."));
        return;
    }
#    if defined(LUDUS_EDITOR_BROWSER_PREVIEW)
    if (ShouldRenderPresentation() == false && Frames_ != 0)
    {
        return;
    }
    // Shadow preparation may have recorded an offscreen-only frame in this tick.
    if (rhi::SetFrameTarget(Device_, Surface_, { .Width = RequestedWidth_, .Height = RequestedHeight_ }) !=
        rhi::DeviceStatus::Ready)
    {
        fail(QStringLiteral("GPU viewport target restoration failed. World edits are preserved."));
        return;
    }
#    endif
    serviceRayPathOverlay();
    // Arm immediately before the viewport frame so the probe encloses it, not a shadow submission.
    PrepareGpuProfileFrame();
    mProducer = {};
    mSubmittedFrameIdentity = mPreparedFrameIdentity;
#    if defined(LUDUS_EDITOR_BROWSER_PREVIEW)
    mBrowserSubmittedSceneIdentity = mBrowserPreparedSceneIdentity;
#    elif defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    mSubmittedWorldLighting = mPreparedWorldLighting;
    mSubmittedWorldLighting.SubmittedTicks = time::NowTicks();
#    endif
    const rhi::RasterStatus rendered = mResources->Viewport.Render(Surface_, mProducer);
    if (mResources->Viewport.HasOpenFrame() == true)
    {
        // A refused submission reports its own status, such as CapacityExceeded. The next tick retries the close.
        mFramePump.SetProducerPending(true);
        return;
    }
    if (rendered == rhi::RasterStatus::NotReady || rendered == rhi::RasterStatus::Pending)
    {
        mFramePump.SetProducerPending(false);
        if (rendered == rhi::RasterStatus::NotReady && mHasPendingFrame == true && HasCurrentSceneFrame() == false)
        {
            // Both images are leased, this one by a frame of an earlier scene that no viewport took, as while
            // one holds its shown image. Return it, or the current scene never gets an image to draw into.
            static_cast<void>(mResources->Viewport.Release(mPendingFrame));
            mHasPendingFrame = false;
            mFramePump.Wake();
        }
        return;
    }
    if (rendered != rhi::RasterStatus::Ready)
    {
        fail(QStringLiteral("GPU viewport draw failed (%1). World edits are preserved.")
                 .arg(static_cast<uint32>(rendered)));
        return;
    }
    NotifyGpuProfileSubmission();
    mIsAwaitingProducer = true;
    mFramePump.SetProducerPending(true);
    recordFrameStatistics(frameTimer);
    if (FreshReport_ == true || Frames_ % 60 == 0)
    {
        FreshReport_ = false;
        Status_ =
            QStringLiteral("GPU raster viewport · %1×%2 · visible %3 · draws %4%5")
                .arg(Width_)
                .arg(Height_)
                .arg(Report_.Visible)
                .arg(Report_.Draws)
                .arg((IsPreviewDebugShading(mShading) == true || mShading == PreviewShading::ClearCoatTrial)
                         ? GetPreviewShadingStatus(mShading)
                     : Scene_.Lit == true
                         ? (mShading == PreviewShading::Lit
                                ? QStringLiteral(" · Lit: %1 lights / %2 planar area proxies / %3 shadow faces · %4")
                                      .arg(mResources->Lighting.Lights.Count)
                                      .arg(mResources->Lighting.AreaCount)
                                      .arg(mResources->Lighting.ShadowCount)
                                      .arg(mResources->DescribeBake())
                                : (mShading == PreviewShading::Solid ? GetPreviewShadingStatus(PreviewShading::Solid)
                                                                     : GetPreviewShadingStatus(PreviewShading::Albedo)))
                         : (mShading == PreviewShading::Solid ? GetPreviewShadingStatus(PreviewShading::Solid)
                                                              : GetPreviewShadingStatus(PreviewShading::Albedo)));
        Q_EMIT Changed();
    }
#endif
}
} // namespace ludus::editor
