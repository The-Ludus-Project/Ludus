#include "internal/detector_measurement.h"

#include "internal/render_graph_extraction.h"
#include "internal/render_scene.h"
#include "internal/world_virtual_detector.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/light_selection.hpp>
#include <ludus/graphics/renderer/optical_slice.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QSet>

namespace ludus::editor
{
using namespace foundation;
namespace renderer = graphics::renderer;
namespace rhi = graphics::rhi;
using renderer::VirtualDetector;
using renderer::VirtualDetectorCell;
using renderer::VirtualDetectorStatus;
namespace
{
/// Host memory for the frozen scene of one CPU measurement.
constexpr usize SCENE_BYTE_BUDGET = usize{512} * 1024 * 1024;
constexpr int32 FILE_VERSION = 2;
const QString FILE_FORMAT = QStringLiteral("ludus.detector-measurement");
const QString QUANTITY = QStringLiteral("complex scalar field relative to the unobstructed source");
const QString POWER_QUANTITY = QStringLiteral("sensitivity-weighted mean |field|^2 over the cell footprint");
const QString LEGACY_POWER_QUANTITY = QStringLiteral("mean |field|^2 over the cell footprint");
const QString UNIT = QStringLiteral("1");
const QString PHASE_CONVENTION = QStringLiteral("exp(-i k r)");
const QString BOUNDARY_CONDITION =
    QStringLiteral("absorbing half-planes: mean of the soft and hard perfect conductors' UTD fields");
constexpr int32 HEXADECIMAL = 16;
constexpr int32 IDENTITY_DIGITS = 16;
/// One cell's numbers: status, flags, field, diffracted field and relative power.
constexpr qsizetype CELL_VALUES = 7;
constexpr qsizetype CELL_STATUS = 0;
constexpr qsizetype CELL_FLAGS = 1;
constexpr qsizetype CELL_FIELD_REAL = 2;
constexpr qsizetype CELL_FIELD_IMAGINARY = 3;
constexpr qsizetype CELL_DIFFRACTED_REAL = 4;
constexpr qsizetype CELL_DIFFRACTED_IMAGINARY = 5;
constexpr qsizetype CELL_POWER = 6;
constexpr uint32 FLAG_DIRECT = 1;
constexpr uint32 FLAG_BLOCKED = 2;
constexpr uint32 FLAG_OMITTED = 4;
constexpr uint32 FLAG_MASK = FLAG_DIRECT | FLAG_BLOCKED | FLAG_OMITTED;
constexpr qsizetype VECTOR_COMPONENTS = 3;
constexpr qsizetype VECTOR_Z = 2;
constexpr int32 READOUT_DIGITS = 5;

QString FormatIdentity(uint64 identity)
{
    return QStringLiteral("%1").arg(identity, IDENTITY_DIGITS, HEXADECIMAL, QLatin1Char('0'));
}
bool TryParseIdentity(const QJsonValue& value, uint64& outIdentity)
{
    bool isParsed = false;
    const uint64 identity = value.toString().toULongLong(&isParsed, HEXADECIMAL);
    if (isParsed == false || value.toString().size() != IDENTITY_DIGITS)
    {
        return false;
    }
    outIdentity = identity;
    return true;
}
QJsonArray EncodePaths(const QVector<renderer::DetectorPaths>& paths)
{
    QJsonArray records;
    for (const renderer::DetectorPaths& cell : paths)
    {
        QJsonArray record{static_cast<int32>(cell.Direct)};
        for (uint32 index = 0; index < cell.EdgeCount; ++index)
        {
            const renderer::DetectorEdgePath& edge = cell.Edges[index];
            record.append(QJsonArray{FormatIdentity(edge.SourceId),
                                     static_cast<int32>(edge.Incident),
                                     static_cast<int32>(edge.Outgoing),
                                     edge.PointWorld.X,
                                     edge.PointWorld.Y,
                                     edge.PointWorld.Z,
                                     edge.Field.Real,
                                     edge.Field.Imaginary});
        }
        records.append(record);
    }
    return records;
}
bool TryDecodeLeg(const QJsonValue& value, renderer::DetectorLeg& outLeg)
{
    const int32 tag = value.toInt(-1);
    if (tag < 0 || tag > static_cast<int32>(renderer::DetectorLeg::Geometry))
    {
        return false;
    }
    outLeg = static_cast<renderer::DetectorLeg>(tag);
    return true;
}
bool TryDecodePaths(const QJsonArray& record, renderer::DetectorPaths& outPaths)
{
    constexpr qsizetype X = 3;
    constexpr qsizetype Y = 4;
    constexpr qsizetype Z = 5;
    constexpr qsizetype REAL = 6;
    constexpr qsizetype IMAGINARY = 7;
    if (record.isEmpty() == true || record.size() > 1 + renderer::MAX_VIRTUAL_DETECTOR_EDGES ||
        TryDecodeLeg(record.first(), outPaths.Direct) == false)
    {
        return false;
    }
    for (qsizetype index = 1; index < record.size(); ++index)
    {
        const QJsonArray values = record[index].toArray();
        renderer::DetectorEdgePath& edge = outPaths.Edges[outPaths.EdgeCount++];
        if (values.size() != IMAGINARY + 1 || TryParseIdentity(values.first(), edge.SourceId) == false ||
            edge.SourceId == 0 || TryDecodeLeg(values[1], edge.Incident) == false ||
            TryDecodeLeg(values[2], edge.Outgoing) == false)
        {
            return false;
        }
        for (qsizetype component = X; component <= IMAGINARY; ++component)
        {
            if (values[component].isDouble() == false)
            {
                return false;
            }
        }
        edge.PointWorld = {values[X].toDouble(), values[Y].toDouble(), values[Z].toDouble()};
        edge.Field = {values[REAL].toDouble(), values[IMAGINARY].toDouble()};
    }
    return true;
}
QJsonArray EncodeVector(math::Vector3 value)
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}
bool TryDecodeVector(const QJsonValue& value, math::Vector3& outVector)
{
    const QJsonArray values = value.toArray();
    if (values.size() != VECTOR_COMPONENTS)
    {
        return false;
    }
    for (const QJsonValueConstRef component : values)
    {
        if (component.isDouble() == false)
        {
            return false;
        }
    }
    outVector = {static_cast<float32>(values[0].toDouble()),
                 static_cast<float32>(values[1].toDouble()),
                 static_cast<float32>(values[VECTOR_Z].toDouble())};
    return true;
}
uint32 ReadCount(const QJsonObject& values, const QString& key)
{
    return static_cast<uint32>(math::Max(0, values.value(key).toInt()));
}
float32 ReadLength(const QJsonObject& values, const QString& key)
{
    return static_cast<float32>(values.value(key).toDouble());
}
float64 GetDistance(renderer::WaveField first, renderer::WaveField second)
{
    const float64 real = first.Real - second.Real;
    const float64 imaginary = first.Imaginary - second.Imaginary;
    return math::Sqrt(real * real + imaginary * imaginary);
}
QString FormatValue(float64 value)
{
    return QString::number(value, 'g', READOUT_DIGITS);
}
QString DescribeSliceReplay(const renderer::SceneShaderInputs& inputs, const QByteArray& revision)
{
    using renderer::OpticalSliceStatus;
    const OpticalSliceStatus status = renderer::ValidateOpticalSlice(inputs);
    if (status == OpticalSliceStatus::MissingMapping)
    {
        return QStringLiteral(
            "Optical slice: missing geometry mapping. Use one XY half-plane with its edge on the Y axis.\n");
    }
    if (status != OpticalSliceStatus::Sample)
    {
        return QStringLiteral(
            "Optical slice: use one point light at x = 0, z > 0 and a detector at x = 0, z < 0 with footprint 1.\n");
    }
    const renderer::VirtualDetectorSource source = renderer::ResolveVirtualDetectorSource(inputs);
    QString text =
        QStringLiteral("Optical slice at detector centre · separate relative power · uniform incoherent rectangle\n"
                       "Source %1 and detector %2 frozen at World revision %3 · seed %4\n")
            .arg(FormatIdentity(source.LightId),
                 FormatIdentity(inputs.DetectorOrNull->SourceId),
                 QString::fromLatin1(revision.toHex()))
            .arg(LUDUS_SLICE_KEY);
    constexpr uint32 REPLAY_LIMIT = 64;
    constexpr int32 DIGITS = 12;
    const auto number = [](float64 value) { return QString::number(value, 'g', DIGITS); };
    bool hasSample = false;
    bool hasNull = false;
    for (uint32 index = 0; index < REPLAY_LIMIT && (hasSample == false || hasNull == false); ++index)
    {
        const renderer::OpticalSliceSeed seed{ .Index = index };
        const renderer::OpticalSliceDraw draw = renderer::DrawOpticalSlice(seed);
        if (draw.Status == OpticalSliceStatus::Null && hasNull == false)
        {
            text += QStringLiteral("Draw %1 · null (u = %2), no roots, counts as zero.\n")
                        .arg(index)
                        .arg(number(draw.CrossingSeed));
            hasNull = true;
        }
        if (draw.Status == OpticalSliceStatus::Sample && hasSample == false)
        {
            text += QStringLiteral(
                        "Draw %1 · u = %2, v = %3 · X roots ±%4 m, probability %5 each · chosen offset (%6, %7) m\n"
                        "Source area · Jacobian %8 m⁻² · density %9 m⁻²")
                        .arg(index)
                        .arg(number(draw.CrossingSeed),
                             number(draw.HeightSeed),
                             number(draw.RadiusWorld),
                             number(draw.BranchProbability),
                             number(draw.OffsetWorld.X),
                             number(draw.OffsetWorld.Y),
                             number(draw.Jacobian),
                             number(draw.Density));
            text += QStringLiteral(" · replay %1 m⁻²\n")
                        .arg(number(renderer::EvaluateOpticalSliceDensity(draw.OffsetWorld)));
            if (renderer::DrawOpticalSlice(seed, 1).Status == OpticalSliceStatus::SolverFailure)
            {
                text += QStringLiteral(
                    "One-step control: solver failure, discard the estimate. Use the full iteration budget.\n");
            }
            hasSample = true;
        }
    }
    return text;
}
} // namespace

