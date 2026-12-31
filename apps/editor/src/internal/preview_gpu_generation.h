#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/threading/jobs.hpp>

#include <ludus/content/scene_format/luscn.h>

#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/raster.h>

#include <ludus/graphics/renderer/environment.hpp>
#include <ludus/graphics/renderer/lighting.hpp>
#include <ludus/graphics/renderer/materials.hpp>
#include <ludus/graphics/renderer/reference.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/renderer/viewport.hpp>

#include "internal/preview_lighting.h"
#include "internal/preview_shader_set.h"
#include "internal/preview_shading.h"
#include "internal/preview_shadow_frame.h"
#include "internal/preview_sprites.h"
#include "internal/render_scene.h"
#include "internal/render_scene_limits.h"

#include <QByteArray>
#include <QHash>
#include <QSet>
#include <QSharedPointer>
#include <QString>

namespace ludus::editor
{
struct WorldSurfaceBake;

inline constexpr foundation::usize PREVIEW_MESH_CAPACITY = MAX_PREVIEW_MESHES;
inline constexpr foundation::usize PREVIEW_TEXTURE_CAPACITY = MAX_PREVIEW_TEXTURES;
/// Material versions: one per lit object, or per surface plus the unlit debug default.
inline constexpr foundation::usize PREVIEW_MATERIAL_CAPACITY =
    MAX_PREVIEW_OBJECTS > MAX_PREVIEW_SURFACES ? MAX_PREVIEW_OBJECTS : MAX_PREVIEW_SURFACES + 1;

/// Outcome of one nonblocking preparation step; only Ready exposes a drawable snapshot.
enum class PreviewPreparationStatus : foundation::uint8
{
    Pending,
    Ready,
    Failed,
};

enum class PreviewLightingStage : foundation::uint8
{
    Inputs,
    Casters,
    Shadows,
    Submission,
    Materials,
    Ready,
};

/// RT1 retention for a generation whose snapshot feeds BeginReferenceCapture instead of a display.
/// Reference rendering is enabled before any mesh or material version exists, color textures keep
/// their CPU content, and no shadow atlas is prepared: reference transport traces its own visibility.
struct PreviewReferenceSetup final
{
    /// Traversal and admission budgets passed to Renderer::EnableReferenceRendering.
    graphics::renderer::ReferenceRenderingOptions Options{};
    /// Installed native query kernel; borrowed static artifact, ignored by CpuOracle.
    graphics::rhi::ShaderDescription QueryShader{};
    /// GpuCompute transport and reduction kernels; borrowed static artifacts, used by GpuCompute only.
    graphics::rhi::RasterShaderDescription TraceShader{};
    /// Reduction kernel paired with TraceShader.
    graphics::rhi::RasterShaderDescription ReduceShader{};
};

/// Owner-thread GPU generation, frozen to one validated scene and shading mode.
/// The device outlives this owner. Consumers release all image leases before destruction.
/// Preparation never reads mutable workspace/camera state or publishes a display image.
class PreviewGpuGeneration final
{
public:
    /// shaders is copied; the generation draws every program with it for its whole lifetime.
    /// referenceOrNull is copied; non-null prepares a lit RT1 reference snapshot rather than a
    /// display. A reference generation requires a lit scene and Lit shading, and its Viewport stays empty.
    PreviewGpuGeneration(graphics::rhi::DeviceHandle device,
                         const RenderScene& source,
                         PreviewShading shading,
                         const PreviewShaderSet& shaders,
                         const PreviewReferenceSetup* referenceOrNull = nullptr);
    ~PreviewGpuGeneration() noexcept;
    PreviewGpuGeneration(const PreviewGpuGeneration&) = delete;
    PreviewGpuGeneration& operator=(const PreviewGpuGeneration&) = delete;

