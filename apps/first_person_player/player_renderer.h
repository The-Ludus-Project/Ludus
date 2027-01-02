#pragma once

#include "player_scene.h"
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/graphics/renderer/overlays.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>

#include <string_view>

namespace ludus::first_person
{
inline constexpr foundation::uint32 MARKER_SIDE_PIXELS = 24;
inline constexpr foundation::uint32 MARKER_INSET_PIXELS = 48;
inline constexpr foundation::uint32 MIN_TRIAL_EXTENT = 2 * (MARKER_INSET_PIXELS + MARKER_SIDE_PIXELS);
/// Whether the player can draw a cooked project graph: its CPU vertex, instance, scene-input and per-draw uniform
/// interface must equal Engine Raster's, which the player's scene extraction fills. A graph that declares its own
/// per-draw values or another scene interface needs a player that supplies them.
[[nodiscard]] bool IsPlayerGraphInterface(const graphics::renderer::RenderGraphPackage& package) noexcept;
class PlayerRenderer final
{
public:
    // Trial only. Both colors are prepared before the first frame, then drawn in the same surface pass sequence.
    [[nodiscard]] bool PrepareResponseMarker(bool isLower) noexcept;
    void LightResponseMarker() noexcept;
    /// Replay the first drawable view and save GPU samples and its sRGB export in an empty directory.
    /// After timing, verify that removing a terrain surface atlas preserves the presented frame.
    [[nodiscard]] bool MeasureRaster(graphics::rhi::SurfaceHandle surface,
                                     std::string_view directory,
                                     const PlayerScene& scene,
                                     const graphics::renderer::ViewDescription& view) noexcept;
    [[nodiscard]] bool Open(graphics::rhi::DeviceHandle device) noexcept;
    /// Draw a cooked project graph instead of Engine Raster. Call before the first Resize. Takes the package even on
    /// failure; false when it is empty or IsPlayerGraphInterface rejects it, and the renderer keeps Engine Raster.
    [[nodiscard]] bool
    UseCookedGraph(foundation::core::UniquePtr<graphics::renderer::RenderGraphPackage> package) noexcept;
    /// Whether a cooked project graph replaces Engine Raster.
    [[nodiscard]] bool HasCookedGraph() const noexcept;
    [[nodiscard]] bool Resize(foundation::uint32 width, foundation::uint32 height) noexcept;
    /// Publish the scene and view to the Raster graph and wait for it. Ready once drawable; CapacityExceeded when the
    /// World does not fit the device's admission budgets (MakePlayerDeviceDescription); another status otherwise.
    [[nodiscard]] graphics::rhi::RasterStatus Update(const PlayerScene& scene,
                                                     const graphics::renderer::ViewDescription& view,
                                                     foundation::uint64 geometryRevision,
                                                     bool hasChangedLights = false,
                                                     bool hasChangedInstances = false) noexcept;
    /// Blend black at the supplied [0, 1] opacity after display composition. Zero skips overlay setup.
    /// NotReady means acquisition was skipped and the caller must retain the current sample.
    [[nodiscard]] graphics::rhi::RasterStatus Present(graphics::rhi::SurfaceHandle surface,
                                                      foundation::float32 fadeOpacity = 0) noexcept;

    [[nodiscard]] bool
    ReadFixturePixel(foundation::uint32 x, foundation::uint32 y, foundation::uint32& outRgb) noexcept;
    /// Replace a pass's exposure or sample limit from the next Update on (RenderGraph::SetPassInputs).
    [[nodiscard]] graphics::rhi::RasterStatus
    SetPassInputs(foundation::uint32 pass, const graphics::renderer::RenderGraphPassInputs& inputs) noexcept;
    /// Accepted Updates. Each one starts a new accumulation epoch.
    [[nodiscard]] foundation::uint32 GetUpdateCount() const noexcept;
    /// The World's graph, for reading completed results between frames.
    [[nodiscard]] const graphics::renderer::RenderGraph& GetGraph() const noexcept;
    [[nodiscard]] graphics::rhi::DeviceHandle GetDevice() const noexcept;
    [[nodiscard]] graphics::renderer::RenderGraphReport GetReport() const noexcept;
    [[nodiscard]] graphics::renderer::SkyVisibilityReport GetSkyVisibility() const noexcept;

    /// Trial only. Wait for the presented frame and copy its sRGB pixels as tightly packed RGBA8 rows.
    [[nodiscard]] bool ReadTrialFrame(foundation::Array<foundation::uint8>& outPixels) noexcept;

private:
    [[nodiscard]] bool preparePresentation() noexcept;
    [[nodiscard]] bool prepareFade(foundation::float32 opacity,
                                   graphics::renderer::PreparedOverlay& outOverlay) noexcept;
    graphics::renderer::OverlayRenderer mFade;
    graphics::renderer::OverlayList mFadeList;
    bool mHasFade = false;
    graphics::rhi::DeviceHandle mDevice;
    // Owns the plan and stages mGraph borrows, so it is declared first and destroyed after mGraph.
    foundation::core::UniquePtr<graphics::renderer::RenderGraphPackage> mCookedGraphOrNull;
    graphics::renderer::RenderGraph mGraph;
    graphics::renderer::Renderer mCompositor;
    graphics::renderer::Presentation mPresentation;
    graphics::renderer::PreparedView mDarkMarker;
    graphics::renderer::PreparedView mLightMarker;
    bool mHasMarker = false;
    bool mIsLower = false;
    bool mIsLit = false;
    foundation::uint32 mColorResource = 0;
    foundation::uint64 mViewRevision = 0;
    foundation::uint64 mLightRevision = 1;
    foundation::uint64 mInstanceRevision = 1;
    foundation::uint32 mUpdateCount = 0;
    foundation::uint32 mWidth = 0;
    foundation::uint32 mHeight = 0;
    bool mIsSrgbExport = true;
    bool mShouldPreparePresentation = false;
    bool mHasPresentation = false;
    bool mHasReportedMissingFog = false;
    bool mHasReportedMissingCloud = false;
};
} // namespace ludus::first_person
