#pragma once

/// @file
/// Terrain slice T2 static adapter: draw an all-resident cooked terrain revision through the portable raster
/// profile (indexed 16-bit triangle lists, depth-tested pipelines and ordinary sampled textures). Each page
/// becomes one vertex buffer of prepared patches; every patch shares one index buffer; each distinct patch palette
/// binds four ordinary material textures. Visibility, detail cuts and streaming belong to later slices. Contracts:
/// the visibility section of docs/architecture/terrain.md and docs/modules/graphics/terrain.md.

#include <ludus/foundation/base/core.h>

#include <ludus/content/terrain/terrain_materials.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/raster.h>
#include <ludus/graphics/terrain/terrain_patch_mesh.h>

namespace ludus::graphics::terrain
{
/// Largest number of distinct patch palettes, and so binding sets, one loaded revision may use.
inline constexpr foundation::usize MAX_TERRAIN_RENDER_PALETTES = 256;
/// Largest number of material textures one loaded revision may name.
inline constexpr foundation::usize MAX_TERRAIN_RENDER_MATERIALS = 64;

/// One terrain material's ordinary albedo texture.
struct TerrainMaterialTexture final
{
    /// Stable global material ID, as palettes name it; never TERRAIN_MATERIAL_NONE.
    foundation::uint16 MaterialId = content::terrain::TERRAIN_MATERIAL_NONE;
    /// Sampled D2 color view of the albedo, created on the renderer's device. TrySetView rebuilds the binding sets
    /// from it, so keep the view alive until the revision is replaced by a successful TryLoadRevision or Destroy.
    rhi::TextureViewHandle Albedo{};
    /// Metres covered by one texture repeat; positive and finite.
    foundation::float32 RepeatMetres = 1;
};

/// Pipeline creation inputs. The shaders are the renderer_terrain_static recipe's artifacts, compiled for the
/// device's backend with ludus_compile_renderer_shaders(TARGET ... SHADERS renderer_terrain_static).
struct TerrainStaticRendererDescription final
{
    /// renderer_terrain_static::Vertex(); its reflection must match the recipe's slot table.
    rhi::RasterShaderDescription VertexShader{};
    /// renderer_terrain_static::Fragment().
    rhi::RasterShaderDescription FragmentShader{};
    /// Color attachment compatibility of the pass the renderer records into.
    rhi::RasterTarget Target = rhi::RasterTarget::Surface;
    /// Depth comparison; reverse-Z projections use Greater with a zero depth clear.
    rhi::RasterDepthCompare DepthCompare = rhi::RasterDepthCompare::Less;
};

/// One cooked revision and the materials it draws with. All views are borrowed until TryLoadRevision returns.
struct TerrainRevisionInput final
{
    /// Manifest bytes from TerrainCookedRevision::GetManifestBytes.
    foundation::BorrowedView<const foundation::uint8> ManifestBytes;
    /// Page pack bytes from TerrainCookedRevision::GetPagePackBytes.
    foundation::BorrowedView<const foundation::uint8> PagePackBytes;
    /// Origin that every prepared position subtracts.
    TerrainRenderAnchor Anchor{};
    /// Patch size and material phase; validated by TryGetTerrainPatchGrid.
    TerrainPatchMeshLayout Mesh{};
    /// One texture per material ID the palettes name; at least one. Without palettes every patch draws Materials[0].
    foundation::BorrowedView<const TerrainMaterialTexture> Materials;
    /// Empty, or one palette per revision patch in row-major patch order over the whole revision, as
    /// TryBuildTerrainPatchPalettes writes for the revision's field with CellsPerPatch = Mesh.CellsPerPatch.
    foundation::BorrowedView<const content::terrain::TerrainPatchPalette> Palettes;
    /// Empty with empty Palettes; otherwise patch-major per-sample weights from the same call.
    foundation::BorrowedView<const content::terrain::TerrainMaterialWeights> SampleWeights;
};

/// Per-view constants.
struct TerrainView final
{
    /// Anchor-relative world to clip transform. Build it from anchor-relative camera positions
    /// (TryGetTerrainAnchorPosition) so large world coordinates never reach binary32.
    foundation::math::Matrix4 AnchorToClip{};
    /// Unit direction toward the sun.
    foundation::math::Vector3 SunDirectionWorld{0, 1, 0};
    /// Sun irradiance scale applied to albedo times the cosine term.
    foundation::math::Vector3 SunColor{};
    /// Ambient irradiance scale applied to albedo.
    foundation::math::Vector3 AmbientColor{1, 1, 1};
};

/// What the loaded revision costs to draw.
struct TerrainRenderStatistics final
{
    /// Pages with a vertex buffer.
    foundation::usize Pages = 0;
    /// Patches drawn by Record, one indexed draw each.
    foundation::usize Patches = 0;
    /// Distinct palettes, one binding set each.
    foundation::usize Palettes = 0;
    /// Triangles drawn by Record.
    foundation::usize Triangles = 0;
    /// Bytes of all page vertex buffers.
    foundation::usize VertexBytes = 0;
    /// Bytes of the shared index buffer.
    foundation::usize IndexBytes = 0;
    /// Largest height quantization error in metres over the loaded pages, from the manifest records.
    foundation::float32 MaximumHeightErrorMetres = 0;
};

/// Owner of the GPU resources that draw one static terrain revision. Owner-thread only, like the RHI.
/// Destroy before the device; the destructor asserts that no resources remain.
class TerrainStaticRenderer final
{
public:
    /// An empty renderer; call TryCreate before any other method.
    TerrainStaticRenderer() noexcept = default;
    /// Asserts that Destroy released every resource.
    ~TerrainStaticRenderer() noexcept;
    /// Not copyable: the renderer uniquely owns its device resources.
    TerrainStaticRenderer(const TerrainStaticRenderer&) = delete;
    /// Not copyable: the renderer uniquely owns its device resources.
    TerrainStaticRenderer& operator=(const TerrainStaticRenderer&) = delete;
    /// Transfer the resources; @p other becomes empty.
    TerrainStaticRenderer(TerrainStaticRenderer&& other) noexcept;
    /// Destroyed resources must already be released; asserts that this renderer is empty.
    TerrainStaticRenderer& operator=(TerrainStaticRenderer&& other) noexcept;