    /// Advance at most one resource stage; Pending owns accepted work and is polled again.
    /// Failed is terminal for this generation; the caller retains the previous display generation.
    /// surface is borrowed for shadow submission. outError may supply a lighting diagnostic.
    [[nodiscard]] PreviewPreparationStatus Prepare(graphics::rhi::SurfaceHandle surface, QString& outError) noexcept;
    [[nodiscard]] LUDUS_INLINE bool IsPrepared() const noexcept
    {
        return mStage == PreparationStage::Ready && mHasFailed == false;
    }
    /// Close the shadow frame that Prepare left open because its submission could not be reserved. Call this,
    /// not Prepare, until ShadowFrame.IsOpen() is false; Prepare then continues.
    /// @return Pending while the frame stays open and once it is closed. Failed when closing it failed, which is
    /// terminal for this generation.
    /// @pre ShadowFrame.IsOpen() is true.
    [[nodiscard]] PreviewPreparationStatus RetryShadowFrame() noexcept;
    /// Whether this generation draws the scene's sprites and omits the objects they replace: in the Albedo view of
    /// an unlit scene, on a native device whose raster profile admits sprites. A sequence sample poses and hides
    /// objects that the game's extraction placed, so while one is shown every object draws as its mesh.
    [[nodiscard]] LUDUS_INLINE bool ShouldDrawSprites() const noexcept
    {
        return mHasPose == false && hasSpriteLayer() == true;
    }
    /// Replace the prepared scene's view, with its sprites when ShouldDrawSprites.
    /// @param view Camera and render state.
    /// @param width Viewport width in pixels.
    /// @param height Viewport height in pixels.
    /// @param inoutReport Replaced when the view is accepted.
    /// @return NotReady while an earlier view is still pending, which stays: poll Viewport and ask again. Otherwise
    /// RasterViewport::Update's status; failure keeps the last drawable view.
    [[nodiscard]] graphics::rhi::RasterStatus UpdateView(const graphics::renderer::ViewDescription& view,
                                                         foundation::uint32 width,
                                                         foundation::uint32 height,
                                                         graphics::renderer::ViewReport& inoutReport) noexcept;
    /// Lighting summary for a Lit frame or its pending replacement.
    [[nodiscard]] QString DescribeBake() const;
    /// Switch probe inputs while keeping the prepared realtime snapshot available for drawing.
    [[nodiscard]] bool SetProbeGrid(const graphics::renderer::GiProbeGrid& grid) noexcept;
    /// The preview supplies bake data only from the current extraction and grid.
    void SetSurfaceBake(const QSharedPointer<const WorldSurfaceBake>& bake, const QString& failure);
    [[nodiscard]] const WorldSurfaceBake* GetPublishedBakeOrNull() const noexcept;
    [[nodiscard]] foundation::usize GetPublishedProbeReceiverDraws() const noexcept;
    [[nodiscard]] LUDUS_INLINE foundation::uint64 GetBakePublication() const noexcept
    {
        return mBakePublication;
    }

