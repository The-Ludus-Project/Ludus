#pragma once

#include "player_scene.h"

namespace ludus::first_person
{
inline constexpr foundation::uint32 MARKER_SIDE_PIXELS = 24;
inline constexpr foundation::uint32 MARKER_INSET_PIXELS = 48;
inline constexpr foundation::uint32 MIN_TRIAL_EXTENT = 2 * (MARKER_INSET_PIXELS + MARKER_SIDE_PIXELS);
class PlayerRenderer final
{
public:
    // Trial only. Both colors are prepared before the first frame, then drawn in the same surface pass sequence.
    [[nodiscard]] bool PrepareResponseMarker(bool isLower) noexcept;
    void LightResponseMarker() noexcept;
    [[nodiscard]] bool Open(graphics::rhi::DeviceHandle device) noexcept;
    [[nodiscard]] bool Resize(foundation::uint32 width, foundation::uint32 height) noexcept;
    /// Publish the scene and view to the Raster graph and wait for it. Ready once drawable; CapacityExceeded when the
    /// World does not fit the device's admission budgets (MakePlayerDeviceDescription); another status otherwise.
    [[nodiscard]] graphics::rhi::RasterStatus Update(const PlayerScene& scene,
                                                     const graphics::renderer::ViewDescription& view,
                                                     foundation::uint64 geometryRevision,
                                                     bool hasChangedLights = false,
                                                     bool hasChangedInstances = false) noexcept;
    [[nodiscard]] graphics::rhi::RasterStatus Present(graphics::rhi::SurfaceHandle surface) noexcept;

    [[nodiscard]] bool
    ReadFixturePixel(foundation::uint32 x, foundation::uint32 y, foundation::uint32& outRgb) noexcept;
    [[nodiscard]] graphics::renderer::RenderGraphReport GetReport() const noexcept;
    [[nodiscard]] graphics::renderer::SkyVisibilityReport GetSkyVisibility() const noexcept;

private:
    [[nodiscard]] bool preparePresentation() noexcept;
    graphics::rhi::DeviceHandle mDevice;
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
    foundation::uint32 mWidth = 0;
    foundation::uint32 mHeight = 0;
    bool mShouldPreparePresentation = false;
    bool mHasPresentation = false;
};
} // namespace ludus::first_person