    /// @brief Check the raster profile and create the pipeline, binding layout and sampler.
    ///
    /// Requires a ready device with a portable raster profile, 16-bit indices, four vertex attributes, depth
    /// attachments and sampled filterable Rgba8Unorm textures. Call between frames.
    /// @return Success; Unsupported naming no partial state; InvalidArgument when the shaders do not reflect the
    ///         recipe's slot table; NotReady, DeviceFailure or DeviceLost from the device. Failure leaves the
    ///         renderer empty.
    [[nodiscard]] TerrainRenderStatus TryCreate(rhi::DeviceHandle device,
                                                const TerrainStaticRendererDescription& description) noexcept;

    /// @brief Read, prepare and upload a cooked revision, replacing the loaded one only on success.
    ///
    /// Decodes every page from its own byte range, prepares its patches and creates one vertex buffer per page,
    /// one shared index buffer, one palette uniform per distinct palette and, once a view is set, the binding
    /// sets. A failure destroys the candidate and keeps the previously loaded revision drawable. Call between
    /// frames after TryCreate.
    /// @return Success; MalformedPage, InvalidArgument, InvalidStorage, PaletteMismatch, CoordinateOutOfRange or
    ///         CapacityExceeded for the inputs; AllocationFailed; or a device status.
    [[nodiscard]] TerrainRenderStatus TryLoadRevision(rhi::DeviceHandle device,
                                                      const TerrainRevisionInput& input) noexcept;

    /// @brief Publish view constants for the following Record calls.
    ///
    /// Creates a new view uniform and binding sets, then releases the previous ones; the RHI retains them through
    /// submitted GPU work. Call between frames.
    /// @return Success, InvalidArgument for non-finite values, NotReady before TryCreate, or a device status. Failure
    ///         keeps the previous view.
    [[nodiscard]] TerrainRenderStatus TrySetView(rhi::DeviceHandle device, const TerrainView& view) noexcept;

