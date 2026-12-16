#pragma once

/// @file
/// CPU preparation of terrain slice T2: turn one decoded cooked page (Ludus::ContentTerrain) into fixed-footprint
/// render patches with one shared 16-bit index pattern. Positions are relative to a caller-chosen render anchor,
/// subtracted in signed 64-bit lattice units and binary64 before narrowing to binary32. Material coordinates keep a
/// persistent phase from global sample addresses, so moving the anchor does not move textures. Contracts:
/// the coordinates section of docs/architecture/terrain.md and docs/modules/graphics/terrain.md.

#include <ludus/foundation/base/core.h>

#include <ludus/content/terrain/terrain_cook.h>
#include <ludus/content/terrain/terrain_materials.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::graphics::terrain
{
/// Version of the TerrainVertex record and the patch index order. Bump when either changes.
inline constexpr foundation::uint32 TERRAIN_PATCH_MESH_LAYOUT_VERSION = 1;
/// Largest cells per patch edge; (cells + 1) squared vertices must fit 16-bit indices.
inline constexpr foundation::uint32 MAX_TERRAIN_RENDER_PATCH_CELLS = 128;
/// Default patch edge in cells, the architecture's 32-cell render patch.
inline constexpr foundation::uint32 DEFAULT_TERRAIN_RENDER_PATCH_CELLS = content::terrain::DEFAULT_TERRAIN_PATCH_CELLS;
/// Default material phase period in samples on each axis.
inline constexpr foundation::uint32 DEFAULT_TERRAIN_MATERIAL_PHASE_SAMPLES = 1024;
/// Largest admitted distance, in metres on any axis, between a prepared vertex and the render anchor. Binary32 keeps
/// a spacing of at most 2^-8 m (about 4 mm) below this distance.
inline constexpr foundation::float64 MAX_TERRAIN_ANCHOR_OFFSET_METRES = 32768;
/// Largest material phase period in metres; binary32 material coordinates keep about 1 mm steps below it.
inline constexpr foundation::float64 MAX_TERRAIN_MATERIAL_PHASE_METRES = 8192;

/// Outcome of terrain render preparation and of the static renderer.
enum class TerrainRenderStatus : foundation::uint8
{
    /// The operation completed and wrote its outputs.
    Success,
    /// A layout, address, anchor or description field is invalid.
    InvalidArgument,
    /// Output or input storage has the wrong size, or a required input is empty.
    InvalidStorage,
    /// A vertex or material coordinate exceeds the declared anchor or phase range.
    CoordinateOutOfRange,
    /// The revision needs more patches, palettes, materials or bytes than the adapter or device admits.
    CapacityExceeded,
    /// Engine memory allocation failed.
    AllocationFailed,
    /// A cooked manifest or page failed validation, or a page does not belong to the layout.
    MalformedPage,
    /// A palette names a material without a texture, or the weights do not match the patch grid.
    PaletteMismatch,
    /// The device or a resource is not ready, or no view has been set; retry later.
    NotReady,
    /// The device's raster profile lacks a required format, draw or vertex capability.
    Unsupported,
    /// The device rejected a resource, pipeline or draw.
    DeviceFailure,
    /// The device was lost; recreate the renderer on a new device.
    DeviceLost,
};

/// One prepared terrain vertex, as the renderer_terrain_static recipe reads it. 48 bytes, no padding.
struct TerrainVertex final
{
    /// Position in metres relative to the render anchor; +Y is elevation.
    foundation::math::Vector3 PositionAnchor{};
    /// Unit smooth shading normal: normalize(cross(tangentZ, tangentX)) from central height differences, one-sided
    /// at the terrain domain boundary, as the Editor's terrain mesh computes it.
    foundation::math::Vector3 NormalWorld{0, 1, 0};
    /// Persistent material coordinate in metres along X and Z, wrapped every material phase period.
    foundation::math::Vector2 MaterialMetres{};
    /// Palette channel weights in [0, 1], summing to one.
    foundation::math::Vector4 Weights{1, 0, 0, 0};
};
/// Bytes between TerrainVertex records in a vertex buffer.
inline constexpr foundation::uint32 TERRAIN_VERTEX_STRIDE_BYTES = 48;
/// Byte offset of TerrainVertex::PositionAnchor.
inline constexpr foundation::uint32 TERRAIN_VERTEX_POSITION_OFFSET = 0;
/// Byte offset of TerrainVertex::NormalWorld.
inline constexpr foundation::uint32 TERRAIN_VERTEX_NORMAL_OFFSET = 12;
/// Byte offset of TerrainVertex::MaterialMetres.
inline constexpr foundation::uint32 TERRAIN_VERTEX_MATERIAL_OFFSET = 24;
/// Byte offset of TerrainVertex::Weights.
inline constexpr foundation::uint32 TERRAIN_VERTEX_WEIGHTS_OFFSET = 32;
static_assert(sizeof(TerrainVertex) == TERRAIN_VERTEX_STRIDE_BYTES, "TerrainVertex must be tightly packed");

/// Render anchor: the origin that prepared positions subtract.
struct TerrainRenderAnchor final
{
    /// Global lattice sample at the anchor. World X and Z of sample s are s times the revision spacing.
    content::terrain::TerrainSampleAddress Sample{};
    /// Elevation of the anchor in metres, in the revision's height frame.
    foundation::float64 HeightMetres = 0;
};

/// How pages divide into render patches and how material coordinates repeat.
struct TerrainPatchMeshLayout final
{
    /// Cells per patch edge, 1 through MAX_TERRAIN_RENDER_PATCH_CELLS, dividing the revision's cells per page.
    foundation::uint32 CellsPerPatch = DEFAULT_TERRAIN_RENDER_PATCH_CELLS;
    /// Material coordinates wrap every this many samples on each axis. A positive multiple of CellsPerPatch;
    /// times the spacing at most MAX_TERRAIN_MATERIAL_PHASE_METRES. Choose it so the period in metres is a whole
    /// multiple of every material's repeat length, or textures show a seam at the wrap.
    foundation::uint32 MaterialPhaseSamples = DEFAULT_TERRAIN_MATERIAL_PHASE_SAMPLES;
};

/// Patch counts of a revision under a TerrainPatchMeshLayout.
struct TerrainPatchGrid final
{
    /// Patches along each axis of one page.
    foundation::uint32 PatchesPerPageAxis = 0;
    /// Patches along X over the whole revision.
    foundation::uint32 PatchesX = 0;
    /// Patches along Z over the whole revision.
    foundation::uint32 PatchesZ = 0;
    /// Vertices of one patch: (CellsPerPatch + 1) squared.
    foundation::usize VerticesPerPatch = 0;
    /// Indices of one patch: six per cell.
    foundation::usize IndicesPerPatch = 0;
};

/// @brief Validate a mesh layout against a revision and count its patches.
/// @param revision Layout from TryReadTerrainManifest.
/// @param mesh Patch size and material phase.
/// @param outGrid Written only on Success.
/// @return Success, or InvalidArgument when the patch size does not divide the page, the phase period is not a
///         multiple of the patch size or exceeds MAX_TERRAIN_MATERIAL_PHASE_METRES.
[[nodiscard]] TerrainRenderStatus TryGetTerrainPatchGrid(const content::terrain::TerrainRevisionLayout& revision,
                                                         const TerrainPatchMeshLayout& mesh,
                                                         TerrainPatchGrid& outGrid) noexcept;

/// @brief Write the shared index pattern of one patch: a triangle list in row-major cell order.
///
/// Each cell splits along its (0,0)-(1,1) diagonal into (minimum, maximum, +X) and (minimum, +Z, maximum), the
/// upward-wound canonical triangles that TryExportTerrainTileMesh and the CPU queries use. Vertex v of a patch is
/// sample (v mod (cells + 1), v div (cells + 1)) from its minimum corner.
/// @param cellsPerPatch 1 through MAX_TERRAIN_RENDER_PATCH_CELLS.
/// @param outIndices Exactly 6 * cellsPerPatch^2 entries; unchanged on failure.
/// @return Success, InvalidArgument or InvalidStorage.
[[nodiscard]] TerrainRenderStatus
TryBuildTerrainPatchIndices(foundation::uint32 cellsPerPatch,
                            foundation::BorrowedView<foundation::uint16> outIndices) noexcept;

/// @brief Prepare the vertices of one patch of a decoded page.
///
/// Positions subtract the anchor's lattice address in int64 before scaling by the spacing in binary64, then
/// narrow; two pages prepared with one anchor give bit-identical positions on their shared edge. Normals read the
/// page halo, so a patch needs no neighbouring page. Material coordinates are (global sample mod phase) times the
/// spacing, independent of the anchor.
/// @param revision Layout of the manifest that @p page belongs to.
/// @param page A page decoded by TryReadTerrainPage from that manifest.
/// @param patchColumn Patch column within the page, below TerrainPatchGrid::PatchesPerPageAxis.
/// @param patchRow Patch row within the page.
/// @param mesh Mesh layout accepted by TryGetTerrainPatchGrid.
/// @param anchor Render anchor shared by every patch drawn with one view.
/// @param sampleWeights Empty for channel zero everywhere, or VerticesPerPatch quantized weights of this patch,
///        row-major from its minimum corner, as one patch block of TryBuildTerrainPatchPalettes.
/// @param outVertices Exactly VerticesPerPatch records, in index-pattern order; unchanged on failure.
/// @return Success, InvalidArgument, InvalidStorage, MalformedPage for a page outside the layout,
///         CoordinateOutOfRange beyond MAX_TERRAIN_ANCHOR_OFFSET_METRES, or PaletteMismatch for weights that do
///         not sum to TERRAIN_MATERIAL_WEIGHT_ONE.
[[nodiscard]] TerrainRenderStatus
TryPrepareTerrainPatchVertices(const content::terrain::TerrainRevisionLayout& revision,
                               const content::terrain::TerrainPage& page,
                               foundation::uint32 patchColumn,
                               foundation::uint32 patchRow,
                               const TerrainPatchMeshLayout& mesh,
                               const TerrainRenderAnchor& anchor,
                               foundation::BorrowedView<const content::terrain::TerrainMaterialWeights> sampleWeights,
                               foundation::BorrowedView<TerrainVertex> outVertices) noexcept;

/// Perspective camera in binary64 world coordinates for checked anchor-relative projection construction.
struct TerrainCameraDescription final
{
    /// Camera eye position in world metres.
    foundation::math::Vector3d EyeWorld{};
    /// Camera look-at target position in world metres.
    foundation::math::Vector3d TargetWorld{};
    /// World up hint vector; must not be parallel to the view direction.
    foundation::math::Vector3d UpHintWorld{0, 1, 0};
    /// Vertical field of view in radians, strictly between 0 and pi.
    foundation::float64 VerticalFovRadians = 0;
    /// Positive viewport aspect ratio (width divided by height).
    foundation::float64 AspectRatio = 0;
    /// Positive near clip distance in metres.
    foundation::float64 NearPlaneMetres = 0;
    /// Far clip distance in metres, strictly greater than NearPlaneMetres.
    foundation::float64 FarPlaneMetres = 0;
};

/// @brief Express a binary64 world position, such as a camera eye, relative to the render anchor.
///
/// Build the view matrix from anchor-relative eye and target positions, so the GPU never sees large world
/// coordinates. World X and Z of global sample s are s times the revision spacing.
/// @param revision Revision whose spacing places the anchor.
/// @param anchor Render anchor of the prepared patches.
/// @param positionWorld Finite world position in metres.
/// @param outPositionAnchor Written only on Success.
/// @return Success, InvalidArgument for a non-finite input, or CoordinateOutOfRange beyond
///         MAX_TERRAIN_ANCHOR_OFFSET_METRES.
[[nodiscard]] TerrainRenderStatus TryGetTerrainAnchorPosition(const content::terrain::TerrainRevisionLayout& revision,
                                                              const TerrainRenderAnchor& anchor,
                                                              const foundation::math::Vector3d& positionWorld,
                                                              foundation::math::Vector3& outPositionAnchor) noexcept;

/// @brief Snap a world position to the nearest grid anchor in anchor-relative metres.
///
/// Computes (positionWorld - anchorWorld) in binary64, snaps each component to the nearest multiple of
/// @p gridSpacingMetres, and narrows that grid multiple to binary32. Choose a power-of-two spacing so the snapped
/// offset is exact in binary32 and mesh-space subtraction (TerrainView::GridAnchorAnchor) introduces no rounding
/// error. Pass the result to both TryBuildTerrainAnchorToClip and TerrainView::GridAnchorAnchor to preserve subpixel
/// motion across the full MAX_TERRAIN_ANCHOR_OFFSET_METRES range without reloading vertex buffers.
/// @param revision Revision whose spacing places @p anchor.
/// @param anchor Render anchor of the prepared patches.
/// @param positionWorld Finite world position (typically the camera eye) in metres.
/// @param gridSpacingMetres Positive finite grid spacing in metres, at most MAX_TERRAIN_ANCHOR_OFFSET_METRES.
/// @param outGridAnchorAnchor Written only on Success.
/// @return Success, InvalidArgument for non-finite or non-positive inputs, or CoordinateOutOfRange when the snapped
///         offset exceeds MAX_TERRAIN_ANCHOR_OFFSET_METRES.
[[nodiscard]] TerrainRenderStatus TryChooseTerrainGridAnchor(const content::terrain::TerrainRevisionLayout& revision,
                                                             const TerrainRenderAnchor& anchor,
                                                             const foundation::math::Vector3d& positionWorld,
                                                             foundation::float64 gridSpacingMetres,
                                                             foundation::math::Vector3& outGridAnchorAnchor) noexcept;

/// @brief Build a reverse-Z perspective clip matrix using checked binary64 subtraction before narrowing.
///
/// Subtracts (anchorWorld + gridAnchorAnchor) from EyeWorld and TargetWorld in binary64, constructs the
/// right-handed look-at view matrix and finite reverse-Z perspective projection in binary64, multiplies them in
/// binary64, and narrows the final matrix to binary32. Pass a zero @p gridAnchorAnchor for ordinary anchor-local
/// draws, or pair a snapped grid anchor from TryChooseTerrainGridAnchor with TerrainView::GridAnchorAnchor.
/// @param revision Revision whose spacing places @p anchor.
/// @param anchor Render anchor of the prepared patches.
/// @param gridAnchorAnchor Optional mesh-space grid anchor offset in anchor-relative metres.
/// @param camera Perspective camera in binary64 world coordinates.
/// @param outAnchorToClip Written only on Success.
/// @return Success, InvalidArgument for invalid or degenerate layout/camera parameters, or CoordinateOutOfRange when
///         the eye offset from the effective anchor exceeds MAX_TERRAIN_ANCHOR_OFFSET_METRES.
[[nodiscard]] TerrainRenderStatus TryBuildTerrainAnchorToClip(const content::terrain::TerrainRevisionLayout& revision,
                                                              const TerrainRenderAnchor& anchor,
                                                              const foundation::math::Vector3& gridAnchorAnchor,
                                                              const TerrainCameraDescription& camera,
                                                              foundation::math::Matrix4& outAnchorToClip) noexcept;
} // namespace ludus::graphics::terrain