bool HasMatchingDetectorSampling(const VirtualDetector& first, const VirtualDetector& second) noexcept
{
    return first.SourceId == second.SourceId && first.CenterWorld == second.CenterWorld &&
           first.AxisXWorld == second.AxisXWorld && first.AxisYWorld == second.AxisYWorld &&
           first.WidthWorld == second.WidthWorld && first.HeightWorld == second.HeightWorld &&
           first.Columns == second.Columns && first.Rows == second.Rows &&
           first.FootprintSamples == second.FootprintSamples && first.WavelengthWorld == second.WavelengthWorld &&
           first.Geometry == second.Geometry;
}

bool AreDetectorsEqual(const VirtualDetector& first, const VirtualDetector& second) noexcept
{
    return HasMatchingDetectorSampling(first, second) == true && first.Response == second.Response;
}

QString MeasureWorldDetector(const RenderScene& scene, DetectorMeasurement& outMeasurement)
{
    if (scene.Detector.IsPresent() == false)
    {
        return QStringLiteral("The World has no enabled Virtual Detector. Use Add World Preset → Virtual Detector.");
    }
    // Detector measurements ignore the camera, which the extraction still needs.
    RenderGraphExtraction extraction;
    QString error;
    if (MakeRenderGraphExtraction(scene, {}, 1, extraction, error, {}, RenderGraphMaterialSource::World) == false)
    {
        return error;
    }
    const renderer::VirtualDetectorError validation = renderer::ValidateDetectorMeasurement(extraction.ShaderInputs);
    if (validation != renderer::VirtualDetectorError::None)
    {
        return QString::fromUtf8(renderer::DescribeVirtualDetectorError(validation));
    }
    static_cast<void>(ExcludeFoliageItems(extraction.Items));
    DetectorMeasurement measurement;
    measurement.Name = scene.Detector.Name;
    measurement.Detector = scene.Detector.Detector;
    measurement.Source = renderer::ResolveVirtualDetectorSource(extraction.ShaderInputs);
    measurement.SourceName = scene.LightNames.value(measurement.Source.LightId);
    renderer::RenderGraphSceneDescription description;
    renderer::SceneShaderDiagnostics diagnostics;
    description.Meshes = {extraction.Meshes.constData(), static_cast<usize>(extraction.Meshes.size())};
    description.Items = {extraction.Items.constData(), static_cast<usize>(extraction.Items.size())};
    description.Inputs = extraction.ShaderInputs;
    description.HasMaterialInterface = true;
    description.DiagnosticsOrNull = &diagnostics;
    const usize cellCount = usize{measurement.Detector.Columns} * measurement.Detector.Rows;
    measurement.Cells.resize(static_cast<qsizetype>(cellCount));
    measurement.Paths.resize(measurement.Cells.size());
    const rhi::RasterStatus status = renderer::MeasureVirtualDetectorPaths(description,
                                                                           SCENE_BYTE_BUDGET,
                                                                           {measurement.Cells.data(), cellCount},
                                                                           {measurement.Paths.data(), cellCount});
    if (diagnostics.DetectorError != renderer::VirtualDetectorError::None)
    {
        return QString::fromUtf8(renderer::DescribeVirtualDetectorError(diagnostics.DetectorError));
    }
    if (status == rhi::RasterStatus::CapacityExceeded)
    {
        return QStringLiteral("The World's geometry needs more memory than one measurement may use. Hide meshes that "
                              "do not touch the light's paths.");
    }
    if (status != rhi::RasterStatus::Ready)
    {
        return QStringLiteral("The World's geometry could not be prepared for the measurement. Check that every mesh "
                              "and analytic surface has a finite, invertible Transform.");
    }
    measurement.SliceReplay = DescribeSliceReplay(description.Inputs, scene.Identity);
    outMeasurement = foundation::Move(measurement);
    return {};
}

