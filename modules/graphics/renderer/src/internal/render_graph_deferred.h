#pragma once

#include "render_graph_antialiasing.h"
#include "render_graph_atmosphere.h"
#include "render_graph_clear_glass.h"
#include "render_graph_screen_space_gi.h"

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <ludus/content/render_graph_format/plan.h>
#include <ludus/graphics/renderer/deferred_layout.h>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/gpu_scope.h>

namespace ludus::graphics::renderer::internal
{
/// Whether an enabled profile can run the clustered deferred targets and lighting resolve.
/// @param rgba16Float Capabilities of rhi::RasterFormat::Rgba16Float on the same device.
[[nodiscard]] bool HasDeferredProfile(const rhi::DeviceProfile& profile,
                                      const rhi::FormatCapabilities& rgba16Float) noexcept;
/// Skin diffusion targets of one view: radiance without skin diffuse, skin diffuse and its horizontal blur.
inline constexpr foundation::uint32 DEFERRED_SKIN_TARGET_COUNT = 3;
/// Borrowed immutable resources from the graph's common scene-lighting material.
struct DeferredMaterialBindings final
{
    foundation::StaticArray<rhi::RasterBindingResource, CLUSTERED_AUTHORED_BINDING_COUNT> Resources{};
    bool HasMaterial = false;
    /// An opaque packet of the view draws skin with a nonzero scattering distance, so the view runs the skin
    /// diffusion passes.
    bool HasSkin = false;
    bool HasBakedIrradiance = false;
    bool HasClearGlass = false;
    foundation::math::Vector3 GlassReflectionRadiance{};
    /// Scattering distance in metres (xyz) of each skin profile slot, in slot order; free slots keep stale values,
    /// which no pixel references.
    foundation::StaticArray<foundation::math::Vector4, DEFERRED_MAX_SKIN_PROFILES> SkinProfiles{};
};
/// Skin diffusion programs a test draws in place of the built-in renderer_skin_blur and renderer_skin_composite
/// recipes, such as their retained Slang originals (LUSL L5d wave 2).
struct SkinDiffusionShaders final
{
    rhi::RasterShaderDescription Vertex{};             ///< Fullscreen vertex stage shared by every skin stage.
    rhi::RasterShaderDescription Blur{};               ///< Horizontal blur fragment.
    rhi::RasterShaderDescription Composite{};          ///< Vertical blur and composite fragment.
    rhi::RasterShaderDescription Lighting{};           ///< Skin resolve fragment, which separates the skin diffuse.
    rhi::RasterShaderDescription AtmosphereLighting{}; ///< The skin resolve of Atmosphere-lit views.
};
/// Test builds only (LUDUS_RENDERER_TEST_READBACK): deferred programs whose skin resources are created after this call
/// draw with shadersOrNull's programs instead of the built-in recipes; nullptr restores the recipes. The programs must
/// keep the recipes' binding slots (renderer_skin_composite_slots.h). The descriptions are copied; the artifacts they
/// borrow must outlive the programs. Owner thread only, between graph preparations. Without offline shader tools
/// (LUDUS_RENDERER_SKIN_SHADERS undefined) the renderer has no skin programs and the call does nothing.
void SetSkinDiffusionShadersForTesting(const SkinDiffusionShaders* shadersOrNull) noexcept;
/// Test builds only (LUDUS_RENDERER_TEST_READBACK): while shouldProbe is true, every Atmosphere-lit deferred view that
/// holds a shared lighting environment draws the environment validation probe after it
/// (renderer_atmosphere_environment_probe) into its program's RGBA8 probe target of
/// LUDUS_ATMOSPHERE_ENVIRONMENT_PROBE_ELEVATIONS * LUDUS_ATMOSPHERE_ENVIRONMENT_PROBE_AZIMUTHS by
/// LUDUS_ATMOSPHERE_ENVIRONMENT_PROBE_ROWS texels. Owner thread only.
void SetAtmosphereEnvironmentProbeForTesting(bool shouldProbe) noexcept;
/// Test builds only: the probe target the latest probe draw wrote, for rhi::RequestTextureReadback.
/// @return False before any probe draw.
[[nodiscard]] bool TryGetAtmosphereEnvironmentProbeForTesting(rhi::TextureHandle& outTexture) noexcept;
/// Graph-owned fullscreen geometry, shaders and immutable lighting/depth-copy pipelines.
class RenderGraphDeferredProgram final
{
public:
    RenderGraphDeferredProgram() noexcept = default;
    ~RenderGraphDeferredProgram() noexcept;
    RenderGraphDeferredProgram(const RenderGraphDeferredProgram&) = delete;
    RenderGraphDeferredProgram& operator=(const RenderGraphDeferredProgram&) = delete;
    [[nodiscard]] rhi::RasterStatus Initialize(rhi::DeviceHandle device,
                                               const rhi::RasterShaderDescription& vertex,
                                               const rhi::RasterShaderDescription& lighting,
                                               const rhi::RasterShaderDescription& depth,
                                               const rhi::RasterShaderDescription* surfaceOrNull) noexcept;
    [[nodiscard]] rhi::RasterStatus Poll() noexcept;
    /// Create the skin diffusion shaders, kernel and pipelines on first use, then poll them. Unsupported, and stays
    /// so, in builds without the renderer's built-in shaders; a view with skin then shades it as metallic/roughness.
    [[nodiscard]] rhi::RasterStatus PrepareSkin() noexcept;
    /// Resolve variants that draw a diagnostic lighting view: the ordinary one, the atmosphere-lit one, and the
    /// ordinary one into clear glass's floating-point background.
    enum class LightingViewStage : foundation::uint8
    {
        Surface,
        AtmosphereSurface,
        ClearGlass,
        Count,
    };
    /// Create one lighting-view resolve on first use, then poll it. The shipping resolves draw only the final colour.
    /// Unsupported, and stays so, in builds without the renderer's built-in shaders.
    [[nodiscard]] rhi::RasterStatus PrepareLightingView(LightingViewStage stage) noexcept;
    /// The shared atmospheric lighting environment's generations across this program's views.
    [[nodiscard]] const AtmosphereEnvironmentCounters& GetAtmosphereEnvironmentCounters() const noexcept;

private:
    friend class RenderGraphDeferredTargets;
    friend class RenderGraphDeferredPass;
    /// Built-in skin stages: the two resolve variants, the horizontal blur and the vertical blur with composite.
    enum class SkinStage : foundation::uint8
    {
        Lighting,
        AtmosphereLighting,
        Blur,
        Composite,
        Count,
    };
    struct ResolveStageResources final
    {
        rhi::RasterShaderHandle Shader{};
        rhi::BindingLayoutHandle Layout{};
        rhi::RasterPipelineHandle Pipeline{};
        foundation::BorrowedView<const rhi::RasterBinding> Bindings;
    };
    using SkinStageResources = ResolveStageResources;
    struct LightingViewResources final
    {
        ResolveStageResources Stage;
        rhi::RasterShaderHandle Vertex{};
        rhi::RasterStatus Status = rhi::RasterStatus::NotReady;
        bool HasResources = false;
        bool HasPipeline = false;
    };
    [[nodiscard]] const ResolveStageResources& getLightingViewStage(LightingViewStage stage) const noexcept;
    [[nodiscard]] rhi::RasterStatus draw(rhi::RasterPipelineHandle pipeline, rhi::BindingSetHandle bindings) noexcept;
    [[nodiscard]] const SkinStageResources& getSkinStage(SkinStage stage) const noexcept;
    RenderGraphAtmosphereProgram mAtmosphere;
    rhi::DeviceHandle mDevice{};
    rhi::RasterShaderHandle mVertex{};
    rhi::RasterShaderHandle mLighting{};
    rhi::RasterShaderHandle mDepth{};
    rhi::BindingLayoutHandle mLayout{};
    rhi::BindingLayoutHandle mDepthLayout{};
    rhi::BufferHandle mVertices{};
    rhi::BufferHandle mIndices{};
    rhi::BufferHandle mLtcTable{};
    rhi::SamplerHandle mAtmosphereSampler{};
    rhi::RasterPipelineHandle mPipeline{};
    rhi::RasterPipelineHandle mDepthPipeline{};
    rhi::RasterStatus mStatus = rhi::RasterStatus::NotReady;
    rhi::GpuScopeDescription mGeometryScope{};
    rhi::GpuScopeDescription mLightingScope{};
    rhi::GpuScopeDescription mDepthScope{};
    rhi::GpuScopeDescription mOverlayScope{};
    rhi::GpuScopeDescription mClearGlassScope{};
    rhi::GpuScopeDescription mSkinBlurScope{};
    rhi::GpuScopeDescription mSkinCompositeScope{};
    rhi::GpuScopeDescription mSkyVisibilityScope{};
    rhi::GpuScopeDescription mEnvironmentScope{};
    /// Test builds' environment validation probe target (SetAtmosphereEnvironmentProbeForTesting), created on first
    /// use.
    rhi::TextureHandle mEnvironmentProbe{};
    /// Only test builds read it, but every build declares it: LUDUS_RENDERER_TEST_READBACK is defined per source
    /// file, so a conditional member would give translation units different layouts of this class.
    [[maybe_unused]] bool mHasEnvironmentProbe = false;
    foundation::StaticArray<SkinStageResources, static_cast<foundation::usize>(SkinStage::Count)> mSkinStages{};
    foundation::StaticArray<LightingViewResources, static_cast<foundation::usize>(LightingViewStage::Count)>
        mLightingViews{};
    rhi::RasterShaderHandle mSkinVertex{};
    /// Uniform SkinDiffusionKernel words, shared by every view.
    rhi::BufferHandle mSkinKernel{};
    rhi::RasterStatus mSkinStatus = rhi::RasterStatus::NotReady;
    bool mIsInitialized = false;
    bool mHasPipelines = false;
    bool mHasSkinResources = false;
    bool mHasSkinPipelines = false;
};
/// One fixed-extent G-buffer, shared across immutable scene/camera generations.
class RenderGraphDeferredTargets final
{
public:
    RenderGraphDeferredTargets() noexcept = default;
    ~RenderGraphDeferredTargets() noexcept;
    RenderGraphDeferredTargets(const RenderGraphDeferredTargets&) = delete;
    RenderGraphDeferredTargets& operator=(const RenderGraphDeferredTargets&) = delete;
    [[nodiscard]] rhi::RasterStatus Initialize(RenderGraphDeferredProgram& inoutProgram,
                                               rhi::TextureHandle output,
                                               foundation::uint32 width,
                                               foundation::uint32 height) noexcept;
    [[nodiscard]] rhi::RasterStatus Poll() noexcept;
    /// Whether a new scene may draw into these targets: they are Ready, belong to this output and extent, and no
    /// attachment allocated on first use has failed, since a failed one is never allocated again.
    [[nodiscard]] bool
    CanServe(rhi::TextureHandle output, foundation::uint32 width, foundation::uint32 height) const noexcept;
    /// Allocate the skin diffusion targets on first use, then poll them: the resolve's radiance without skin diffuse,
    /// the skin diffuse and its horizontal blur, each RGBA16F with private depth at the G-buffer's extent.
    [[nodiscard]] rhi::RasterStatus PrepareSkin() noexcept;
    /// Logical color plus private depth bytes of the skin targets; zero until PrepareSkin allocates them.
    [[nodiscard]] foundation::uint64 GetSkinAttachmentBytes() const noexcept;
    [[nodiscard]] foundation::uint64 GetClearGlassAttachmentBytes() const noexcept;
    /// Allocate the reduced-resolution sky lighting target on first use, then poll it: two RGBA16F attachments with
    /// private depth for the direction table and the reduced grid with its copy of the table. The resolve samples both.
    [[nodiscard]] rhi::RasterStatus PrepareSkyVisibility() noexcept;
    /// Logical color plus private depth bytes of the sky lighting target; zero until PrepareSkyVisibility allocates it.
    [[nodiscard]] foundation::uint64 GetSkyVisibilityAttachmentBytes() const noexcept;
    [[nodiscard]] foundation::uint64 GetScreenSpaceGiAttachmentBytes() const noexcept;
    /// Logical bytes of the unfiltered image an Antialias filters; zero until a view filters its image.
    [[nodiscard]] foundation::uint64 GetAntialiasingAttachmentBytes() const noexcept;

private:
    friend class RenderGraphDeferredPass;
    /// Skin targets, in the order the passes write them.
    enum class SkinTarget : foundation::uint8
    {
        Radiance,
        Diffuse,
        Blurred,
        Count,
    };
    static constexpr foundation::usize SKIN_TARGET_COUNT = static_cast<foundation::usize>(SkinTarget::Count);
    static_assert(SKIN_TARGET_COUNT == DEFERRED_SKIN_TARGET_COUNT);
    RenderGraphDeferredProgram* mProgramOrNull = nullptr;
    foundation::StaticArray<rhi::TextureHandle, DEFERRED_TARGET_COUNT> mTextures{};
    foundation::StaticArray<rhi::TextureViewHandle, DEFERRED_TARGET_COUNT> mSampled{};
    foundation::StaticArray<rhi::TextureViewHandle, DEFERRED_TARGET_COUNT> mAttachments{};
    ClearGlassTarget mClearGlass;
    RenderGraphScreenSpaceGi mScreenSpaceGi;
    RenderGraphScreenSpaceGi mDynamicGi;
    RenderGraphAntialiasing mAntialiasing;
    rhi::TextureViewHandle mDepth{};
    rhi::TextureViewHandle mOutputDepth{};
    rhi::TextureHandle mOutput{};
    rhi::BindingSetHandle mDepthBindings{};
    foundation::StaticArray<rhi::TextureHandle, SKIN_TARGET_COUNT> mSkinTextures{};
    foundation::StaticArray<rhi::TextureViewHandle, SKIN_TARGET_COUNT> mSkinSampled{};
    foundation::StaticArray<rhi::TextureViewHandle, SKIN_TARGET_COUNT> mSkinAttachments{};
    rhi::TextureHandle mSkyDirections{};
    rhi::TextureHandle mSkyVisibility{};
    rhi::TextureViewHandle mSkyDirectionsSampled{};
    rhi::TextureViewHandle mSkyVisibilitySampled{};
    foundation::uint32 mWidth = 0;
    foundation::uint32 mHeight = 0;
    bool mHasViews = false;
    bool mHasBindings = false;
    bool mHasSkinTextures = false;
    bool mHasSkinViews = false;
    bool mHasSkyVisibilityTexture = false;
    bool mHasSkyVisibilityView = false;
    rhi::RasterStatus mStatus = rhi::RasterStatus::NotReady;
    rhi::RasterStatus mSkinStatus = rhi::RasterStatus::NotReady;
    rhi::RasterStatus mSkyVisibilityStatus = rhi::RasterStatus::NotReady;
};
/// One-based indices into the resolve's packed light array, zero for none.
struct DeferredResolveLights final
{
    /// The directional light an Atmosphere lights as its Sun.
    foundation::uint32 AtmosphereSunIndex = 0;
    /// The directional light an Atmosphere lights as its Moon (AtmosphereDescription::MoonSourceId).
    foundation::uint32 AtmosphereMoonIndex = 0;
    /// The light ViewDescription::LightingView isolates.
    foundation::uint32 LightingViewLightIndex = 0;
    foundation::uint32 NearTableWord = 0; ///< Zero or the first per-light near record in the scene storage buffer.
    rhi::RasterBindingResource DynamicProbes{};
};
/// Per-view camera uniform and common light bindings; owns no mutable scene data. The operation's
/// ToneMap exposure and curve, when nonzero, are applied by the lighting resolve before RGBA8 output. A view with skin
/// resolves into the targets' skin targets, spreads the skin diffuse horizontally, then vertically while compositing
/// and tone mapping into the output (renderer_skin_diffusion.luslh). An Atmosphere-lit view first evaluates its sky
/// visibility into the targets' reduced-resolution sky lighting target, which its resolve interpolates. An operation
/// with Antialiasing draws its final colour, overlays included, into the targets' private image and filters that into
/// the output.
class RenderGraphDeferredPass final
{
public:
    RenderGraphDeferredPass() noexcept = default;
    ~RenderGraphDeferredPass() noexcept;
    RenderGraphDeferredPass(const RenderGraphDeferredPass&) = delete;
    RenderGraphDeferredPass& operator=(const RenderGraphDeferredPass&) = delete;
    [[nodiscard]] rhi::RasterStatus Initialize(RenderGraphDeferredTargets& inoutTargets,
                                               Renderer& inoutRenderer,
                                               PreparedView view,
                                               const ViewDescription& camera,
                                               rhi::RasterBindingResource meshLights,
                                               foundation::uint32 meshLightCount,
                                               foundation::uint32 meshLightGridWord,
                                               bool hasShadowAtlas,
                                               rhi::TextureViewHandle shadowAtlas,
                                               const content::render_graph_format::Pass& operation,
                                               const DeferredResolveLights& lights) noexcept;
    [[nodiscard]] rhi::RasterStatus Poll() noexcept;
    [[nodiscard]] DeferredLightingSource GetLightingSource() const noexcept;
    [[nodiscard]] bool ShouldDrawScreenSpaceGi() const noexcept;
    [[nodiscard]] bool ShouldDrawDynamicGi() const noexcept;
    [[nodiscard]] rhi::RasterStatus
    Draw(Renderer& inoutRenderer, PreparedView view, const rhi::RasterPassDescription& description) noexcept;

private:
    [[nodiscard]] rhi::RasterStatus pollSkin() noexcept;
    [[nodiscard]] rhi::RasterStatus pollScreenSpaceGi() noexcept;
    /// Draw the view, overlays included, into image.
    /// @param image Where the finished color and depth go: the operation's attachments, or the image a filter reads.
    /// @param depthLoad The operation's authored depth load; Load means its depth holds a prepass.
    [[nodiscard]] rhi::RasterStatus drawImage(Renderer& inoutRenderer,
                                              PreparedView view,
                                              const rhi::RasterPassDescription& image,
                                              rhi::RasterLoad depthLoad) noexcept;
    [[nodiscard]] rhi::RasterStatus drawSkin(const rhi::RasterPassDescription& lighting) noexcept;
    [[nodiscard]] rhi::RasterStatus drawSkyVisibility() noexcept;
    /// Hold the view's shared lighting environment and bind its pass (and, in test builds, its probe) once ready.
    [[nodiscard]] rhi::RasterStatus pollEnvironment() noexcept;
    /// Draw the held environment while no accepted submission has defined it, then the test probe when enabled.
    [[nodiscard]] rhi::RasterStatus drawEnvironment() noexcept;
    RenderGraphDeferredTargets* mTargetsOrNull = nullptr;
    rhi::BufferHandle mParameters{};
    rhi::BufferHandle mClearGlassParameters{};
    rhi::BindingSetHandle mClearGlassBindings{};
    bool mHasClearGlass = false;
    bool mHasClearGlassBindings = false;
    bool mShouldDrawScreenSpaceGi = false;
    RenderGraphScreenSpaceGiView mScreenSpaceGi;
    rhi::RasterBindingResource mDynamicProbes{};
    Renderer* mRendererOrNull = nullptr;
    rhi::BindingSetHandle mBindings{};
    rhi::RasterPipelineHandle mLightingPipeline{};
    DeferredMaterialBindings mMaterial;
    RenderGraphAtmosphereView mAtmosphere;
    ViewDescription mCamera{};
    foundation::float32 mExposure = 0;
    foundation::uint32 mToneCurve = 0;
    /// The view filters its final colour, unless preparation finds no built-in filter shader.
    bool mShouldFilter = false;
    bool mIsFilterBalanced = false;
    rhi::RasterBindingResource mMeshLights{};
    /// Sampled directional and mesh-light shadow atlas bound in place of the unused material base-colour texture, when
    /// present.
    rhi::TextureViewHandle mShadowAtlas{};
    bool mHasShadowAtlas = false;

