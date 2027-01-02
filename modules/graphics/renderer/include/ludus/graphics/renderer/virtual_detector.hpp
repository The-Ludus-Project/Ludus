#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/rhi/raster.h>

#include <ludus/graphics/renderer/virtual_detector_layout.h>
#include <ludus/graphics/renderer/wave_tracing.hpp>

/// @file
/// The virtual detector: a passive window in a scene whose cells hold the complex field and the relative power of one
/// coherent source behind absorbing half-planes and planar masks. It is not a camera: no view, exposure or colour
/// enters a measurement. docs/development/render-graph-diffraction-templates.md, "Measure a field on a virtual
/// detector", owns the model and its limits.
namespace ludus::graphics::renderer
{
struct RenderGraphSceneDescription;
struct SceneShaderInputs;
/// Most cells of one detector.
inline constexpr foundation::uint32 MAX_VIRTUAL_DETECTOR_CELLS = LUDUS_DETECTOR_MAX_CELLS;
/// Most field samples over all cells of one detector.
inline constexpr foundation::uint32 MAX_VIRTUAL_DETECTOR_SAMPLES = LUDUS_DETECTOR_MAX_SAMPLES;
/// Most samples along each axis of a cell's footprint.
inline constexpr foundation::uint32 MAX_VIRTUAL_DETECTOR_FOOTPRINT_SAMPLES = LUDUS_DETECTOR_MAX_FOOTPRINT_SAMPLES;
/// Most edges of analytic half-planes and planar masks that one measurement adds.
inline constexpr foundation::uint32 MAX_VIRTUAL_DETECTOR_EDGES = LUDUS_DETECTOR_MAX_EDGES;
/// Largest absolute coordinate of a detector's centre, and its largest width and height, in metres.
inline constexpr foundation::float32 MAX_VIRTUAL_DETECTOR_COORDINATE = 1000000;
/// How a measurement treats a path that meets a mesh, sphere or plane, whose diffraction the detector does not model.
enum class VirtualDetectorGeometry : foundation::uint8
{
    /// The sample is unresolved with VirtualDetectorStatus::UnmodelledGeometry.
    Reject,
    /// The geometry blocks that path and adds no diffracted field of its own. Its edges are missing from the result.
    BlockOnly,
};
/// Dimensionless sensitivity on the active rectangle, calibrated to unit mean over the full window.
enum class VirtualDetectorResponse : foundation::uint8
{
    UniformV1, ///< Equal sensitivity at every point.
    LinearXV1, ///< Twice the fraction of the window traversed along local X, from zero to two.
};
/// A detector window and its sampling. SceneShaderInputs::DetectorOrNull borrows one.
struct VirtualDetector final
{
    foundation::uint64 SourceId = 0;                  ///< Stable nonzero identity of the detector instance.
    foundation::math::Vector3 CenterWorld{};          ///< Window centre in metres.
    foundation::math::Vector3 AxisXWorld = {1, 0, 0}; ///< Unit axis of increasing columns.
    foundation::math::Vector3 AxisYWorld = {0, 1, 0}; ///< Unit axis of increasing rows, perpendicular to AxisXWorld.
    foundation::float32 WidthWorld = 1;               ///< Window size along AxisXWorld, in metres.
    foundation::float32 HeightWorld = 1;              ///< Window size along AxisYWorld, in metres.
    foundation::uint32 Columns = 1;                   ///< Cells along AxisXWorld.
    foundation::uint32 Rows = 1;                      ///< Cells along AxisYWorld.
    /// Midpoint samples along each axis of a cell, 1 to MAX_VIRTUAL_DETECTOR_FOOTPRINT_SAMPLES. One measures the power
    /// at the cell's centre. N > 1 weights |field|^2 by sensitivity over N by N samples of the cell's area and also
    /// samples the centre, whose complex field the cell keeps.
    foundation::uint32 FootprintSamples = 1;
    foundation::float32 WavelengthWorld = 0; ///< Wavelength of the measured field, in metres.
    VirtualDetectorGeometry Geometry = VirtualDetectorGeometry::Reject; ///< Treatment of unmodelled geometry.
    VirtualDetectorResponse Response =
        VirtualDetectorResponse::UniformV1; ///< Power response, independent of the field.
};
/// Why a detector was refused. No field is measured and the scene is not prepared.
enum class VirtualDetectorError : foundation::uint8
{
    None,       ///< The detector is valid, or the scene has none.
    Identity,   ///< SourceId is zero.
    Frame,      ///< The centre is outside MAX_VIRTUAL_DETECTOR_COORDINATE or the axes are not orthonormal.
    Window,     ///< The width or height is not positive or exceeds MAX_VIRTUAL_DETECTOR_COORDINATE.
    Cells,      ///< Columns times Rows is zero or exceeds MAX_VIRTUAL_DETECTOR_CELLS.
    Footprint,  ///< FootprintSamples is outside [1, MAX_VIRTUAL_DETECTOR_FOOTPRINT_SAMPLES], or Geometry is unknown.
    Samples,    ///< The cells and their footprints need more than MAX_VIRTUAL_DETECTOR_SAMPLES samples.
    Wavelength, ///< The wavelength is not positive and finite.
    WavelengthConflict, ///< The active source and detector specify different wavelengths.
    Response,           ///< Unknown sensitivity calibration.
};
/// Whether a cell holds a field, or why it does not. Every value above Measured is unresolved: its field and power are
/// zero and stand for no measurement. Values are the shader's LUDUS_DETECTOR_STATUS_* tags.
// NOLINTNEXTLINE(performance-enum-size): 32-bit shader tag.
enum class VirtualDetectorStatus : foundation::uint32
{
    Unwritten = LUDUS_DETECTOR_STATUS_UNWRITTEN,        ///< No pass wrote the cell.
    Measured = LUDUS_DETECTOR_STATUS_MEASURED,          ///< The cell holds a field.
    SourceCount = LUDUS_DETECTOR_STATUS_SOURCE_COUNT,   ///< The scene does not have exactly one lit analytic light.
    SourceKind = LUDUS_DETECTOR_STATUS_SOURCE_KIND,     ///< The light is neither a point nor a directional light.
    SourceExtent = LUDUS_DETECTOR_STATUS_SOURCE_EXTENT, ///< The light's angular radius or coherence width is not zero.
    EdgeCapacity = LUDUS_DETECTOR_STATUS_EDGE_CAPACITY, ///< More than MAX_VIRTUAL_DETECTOR_EDGES screen edges.
    VoxelGeometry = LUDUS_DETECTOR_STATUS_VOXEL_GEOMETRY, ///< The scene has a voxel grid, which no path tests.
    /// A mesh, sphere or plane blocks a path under VirtualDetectorGeometry::Reject.
    UnmodelledGeometry = LUDUS_DETECTOR_STATUS_UNMODELLED_GEOMETRY,
    /// Another half-plane or mask blocks one edge's path, so the field needs diffraction by two edges in a row.
    MultipleDiffraction = LUDUS_DETECTOR_STATUS_MULTIPLE_DIFFRACTION,
    EdgePlane = LUDUS_DETECTOR_STATUS_EDGE_PLANE, ///< The source or a sample lies in the plane of a screen.
    NearEdge = LUDUS_DETECTOR_STATUS_NEAR_EDGE,   ///< A point source or a sample is too few wavelengths from an edge.
    /// Binary32 world coordinates cannot resolve the phase of an edge path. Only the GPU reports it: the CPU reference
    /// measures the same sample in binary64.
    PhasePrecision = LUDUS_DETECTOR_STATUS_PHASE_PRECISION,
    QueryFailure = LUDUS_DETECTOR_STATUS_QUERY_FAILURE,   ///< A visibility query failed.
    FieldGeometry = LUDUS_DETECTOR_STATUS_FIELD_GEOMETRY, ///< The scene has a distance field, which no path tests.
};
/// The one coherent source that a detector measures.
struct VirtualDetectorSource final
{
    /// Measured, or the reason that leaves every cell unresolved: SourceCount, SourceKind, SourceExtent, EdgeCapacity,
    /// VoxelGeometry or FieldGeometry.
    VirtualDetectorStatus Status = VirtualDetectorStatus::SourceCount;
    /// Identity of the light, and so of the coherence group that all cells share. Zero for SourceCount, SourceKind and
    /// SourceExtent. The geometry reasons keep the light, which a graph with an estimator of its own can still use.
    foundation::uint64 LightId = 0;
    bool IsPlaneWave = false; ///< The light is directional: a unit plane wave.
    /// Position of a point light in metres, or the unit propagation direction of a directional light.
    foundation::math::Vector3 PositionOrDirectionWorld{};
};
/// One measured cell. Fields are relative to the field that the unobstructed source would give at the same point, so
/// they and RelativePower have no unit. Phases follow exp(-i k r).
struct VirtualDetectorCell final
{
    VirtualDetectorStatus Status = VirtualDetectorStatus::Unwritten; ///< Whether the values below are a measurement.
    foundation::math::Vector3d PositionWorld{};                      ///< Cell centre in metres.
    WaveField Field{};                                               ///< Total field at the centre.
    WaveField DiffractedField{}; ///< The edges' part of Field; the rest is the direct field, one or zero.
    foundation::float64 RelativePower =
        0; ///< Sensitivity-weighted mean |field|^2 over the footprint, see VirtualDetector::FootprintSamples.
    bool IsDirectVisible = false; ///< Nothing crosses the straight path from the source to the centre.
    /// Under VirtualDetectorGeometry::BlockOnly, geometry whose edges are not modelled blocked a path of the cell.
    bool HasBlockedPath = false;
    /// At least one screen edge was intentionally excluded from diffraction, never from visibility.
    bool HasOmittedEdges = false;
};
/// Check a detector's identity, frame, window, sampling and wavelength.
/// @return The first problem, or None.
[[nodiscard]] VirtualDetectorError ValidateVirtualDetector(const VirtualDetector& detector) noexcept;
/// Check the detector and reconcile its wavelength with the only active source and an optional graph value
/// in metres. Zero means unspecified for the source and graph only. A missing detector returns Identity.
/// Source-count and source-kind diagnostics remain with ResolveVirtualDetectorSource. Inputs are borrowed.
[[nodiscard]] VirtualDetectorError ValidateDetectorMeasurement(const SceneShaderInputs& inputs,
                                                               foundation::float32 graphWavelengthWorld = 0) noexcept;
/// Field samples of each cell: one for a point footprint, otherwise the centre and FootprintSamples squared.
[[nodiscard]] foundation::uint32 GetVirtualDetectorCellSamples(const VirtualDetector& detector) noexcept;
/// World position in metres of one sample. Sample 0 of a cell is its centre; the footprint's samples follow by rows.
/// @param detector Valid detector.
/// @param cellIndex Row * Columns + column. The first cell is at the corner opposite to both axes.
/// @param cellSample Sample within the cell, below GetVirtualDetectorCellSamples.
[[nodiscard]] foundation::math::Vector3d GetVirtualDetectorSamplePosition(const VirtualDetector& detector,
                                                                          foundation::uint32 cellIndex,
                                                                          foundation::uint32 cellSample) noexcept;
/// The parallelogram of one cell: every point CenterWorld + a HalfAxisXWorld + b HalfAxisYWorld with a and b in
/// [-1, 1). The cells tile the window, so each window point belongs to one cell.
struct VirtualDetectorFootprint final
{
    foundation::math::Vector3d CenterWorld{};    ///< Cell centre in metres.
    foundation::math::Vector3d HalfAxisXWorld{}; ///< From the centre to the edge of increasing columns, in metres.
    foundation::math::Vector3d HalfAxisYWorld{}; ///< From the centre to the edge of increasing rows, in metres.
    foundation::float64 AreaWorld = 0;           ///< Area in square metres.
};
/// Coordinates in a detector's plane, relative to its window: (0, 0) at the corner opposite to both axes and (1, 1) at
/// the other. The window holds the coordinates in [0, 1).
struct VirtualDetectorWindowPosition final
{
    foundation::float64 X = 0; ///< Along AxisXWorld, in window widths.
    foundation::float64 Y = 0; ///< Along AxisYWorld, in window heights.
};
/// Where a ray meets the detector's unbounded plane.
struct VirtualDetectorPlaneHit final
{
    foundation::float64 DistanceWorld = 0;  ///< Distance along the unit direction, in metres.
    VirtualDetectorWindowPosition Window{}; ///< The point's coordinates; it may lie outside the window.
};
/// Footprint of one cell of a valid detector. cellIndex must be below Columns times Rows.
[[nodiscard]] VirtualDetectorFootprint GetVirtualDetectorCellFootprint(const VirtualDetector& detector,
                                                                       foundation::uint32 cellIndex) noexcept;
/// Coordinates of a position's projection onto a valid detector's plane.
[[nodiscard]] VirtualDetectorWindowPosition
GetVirtualDetectorWindowPosition(const VirtualDetector& detector, foundation::math::Vector3d positionWorld) noexcept;
/// Find the cell that holds a window position, the inverse of the cell footprints.
/// @param detector Valid detector.
/// @param window Coordinates from GetVirtualDetectorWindowPosition.
/// @param outCellIndex Receives row * Columns + column; unchanged on failure.
/// @return False outside the half-open window.
[[nodiscard]] bool TryFindVirtualDetectorCell(const VirtualDetector& detector,
                                              VirtualDetectorWindowPosition window,
                                              foundation::uint32& outCellIndex) noexcept;
/// Intersect a ray with a valid detector's unbounded plane, from either side.
/// @param detector Valid detector.
/// @param originWorld Finite ray origin in metres.
/// @param directionWorld Unit ray direction.
/// @param outHit Receives the hit; unchanged on failure.
/// @return False for a ray parallel to the plane, also inside it, and for a plane behind the origin.
[[nodiscard]] bool TryIntersectVirtualDetectorPlane(const VirtualDetector& detector,
                                                    foundation::math::Vector3d originWorld,
                                                    foundation::math::Vector3d directionWorld,
                                                    VirtualDetectorPlaneHit& outHit) noexcept;
/// Dimensionless sensitivity at the sample identified as in GetVirtualDetectorSamplePosition.
/// Sample zero also gives the exact mean sensitivity of the cell for both v1 responses. For a finite footprint,
/// use only samples 1 through N squared in the power sum, dividing by their summed sensitivity.
[[nodiscard]] foundation::float64 GetVirtualDetectorSensitivity(const VirtualDetector& detector,
                                                                foundation::uint32 cellIndex,
                                                                foundation::uint32 cellSample) noexcept;
/// Physical area in square metres of each cell of a valid detector, independent of sampling.
[[nodiscard]] foundation::float64 GetVirtualDetectorCellArea(const VirtualDetector& detector) noexcept;
/// Response over measured, unmasked cells only. No source intensity or distance conversion enters these values.
struct VirtualDetectorPower final
{
    foundation::uint32 MeasuredCells = 0;            ///< Number contributing to both sums.
    foundation::float64 EffectiveArea = 0;           ///< Integral of sensitivity in square metres.
    foundation::float64 IntegratedRelativePower = 0; ///< Integral of sensitivity times relative power in square metres.
    foundation::float64 MeanRelativePower = 0; ///< Dimensionless weighted mean, undefined if MeasuredCells is zero.
};
/// Integrate a grid from the same detector, omitting unresolved cells without extrapolating to the full window.
/// @param detector Frame, grid and response used to measure cells.
/// @param cells One row-major entry per cell, borrowed for the call.
/// @param mask Optional borrowed grid of the same size. Nonzero entries exclude the corresponding cell.
/// @return Zero coverage for invalid inputs or empty support.
[[nodiscard]] VirtualDetectorPower
IntegrateVirtualDetectorPower(const VirtualDetector& detector,
                              foundation::BorrowedView<const VirtualDetectorCell> cells,
                              foundation::BorrowedView<const foundation::uint8> mask = {}) noexcept;
/// Select the source that a detector measures: the scene's only light with a positive intensity, which must be a point
/// light or a directional light without angular radius or coherence width. A light's intensity, colour and range do not
/// change relative fields. Emissive surfaces, panels and the environment are not measured and do not count.
/// @param inputs Scene inputs, borrowed for the call.
[[nodiscard]] VirtualDetectorSource ResolveVirtualDetectorSource(const SceneShaderInputs& inputs) noexcept;
/// Measure a scene's detector on the CPU in binary64: the reference of MeasureSceneDetectorSample
/// (scene_detector.slang). Builds the scene's triangle hierarchy for the call and blocks; call it from a worker for
/// scenes with many triangles.
/// @param scene Scene whose Inputs.DetectorOrNull is the detector. Its views must stay unchanged during the call.
/// @param byteBudget Most bytes of host memory for the frozen scene.
/// @param outCells One entry per cell in cell order; its size must equal Columns times Rows. Unchanged unless Ready.
/// @return Ready, also when cells are unresolved; InvalidDescription without a valid detector, scene or output size;
/// otherwise the scene preparation's status.
[[nodiscard]] rhi::RasterStatus MeasureVirtualDetector(const RenderGraphSceneDescription& scene,
                                                       foundation::usize byteBudget,
                                                       foundation::BorrowedView<VirtualDetectorCell> outCells) noexcept;
/// Measure as in MeasureVirtualDetector, adding only selected diffraction terms. Low bits of edgeMask select
/// boundaries in scene surface order, then local boundary order. Rebuild the mask for every scene. Zero measures
/// direct light only. All screens still block every path. Unused high bits are ignored.
/// @param scene Scene and detector borrowed for the call.
/// @param byteBudget Host scene budget in bytes.
/// @param edgeMask One bit per boundary, starting at bit zero.
/// @param outCells One value per cell, unchanged on failure.
/// @return As for MeasureVirtualDetector.
[[nodiscard]] rhi::RasterStatus
MeasureSelectedDetectorEdges(const RenderGraphSceneDescription& scene,
                             foundation::usize byteBudget,
                             foundation::uint32 edgeMask,
                             foundation::BorrowedView<VirtualDetectorCell> outCells) noexcept;
/// Visibility of one segment in a CPU centre sample. Queries short-circuit on a rejected path.
enum class DetectorLeg : foundation::uint8
{
    Untested, ///< An earlier test stopped the query.
    Clear,    ///< The segment contributes to an admitted path if its other leg is also clear.
    Screen,   ///< An analytic screen occludes the segment.
    Geometry, ///< A mesh or other non-diffracting surface occludes the segment.
};
/// A single diffraction candidate before visibility tests, relative to the unobstructed source.
struct DetectorEdgePath final
{
    foundation::uint64 SourceId = 0;              ///< Screen that owns the edge.
    foundation::math::Vector3d PointWorld{};      ///< Stationary point on the edge in metres.
    WaveField Field{};                            ///< Complex term before blocking. Only two clear legs admit it.
    DetectorLeg Incident = DetectorLeg::Untested; ///< Source to edge.
    DetectorLeg Outgoing = DetectorLeg::Untested; ///< Edge to detector.
};
/// Optional CPU diagnostics for the centre only, independent of the power quadrature.
struct DetectorPaths final
{
    DetectorLeg Direct = DetectorLeg::Untested; ///< Straight source to detector segment.
    foundation::uint32 EdgeCount = 0;           ///< Number of evaluated candidates, possibly partial on rejection.
    foundation::StaticArray<DetectorEdgePath, MAX_VIRTUAL_DETECTOR_EDGES> Edges{}; ///< In scene order.
};
/// MeasureVirtualDetector with visibility diagnostics from the same queries, without additional rays.
/// @param scene Scene borrowed for the blocking call, as for MeasureVirtualDetector.
/// @param byteBudget Host scene budget in bytes.
/// @param outCells One value per detector cell in row order.
/// @param outPaths Either empty or one record per cell. Both outputs are unchanged on failure.
/// @return As for MeasureVirtualDetector, or InvalidDescription for an invalid path view.
[[nodiscard]] rhi::RasterStatus MeasureVirtualDetectorPaths(const RenderGraphSceneDescription& scene,
                                                            foundation::usize byteBudget,
                                                            foundation::BorrowedView<VirtualDetectorCell> outCells,
                                                            foundation::BorrowedView<DetectorPaths> outPaths) noexcept;
/// One cell record of a graph's detector buffer, with the metadata that identifies its measurement.
struct VirtualDetectorRecord final
{
    VirtualDetectorCell Cell{};              ///< The cell's values, in binary32 precision.
    foundation::uint32 Columns = 0;          ///< Grid that the pass measured.
    foundation::uint32 Rows = 0;             ///< Grid that the pass measured.
    foundation::uint64 SourceGeneration = 0; ///< RenderGraphSceneDescription::SourceGeneration of the measured scene.
    VirtualDetectorResponse Response = VirtualDetectorResponse::UniformV1; ///< Response applied by the graph.
};
/// Decode one SceneDetectorCell record as a shader stored it, little-endian.
/// @param bytes Exactly LUDUS_DETECTOR_CELL_BYTES bytes, borrowed for the call.
/// @param outRecord Receives the record; unchanged on failure.
/// @return False for another size, a status outside VirtualDetectorStatus or another record revision that is not
/// zeroed memory. Zeroed memory decodes as an Unwritten cell.
[[nodiscard]] bool TryDecodeVirtualDetectorRecord(foundation::BorrowedView<const foundation::uint8> bytes,
                                                  VirtualDetectorRecord& outRecord) noexcept;
/// Short English explanation of a status and, for an unresolved one, its repair. Never empty; storage is static.
[[nodiscard]] const char* DescribeVirtualDetectorStatus(VirtualDetectorStatus status) noexcept;
/// Short English explanation of a refused detector and its repair. Never empty; storage is static.
[[nodiscard]] const char* DescribeVirtualDetectorError(VirtualDetectorError error) noexcept;
} // namespace ludus::graphics::renderer