QString
DecodeGraphDetector(const QByteArray& bytes, const DetectorMeasurement& reference, DetectorMeasurement& outMeasurement)
{
    const qsizetype cellCount = reference.Cells.size();
    if (bytes.size() < cellCount * static_cast<qsizetype>(LUDUS_DETECTOR_CELL_BYTES) || cellCount == 0)
    {
        return QStringLiteral("The graph's detector buffer is smaller than the detector's grid.");
    }
    DetectorMeasurement measurement = reference;
    measurement.Paths.clear();
    measurement.Provider = DetectorProvider::RenderGraph;
    for (qsizetype index = 0; index < cellCount; ++index)
    {
        renderer::VirtualDetectorRecord record;
        const uint8* cellBytes = reinterpret_cast<const uint8*>(bytes.constData()) +
                                 index * static_cast<qsizetype>(LUDUS_DETECTOR_CELL_BYTES);
        if (renderer::TryDecodeVirtualDetectorRecord({cellBytes, LUDUS_DETECTOR_CELL_BYTES}, record) == false)
        {
            return QStringLiteral("The graph's buffer holds no detector records of this Editor's version. Create the "
                                  "Virtual detector graph again.");
        }
        if (index == 0)
        {
            measurement.SourceGeneration = record.SourceGeneration;
        }
        if (record.Cell.Status == VirtualDetectorStatus::Unwritten || record.Columns != reference.Detector.Columns ||
            record.Rows != reference.Detector.Rows || record.SourceGeneration != measurement.SourceGeneration)
        {
            return QStringLiteral("The graph has not measured the current detector yet.");
        }
        if (record.Response != reference.Detector.Response)
        {
            return QStringLiteral(
                "The graph measured another power response. Rebuild the Virtual detector graph and measure again.");
        }
        measurement.Cells[index] = record.Cell;
    }
    outMeasurement = foundation::Move(measurement);
    return {};
}

