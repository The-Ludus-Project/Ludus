#pragma once

/// @file
/// Terrain slice T2 static adapter: draw an all-resident cooked terrain revision through the portable raster
/// profile (indexed 16-bit triangle lists, depth-tested pipelines and ordinary sampled textures). Each page
/// becomes one vertex buffer of prepared patches; every patch shares one index buffer; each distinct patch palette
/// binds four ordinary material textures. An optional T3 hierarchy selects stitched index ranges. Record groups the
/// patches of one page and palette into shared draws. Contracts:
/// the visibility section of docs/architecture/terrain.md and docs/modules/graphics/terrain.md.

#include <ludus/foundation/base/core.h>

#include <ludus/content/terrain/terrain_materials.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/rhi/compute.h>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/raster.h>
#include <ludus/graphics/terrain/terrain_lod.h>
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
    /// Sampled D2 color view of the albedo, created on the renderer's device. Poll builds binding sets from it
    /// whenever a revision or view is published, so keep the view alive until a later revision replaces this one
    /// or Destroy. A view that is still Pending delays publication; it is not an error.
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
    /// Prepare all-resident detail cuts for even patch sizes. Requires Lod on each view.
    bool ShouldSelectDetail = false;
    /// Optional patch-major finest-cell masks as in TerrainLodHierarchy::TryBuild. Requires detail selection.
    foundation::BorrowedView<const foundation::uint8> Holes{nullptr, 0};
    /// Runtime admission: most bytes the candidate's vertex and index buffers may occupy, as the caller's World
    /// budget allots (docs/architecture/world-budgets.md). Zero admits any size the device accepts. A larger
    /// candidate returns CapacityExceeded; the fixed-detail check runs before any page is prepared or uploaded.
    foundation::usize MaximumGpuBytes = 0;
    /// Optional complete finest-detail cut from TerrainStream. Each pointer names a distinct decoded page
    /// matching ManifestBytes. Leave PagePackBytes empty and disable detail selection. With this input,
    /// palettes and weights are compact in page order, then row-major patch order within each page.
    foundation::BorrowedView<const content::terrain::TerrainPage* const> StreamedPages{nullptr, 0};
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
    /// Optional mesh-space grid anchor in metres relative to the revision's TerrainRenderAnchor, subtracted from
    /// TerrainVertex::PositionAnchor in the vertex stage before applying AnchorToClip. Pair with
    /// TryChooseTerrainGridAnchor and TryBuildTerrainAnchorToClip to keep subpixel motion precision across large
    /// admitted anchor spans without reloading vertex buffers. Zero keeps the ordinary anchor-local draw.
    foundation::math::Vector3 GridAnchorAnchor{};
    /// Detail budget and physical viewport size. Ignored for fixed-detail revisions.
    TerrainLodView Lod{};
};

/// What the loaded revision costs to draw.
struct TerrainRenderStatistics final
{
    /// Pages with a vertex buffer.
    foundation::usize Pages = 0;
    /// Patches drawn by Record.
    foundation::usize Patches = 0;
    /// RHI draws Record issues for those patches. With indirect draw offsets, one per page, palette and
    /// IndirectCapabilities::MaxCommandsPerDraw patches. Otherwise one per page and palette whose sparse patches
    /// merge, plus one per dense patch.
    foundation::usize Draws = 0;
    /// Distinct palettes, one binding set each.
    foundation::usize Palettes = 0;
    /// Triangles drawn by Record.
    foundation::usize Triangles = 0;
    /// Bytes of all page vertex buffers.
    foundation::usize VertexBytes = 0;
    /// Bytes of the shared index buffer.
    foundation::usize IndexBytes = 0;
    /// Bytes of the published cut's own draw buffer: indirect commands, or merged 32-bit indices without them.
    /// Outside TerrainRevisionInput::MaximumGpuBytes. Detail selection writes a new buffer per view.
    foundation::usize DrawBytes = 0;
    /// Largest height quantization error in metres over the loaded pages, from the manifest records.
    foundation::float32 MaximumHeightErrorMetres = 0;
    /// Most recently published cut. Zero on the fixed-detail path.
    TerrainLodStatistics Lod{};
};