    bool mHasBindings = false;
    /// The selected resolve reads the reduced-resolution sky lighting target (LUDUS_DEFERRED_SKY_VISIBILITY_INPUT), so
    /// the view draws the sky visibility pass before it.
    bool mHasSkyVisibility = false;
    rhi::BindingSetHandle mSkyDirectionsBindings{};
    rhi::BindingSetHandle mSkyVisibilityBindings{};
    rhi::RasterPipelineHandle mSkyDirectionsPipeline{};
    rhi::RasterPipelineHandle mSkyVisibilityPipeline{};
    /// Every input of the view's shared lighting environment, from its own uniform rows
    /// (TryMakeAtmosphereEnvironmentKey).
    AtmosphereEnvironmentKey mEnvironmentKey{};
    rhi::BindingSetHandle mEnvironmentBindings{};
    rhi::BindingSetHandle mEnvironmentProbeBindings{};
    rhi::RasterPipelineHandle mEnvironmentPipeline{};
    rhi::RasterPipelineHandle mEnvironmentProbePipeline{};
    bool mHasEnvironmentKey = false;
    bool mHasEnvironmentBindings = false;
    /// Only test builds read it; declared in every build for the same reason as mHasEnvironmentProbe.
    [[maybe_unused]] bool mHasEnvironmentProbeBindings = false;
    /// Bindings of the skin resolve variant, blur and composite, and the selected resolve variant.
    rhi::BindingSetHandle mSkinLightingBindings{};
    rhi::BindingSetHandle mSkinBlurBindings{};
    rhi::BindingSetHandle mSkinCompositeBindings{};
    rhi::RasterPipelineHandle mSkinLightingPipeline{};
    /// Whole-target resolve bindings by slot, kept to select the skin variant's subset.
    foundation::StaticArray<rhi::RasterBindingResource, DEFERRED_BINDING_COUNT> mResolveResources{};
    /// Per-view skin profile table, SkinProfiles of the view's material bindings, while the view spreads skin.
    rhi::BufferHandle mSkinProfiles{};
    /// The view draws skin in its final colour, so it prepares the skin passes.
    bool mShouldSpreadSkin = false;
    bool mHasSkin = false;
    bool mHasSkinBindings = false;
    /// The resolve uses the atmosphere's lighting variant, so the skin resolve uses its atmosphere variant too.
    bool mIsAtmosphereLit = false;
    foundation::float32 mClearDepth = 1;
    rhi::RasterStatus mStatus = rhi::RasterStatus::NotReady;
};
} // namespace ludus::graphics::renderer::internal