    [[nodiscard]] LUDUS_INLINE graphics::renderer::Mesh GetMesh(foundation::usize index) const noexcept
    {
        return mMeshes[index];
    }
    [[nodiscard]] LUDUS_INLINE graphics::renderer::Snapshot GetSnapshot() const noexcept
    {
        return mHasPose == true                          ? mPosedSnapshot
               : mPublishedBake.Source.isNull() == false ? mPublishedBake.Snapshot
                                                         : mSnapshot;
    }
    /// Draw a sequence sample over the prepared scene, or the authored scene again when both sets are empty.
    /// Light baked onto unmoved objects stays; the renderer omits shadows whose casters no longer match.
    /// @param revision Identity of the sample; repeating one costs nothing.
    /// @param transforms Mesh-to-World transform by object ID.
    /// @param hiddenObjects IDs of the objects to leave out.
    /// @return Ready once GetSnapshot draws this sample. On Pending or a failure it draws the previous one.
    /// @pre IsPrepared() is true.
    [[nodiscard]] graphics::rhi::RasterStatus PoseObjects(foundation::uint64 revision,
                                                          const QHash<QString, foundation::math::Affine3>& transforms,
                                                          const QSet<QString>& hiddenObjects) noexcept;
    // Generation-local handles used by viewport and shadow preparation.
    const graphics::rhi::DeviceHandle Device;
    graphics::renderer::Renderer Renderer;
    /// Declared before Viewport, which releases its overlay version through it.
    PreviewSpriteLayer Sprites;
    /// False shows every object as its mesh, for a view that puts another overlay over the scene. Set before the
    /// first Prepare.
    bool CanDrawSprites = true;
    graphics::renderer::RasterViewport Viewport;
    foundation::StaticArray<graphics::rhi::TextureHandle, PREVIEW_TEXTURE_CAPACITY> Textures{};
    foundation::uint32 ExternalLeases = 0;
    const RenderScene Source;
    const PreviewShading Shading;
    /// Renderer shaders of this generation; owns any run-time replacement code its pipelines use.
    const PreviewShaderSet Shaders;
    const QByteArray LightingKey;
    /// True when this generation retains RT1 reference inputs instead of preparing shadows.
    const bool IsReference;
    preview_lighting::Inputs Lighting;
    graphics::renderer::EnvironmentMap Environment;
    bool HasEnvironment = false;
    graphics::renderer::ShadowAtlas Shadows;
    graphics::renderer::Snapshot Casters;
    foundation::StaticArray<graphics::renderer::MaterialVersion, MAX_PREVIEW_OBJECTS> CasterMaterials{};
    /// Owns the shadow submission; IsOpen means only RetryShadowFrame may use the device.
    PreviewShadowFrame ShadowFrame;
    PreviewLightingStage LightingStage = PreviewLightingStage::Inputs;
    foundation::usize MaterialCursor = 0;

private:
    enum class PreparationStage : foundation::uint8
    {
        Renderer,
        Views,
        Materials,
        Assets,
        Snapshot,
        Ready,
    };
    [[nodiscard]] LUDUS_INLINE bool shouldUseLitMaterials() const noexcept
    {
        return Source.Lit == true && Shading != PreviewShading::Albedo;
    }
    /// Debug view of the selected shading. Albedo of a lit scene with layered terrain needs one: only the lit
    /// program blends the layers, and the flat material program would show the baked colour instead.
    [[nodiscard]] LUDUS_INLINE graphics::renderer::MaterialDebugView getDebugView() const noexcept
    {
        return Shading == PreviewShading::Albedo && Source.Lit == true && HasTerrainLayers(Source) == true
                   ? graphics::renderer::MaterialDebugView::BaseColor
                   : GetMaterialDebugView(Shading);
    }
    [[nodiscard]] LUDUS_INLINE bool isDebugView() const noexcept
    {
        return getDebugView() != graphics::renderer::MaterialDebugView::None;
    }
    /// Cooked scenes take the authored-lighting path for Lit and every debug view, so debug
    /// views read the same surface maps, clusters and lights as Lit.
    [[nodiscard]] LUDUS_INLINE bool shouldUseAuthoredLighting() const noexcept
    {
        return Source.Lit == true && (IsPreviewRasterComparison(Shading) == true || isDebugView() == true);
    }
    /// Unlit authored Worlds draw debug views with the L4 debug program and editor-derived normals.
    [[nodiscard]] LUDUS_INLINE bool shouldUseUnlitDebugView() const noexcept
    {
        return Source.Lit == false && IsPreviewDebugShading(Shading) == true;
    }
    /// Debug-program rasterization: triangle edges for Wireframe, filled triangles otherwise.
    [[nodiscard]] LUDUS_INLINE graphics::rhi::RasterFillMode getDebugFillMode() const noexcept
    {
        return IsPreviewLineShading(Shading) == true ? graphics::rhi::RasterFillMode::Lines
                                                     : graphics::rhi::RasterFillMode::Solid;
    }
    /// Material slot shared by untextured objects in unlit debug views, after the scene's surfaces.
    [[nodiscard]] LUDUS_INLINE foundation::int32 getDefaultDebugMaterial() const noexcept
    {
        return static_cast<foundation::int32>(Source.Surfaces.size());
    }
    /// Whether this generation draws sprites whenever no sequence sample is shown.
    [[nodiscard]] LUDUS_INLINE bool hasSpriteLayer() const noexcept
    {
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
        return CanDrawSprites == true && Source.Sprites.IsPresent() == true && Source.Lit == false &&
               Shading == PreviewShading::Albedo;
#else
        return false;
#endif
    }
    [[nodiscard]] bool hasBendingFoliage() const noexcept;
    [[nodiscard]] bool isBendingFoliage(const PreviewObject& object) const noexcept;
    [[nodiscard]] bool isBendingFoliageIndex(foundation::usize index) const noexcept;
    [[nodiscard]] bool createUnlitDebugMaterials() noexcept;
    [[nodiscard]] bool acceptStage(graphics::rhi::RasterStatus status, PreparationStage next) noexcept;
    [[nodiscard]] bool prepareRenderer() noexcept;
    [[nodiscard]] bool prepareViews() noexcept;
    [[nodiscard]] bool prepareMaterials() noexcept;
    [[nodiscard]] bool prepareAssets(QString& outError) noexcept;
    [[nodiscard]] bool enableReferenceRendering(QString& outError) noexcept;
    [[nodiscard]] bool prepareSnapshot(graphics::rhi::SurfaceHandle surface, QString& outError) noexcept;
    [[nodiscard]] bool prepareResources(graphics::rhi::SurfaceHandle surface, QString& outError) noexcept;
    [[nodiscard]] bool prepareLighting(graphics::rhi::SurfaceHandle surface, QString& outError) noexcept;
    /// Move past a shadow submission step, or back to preparing the atlas when its frame was discarded.
    [[nodiscard]] bool advanceShadowStage(PreviewShadowSubmission submission) noexcept;
    [[nodiscard]] bool shouldBakeLighting() const noexcept;
    [[nodiscard]] graphics::rhi::RasterStatus prepareBake() noexcept;
    [[nodiscard]] graphics::rhi::RasterStatus prepareBakedSnapshot() noexcept;
    /// World objects, then foliage parts.
    [[nodiscard]] foundation::usize getDrawCount() const noexcept;
    [[nodiscard]] const PreviewObject& getDraw(foundation::usize index) const noexcept;
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
    /// Fill the geometry, stand and unique source identity of a foliage draw.
    void describeFoliage(foundation::usize index, graphics::renderer::SceneItem& outItem) const noexcept;
#endif
    [[nodiscard]] graphics::rhi::RasterStatus
    makeUnlitItems(foundation::Array<graphics::renderer::SceneItem>& outItems) noexcept;
    [[nodiscard]] graphics::rhi::RasterStatus
    makeLitItems(foundation::BorrowedView<const graphics::renderer::MaterialVersion> materials,
                 bool shouldUseBake,
                 foundation::Array<graphics::renderer::SceneItem>& outItems) noexcept;
    [[nodiscard]] graphics::rhi::RasterStatus
    createLitSnapshot(foundation::BorrowedView<const graphics::renderer::MaterialVersion> materials,
                      bool shouldUseBake,
                      graphics::renderer::Snapshot& outSnapshot) noexcept;
    [[nodiscard]] graphics::rhi::RasterStatus
    createLightingMaterial(foundation::usize objectIndex,
                           bool hasShadows,
                           bool shouldUseBake,
                           graphics::renderer::MaterialVersion& outMaterial) noexcept;
    struct BakeResources final
    {
        QSharedPointer<const WorldSurfaceBake> Source;
        foundation::usize ProbeReceiverDraws = 0;
        graphics::renderer::Snapshot Snapshot;
        foundation::Array<graphics::renderer::BakedLighting> Charts;
        graphics::renderer::BakedGiProbeVolume ProbeVolume{};
        foundation::Array<graphics::renderer::MaterialVersion> Materials;
        foundation::usize MaterialCursor = 0;
    };