namespace testing
{
struct TerrainCutReplay;
}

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

    /// @brief Check the raster profile and start creating the shaders, binding layout, sampler and fallback texture.
    ///
    /// Requires a ready device with a portable raster profile, 16-bit indices, four vertex attributes, depth
    /// attachments and sampled filterable Rgba8Unorm textures. Browser backends finish creation asynchronously:
    /// Poll creates the pipeline once its shaders are Ready. Call between frames.
    /// @return Success; Unsupported naming no partial state; InvalidArgument when the shaders do not reflect the
    ///         recipe's slot table; NotReady, DeviceFailure or DeviceLost from the device. Failure leaves the
    ///         renderer empty.
    [[nodiscard]] TerrainRenderStatus TryCreate(rhi::DeviceHandle device,
                                                const TerrainStaticRendererDescription& description) noexcept;

    /// @brief Read, prepare and upload a cooked revision as the pending candidate.
    ///
    /// Decodes every page from its own byte range, prepares its patches and creates one vertex buffer per page,
    /// one shared index buffer, one palette uniform per distinct palette and, for fixed detail, the grouped draws'
    /// buffer. Poll publishes the candidate once
    /// its buffers, the view and its binding sets are Ready; until then Record keeps drawing the published
    /// revision. A later call replaces a candidate that is still pending. A failure destroys the new candidate
    /// and keeps both the published revision and any earlier pending candidate. Call between frames after
    /// TryCreate.
    /// @return Success when the candidate is accepted; MalformedPage, InvalidArgument, InvalidStorage,
    ///         PaletteMismatch, CoordinateOutOfRange or CapacityExceeded for the inputs; AllocationFailed; or a
    ///         device status.
    [[nodiscard]] TerrainRenderStatus TryLoadRevision(rhi::DeviceHandle device,
                                                      const TerrainRevisionInput& input) noexcept;

    /// @brief Stage view constants for publication by Poll.
    ///
    /// Creates a new view uniform; Poll builds binding sets for it and then releases the previous view, which
    /// the RHI retains through submitted GPU work. A later call replaces a view that is still pending. Call
    /// between frames.
    /// @return Success, InvalidArgument for non-finite values, NotReady before TryCreate, or a device status. Failure
    ///         keeps the published view and any pending one.
    [[nodiscard]] TerrainRenderStatus TrySetView(rhi::DeviceHandle device, const TerrainView& view) noexcept;

    /// @brief Advance asynchronous preparation and publish a pending revision or view once it is drawable.
    ///
    /// Creates the pipeline and fallback view when their dependencies are Ready, builds binding sets for the
    /// newest revision and view, and replaces the published state only when every new resource is Ready. Call
    /// between frames, once per frame before Record; native backends usually finish in the first call.
    /// @return Success when the published revision and view are drawable and nothing is pending; NotReady while
    ///         creation, a candidate or a view is pending, or before both a revision and a view exist; or a
    ///         device status when a resource failed. A T3 view can also return InvalidArgument for an invalid
    ///         projection or CapacityExceeded for an impossible mandatory budget. A failed candidate is destroyed
    ///         and the published state kept.
    [[nodiscard]] TerrainRenderStatus Poll(rhi::DeviceHandle device) noexcept;

    /// @brief Record the selected patches into the open raster pass, grouped by page and palette.
    ///
    /// Issues TerrainRenderStatistics::Draws indexed draws. Poll or TryLoadRevision prepared them, so the call
    /// allocates nothing and its cost follows the draws, plus one native command per patch where the device has
    /// indirect draw offsets.
    /// Draws the published revision with the published view. The pass must have a depth attachment and a color
    /// format matching the description's Target.
    /// @return Success; NotReady before Poll has published a revision and a view; DeviceFailure or DeviceLost when
    ///         the RHI rejects a draw. Earlier accepted draws are not rolled back.
    [[nodiscard]] TerrainRenderStatus Record(rhi::DeviceHandle device) const noexcept;

    /// Release every resource on @p device, pending ones included. Idempotent; call between frames.
    void Destroy(rhi::DeviceHandle device) noexcept;

    /// True after a successful TryCreate and before Destroy.
    [[nodiscard]] LUDUS_INLINE bool IsCreated() const noexcept
    {
        return mState.IsCreated;
    }
    /// Costs of the published revision; zero before Poll publishes the first one.
    [[nodiscard]] LUDUS_INLINE const TerrainRenderStatistics& GetStatistics() const noexcept
    {
        return mState.Published.Statistics;
    }

