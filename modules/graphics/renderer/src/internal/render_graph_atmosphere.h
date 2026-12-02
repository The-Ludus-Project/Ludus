#pragma once

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/atmosphere.hpp>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/raster.h>

#include <span>

namespace ludus::graphics::renderer
{
struct ViewDescription;
namespace internal
{
[[nodiscard]] bool TryGetAtmosphereObserver(const AtmosphereDescription& atmosphere,
                                            foundation::math::Vector3 eyeWorld,
                                            foundation::float64& outAltitudeMetres,
                                            foundation::math::Vector3& outUpWorld) noexcept;

/// Rows of CloudLayerParameters (renderer_cloud_layer.slang), shared by the sky and deferred resolve uniforms. All
/// zero omits the layer.
struct CloudLayerUniform final
{
    foundation::math::Vector4 AxisXWorld{};
    foundation::math::Vector4 UpWorld{};
    foundation::math::Vector4 AxisZWorld{};
    foundation::math::Vector4 CameraLocal{};
    foundation::math::Vector4 Medium{};
    foundation::math::Vector4 Phase{};
    /// CloudLayerTestField: unit split normal in the layer frame and the plane's offset in metres.
    foundation::math::Vector4 TestSplit{};
    /// Per region: source radiance in xyz and extinction (density applied) per metre in w.
    foundation::StaticArray<foundation::math::Vector4, CloudLayerTestField::REGION_COUNT> TestRegions{};
    /// CloudLayerWeather: coverage threshold, type and the map's offset in lattice cells, reduced modulo the period.
    foundation::math::Vector4 Weather{};
    /// Step count and flags for smooth density, empty-space skipping and single scattering.
    foundation::math::Vector4 Validation{};
    /// Constant incident sky radiance and the weight of the atmosphere sky table.
    foundation::math::Vector4 IncidentSky{};
};

/// Validate an Atmosphere's cloud layer (CloudLayerDescription) and pack it for one camera. A disabled layer, an
/// orthographic camera, or an eye below the ground or above the shell writes the all-zero uniform, which omits the
/// layer. The camera's position enters in binary64 relative to the surface anchor.
/// @return False for invalid cloud fields or anchor, preserving outUniform; the caller rejects the description.
[[nodiscard]] bool TryPackCloudLayer(const AtmosphereDescription& atmosphere,
                                     const ViewDescription& camera,
                                     CloudLayerUniform& outUniform) noexcept;

// Mirrors AuroraLayerParameters in the sky and deferred resolve shaders.
struct AuroraLayerUniform final
{
    foundation::math::Vector4 AxisXWorld{};
    foundation::math::Vector4 AxisZWorld{};
};

/// Validate the emission, frame and time. Write zero for disabled or unsupported views.
[[nodiscard]] bool TryPackAuroraLayer(const AtmosphereDescription& atmosphere,
                                      bool isOrthographic,
                                      bool isOrbital,
                                      AuroraLayerUniform& outUniform) noexcept;

struct AtmosphereLightingResources final
{
    rhi::BindingLayoutHandle Layout{};
    rhi::RasterPipelineHandle Pipeline{};
    std::span<const rhi::RasterBinding> Bindings;
    /// The reduced-resolution sky lighting pass the resolve reads at LUDUS_ATMOSPHERE_DEFERRED_SKY_VISIBILITY_SLOT
    /// (renderer_atmosphere_sky_visibility): its layout, its RGBA16F pipeline without depth, and its bindings, which
    /// are the resolve's slots without that one.
    rhi::BindingLayoutHandle SkyVisibilityLayout{};
    rhi::RasterPipelineHandle SkyVisibilityPipeline{};
    foundation::BorrowedView<const rhi::RasterBinding> SkyVisibilityBindings;
    rhi::TextureViewHandle Transmittance{};
    rhi::TextureViewHandle Multiple{};
    rhi::TextureViewHandle Sky{};
};

struct AtmosphereSkyTable;
struct AtmosphereViewUniform;
class RenderGraphAtmosphereView;

/// Atmosphere table and display programs a test draws in place of the built-in renderer_atmosphere_transmittance,
/// renderer_atmosphere_multiple, renderer_atmosphere_sky and renderer_atmosphere_display recipes, such as their
/// retained Slang original (LUSL L5d wave 2). The reduced-resolution sky lighting pass has no Slang original and always
/// draws the built-in renderer_atmosphere_sky_visibility recipe.
struct AtmosphereTableShaders final
{
    rhi::RasterShaderDescription Vertex{};        ///< Fullscreen vertex stage shared by every table and the display.
    rhi::RasterShaderDescription Transmittance{}; ///< Transmittance table fragment.
    rhi::RasterShaderDescription Multiple{};      ///< Multiple-scattering table fragment.
    rhi::RasterShaderDescription Sky{};           ///< Sky-view table fragment.
    rhi::RasterShaderDescription Display{};       ///< Background display fragment.
    rhi::RasterShaderDescription Surface{};       ///< Deferred resolve fragment of Atmosphere-lit surfaces.
    /// Cloud shadow map fragment. An empty description keeps the built-in renderer_atmosphere_cloud_shadow recipe.
    rhi::RasterShaderDescription CloudShadow{};
};
/// Test builds only (LUDUS_RENDERER_TEST_READBACK): atmosphere programs prepared after this call draw with
/// shadersOrNull's programs instead of the built-in recipes; nullptr restores the recipes. The programs must keep the
/// recipes' binding slots (renderer_atmosphere_display_slots.h). The descriptions are copied; the artifacts they
/// borrow must outlive the programs. Owner thread only, between graph preparations. Without offline shader tools
/// (LUDUS_RENDERER_ATMOSPHERE_SHADERS undefined) the renderer has no atmosphere programs and the call does nothing.
void SetAtmosphereTableShadersForTesting(const AtmosphereTableShaders* shadersOrNull) noexcept;

class RenderGraphAtmosphereProgram final
{
public:
    RenderGraphAtmosphereProgram() noexcept = default;
    ~RenderGraphAtmosphereProgram() noexcept;
    RenderGraphAtmosphereProgram(const RenderGraphAtmosphereProgram&) = delete;
    RenderGraphAtmosphereProgram& operator=(const RenderGraphAtmosphereProgram&) = delete;