DetectorDifference CompareDetectors(const DetectorMeasurement& reference, const DetectorMeasurement& other)
{
    DetectorDifference difference;
    const qsizetype count = math::Min(reference.Cells.size(), other.Cells.size());
    for (qsizetype index = 0; index < count; ++index)
    {
        const VirtualDetectorCell& first = reference.Cells[index];
        const VirtualDetectorCell& second = other.Cells[index];
        const math::Vector3d offsetWorld = first.PositionWorld - second.PositionWorld;
        difference.LargestDistance =
            math::Max(difference.LargestDistance, math::Sqrt(math::Dot(offsetWorld, offsetWorld)));
        if (first.Status == VirtualDetectorStatus::Measured && second.Status == VirtualDetectorStatus::PhasePrecision)
        {
            ++difference.PrecisionLimited;
            continue;
        }
        if (first.Status != second.Status)
        {
            ++difference.StatusChanges;
            continue;
        }
        if (first.Status != VirtualDetectorStatus::Measured)
        {
            continue;
        }
        ++difference.Compared;
        difference.LargestField = math::Max(difference.LargestField, GetDistance(first.Field, second.Field));
        difference.LargestPower =
            math::Max(difference.LargestPower, math::Abs(first.RelativePower - second.RelativePower));
    }
    return difference;
}