private:
    /// Allow the SDK acceptance fixture to replay a published cut without exposing device handles to callers.
    friend struct testing::TerrainCutReplay;

    /// One distinct palette: its material table entries and binding resources.
    struct Palette final
    {
        /// Index into Revision::Materials per channel, or the no-material marker for the fallback texture.
        foundation::StaticArray<foundation::uint32, content::terrain::TERRAIN_PATCH_MATERIAL_CHANNELS> Materials{};
        /// Per-channel inverse repeat lengths.
        rhi::BufferHandle Uniform{};
        /// View, palette, channel textures and sampler for the revision's view; rebuilt when a view is published.
        rhi::BindingSetHandle Bindings{};
    };
    /// Patches that can share one draw: one page buffer and one palette.
    struct DrawGroup final
    {
        /// Index into Revision::PageBuffers.
        foundation::uint32 Page = 0;
        /// Index into Revision::Palettes.
        foundation::uint32 Palette = 0;
    };
    /// Where one patch's vertices are and which patches it may share a draw with.
    struct PatchDraw final
    {
        /// Index into Revision::Groups.
        foundation::uint32 Group = 0;
        /// Index of the patch's first vertex in its page buffer.
        foundation::uint32 FirstVertex = 0;
    };
    /// One RHI draw of a cut.
    struct DrawPacket final
    {
        /// Index into Revision::Groups.
        foundation::uint32 Group = 0;
        /// First addressable vertex of the page buffer; zero for grouped patches.
        foundation::uint32 FirstVertex = 0;
        /// Vertices the draw may address.
        foundation::uint32 VertexCount = 0;
        /// Byte offset of the first index in the index buffer the draw reads.
        foundation::usize IndexOffset = 0;
        /// Indices drawn, or the range that bounds every indirect command.
        foundation::uint32 IndexCount = 0;
        /// Byte offset of the first indirect command.
        foundation::usize CommandOffset = 0;
        /// Indirect commands in DrawCut::Buffer; zero draws IndexCount indices directly.
        foundation::uint32 CommandCount = 0;
        /// Read the merged indices in DrawCut::Buffer instead of the shared patterns.
        bool IsMerged = false;
    };
    /// The draws of one selected set of patches, and what GetStatistics reports about them.
    struct DrawCut final
    {
        /// Draws in group order.
        foundation::Array<DrawPacket> Packets;
        /// Indirect commands or merged indices; null when no packet reads it.
        rhi::BufferHandle Buffer{};
        /// Bytes of Buffer.
        foundation::usize Bytes = 0;
        /// Patches in the cut.
        foundation::usize Patches = 0;
        /// Triangles in the cut.
        foundation::usize Triangles = 0;
    };
    /// CPU copies of the newest cut, kept so that a view update does not allocate once they are large enough.
    struct DrawScratch final
    {
        /// Per group: first a patch or index count, then the next element to write.
        foundation::Array<foundation::usize> Next;
        /// Indirect commands before upload.
        foundation::Array<rhi::IndexedIndirectArguments> Commands;
        /// Merged page-relative indices before upload.
        foundation::Array<foundation::uint32> Indices;
    };
    /// Everything TryLoadRevision replaces at once.
    struct Revision final
    {
        /// One vertex buffer per page, in canonical page order.
        foundation::Array<rhi::BufferHandle> PageBuffers;
        /// The shared 16-bit patch index pattern.
        rhi::BufferHandle Indices{};
        /// Pattern of one fixed-detail patch; empty with detail selection.
        foundation::Array<foundation::uint16> FixedIndices;
        /// Distinct palettes, one binding set each.
        foundation::Array<Palette> Palettes;
        /// One entry per patch: row-major over the revision, or page order for streamed pages.
        foundation::Array<PatchDraw> Draws;
        /// Page and palette pairs the patches use, in page order.
        foundation::Array<DrawGroup> Groups;
        /// The draws Record issues. Fixed detail builds them on load; T3 replaces them with each published view.
        DrawCut Cut;
        /// T3 selection over Draws. Empty for fixed detail.
        TerrainLodHierarchy Detail;
        /// The caller's materials, kept for binding-set rebuilds.
        foundation::Array<TerrainMaterialTexture> Materials;
        /// Indices of one fixed-detail patch.
        foundation::uint32 IndexCount = 0;
        /// Indices in the shared pattern buffer, a whole number of triangles.
        foundation::uint32 PatternIndexCount = 0;
        /// Vertices of one patch.
        foundation::uint32 VertexCount = 0;
        /// Vertices of one page buffer.
        foundation::uint32 PageVertexCount = 0;
        /// What GetStatistics reports.
        TerrainRenderStatistics Statistics{};
    };
    /// Everything the renderer owns; moved as one value.
    struct State final
    {
        /// True between a successful TryCreate and Destroy.
        bool IsCreated = false;
        /// Vertex stage of the recipe.
        rhi::RasterShaderHandle VertexShader{};
        /// Fragment stage of the recipe.
        rhi::RasterShaderHandle FragmentShader{};
        /// Color attachment compatibility, kept until Poll creates the pipeline.
        rhi::RasterTarget Target = rhi::RasterTarget::Surface;
        /// Depth comparison, kept until Poll creates the pipeline.
        rhi::RasterDepthCompare DepthCompare = rhi::RasterDepthCompare::Less;
        /// Group-zero layout of the recipe's slot table.
        rhi::BindingLayoutHandle Layout{};
        /// Created by Poll once both shaders are Ready.
        rhi::RasterPipelineHandle Pipeline{};
        /// True once CreateRasterPipeline accepted Pipeline; raster handles have no null comparison.
        bool HasPipeline = false;
        /// Most patches one indirect draw may hold; zero merges indices because the device has no draw offsets.
        foundation::uint32 MaximumCommands = 0;
        /// Repeat-addressed linear material sampler.
        rhi::SamplerHandle Sampler{};
        /// White 1x1 texture bound to unused palette channels.
        rhi::TextureHandle FallbackTexture{};
        /// Created by Poll once FallbackTexture is Ready.
        rhi::TextureViewHandle FallbackView{};
        /// True once CreateTextureView accepted FallbackView.
        bool HasFallbackView = false;
        /// The drawable revision; its binding sets use PublishedView.
        Revision Published;
        /// The drawable view uniform, or null before the first publication.
        rhi::BufferHandle PublishedView{};
        /// CPU copy paired with PublishedView for replacement revisions.
        TerrainView PublishedCamera{};
        /// The newest accepted revision awaiting publication; empty when none is pending.
        Revision Candidate;
        /// The newest view uniform awaiting publication, or null when none is pending.
        rhi::BufferHandle CandidateView{};
        /// CPU copy paired with CandidateView, read by detail selection.
        TerrainView CandidateCamera{};
        /// Binding sets for the revision and view Poll will publish next, one per palette.
        foundation::Array<rhi::BindingSetHandle> CandidateSets;
        /// Draws selected for the view Poll will publish next. Record keeps using Published.Cut until then.
        DrawCut CandidateCut;
        /// Statistics of the selection behind CandidateCut.
        TerrainLodStatistics CandidateLod{};
        /// True once CandidateCut holds the selection for the newest revision and view.
        bool HasCandidateCut = false;
        /// Reused by every cut.
        DrawScratch Scratch;
    };

    [[nodiscard]] TerrainRenderStatus pollCreation(rhi::DeviceHandle device) noexcept;
    [[nodiscard]] TerrainRenderStatus
    buildCandidateSets(rhi::DeviceHandle device, const Revision& revision, rhi::BufferHandle viewUniform) noexcept;
    [[nodiscard]] TerrainRenderStatus
    selectCandidateCut(rhi::DeviceHandle device, Revision& inoutRevision, const TerrainView& camera) noexcept;
    void publish(rhi::DeviceHandle device) noexcept;
    void discardCandidates(rhi::DeviceHandle device) noexcept;
    void discardCandidateDraws(rhi::DeviceHandle device) noexcept;
    [[nodiscard]] static TerrainRenderStatus buildCut(rhi::DeviceHandle device,
                                                      const Revision& revision,
                                                      foundation::uint32 maximumCommands,
                                                      DrawScratch& inoutScratch,
                                                      DrawCut& inoutCut) noexcept;
    [[nodiscard]] static TerrainRenderStatus buildCommands(const Revision& revision,
                                                           foundation::uint32 maximumCommands,
                                                           DrawScratch& inoutScratch,
                                                           DrawCut& inoutCut) noexcept;
    [[nodiscard]] static TerrainRenderStatus
    buildMergedIndices(const Revision& revision, DrawScratch& inoutScratch, DrawCut& inoutCut) noexcept;
    [[nodiscard]] static foundation::usize getCutSize(const Revision& revision) noexcept;
    [[nodiscard]] static TerrainLodDraw getCutPatch(const Revision& revision, foundation::usize index) noexcept;
    static void destroyCut(rhi::DeviceHandle device, DrawCut& inoutCut) noexcept;
    static void destroySets(rhi::DeviceHandle device, foundation::Array<rhi::BindingSetHandle>& inoutSets) noexcept;
    static void destroyRevision(rhi::DeviceHandle device, Revision& inoutRevision) noexcept;

    State mState;
};
} // namespace ludus::graphics::terrain