    void advanceBake() noexcept;
    void discardBake(BakeResources& inoutBake) noexcept;
    graphics::renderer::GiProbeGrid mProbeGrid{};
    BakeResources mBakeCandidate;
    BakeResources mPublishedBake;
    foundation::uint64 mBakePublication = 0;
    QSharedPointer<const WorldSurfaceBake> mSurfaceBake;
    QString mBakeFailure;
    QString mWorkerBakeFailure;
    foundation::StaticArray<graphics::renderer::Mesh, PREVIEW_MESH_CAPACITY> mMeshes{};
    foundation::StaticArray<graphics::renderer::MaterialVersion, PREVIEW_MATERIAL_CAPACITY> mMaterials{};
    foundation::StaticArray<graphics::renderer::MaterialVersion, PREVIEW_MATERIAL_CAPACITY> mFoliageWindMaterials{};
    foundation::Array<foundation::usize> mLightingMaterialOwners;
    graphics::renderer::MaterialProgram mProgram{};
    graphics::renderer::MaterialProgram mFoliageWindProgram{};
    bool mHasFoliageWindProgram = false;
    foundation::math::Vector3 mShadowWindCameraPosition{0, 0, 1};
    graphics::renderer::Snapshot mSnapshot{};
    graphics::renderer::Snapshot mPosedSnapshot{};
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
    foundation::uint64 mPoseRevision = 0;
    foundation::uint64 mPoseBakePublication = 0;
#endif
    PreviewReferenceSetup mReference{};

    PreparationStage mStage = PreparationStage::Renderer;
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
    bool mIsLightingInitialized = false;
    bool mIsGridInitialized = false;
    bool mAreAssetsCreated = false;
#endif
    bool mHasFailed = false;
    bool mHasPose = false;
};
} // namespace ludus::editor