    /// @brief Record one indexed draw per patch, grouped by palette, into the open raster pass.
    ///
    /// The pass must have a depth attachment and a color format matching the description's Target.
    /// @return Success; NotReady without a loaded revision or view, or while a resource is pending; DeviceFailure
    ///         or DeviceLost when the RHI rejects a draw. Earlier accepted draws are not rolled back.
    [[nodiscard]] TerrainRenderStatus Record(rhi::DeviceHandle device) const noexcept;

    /// Release every resource on @p device. Idempotent; call between frames.
    void Destroy(rhi::DeviceHandle device) noexcept;

    /// True after a successful TryCreate and before Destroy.
    [[nodiscard]] LUDUS_INLINE bool IsCreated() const noexcept
    {
        return mIsCreated;
    }
    /// Costs of the loaded revision; zero before the first successful TryLoadRevision.
    [[nodiscard]] LUDUS_INLINE const TerrainRenderStatistics& GetStatistics() const noexcept
    {
        return mRevision.Statistics;
    }

private:
    /// One distinct palette: its material table entries and binding resources.
    struct Palette final
    {
        /// Index into Revision::Materials per channel, or the no-material marker for the fallback texture.
        foundation::StaticArray<foundation::uint32, content::terrain::TERRAIN_PATCH_MATERIAL_CHANNELS> Materials{};
        /// Per-channel inverse repeat lengths.
        rhi::BufferHandle Uniform{};
        /// View, palette, channel textures and sampler; rebuilt by TrySetView.
        rhi::BindingSetHandle Bindings{};
    };
    /// One patch draw: its page buffer, byte offset and palette.
    struct PatchDraw final
    {
        /// Index into Revision::PageBuffers.
        foundation::uint32 Page = 0;
        /// Index into Revision::Palettes.
        foundation::uint32 Palette = 0;
        /// Byte offset of the patch's first vertex in its page buffer.
        foundation::usize VertexOffset = 0;
    };
    /// Everything TryLoadRevision replaces at once.
    struct Revision final
    {
        /// One vertex buffer per page, in canonical page order.
        foundation::Array<rhi::BufferHandle> PageBuffers;
        /// The shared 16-bit patch index pattern.
        rhi::BufferHandle Indices{};
        /// Distinct palettes, one binding set each.
        foundation::Array<Palette> Palettes;
        /// Patch draws, grouped by palette.
        foundation::Array<PatchDraw> Draws;
        /// The caller's materials, kept for binding-set rebuilds.
        foundation::Array<TerrainMaterialTexture> Materials;
        /// Indices per patch draw.
        foundation::uint32 IndexCount = 0;
        /// Vertices per patch draw.
        foundation::uint32 VertexCount = 0;
        /// Bytes of one patch's vertices.
        foundation::usize VertexBytes = 0;
        /// What GetStatistics reports.
        TerrainRenderStatistics Statistics{};
    };

    [[nodiscard]] TerrainRenderStatus
    buildBindingSets(rhi::DeviceHandle device, rhi::BufferHandle viewUniform, Revision& inoutRevision) const noexcept;
    static void destroyRevision(rhi::DeviceHandle device, Revision& inoutRevision) noexcept;
    static void destroyBindingSets(rhi::DeviceHandle device, Revision& inoutRevision) noexcept;

    bool mIsCreated = false;
    rhi::RasterShaderHandle mVertexShader{};
    rhi::RasterShaderHandle mFragmentShader{};
    rhi::BindingLayoutHandle mLayout{};
    rhi::RasterPipelineHandle mPipeline{};
    rhi::SamplerHandle mSampler{};
    rhi::TextureHandle mFallbackTexture{};
    rhi::TextureViewHandle mFallbackView{};
    rhi::BufferHandle mViewUniform{};
    bool mHasView = false;
    Revision mRevision;
};
} // namespace ludus::graphics::terrain