    [[nodiscard]] rhi::RasterStatus Prepare(rhi::DeviceHandle device) noexcept;

private:
    friend class RenderGraphAtmosphereView;
    enum class Stage : foundation::uint8
    {
        Transmittance,
        Multiple,
        Sky,
        Display,
        Surface,
        SkyVisibility,
        CloudShadow,
        Count,
    };
    enum class Phase : foundation::uint8
    {
        Empty,
        Dependencies,
        Pipelines,
        Ready,
        Failed,
    };
    struct PassResources final
    {
        rhi::RasterShaderHandle Shader{};
        rhi::BindingLayoutHandle Layout{};
        rhi::RasterPipelineHandle Pipeline{};
        std::span<const rhi::RasterBinding> Bindings;
    };
    [[nodiscard]] rhi::RasterStatus pollDependencies() noexcept;
    [[nodiscard]] rhi::RasterStatus draw(Stage stage,
                                         rhi::BindingSetHandle bindings,
                                         const rhi::RasterVertexSlice& vertices,
                                         rhi::BufferHandle indices) const noexcept;
    [[nodiscard]] rhi::RasterStatus acquireSky(const AtmosphereViewUniform& uniform,
                                               AtmosphereSkyTable*& outTableOrNull) noexcept;
    void releaseSky(AtmosphereSkyTable& inoutTable) noexcept;

    foundation::StaticArray<PassResources, static_cast<foundation::usize>(Stage::Count)> mPasses{};
    rhi::DeviceHandle mDevice{};
    rhi::RasterShaderHandle mVertex{};
    /// The transmittance table in its first LUDUS_ATMOSPHERE_TRANSMITTANCE_HEIGHT rows, drawn once, then the cloud
    /// shadow map (LUDUS_CLOUD_SHADOW_MAP_SIZE square from LUDUS_CLOUD_SHADOW_MAP_ROW), which each view with a cloud
    /// layer draws again before its resolve. Every pass that reads the table can read the map without another binding.
    rhi::TextureHandle mTransmittance{};
    rhi::TextureViewHandle mTransmittanceView{};
    rhi::BindingSetHandle mTransmittanceBindings{};
    rhi::TextureHandle mMultiple{};
    rhi::TextureViewHandle mMultipleView{};
    rhi::BindingSetHandle mMultipleBindings{};
    AtmosphereSkyTable* mSkyTablesOrNull = nullptr;
    Phase mPhase = Phase::Empty;
    rhi::RasterStatus mStatus = rhi::RasterStatus::NotReady;
};

// Tied to a prepared deferred view. The program owns the fixed Earth transmittance
// table and shares sky tables between live views of the same altitude and solar zenith.
class RenderGraphAtmosphereView final
{
public:
    RenderGraphAtmosphereView() noexcept = default;
    ~RenderGraphAtmosphereView() noexcept;
    RenderGraphAtmosphereView(const RenderGraphAtmosphereView&) = delete;
    RenderGraphAtmosphereView& operator=(const RenderGraphAtmosphereView&) = delete;

    [[nodiscard]] rhi::RasterStatus Prepare(RenderGraphAtmosphereProgram& inoutProgram,
                                            rhi::DeviceHandle device,
                                            const ViewDescription& camera,
                                            foundation::uint32 width,
                                            foundation::uint32 height,
                                            foundation::float32 exposure,
                                            foundation::uint32 curve) noexcept;
    [[nodiscard]] bool TryGetLightingResources(AtmosphereLightingResources& outResources) const noexcept;
    [[nodiscard]] rhi::RasterStatus RecordTables(const rhi::RasterVertexSlice& vertices,
                                                 rhi::BufferHandle indices) const noexcept;
    [[nodiscard]] rhi::RasterStatus RecordSky(const rhi::RasterVertexSlice& vertices,
                                              rhi::BufferHandle indices) const noexcept;

private:
    RenderGraphAtmosphereProgram* mProgramOrNull = nullptr;
    AtmosphereSkyTable* mSkyOrNull = nullptr;
    rhi::BufferHandle mUniform{};
    rhi::BindingSetHandle mSkyBindings{};
    rhi::BindingSetHandle mDisplayBindings{};
    rhi::BindingSetHandle mCloudShadowBindings{};
    bool mIsOrbital = false;
    bool mHasCloudLayer = false;
    bool mHasCloudShadowBindings = false;
    bool mHasUniform = false;
    bool mHasSkyBindings = false;
    bool mHasDisplayBindings = false;
};
} // namespace internal
} // namespace ludus::graphics::renderer
