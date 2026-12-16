#pragma once

// Shared T2 motion-precision study fixture and float64 reference oracles (issue #3444, #1199 comment of
// 2026-12-01). Free of Catch2 and of RHI device calls, so the CPU unit suite, the native Metal/Vulkan/D3D12
// GPU suite, the Editor saved-World viewport test, and the installed-SDK native and browser consumer all
// evaluate the exact same cooked two-tile shared edge, small instanced/baked marker mesh, camera trajectory,
// pre-declared screen-space tolerance, and float64 projection oracle.
//
// Thanks to Benjamin Supnik, "Fixing Camera Shake on Single Precision GPUs", sections "Fixing Large Meshes"
// and "Fixing Hardware Instancing" (2018, https://hacksoflife.blogspot.com/2018/01/fixing-camera-shake-on-
// single-precision.html), which motivates the anchor-before-rotation subtraction and instanced control.

#include <ludus/foundation/base/core.h>

#include <ludus/content/terrain/terrain_materials.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/terrain/terrain_patch_mesh.h>
#include <ludus/graphics/terrain/terrain_static_renderer.h>

#include "terrain_test_fixtures.h"

namespace ludus::graphics::terrain::testing
{
/// Target viewport width in physical pixels (320 * 192 * 4 = 245,760 B < 256 KiB RHI transfer slice, 1280 B/row).
inline constexpr foundation::uint32 MOTION_VIEW_WIDTH = 320;
/// Target viewport height in physical pixels.
inline constexpr foundation::uint32 MOTION_VIEW_HEIGHT = 192;
/// Rgba8Unorm channels per pixel.
inline constexpr foundation::usize MOTION_IMAGE_CHANNELS = 4;
/// Tightly packed row stride in bytes.
inline constexpr foundation::usize MOTION_IMAGE_ROW_BYTES =
    foundation::usize{MOTION_VIEW_WIDTH} * MOTION_IMAGE_CHANNELS;
/// Full readback image size in bytes.
inline constexpr foundation::usize MOTION_IMAGE_BYTES = MOTION_IMAGE_ROW_BYTES * MOTION_VIEW_HEIGHT;
/// Focal length in pixels (640 px at 320x192, matching the 2:1 focal-to-width ratio of 960 px at 480 px height).
inline constexpr foundation::float64 MOTION_FOCAL_PIXELS = 640;
/// Near clip plane in metres.
inline constexpr foundation::float64 MOTION_NEAR_METRES = 0.25;
/// Far clip plane in metres.
inline constexpr foundation::float64 MOTION_FAR_METRES = 2000;
/// Lateral step per frame in metres (0.25 mm, ~0.12 px/step at 2 m forward and 960 px focal length).
inline constexpr foundation::float64 MOTION_LATERAL_STEP_METRES = 0.00025;
/// Slow yaw increment per step in radians (~0.14 px/step at 960 px focal length).
inline constexpr foundation::float64 MOTION_YAW_STEP_RADIANS = 0.00015;
/// Base oblique yaw in radians (matches the #1199 CPU arithmetic control).
inline constexpr foundation::float64 MOTION_BASE_YAW_RADIANS = 0.17;
/// Oblique downward pitch in radians.
inline constexpr foundation::float64 MOTION_PITCH_RADIANS = -0.38;
/// Camera elevation in metres above the shared edge base.
inline constexpr foundation::float64 MOTION_EYE_HEIGHT_METRES = 0.8;
/// Camera Z coordinate in metres (2 m south of the landmark at Z = 8 m).
inline constexpr foundation::float64 MOTION_EYE_Z_METRES = 10;
/// Landmark Z coordinate in metres along the shared indexed edge.
inline constexpr foundation::float64 MOTION_LANDMARK_Z_METRES = 8;
/// Shared indexed edge X coordinate for the far-origin test (50 km).
inline constexpr foundation::float64 MOTION_FAR_EDGE_X_METRES = 50000;
/// Cells per page edge for each of the two cooked tiles sharing the indexed edge.
inline constexpr foundation::uint32 MOTION_PAGE_CELLS = 16;
/// Pages along X (two tiles sharing one indexed edge along X = EdgeX).
inline constexpr foundation::uint32 MOTION_PAGES_X = 2;
/// Pages along Z.
inline constexpr foundation::uint32 MOTION_PAGES_Z = 1;
/// Horizontal lattice spacing in metres.
inline constexpr foundation::float32 MOTION_SPACING_METRES = 1;
/// Height quantization quantum in metres (1/64 m, matching docs/architecture/terrain.md).
inline constexpr foundation::float32 MOTION_HEIGHT_QUANTUM_METRES = 0.015625F;
/// Material phase period in samples (whole multiple of patch size).
inline constexpr foundation::uint32 MOTION_MATERIAL_PHASE_SAMPLES = 32;
/// Anchor grid spacing chosen from the 32-cell render patch and subpixel budget.
inline constexpr foundation::float64 MOTION_GRID_ANCHOR_SPACING_METRES = 32;
/// Admitted large anchor offset tested to expose cancellation inside MAX_TERRAIN_ANCHOR_OFFSET_METRES.
inline constexpr foundation::int64 MOTION_LARGE_OFFSET_ANCHOR_SAMPLE_X = 20000;
/// First scanline (inclusive) of the slanted shared-edge measurement band.
inline constexpr foundation::uint32 MOTION_EDGE_BAND_TOP = 24;
/// Last scanline (exclusive) of the slanted shared-edge measurement band (144 rows, ~0.0069 px/flip).
inline constexpr foundation::uint32 MOTION_EDGE_BAND_BOTTOM = 168;
/// First scanline (inclusive) of the tilted small-mesh left-edge measurement band.
inline constexpr foundation::uint32 MOTION_MARKER_BAND_TOP = 16;
/// Last scanline (exclusive) of the tilted small-mesh left-edge measurement band (64 unoccluded rows, ~0.0156 px/flip).
inline constexpr foundation::uint32 MOTION_MARKER_BAND_BOTTOM = 80;
/// Pre-declared screen-space tolerance for continuous CPU vertex projection (pixels per step).
/// Chosen before running: < 0.05 px is well below the ~0.12-0.24 px per-step motion so held intervals stay zero.
inline constexpr foundation::float64 MOTION_CPU_STEP_TOLERANCE_PIXELS = 0.05;
/// Pre-declared screen-space tolerance for GPU rasterized edge-centroid trajectory and step error against
/// the exact binary64 pixel-center rasterization of the same stored triangles (pixels).
inline constexpr foundation::float64 MOTION_GPU_STEP_TOLERANCE_PIXELS = 0.05;
/// Pre-declared screen-space tolerance for GPU edge-centroid step error against the continuous binary64 edge
/// line (includes the inherent 1-sample-per-pixel rasterization ripple over the slanted 320-row band).
inline constexpr foundation::float64 MOTION_GPU_CONTINUOUS_STEP_TOLERANCE_PIXELS = 0.1;
/// Two solid tile materials (west red, east blue) plus the small marker mesh (green).
inline constexpr foundation::usize MOTION_MATERIAL_COUNT = 2;
/// Corners of the tilted small marker quad.
inline constexpr foundation::usize MOTION_MARKER_VERTEX_COUNT = 4;
/// Indices of the tilted small marker quad (two triangles).
inline constexpr foundation::usize MOTION_MARKER_INDEX_COUNT = 6;
/// Solid RGBA colors: west tile red, east tile blue, small marker green.
using MotionColor = foundation::StaticArray<foundation::uint8, MOTION_IMAGE_CHANNELS>;
extern const foundation::StaticArray<MotionColor, MOTION_MATERIAL_COUNT> MOTION_TILE_COLORS;
extern const foundation::StaticArray<foundation::uint16, MOTION_MATERIAL_COUNT> MOTION_TILE_MATERIAL_IDS;
extern const MotionColor MOTION_MARKER_COLOR;

/// T2 tile-to-view representation under evaluation.
enum class MotionTransformMode : foundation::uint8
{
    /// Ordinary TerrainStaticRenderer draw: TryGetTerrainAnchorPosition narrowed to binary32, then binary32 LookAt.
    OrdinaryFloat32,
    /// Terrain design's checked per-view subtraction in binary64 before narrowing AnchorToClip (GridAnchor = 0).
    CheckedFloat64View,
    /// Grid anchor subtracted in mesh space before GPU rotation, with residual translation in CPU binary64.
    MeshGridAnchorFloat64,
};

/// Detail lost during cooking/baking, recorded separately from motion precision.
struct MotionCookingReport final
{
    /// Maximum |decodedHeight - sourceHeight| over all samples of the two cooked tiles (metres).
    foundation::float64 MaximumTerrainHeightLossMetres = 0;
    /// Maximum |bakedVertex - sourceVertex| when baking the 50 km offset into binary32 mesh vertices (metres).
    foundation::float64 BakedMarkerVertexLossMetres = 0;
    /// Maximum |instancedLocalVertex - sourceLocalVertex| for the small instanced mesh (metres).
    foundation::float64 InstancedMarkerVertexLossMetres = 0;
};

/// Cooked two-tile scene sharing one indexed edge at EdgeXMetres.
struct MotionTerrainFixture final
{
    /// World X coordinate of the shared indexed edge (0 m or 50,000 m).
    foundation::float64 EdgeXMetres = 0;
    /// Cooked two-page revision (PagesX = 2, PagesZ = 1, CellsPerPage = 16).
    CookedFixture Cooked;
    /// Decoded heights along the shared indexed edge (MOTION_PAGE_CELLS + 1 samples, row 0..16).
    foundation::Array<foundation::float64> SharedEdgeHeightsMetres;
    /// Patch layout (CellsPerPatch = 16, one patch per page).
    TerrainPatchMeshLayout Mesh{};
    /// One palette per patch (west tile material 1, east tile material 2).
    foundation::Array<content::terrain::TerrainPatchPalette> Palettes;
    /// Solid channel-0 weights per vertex.
    foundation::Array<content::terrain::TerrainMaterialWeights> Weights;
    /// Cooking/baking detail loss recorded separately.
    MotionCookingReport Cooking{};
};

/// Small marker quad stored either in local coordinates (with instance translation) or with X baked into binary32.
struct MotionMarkerMesh final
{
    /// Stored binary32 vertex positions (local space for instanced, world space for baked control).
    foundation::StaticArray<foundation::math::Vector3, MOTION_MARKER_VERTEX_COUNT> Vertices{};
    /// World translation in binary64 (non-zero for instanced, zero for baked control).
    foundation::math::Vector3d InstanceTranslationWorld{};
    /// Exact binary64 world positions of the stored geometry (used by the float64 projection oracle).
    foundation::StaticArray<foundation::math::Vector3d, MOTION_MARKER_VERTEX_COUNT> StoredWorldVertices{};
    /// Two upward/front-facing triangles.
    foundation::StaticArray<foundation::uint16, MOTION_MARKER_INDEX_COUNT> Indices{};
};

/// One step of the close, oblique camera pass (outbound +X crossing the anchor boundary, then return -X).
struct MotionCameraStep final
{
    /// Frame index in [0, 2 * halfSteps].
    foundation::uint32 FrameIndex = 0;
    /// Binary64 perspective camera description.
    TerrainCameraDescription Camera{};
    /// True when EyeWorld.X >= EdgeXMetres (east side of the anchor boundary).
    bool IsEastOfBoundary = false;
    /// Continuous binary64 projected X of the shared edge averaged over [MOTION_EDGE_BAND_TOP,
    /// MOTION_EDGE_BAND_BOTTOM).
    foundation::float64 ReferenceEdgeContinuousX = 0;
    /// Binary64 pixel-center rasterized edge X averaged over the same band.
    foundation::float64 ReferenceEdgeRasterX = 0;
    /// Continuous binary64 projected X of the small marker's left edge over the marker band.
    foundation::float64 ReferenceMarkerContinuousX = 0;
    /// Binary64 pixel-center rasterized marker left-edge X over the marker band.
    foundation::float64 ReferenceMarkerRasterX = 0;
};

/// Summary of one GPU readback frame along the shared edge (and optionally the small marker mesh).
struct MotionFrameMeasurement final
{
    /// Measured row-averaged shared-edge X in pixels.
    foundation::float64 EdgeX = 0;
    /// Scanlines in [MOTION_EDGE_BAND_TOP, MOTION_EDGE_BAND_BOTTOM) with a valid west->east transition.
    foundation::uint32 EdgeCheckedRows = 0;
    /// Background/sky pixels appearing between west (red) and east (blue) tiles on checked rows.
    foundation::uint32 SharedEdgeGapPixels = 0;
    /// Missing/non-tile pixels in the interior of either tile along the checked band.
    foundation::uint32 InteriorMissingPixels = 0;
    /// Measured row-averaged small-marker left-edge X in pixels (valid when MarkerCheckedRows > 0).
    foundation::float64 MarkerX = 0;
    /// Scanlines in [MOTION_MARKER_BAND_TOP, MOTION_MARKER_BAND_BOTTOM) with a valid marker left edge.
    foundation::uint32 MarkerCheckedRows = 0;
};

/// Aggregate trajectory statistics across an entire camera pass.
struct MotionPassSummary final
{
    /// Frames evaluated.
    foundation::uint32 Frames = 0;
    /// Number of anchor boundary crossings observed (+X and -X).
    foundation::uint32 BoundaryCrossings = 0;
    /// Held intervals (consecutive frames with |dx| < 1e-6 px in continuous mode, or 0 pixel flips in GPU mode).
    foundation::uint32 HeldIntervals = 0;
    /// Largest |x_measured - x_reference_continuous| over all frames (pixels).
    foundation::float64 MaxPositionErrorContinuousPixels = 0;
    /// Largest |x_measured - x_reference_raster| over all frames (pixels).
    foundation::float64 MaxPositionErrorRasterPixels = 0;
    /// Largest |dx_measured - dx_reference_raster| over all step intervals (pixels).
    foundation::float64 MaxStepErrorRasterPixels = 0;
    /// Largest |dx_measured - dx_reference_continuous| over all step intervals (pixels).
    foundation::float64 MaxStepErrorContinuousPixels = 0;
    /// Total shared-edge gap pixels summed across all frames (must be 0).
    foundation::uint32 TotalSharedEdgeGapPixels = 0;
    /// Total interior missing pixels summed across all frames (must be 0).
    foundation::uint32 TotalInteriorMissingPixels = 0;
    /// Minimum checked rows per frame (must equal band height).
    foundation::uint32 MinimumCheckedRows = 0;
    /// First and last measured landmark X coordinates (pixels) for trajectory reporting.
    foundation::float64 FirstX = 0;
    foundation::float64 PeakX = 0;
    foundation::float64 LastX = 0;
};

/// Result of verifying render-origin-move invariants (addresses, UV phase, normals, seam, CPU collision).
struct MotionInvariantReport final
{
    bool AreAddressesFixed = false;
    bool IsMaterialPhaseFixed = false;
    bool AreNormalsFixed = false;
    bool IsSharedEdgeBitIdentical = false;
    bool AreCollisionSamplesFixed = false;
    foundation::usize SharedEdgeVerticesChecked = 0;
    foundation::usize CollisionQueriesChecked = 0;
};

/// @brief Compute the vertical FOV (radians) for MOTION_VIEW_HEIGHT and MOTION_FOCAL_PIXELS.
[[nodiscard]] foundation::float64 GetMotionVerticalFovRadians() noexcept;

/// @brief Return the tile-local render anchor on the west or east side of the anchor boundary at EdgeX.
[[nodiscard]] TerrainRenderAnchor GetMotionBoundaryAnchor(bool isFarOrigin, bool isEastOfBoundary) noexcept;

/// @brief Cook the two 16-cell tiles sharing one indexed edge at @p isFarOrigin ? 50,000 m : 0 m.
[[nodiscard]] bool TryBuildMotionTerrainFixture(bool isFarOrigin, MotionTerrainFixture& outFixture) noexcept;

/// @brief Build the small marker quad placed by instance translation (isBaked = false) or baked into binary32
///        representable vertices (isBaked = true), recording baking detail loss in @p inoutCooking.
void BuildMotionMarkerMesh(foundation::float64 edgeXMetres,
                           bool isBaked,
                           MotionMarkerMesh& outMesh,
                           MotionCookingReport& inoutCooking) noexcept;

/// @brief Build the close, oblique camera pass (halfSteps outbound +X crossing EdgeX, halfSteps return -X)
///        and evaluate the exact binary64 continuous and pixel-center raster references for every frame.
[[nodiscard]] bool TryBuildMotionCameraPass(const MotionTerrainFixture& fixture,
                                            const MotionMarkerMesh& marker,
                                            foundation::uint32 halfSteps,
                                            foundation::Array<MotionCameraStep>& outSteps) noexcept;

/// @brief Build a TerrainView for a camera step using one of the three T2 representations.
[[nodiscard]] TerrainRenderStatus TryBuildMotionTerrainView(const MotionTerrainFixture& fixture,
                                                            const TerrainRenderAnchor& anchor,
                                                            MotionTransformMode mode,
                                                            foundation::float64 gridSpacingMetres,
                                                            const TerrainCameraDescription& camera,
                                                            TerrainView& outView) noexcept;

/// @brief Measure shared-edge position, shared-edge coverage, and optional small-marker left-edge position
///        from a top-row-first 640x480 Rgba8Unorm GPU readback image.
[[nodiscard]] MotionFrameMeasurement MeasureMotionFrame(foundation::BorrowedView<const foundation::uint8> pixels,
                                                        bool shouldMeasureMarker) noexcept;

/// @brief Aggregate per-frame measurements against the binary64 reference trajectory.
[[nodiscard]] MotionPassSummary SummarizeMotionPass(foundation::BorrowedView<const MotionCameraStep> steps,
                                                    foundation::BorrowedView<const MotionFrameMeasurement> measurements,
                                                    bool isMarkerTrajectory) noexcept;

/// @brief Run the CPU binary32-arithmetic control over a camera pass for a chosen anchor and transform mode.
[[nodiscard]] MotionPassSummary
EvaluateMotionCpuControl(const MotionTerrainFixture& fixture,
                         const TerrainRenderAnchor& anchor,
                         MotionTransformMode mode,
                         foundation::float64 gridSpacingMetres,
                         foundation::BorrowedView<const MotionCameraStep> steps) noexcept;

/// @brief Run the CPU binary32-arithmetic control for the small marker mesh (ordinary WorldToClip * M vs
///        checked float64 instance subtraction / mesh-space grid anchor subtraction).
[[nodiscard]] MotionPassSummary
EvaluateMarkerCpuControl(const MotionMarkerMesh& marker,
                         foundation::float64 anchorXMetres,
                         bool shouldSubtractBeforeRotation,
                         foundation::BorrowedView<const MotionCameraStep> steps) noexcept;

/// @brief Verify that moving the render anchor preserves tile/sample addresses, UV phase, normals,
///        bit-identical shared-edge vertices, and CPU collision samples/raycasts.
[[nodiscard]] bool TryVerifyMotionAnchorInvariants(const MotionTerrainFixture& fixture,
                                                   const TerrainRenderAnchor& westAnchor,
                                                   const TerrainRenderAnchor& eastAnchor,
                                                   MotionInvariantReport& outReport) noexcept;
} // namespace ludus::graphics::terrain::testing
