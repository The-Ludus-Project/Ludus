#include "internal/detector_sweep.h"

#include "internal/render_scene.h"
#include "internal/rendering_experiment.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/analytic_surface.hpp>

#include <QJsonArray>
#include <QJsonDocument>

namespace ludus::editor
{
using namespace foundation;
namespace renderer = graphics::renderer;
namespace
{
constexpr int32 SWEEP_VERSION = 1;
constexpr uint32 AREA_SAMPLES = 2;
constexpr float32 AXIS_ROUNDING = 1e-5F;
const QString SWEEP_KIND = QStringLiteral("ludus.detector-sweep");
const QString UNITS_ERROR =
    QStringLiteral("Detector power is dimensionless. Camera radiance and display values need a defined response and "
                   "conversion. Open a relative-power detector experiment.");
const QString INVALID_FILE =
    QStringLiteral("Inconsistent detector experiment. Open the original recipe or an intact result file.");

DetectorSweep FailSweep(const QString& message)
{
    DetectorSweep failure;
    failure.Error = message;
    return failure;
}

// Equal centre fractions (2i + 1)/(2n) are exact, including off-axis points and rotated frames.
// Both grids have already passed the detector cell bound.
bool TryMapCentre(uint32 index, uint32 count, uint32 otherCount, uint32& outIndex)
{
    const uint64 numerator = (2 * uint64{index} + 1) * otherCount;
    const uint64 scaled = numerator / count;
    if (numerator % count != 0 || scaled % 2 == 0)
    {
        return false;
    }
    outIndex = static_cast<uint32>(scaled / 2);
    return true;
}

DetectorSweep MakePlan(const QByteArray& identity,
                       renderer::VirtualDetector detector,
                       float32 openingWorld,
                       uint32 cell,
                       QSize alternate)
{
    if (identity.isEmpty() == true ||
        renderer::ValidateVirtualDetector(detector) != renderer::VirtualDetectorError::None ||
        cell >= detector.Rows * detector.Columns || openingWorld * 0.5F <= 0 ||
        math::IsFinite(openingWorld * 2) == false)
    {
        return FailSweep(QStringLiteral("Select a cell on the saved single-slit World and measure again."));
    }
    detector.FootprintSamples = 1;
    renderer::VirtualDetector other = detector;
    other.Columns = static_cast<uint32>(alternate.width());
    other.Rows = static_cast<uint32>(alternate.height());
    other.FootprintSamples = AREA_SAMPLES;
    const renderer::VirtualDetectorError problem = renderer::ValidateVirtualDetector(other);
    if (problem != renderer::VirtualDetectorError::None)
    {
        return FailSweep(QString::fromUtf8(renderer::DescribeVirtualDetectorError(problem)));
    }
    uint32 column = 0;
    uint32 row = 0;
    if ((other.Columns == detector.Columns && other.Rows == detector.Rows) ||
        TryMapCentre(cell % detector.Columns, detector.Columns, other.Columns, column) == false ||
        TryMapCentre(cell / detector.Columns, detector.Rows, other.Rows, row) == false)
    {
        return FailSweep(QStringLiteral("Choose a different grid with this exact cell centre. For the centre of an odd "
                                        "grid, use odd counts on both axes."));
    }
    const uint32 otherCell = row * other.Columns + column;
    DetectorSweep plan;
    uint64 samples = 0;
    QJsonArray widths;
    const auto appendTrial = [&](float32 widthWorld, const renderer::VirtualDetector& grid, uint32 selected) {
        DetectorTrial trial;
        trial.OpeningWorld = widthWorld;
        trial.Cell = selected;
        trial.Measurement.Detector = grid;
        samples += uint64{grid.Columns} * grid.Rows * renderer::GetVirtualDetectorCellSamples(grid);
        plan.Trials.append(trial);
    };
    other.FootprintSamples = 1;
    for (const float32 widthWorld : {openingWorld * 0.5F, openingWorld, openingWorld * 2})
    {
        widths.append(static_cast<float64>(widthWorld));
        appendTrial(widthWorld, detector, cell);
        appendTrial(widthWorld, other, otherCell);
    }
    appendTrial(0, other, otherCell);
    other.FootprintSamples = AREA_SAMPLES;
    appendTrial(0, other, otherCell);
    if (samples > MAXIMUM_EXPERIMENT_TOTAL_SAMPLES || plan.Trials.size() > MAXIMUM_EXPERIMENT_ROWS)
    {
        return FailSweep(
            QStringLiteral("This sweep needs %1 field samples. Reduce the alternate grid to stay within %2.")
                .arg(samples)
                .arg(MAXIMUM_EXPERIMENT_TOTAL_SAMPLES));
    }
    const math::Vector3d positionWorld = renderer::GetVirtualDetectorSamplePosition(detector, cell, 0);
    plan.Recipe = QJsonObject{
        {QStringLiteral("kind"), SWEEP_KIND},
        {QStringLiteral("version"), SWEEP_VERSION},
        {QStringLiteral("measurementSpace"),
         GetExperimentMeasurementSpaceName(ExperimentMeasurementSpace::RelativePower)},
        {QStringLiteral("scene"), QString::fromLatin1(identity.toHex())},
        {QStringLiteral("openingMetres"), widths},
        {QStringLiteral("wavelengthMetres"), static_cast<float64>(detector.WavelengthWorld)},
        {QStringLiteral("positionWorldMetres"), QJsonArray{positionWorld.X, positionWorld.Y, positionWorld.Z}},
        {QStringLiteral("cell"), static_cast<int32>(cell)},
        {QStringLiteral("columns"), static_cast<int32>(detector.Columns)},
        {QStringLiteral("rows"), static_cast<int32>(detector.Rows)},
        {QStringLiteral("alternateColumns"), alternate.width()},
        {QStringLiteral("alternateRows"), alternate.height()},
        {QStringLiteral("controlSamplesPerAxis"), static_cast<int32>(AREA_SAMPLES)},
        {QStringLiteral("samples"), static_cast<qint64>(samples)},
    };
    return plan;
}
} // namespace

DetectorSweep PlanDetectorSweep(const RenderScene& scene, uint32 cell, QSize alternate)
{
    const QString repair = QStringLiteral("Open single-slit.world.json with just its two outward-facing half-planes, "
                                          "one light and one detector. Remove blockers before the uniform control.");
    if (scene.AnalyticSurfaces.size() != 2 || scene.Objects.isEmpty() == false || scene.Voxels.isEmpty() == false ||
        scene.DistanceFields.isEmpty() == false)
    {
        return FailSweep(repair);
    }
    // The fixture has a finite opening along X, with both edges parallel to Y.
    const math::Vector3 firstWorld = scene.AnalyticSurfaces.first().ShapeToWorld.Translation;
    const math::Vector3 secondWorld = scene.AnalyticSurfaces.last().ShapeToWorld.Translation;
    const float32 openingWorld = math::Abs(firstWorld.X - secondWorld.X);
    if (openingWorld == 0 || firstWorld.Z != secondWorld.Z)
    {
        return FailSweep(repair);
    }
    for (const PreviewAnalyticSurface& surface : scene.AnalyticSurfaces)
    {
        const math::Affine3& transform = surface.ShapeToWorld;
        math::Vector3 tangentWorld;
        math::Vector3 faceWorld;
        const float32 outward = transform.Translation.X == math::Min(firstWorld.X, secondWorld.X) ? -1.0F : 1.0F;
        if (surface.Kind != renderer::AnalyticSurfaceKind::HalfPlane ||
            math::TryNormalize(transform.Columns[1], tangentWorld) != math::MathStatus::Success ||
            math::TryNormalize(transform.Columns[0], faceWorld) != math::MathStatus::Success ||
            math::Abs(tangentWorld.X) > AXIS_ROUNDING || math::Abs(tangentWorld.Z) > AXIS_ROUNDING ||
            math::Abs(faceWorld.Z) > AXIS_ROUNDING || faceWorld.X * outward < 1 - AXIS_ROUNDING)
        {
            return FailSweep(repair);
        }
    }
    return MakePlan(scene.Identity, scene.Detector.Detector, openingWorld, cell, alternate);
}

DetectorSweep RunDetectorSweep(RenderScene scene, DetectorSweep plan)
{
    if (plan.Error.isEmpty() == false || plan.Trials.isEmpty() == true)
    {
        return plan;
    }
    if (scene.AnalyticSurfaces.size() != 2 ||
        plan.Recipe.value(QStringLiteral("scene")).toString() != QString::fromLatin1(scene.Identity.toHex()))
    {
        return FailSweep(QStringLiteral("The World changed. Reopen the original World before replay."));
    }
    const float32 first = scene.AnalyticSurfaces.first().ShapeToWorld.Translation.X;
    const float32 last = scene.AnalyticSurfaces.last().ShapeToWorld.Translation.X;
    const float32 midpoint = (first + last) * 0.5F;
    for (DetectorTrial& trial : plan.Trials)
    {
        if (trial.OpeningWorld == 0)
        {
            scene.AnalyticSurfaces.clear();
        }
        else
        {
            const float32 offsetWorld = trial.OpeningWorld * (first < last ? -0.5F : 0.5F);
            scene.AnalyticSurfaces.first().ShapeToWorld.Translation.X = midpoint + offsetWorld;
            scene.AnalyticSurfaces.last().ShapeToWorld.Translation.X = midpoint - offsetWorld;
        }
        scene.Detector.Detector = trial.Measurement.Detector;
        plan.Error = MeasureWorldDetector(scene, trial.Measurement);
        if (plan.Error.isEmpty() == false)
        {
            return plan;
        }
        if (trial.Measurement.Source.Status != renderer::VirtualDetectorStatus::Measured)
        {
            return FailSweep(
                QString::fromUtf8(renderer::DescribeVirtualDetectorStatus(trial.Measurement.Source.Status)));
        }
    }
    return plan;
}

QByteArray EncodeDetectorSweep(const DetectorSweep& sweep, bool shouldIncludeEvidence)
{
    QJsonObject root = sweep.Recipe;
    if (shouldIncludeEvidence == true)
    {
        QJsonArray records;
        for (const DetectorTrial& trial : sweep.Trials)
        {
            records.append(QJsonDocument::fromJson(EncodeDetectorMeasurement(trial.Measurement)).object());
        }
        root.insert(QStringLiteral("measurements"), records);
    }
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

DetectorSweep DecodeDetectorSweep(const QByteArray& bytes, const RenderScene& scene)
{
    if (bytes.size() > MAX_SWEEP_BYTES)
    {
        return FailSweep(INVALID_FILE);
    }
    QJsonObject recipe = QJsonDocument::fromJson(bytes).object();
    if (recipe.isEmpty() == true)
    {
        return FailSweep(INVALID_FILE);
    }
    if (recipe.value(QStringLiteral("measurementSpace")).toString() !=
        GetExperimentMeasurementSpaceName(ExperimentMeasurementSpace::RelativePower))
    {
        return FailSweep(UNITS_ERROR);
    }
    const QJsonValue evidence = recipe.take(QStringLiteral("measurements"));
    const uint32 cell = static_cast<uint32>(recipe.value(QStringLiteral("cell")).toInt(-1));
    const QSize alternate(recipe.value(QStringLiteral("alternateColumns")).toInt(),
                          recipe.value(QStringLiteral("alternateRows")).toInt());
    if (evidence.isUndefined() == true)
    {
        const DetectorSweep plan = PlanDetectorSweep(scene, cell, alternate);
        if (plan.Recipe != recipe || bytes.size() > MAXIMUM_EXPERIMENT_RECIPE_BYTES)
        {
            return FailSweep(QStringLiteral("This recipe does not match the current World or detector settings. Reopen "
                                            "the original World or create a new sweep."));
        }
        return plan;
    }
    const QJsonArray records = evidence.toArray();
    const QJsonArray widths = recipe.value(QStringLiteral("openingMetres")).toArray();
    if (records.size() != DETECTOR_TRIAL_COUNT || widths.size() < 2)
    {
        return FailSweep(INVALID_FILE);
    }
    DetectorSweep sweep;
    for (qsizetype index = 0; index < records.size(); ++index)
    {
        DetectorMeasurement measurement;
        const QString problem =
            DecodeDetectorMeasurement(QJsonDocument(records[index].toObject()).toJson(QJsonDocument::Compact),
                                      measurement);
        if (problem.isEmpty() == false)
        {
            return FailSweep(problem);
        }
        if (index == 0)
        {
            sweep = MakePlan(QByteArray::fromHex(recipe.value(QStringLiteral("scene")).toString().toLatin1()),
                             measurement.Detector,
                             static_cast<float32>(widths[1].toDouble()),
                             cell,
                             alternate);
            if (sweep.Recipe != recipe || sweep.Trials.size() != records.size())
            {
                return FailSweep(INVALID_FILE);
            }
        }
        const renderer::VirtualDetectorSource& source = sweep.Trials.first().Measurement.Source;
        if (measurement.Provider != DetectorProvider::CpuReference ||
            measurement.Source.Status != renderer::VirtualDetectorStatus::Measured ||
            AreDetectorsEqual(measurement.Detector, sweep.Trials[index].Measurement.Detector) == false ||
            (index > 0 &&
             (source.LightId != measurement.Source.LightId || source.IsPlaneWave != measurement.Source.IsPlaneWave ||
              source.PositionOrDirectionWorld != measurement.Source.PositionOrDirectionWorld)))
        {
            return FailSweep(INVALID_FILE);
        }
        sweep.Trials[index].Measurement = Move(measurement);
    }
    return sweep;
}
} // namespace ludus::editor