QByteArray EncodeDetectorMeasurement(const DetectorMeasurement& measurement)
{
    const VirtualDetector& detector = measurement.Detector;
    const renderer::VirtualDetectorSource& source = measurement.Source;
    QJsonArray cells;
    for (const VirtualDetectorCell& cell : measurement.Cells)
    {
        const uint32 flags = (cell.IsDirectVisible == true ? FLAG_DIRECT : 0) |
                             (cell.HasBlockedPath == true ? FLAG_BLOCKED : 0) |
                             (cell.HasOmittedEdges == true ? FLAG_OMITTED : 0);
        cells.append(QJsonArray{static_cast<int32>(cell.Status),
                                static_cast<int32>(flags),
                                cell.Field.Real,
                                cell.Field.Imaginary,
                                cell.DiffractedField.Real,
                                cell.DiffractedField.Imaginary,
                                cell.RelativePower});
    }
    QJsonObject root{
        {QStringLiteral("format"), FILE_FORMAT},
        {QStringLiteral("version"), FILE_VERSION},
        {QStringLiteral("provider"),
         measurement.Provider == DetectorProvider::RenderGraph ? QStringLiteral("render-graph")
                                                               : QStringLiteral("cpu-reference")},
        {QStringLiteral("sceneGeneration"), FormatIdentity(measurement.SourceGeneration)},
        {QStringLiteral("sliceReplay"), measurement.SliceReplay},
        {QStringLiteral("quantity"), QUANTITY},
        {QStringLiteral("unit"), UNIT},
        {QStringLiteral("powerQuantity"), POWER_QUANTITY},
        {QStringLiteral("powerUnit"), UNIT},
        {QStringLiteral("phaseConvention"), PHASE_CONVENTION},
        {QStringLiteral("boundaryCondition"), BOUNDARY_CONDITION},
        {QStringLiteral("source"),
         QJsonObject{
             {QStringLiteral("coherenceGroup"), FormatIdentity(source.LightId)},
             {QStringLiteral("name"), measurement.SourceName},
             {QStringLiteral("status"), static_cast<int32>(source.Status)},
             {QStringLiteral("kind"),
              source.IsPlaneWave == true ? QStringLiteral("plane-wave") : QStringLiteral("point")},
             {source.IsPlaneWave == true ? QStringLiteral("directionWorld") : QStringLiteral("positionWorldMetres"),
              EncodeVector(source.PositionOrDirectionWorld)},
         }},
        {QStringLiteral("detector"),
         QJsonObject{
             {QStringLiteral("id"), FormatIdentity(detector.SourceId)},
             {QStringLiteral("name"), measurement.Name},
             {QStringLiteral("centerWorldMetres"), EncodeVector(detector.CenterWorld)},
             {QStringLiteral("axisXWorld"), EncodeVector(detector.AxisXWorld)},
             {QStringLiteral("axisYWorld"), EncodeVector(detector.AxisYWorld)},
             {QStringLiteral("widthMetres"), static_cast<float64>(detector.WidthWorld)},
             {QStringLiteral("heightMetres"), static_cast<float64>(detector.HeightWorld)},
             {QStringLiteral("columns"), static_cast<int32>(detector.Columns)},
             {QStringLiteral("rows"), static_cast<int32>(detector.Rows)},
             {QStringLiteral("footprintSamples"), static_cast<int32>(detector.FootprintSamples)},
             {QStringLiteral("footprintAreaSquareMetres"), renderer::GetVirtualDetectorCellArea(detector)},
             {QStringLiteral("response"), GetDetectorResponseName(detector.Response)},
             {QStringLiteral("wavelengthMetres"), static_cast<float64>(detector.WavelengthWorld)},
             {QStringLiteral("geometry"),
              detector.Geometry == renderer::VirtualDetectorGeometry::BlockOnly ? QStringLiteral("blockOnly")
                                                                                : QStringLiteral("reject")},
         }},
        {QStringLiteral("cellValues"),
         QJsonArray{QStringLiteral("status"),
                    QStringLiteral("flags"),
                    QStringLiteral("fieldReal"),
                    QStringLiteral("fieldImaginary"),
                    QStringLiteral("diffractedReal"),
                    QStringLiteral("diffractedImaginary"),
                    QStringLiteral("relativePower")}},
        {QStringLiteral("cells"), cells},
    };
    if (measurement.Paths.isEmpty() == false)
    {
        root.insert(QStringLiteral("centrePaths"), EncodePaths(measurement.Paths));
    }
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

QString DecodeDetectorMeasurement(const QByteArray& bytes, DetectorMeasurement& outMeasurement)
{
    QString damaged = QStringLiteral("This is not a readable detector measurement file.");
    if (bytes.size() > MAX_DETECTOR_FILE_BYTES)
    {
        return damaged;
    }
    QJsonParseError parseError;
    const QJsonObject root = QJsonDocument::fromJson(bytes, &parseError).object();
    if (parseError.error != QJsonParseError::NoError || root.value(QStringLiteral("format")).toString() != FILE_FORMAT)
    {
        return damaged;
    }
    const int32 version = root.value(QStringLiteral("version")).toInt();
    if ((version != 1 && version != FILE_VERSION) || root.value(QStringLiteral("quantity")).toString() != QUANTITY ||
        root.value(QStringLiteral("unit")).toString() != UNIT ||
        root.value(QStringLiteral("powerQuantity")).toString() !=
            (version == 1 ? LEGACY_POWER_QUANTITY : POWER_QUANTITY) ||
        root.value(QStringLiteral("powerUnit")).toString() != UNIT ||
        root.value(QStringLiteral("phaseConvention")).toString() != PHASE_CONVENTION ||
        root.value(QStringLiteral("boundaryCondition")).toString() != BOUNDARY_CONDITION)
    {
        return QStringLiteral("The file holds another quantity, unit or convention than this Editor measures.");
    }
    DetectorMeasurement measurement;
    const QString provider = root.value(QStringLiteral("provider")).toString();
    measurement.Provider =
        provider == QStringLiteral("render-graph") ? DetectorProvider::RenderGraph : DetectorProvider::CpuReference;
    const QJsonObject source = root.value(QStringLiteral("source")).toObject();
    const QJsonObject window = root.value(QStringLiteral("detector")).toObject();
    VirtualDetector& detector = measurement.Detector;
    measurement.Source.IsPlaneWave = source.value(QStringLiteral("kind")).toString() == QStringLiteral("plane-wave");
    const int32 sourceStatus = source.value(QStringLiteral("status")).toInt(-1);
    if (TryParseIdentity(root.value(QStringLiteral("sceneGeneration")), measurement.SourceGeneration) == false ||
        TryParseIdentity(source.value(QStringLiteral("coherenceGroup")), measurement.Source.LightId) == false ||
        TryParseIdentity(window.value(QStringLiteral("id")), detector.SourceId) == false ||
        TryDecodeVector(source.value(measurement.Source.IsPlaneWave == true ? QStringLiteral("directionWorld")
                                                                            : QStringLiteral("positionWorldMetres")),
                        measurement.Source.PositionOrDirectionWorld) == false ||
        TryDecodeVector(window.value(QStringLiteral("centerWorldMetres")), detector.CenterWorld) == false ||
        TryDecodeVector(window.value(QStringLiteral("axisXWorld")), detector.AxisXWorld) == false ||
        TryDecodeVector(window.value(QStringLiteral("axisYWorld")), detector.AxisYWorld) == false || sourceStatus < 0 ||
        sourceStatus >= static_cast<int32>(LUDUS_DETECTOR_STATUS_COUNT))
    {
        return damaged;
    }
    measurement.Source.Status = static_cast<VirtualDetectorStatus>(sourceStatus);
    measurement.SliceReplay = root.value(QStringLiteral("sliceReplay")).toString();
    measurement.SourceName = source.value(QStringLiteral("name")).toString();
    measurement.Name = window.value(QStringLiteral("name")).toString();
    detector.WidthWorld = ReadLength(window, QStringLiteral("widthMetres"));
    detector.HeightWorld = ReadLength(window, QStringLiteral("heightMetres"));
    detector.Columns = ReadCount(window, QStringLiteral("columns"));
    detector.Rows = ReadCount(window, QStringLiteral("rows"));
    detector.FootprintSamples = ReadCount(window, QStringLiteral("footprintSamples"));
    if ((version == 1 && window.contains(QStringLiteral("response")) == true) ||
        (version == FILE_VERSION &&
         ReadDetectorResponse(window.value(QStringLiteral("response")).toString(), detector.Response) == false))
    {
        return QStringLiteral("Unknown detector response. Export a uniform v1 or linear X v1 measurement.");
    }
    detector.WavelengthWorld = ReadLength(window, QStringLiteral("wavelengthMetres"));
    detector.Geometry = window.value(QStringLiteral("geometry")).toString() == QStringLiteral("blockOnly")
                            ? renderer::VirtualDetectorGeometry::BlockOnly
                            : renderer::VirtualDetectorGeometry::Reject;
    const QJsonArray cells = root.value(QStringLiteral("cells")).toArray();
    if (renderer::ValidateVirtualDetector(detector) != renderer::VirtualDetectorError::None ||
        cells.size() != qsizetype{detector.Columns} * qsizetype{detector.Rows})
    {
        return damaged;
    }
    if (root.contains(QStringLiteral("centrePaths")) == true)
    {
        const QJsonArray paths = root.value(QStringLiteral("centrePaths")).toArray();
        if (paths.size() != cells.size() || measurement.Provider != DetectorProvider::CpuReference)
        {
            return damaged;
        }
        measurement.Paths.resize(paths.size());
        for (qsizetype index = 0; index < paths.size(); ++index)
        {
            if (TryDecodePaths(paths[index].toArray(), measurement.Paths[index]) == false)
            {
                return damaged;
            }
        }
    }
    measurement.Cells.reserve(cells.size());
    for (const QJsonValueConstRef value : cells)
    {
        const QJsonArray values = value.toArray();
        const int32 status = values.isEmpty() == true ? -1 : values[CELL_STATUS].toInt(-1);
        const int32 flags = values.size() != CELL_VALUES ? -1 : values[CELL_FLAGS].toInt(-1);
        if (status < 0 || status >= static_cast<int32>(LUDUS_DETECTOR_STATUS_COUNT) || flags < 0 ||
            flags > static_cast<int32>(FLAG_MASK))
        {
            return damaged;
        }
        for (const QJsonValueConstRef number : values)
        {
            if (number.isDouble() == false)
            {
                return damaged;
            }
        }
        VirtualDetectorCell cell;
        cell.Status = static_cast<VirtualDetectorStatus>(status);
        cell.IsDirectVisible = (static_cast<uint32>(flags) & FLAG_DIRECT) != 0;
        cell.HasBlockedPath = (static_cast<uint32>(flags) & FLAG_BLOCKED) != 0;
        cell.HasOmittedEdges = (static_cast<uint32>(flags) & FLAG_OMITTED) != 0;
        cell.Field = {values[CELL_FIELD_REAL].toDouble(), values[CELL_FIELD_IMAGINARY].toDouble()};
        cell.DiffractedField = {values[CELL_DIFFRACTED_REAL].toDouble(), values[CELL_DIFFRACTED_IMAGINARY].toDouble()};
        cell.RelativePower = values[CELL_POWER].toDouble();
        cell.PositionWorld =
            renderer::GetVirtualDetectorSamplePosition(detector, static_cast<uint32>(measurement.Cells.size()), 0);
        measurement.Cells.append(cell);
    }
    outMeasurement = foundation::Move(measurement);
    return {};
}

QString DescribeDetectorPhase(const VirtualDetectorCell& cell)
{
    constexpr int32 PHASE_DIGITS = 6;
    constexpr float64 DEGREES_PER_RADIAN = 180 / math::kPi;
    if (cell.Status != VirtualDetectorStatus::Measured)
    {
        return QStringLiteral("—");
    }
    return cell.Field.Real == 0 && cell.Field.Imaginary == 0
               ? QStringLiteral("undefined")
               : QString::number(math::Atan2(cell.Field.Imaginary, cell.Field.Real) * DEGREES_PER_RADIAN,
                                 'g',
                                 PHASE_DIGITS);
}

QString DescribeDetectorMeasurement(const DetectorMeasurement& measurement)
{
    const VirtualDetector& detector = measurement.Detector;
    QString report =
        QStringLiteral("%1 · %2\n")
            .arg(measurement.Name,
                 measurement.Provider == DetectorProvider::RenderGraph
                     ? QStringLiteral("render graph, scene generation %1").arg(measurement.SourceGeneration)
                     : QStringLiteral("CPU reference"));
    report += QStringLiteral("Wavelength %1 m · window %2 × %3 m · %4 × %5 cells · footprint %6 × %7 m, %8\n")
                  .arg(FormatValue(static_cast<float64>(detector.WavelengthWorld)),
                       FormatValue(static_cast<float64>(detector.WidthWorld)),
                       FormatValue(static_cast<float64>(detector.HeightWorld)))
                  .arg(detector.Columns)
                  .arg(detector.Rows)
                  .arg(FormatValue(static_cast<float64>(detector.WidthWorld) / detector.Columns),
                       FormatValue(static_cast<float64>(detector.HeightWorld) / detector.Rows),
                       detector.FootprintSamples == 1
                           ? QStringLiteral("sampled at its centre")
                           : QStringLiteral("averaged over %1 × %1 points").arg(detector.FootprintSamples));
    if (measurement.Source.Status == VirtualDetectorStatus::Measured)
    {
        report += QStringLiteral("Source '%1' (coherence group %2), %3\n")
                      .arg(measurement.SourceName,
                           FormatIdentity(measurement.Source.LightId),
                           measurement.Source.IsPlaneWave == true ? QStringLiteral("plane wave")
                                                                  : QStringLiteral("point source"));
    }
    report += QStringLiteral("Field and power are relative to the unobstructed source (unit 1); phases follow "
                             "exp(-i k r); half-planes and masks absorb.\n");
    qsizetype measured = 0;
    qsizetype blocked = 0;
    qsizetype partial = 0;
    float64 lowest = 0;
    float64 highest = 0;
    QSet<uint32> reasons;
    for (const VirtualDetectorCell& cell : measurement.Cells)
    {
        if (cell.Status != VirtualDetectorStatus::Measured)
        {
            reasons.insert(static_cast<uint32>(cell.Status));
            continue;
        }
        lowest = measured == 0 ? cell.RelativePower : math::Min(lowest, cell.RelativePower);
        highest = measured == 0 ? cell.RelativePower : math::Max(highest, cell.RelativePower);
        partial += cell.HasOmittedEdges == true ? 1 : 0;
        blocked += cell.HasBlockedPath == true ? 1 : 0;
        ++measured;
    }
    const renderer::VirtualDetectorPower power = renderer::IntegrateVirtualDetectorPower(
        detector,
        {measurement.Cells.constData(), static_cast<usize>(measurement.Cells.size())});
    report += QStringLiteral("Response %1 · cell area %2 m²\n")
                  .arg(GetDetectorResponseName(detector.Response),
                       FormatValue(renderer::GetVirtualDetectorCellArea(detector)));
    report += QStringLiteral("%1 of %2 cells measured").arg(measured).arg(measurement.Cells.size());
    if (measured > 0)
    {
        report += QStringLiteral(" · relative power %1 to %2").arg(FormatValue(lowest), FormatValue(highest));
        report +=
            QStringLiteral(
                "\nMeasured cells only · effective area %1 m² · weighted mean %2 · integrated relative power %3 m²")
                .arg(FormatValue(power.EffectiveArea),
                     FormatValue(power.MeanRelativePower),
                     FormatValue(power.IntegratedRelativePower));
    }
    report += QLatin1Char('\n');
    if (partial > 0)
    {
        report += QStringLiteral("%1 cells omit diffraction terms. All screens still block rays. "
                                 "Select all edges in World Data for the full field.\n")
                      .arg(partial);
    }
    if (blocked > 0)
    {
        report +=
            QStringLiteral("%1 cells have a path blocked by geometry whose edge field is missing.\n").arg(blocked);
    }
    for (uint32 status = 0; status < LUDUS_DETECTOR_STATUS_COUNT; ++status)
    {
        if (reasons.contains(status) == true)
        {
            report += QStringLiteral("Unresolved: %1\n")
                          .arg(QString::fromUtf8(
                              renderer::DescribeVirtualDetectorStatus(static_cast<VirtualDetectorStatus>(status))));
        }
    }
    return report + measurement.SliceReplay;
}
} // namespace ludus::editor
