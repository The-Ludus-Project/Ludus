#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/graphics/renderer/virtual_detector.hpp>

#include <QByteArray>
#include <QString>
#include <QVector>

class QWidget;

namespace ludus::editor
{
class RenderGraphPreview;
class RenderPreview;
struct RenderScene;

/// Bounded JSON including up to four path candidates per centre.
inline constexpr qsizetype MAX_DETECTOR_FILE_BYTES = qsizetype{24} * 1024 * 1024;
/// Which implementation measured a detector's cells.
enum class DetectorProvider : foundation::uint8
{
    CpuReference, ///< graphics::renderer::MeasureVirtualDetector, in binary64.
    RenderGraph,  ///< The cells buffer of the graph that drew the World, in binary32.
};
/// One measurement of a World's virtual detector: the values and the metadata that a field inspector needs to interpret
/// them. The quantity is the complex scalar field relative to the unobstructed source, which has no unit.
struct DetectorMeasurement final
{
    DetectorProvider Provider = DetectorProvider::CpuReference;
    QString Name;                                 ///< Entity name of the detector.
    graphics::renderer::VirtualDetector Detector; ///< Frame, window, grid, footprint and wavelength.
    /// The coherent source; its LightId names the coherence group that every measured cell shares.
    graphics::renderer::VirtualDetectorSource Source;
    QString SliceReplay; ///< Separate proposal evidence from the frozen World, never part of its coherent field.
    QString SourceName;  ///< Entity name of the light, or empty.
    foundation::uint64 SourceGeneration = 0; ///< Scene generation of a graph measurement; zero for the CPU reference.
    QVector<graphics::renderer::DetectorPaths> Paths;       ///< Optional CPU centre diagnostics, one per cell.
    QVector<graphics::renderer::VirtualDetectorCell> Cells; ///< Row by row, Detector.Columns per row.
};
/// How far one measurement is from another of the same detector.
struct DetectorDifference final
{
    foundation::int64 Compared = 0;          ///< Cells that both measured.
    foundation::int64 StatusChanges = 0;     ///< Cells whose status differs, PhasePrecision excepted.
    foundation::int64 PrecisionLimited = 0;  ///< Cells that only the graph left unresolved, by PhasePrecision.
    foundation::float64 LargestField = 0;    ///< Largest |field difference| over the compared cells.
    foundation::float64 LargestPower = 0;    ///< Largest relative power difference over the compared cells.
    foundation::float64 LargestDistance = 0; ///< Largest distance between two cells' positions, in metres.
};

/// Same detector, frame, grid, footprint, wavelength and geometry policy. Response may differ.
[[nodiscard]] bool HasMatchingDetectorSampling(const graphics::renderer::VirtualDetector& first,
                                               const graphics::renderer::VirtualDetector& second) noexcept;
/// Whether sampling and response are both equal.
[[nodiscard]] bool AreDetectorsEqual(const graphics::renderer::VirtualDetector& first,
                                     const graphics::renderer::VirtualDetector& second) noexcept;
/// Measure a scene's virtual detector with the CPU reference. Blocks; call it from a worker with its own scene copy.
/// @param scene World extraction. No camera enters the measurement.
/// @param outMeasurement Unchanged on failure.
/// @return Cause and repair of a failure, or empty. Unresolved cells are results, not failures.
[[nodiscard]] QString MeasureWorldDetector(const RenderScene& scene, DetectorMeasurement& outMeasurement);
/// Decode the cells buffer of a graph that drew the reference's World.
/// @param bytes LUDUS_DETECTOR_MAX_CELLS records.
/// @param reference CPU measurement of the same scene, which supplies the metadata.
/// @param outMeasurement Unchanged on failure.
/// @return Cause and repair of a failure, or empty.
[[nodiscard]] QString
DecodeGraphDetector(const QByteArray& bytes, const DetectorMeasurement& reference, DetectorMeasurement& outMeasurement);
/// Compare two measurements with matching detector sampling cell by cell.
[[nodiscard]] DetectorDifference CompareDetectors(const DetectorMeasurement& reference,
                                                  const DetectorMeasurement& other);
/// Encode a measurement as JSON with its quantity, units, phase convention, boundary condition, coherence group, frame
/// and footprint. The format is in docs/development/editor-workspace.md#measure-a-field-on-a-virtual-detector.
[[nodiscard]] QByteArray EncodeDetectorMeasurement(const DetectorMeasurement& measurement);
/// Decode a file written by EncodeDetectorMeasurement; every value round-trips exactly.
/// @param outMeasurement Unchanged on failure.
/// @return Cause of a failure, or empty.
[[nodiscard]] QString DecodeDetectorMeasurement(const QByteArray& bytes, DetectorMeasurement& outMeasurement);
/// Wrapped phase in degrees. A zero field has no phase, and unresolved cells have no value.
[[nodiscard]] QString DescribeDetectorPhase(const graphics::renderer::VirtualDetectorCell& cell);
/// Report a measurement's source, sampling, power range and unresolved cells with their repairs.
[[nodiscard]] QString DescribeDetectorMeasurement(const DetectorMeasurement& measurement);
/// Create the Detector tab: measure, compare with the drawing graph, save and open.
/// @param previewOrNull World preview that supplies the scene; not owned.
[[nodiscard]] QWidget* CreateDetectorView(RenderPreview* previewOrNull, QWidget* parentOrNull);
/// Select the graph preview whose detector buffer the tab compares; null for none. Not owned.
/// @param inoutView Result of CreateDetectorView.
void SetDetectorViewGraph(QWidget& inoutView, RenderGraphPreview* graphOrNull);
} // namespace ludus::editor
