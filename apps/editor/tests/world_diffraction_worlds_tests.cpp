// The shipped virtual detector Worlds in tests/scenes/diffraction/virtual-detector (issue 4165): what they hold, how
// they save and edit, and their measured fields against wave_screens_reference.h, which shares no code with the
// detector.

#include "../../../modules/graphics/renderer/tests/wave_screens_reference.h"
#include "internal/detector_measurement.h"
#include "internal/render_graph_extraction.h"
#include "internal/render_graph_preview.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/world_document.h"
#include "internal/world_virtual_detector.h"
#include "viewport_project_graph.h"
#include "virtual_detector_world.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/virtual_detector.hpp>

#include <QByteArray>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QSaveFile>
#include <QSize>
#include <QString>
#include <QTemporaryDir>
#include <QTest>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

namespace ludus::editor
{
namespace
{
namespace math = foundation::math;
namespace renderer = graphics::renderer;
using foundation::float32;
using foundation::float64;
using foundation::int32;
using foundation::uint64;
using foundation::usize;
using renderer::VirtualDetectorCell;
using renderer::VirtualDetectorStatus;
using tests::AddPreset;
using tests::EditComponent;
using tests::LoadScene;
using tests::MakeDefaultWorld;
using tests::Measure;
using tests::RequireEqualCells;
using wave_test::ScreenBench;

// The documented bench, in metres. The Worlds must hold these values; nothing here is read from them.
constexpr float64 WAVELENGTH_WORLD = 0.005;
constexpr float64 SOURCE_DEPTH_WORLD = 0.5;
constexpr float64 WINDOW_DEPTH_WORLD = -1;
constexpr float64 WINDOW_SIZE_WORLD = 0.8;
constexpr float64 SLIT_EDGE_WORLD = 0.025;
/// Where the straight rays past the slit's edges meet the window: 0.025 m times (0.5 + 1) / 0.5.
constexpr float64 SLIT_SHADOW_WORLD = 0.075;
constexpr usize ODD_CELLS = 121;
constexpr usize EVEN_CELLS = 120;
/// Grids that leave room for finite footprints within MAX_VIRTUAL_DETECTOR_SAMPLES.
constexpr usize ODD_FOOTPRINT_CELLS = 61;
constexpr usize EVEN_FOOTPRINT_CELLS = 60;
constexpr usize CALIBRATION_CELLS = 5;
constexpr usize CALIBRATION_SAMPLES = 4;

/// The detector's point-source error is at most this over kL per edge, plus the transition function's accuracy; see
/// docs/development/render-graph-authoring.md, "Measure a field on a virtual detector".
constexpr float64 POINT_ERROR_SCALE = 0.012;
constexpr float64 EXACT_TOLERANCE = 1e-6;
/// kL at normal incidence, L = 0.5 * 1 / (0.5 + 1). Every oblique path of these Worlds has a larger L.
constexpr float64 SMALLEST_DISTANCE_WAVENUMBER = 2 * math::kPi / WAVELENGTH_WORLD / 3;
/// Binary32 transforms place mirrored edges within about 1e-7 m, a small part of the 5 mm wavelength.
constexpr float64 SYMMETRY_TOLERANCE = 1e-4;

enum class Experiment : foundation::uint8
{
    KnifeEdge,
    SingleSlit,
};
QString GetWorldPath(Experiment experiment)
{
    const QString name =
        experiment == Experiment::KnifeEdge ? QStringLiteral("knife-edge") : QStringLiteral("single-slit");
    return QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT
                          "/tests/scenes/diffraction/virtual-detector/authoring/%1.world.json")
        .arg(name);
}
WorldDocument OpenWorld(const QString& path)
{
    QFile file(path);
    INFO(path.toStdString());
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    WorldDocument world = tests::MakeDefaultWorld();
    QString error;
    const bool isLoaded = world.Load(file.readAll(), error);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    return world;
}
void SaveWorld(const QString& path, WorldDocument& inoutWorld)
{
    QSaveFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    const QByteArray bytes = inoutWorld.Encode();
    REQUIRE(file.write(bytes) == bytes.size());
    REQUIRE(file.commit() == true);
    inoutWorld.AcknowledgeSave();
}
QString FindEntity(const WorldDocument& world, const QString& name)
{
    for (const QJsonValue entry : world.Draft().value(QStringLiteral("entities")).toArray())
    {
        const QJsonObject entity = entry.toObject();
        if (entity.value(QStringLiteral("name")).toString() == name)
        {
            return entity.value(QStringLiteral("id")).toString();
        }
    }
    FAIL("The World has no entity named " << name.toStdString());
    return {};
}
void Edit(WorldDocument& inoutWorld, const QString& name, const QString& component, const QJsonObject& changes)
{
    QString error;
    const bool isEdited = EditComponent(inoutWorld, FindEntity(inoutWorld, name), component, changes, error);
    INFO(error.toStdString());
    REQUIRE(isEdited == true);
}
void EditDetector(WorldDocument& inoutWorld, const QJsonObject& changes)
{
    Edit(inoutWorld, QStringLiteral("Virtual Detector"), GetVirtualDetectorComponentId(), changes);
}
void Place(WorldDocument& inoutWorld, const QString& name, const QJsonObject& position)
{
    Edit(inoutWorld, name, QStringLiteral("transform"), position);
}
/// A square grid of the window with one footprint setting.
struct Grid final
{
    usize Cells = ODD_CELLS;
    usize Footprint = 1;
};
DetectorMeasurement MeasureGrid(WorldDocument& inoutWorld, const Grid& grid)
{
    const qint64 cells = static_cast<qint64>(grid.Cells);
    EditDetector(inoutWorld,
                 {{QStringLiteral("columns"), cells},
                  {QStringLiteral("rows"), cells},
                  {QStringLiteral("footprint"), static_cast<qint64>(grid.Footprint)}});
    return Measure(LoadScene(inoutWorld));
}
/// One cell of vanishing extent at x on the window's plane.
VirtualDetectorCell MeasureAt(WorldDocument& inoutWorld, float64 xWorld)
{
    EditDetector(inoutWorld,
                 {{QStringLiteral("columns"), 1}, {QStringLiteral("rows"), 1}, {QStringLiteral("footprint"), 1}});
    Place(inoutWorld, QStringLiteral("Virtual Detector"), {{QStringLiteral("x"), xWorld}});
    return Measure(LoadScene(inoutWorld)).Cells.first();
}
ScreenBench MakeReference(Experiment experiment)
{
    ScreenBench bench;
    bench.SourceWorld = {0, 0, SOURCE_DEPTH_WORLD};
    bench.WavelengthWorld = WAVELENGTH_WORLD;
    if (experiment == Experiment::KnifeEdge)
    {
        bench.Screens[0] = { .EdgeXWorld = 0, .IsCoveringPositiveX = false };
        bench.ScreenCount = 1;
        return bench;
    }
    bench.Screens[0] = { .EdgeXWorld = -SLIT_EDGE_WORLD, .IsCoveringPositiveX = false };
    bench.Screens[1] = { .EdgeXWorld = SLIT_EDGE_WORLD, .IsCoveringPositiveX = true };
    bench.ScreenCount = 2;
    return bench;
}
wave_test::ReceiverWindow MakeWindow(usize cells)
{
    return
    {
        .CenterWorld = {0, 0, WINDOW_DEPTH_WORLD},
        .WidthWorld = WINDOW_SIZE_WORLD,
        .HeightWorld = WINDOW_SIZE_WORLD,
        .Columns = cells,
        .Rows = cells,
    };
}
/// Largest admitted field error of a bench: every edge adds its own.
float64 GetFieldBound(const ScreenBench& bench)
{
    return static_cast<float64>(bench.ScreenCount) *
           (POINT_ERROR_SCALE / SMALLEST_DISTANCE_WAVENUMBER + EXACT_TOLERANCE);
}
/// A power's error from a field's: | |a|^2 - |b|^2 | <= |a - b| (|a| + |b|), with room for |b|'s own error.
float64 GetPowerBound(float64 fieldBound, float64 power)
{
    return fieldBound * (2 * math::Sqrt(power) + fieldBound);
}
const VirtualDetectorCell& GetCell(const DetectorMeasurement& measurement, const wave_test::ReceiverCell& cell)
{
    return measurement.Cells[static_cast<qsizetype>(cell.Row * measurement.Detector.Columns + cell.Column)];
}
/// Require a full window whose cells are all measured.
void RequireMeasured(const DetectorMeasurement& measurement)
{
    REQUIRE(measurement.Cells.size() ==
            static_cast<qsizetype>(usize{measurement.Detector.Columns} * measurement.Detector.Rows));
    qsizetype measured = 0;
    for (const VirtualDetectorCell& cell : measurement.Cells)
    {
        measured += cell.Status == VirtualDetectorStatus::Measured ? 1 : 0;
    }
    REQUIRE(measured == measurement.Cells.size());
}
} // namespace

TEST_CASE("The shipped diffraction Worlds hold only their boundaries, source and detector",
          "[editor][world][virtual-detector][diffraction-worlds]")
{
    const Experiment experiment = GENERATE(Experiment::KnifeEdge, Experiment::SingleSlit);
    const WorldDocument world = OpenWorld(GetWorldPath(experiment));
    const usize screens = MakeReference(experiment).ScreenCount;
    const QJsonObject draft = world.Draft();
    CHECK(draft.value(QStringLiteral("version")).toInt() == 1);
    CHECK(draft.contains(QStringLiteral("scene")) == false);
    CHECK(draft.value(QStringLiteral("entities")).toArray().size() == static_cast<qsizetype>(screens + 2));
    for (const QJsonValue entity : draft.value(QStringLiteral("entities")).toArray())
    {
        const QJsonObject components = entity.toObject().value(QStringLiteral("components")).toObject();
        CHECK(components.contains(QStringLiteral("renderable")) == false);
        CHECK(components.size() == 2);
    }
    const DetectorMeasurement measurement = Measure(LoadScene(world));
    RequireMeasured(measurement);
    CHECK(measurement.Source.IsPlaneWave == false);
    CHECK(measurement.Source.PositionOrDirectionWorld == math::Vector3{0, 0, static_cast<float32>(SOURCE_DEPTH_WORLD)});
    const renderer::VirtualDetector& detector = measurement.Detector;
    CHECK(detector.CenterWorld == math::Vector3{0, 0, static_cast<float32>(WINDOW_DEPTH_WORLD)});
    CHECK(detector.WidthWorld == static_cast<float32>(WINDOW_SIZE_WORLD));
    CHECK(detector.HeightWorld == static_cast<float32>(WINDOW_SIZE_WORLD));
    CHECK(detector.Columns == ODD_CELLS);
    CHECK(detector.Rows == ODD_CELLS);
    CHECK(detector.FootprintSamples == 1);
    CHECK(detector.Response == renderer::VirtualDetectorResponse::UniformV1);
    CHECK(detector.WavelengthWorld == static_cast<float32>(WAVELENGTH_WORLD));
    CHECK(detector.Geometry == renderer::VirtualDetectorGeometry::Reject);
}

TEST_CASE("The shipped diffraction Worlds match an exact point-source solution at cell centres",
          "[editor][world][virtual-detector][diffraction-worlds]")
{
    const Experiment experiment = GENERATE(Experiment::KnifeEdge, Experiment::SingleSlit);
    const usize cells = GENERATE(ODD_CELLS, EVEN_CELLS);
    CAPTURE(experiment, cells);
    WorldDocument world = OpenWorld(GetWorldPath(experiment));
    const DetectorMeasurement measurement = MeasureGrid(world, { .Cells = cells });
    RequireMeasured(measurement);
    const ScreenBench bench = MakeReference(experiment);
    const wave_test::ReceiverWindow window = MakeWindow(cells);
    const float64 fieldBound = GetFieldBound(bench);
    // The middle row and a corner row, where the paths also run along the edges.
    constexpr usize COLUMN_STRIDE = 5;
    float64 largestInterference = 0;
    for (const usize row : {cells / 2, cells - 1})
    {
        for (usize column = 0; column < cells; column += COLUMN_STRIDE)
        {
            const VirtualDetectorCell& cell = GetCell(measurement, { .Column = column, .Row = row });
            const math::Vector3d positionWorld = ComputeReceiverCenter(window, { .Column = column, .Row = row });
            const wave_test::WaveField expected = EvaluateScreensField(bench, positionWorld);
            const float64 power = wave_test::ComputePower(expected);
            CAPTURE(row, positionWorld.X, cell.Field.Real, cell.Field.Imaginary, expected.Real, expected.Imaginary);
            CHECK(math::Abs(cell.PositionWorld.X - positionWorld.X) < EXACT_TOLERANCE);
            CHECK(math::Abs(cell.PositionWorld.Y - positionWorld.Y) < EXACT_TOLERANCE);
            CHECK(wave_test::ComputeDistance(cell.Field, expected) < fieldBound);
            CHECK(math::Abs(cell.RelativePower - power) < GetPowerBound(fieldBound, power));
            // The same edges without their mutual interference.
            const float64 direct = cell.IsDirectVisible == true ? 1 : 0;
            float64 incoherentPower = direct;
            for (usize index = 0; index < bench.ScreenCount; ++index)
            {
                const wave_test::WaveField field = EvaluateScreenField(bench, bench.Screens[index], positionWorld);
                // An edge's own field is at most half the source's, so the total tells whether this screen is passed.
                const float64 passed = field.Real > 0.5 ? 1 : 0;
                incoherentPower += wave_test::ComputePower({field.Real - passed, field.Imaginary});
            }
            largestInterference = math::Max(largestInterference, math::Abs(power - incoherentPower));
        }
    }
    // An incoherent sum would miss the reference by far more than any bound above.
    constexpr float64 INTERFERENCE = 0.1;
    CHECK(largestInterference > INTERFERENCE);
}

TEST_CASE("Finite footprints of the shipped diffraction Worlds average the exact power",
          "[editor][world][virtual-detector][diffraction-worlds]")
{
    const Experiment experiment = GENERATE(Experiment::KnifeEdge, Experiment::SingleSlit);
    const usize cells = GENERATE(ODD_FOOTPRINT_CELLS, EVEN_FOOTPRINT_CELLS);
    CAPTURE(experiment, cells);
    constexpr usize FOOTPRINT = 4;
    WorldDocument world = OpenWorld(GetWorldPath(experiment));
    const DetectorMeasurement points = MeasureGrid(world, { .Cells = cells });
    const DetectorMeasurement averages = MeasureGrid(world, { .Cells = cells, .Footprint = FOOTPRINT });
    RequireMeasured(points);
    RequireMeasured(averages);
    // A finite footprint changes the power only; the complex field stays the centre's.
    float64 largestCentreChange = 0;
    float64 largestAveraging = 0;
    for (qsizetype index = 0; index < points.Cells.size(); ++index)
    {
        const VirtualDetectorCell& point = points.Cells[index];
        const VirtualDetectorCell& average = averages.Cells[index];
        largestCentreChange = math::Max(largestCentreChange, wave_test::ComputeDistance(point.Field, average.Field));
        largestAveraging = math::Max(largestAveraging, math::Abs(point.RelativePower - average.RelativePower));
    }
    CHECK(largestCentreChange == 0);
    // Far above the reference's bound, so the comparison below could not pass with centre powers.
    constexpr float64 AVERAGING = 4e-3;
    CHECK(largestAveraging > AVERAGING);
    const ScreenBench bench = MakeReference(experiment);
    const wave_test::ReceiverWindow window = MakeWindow(cells);
    constexpr usize COLUMN_STRIDE = 12;
    for (usize column = 0; column < cells; column += COLUMN_STRIDE)
    {
        const wave_test::ReceiverCell cell{ .Column = column, .Row = cells / 2 };
        const float64 expected = AverageScreensPower(bench,
                                                     window,
                                                     cell,
                                                     {
                                                         .AcrossX = FOOTPRINT,
                                                         .AcrossY = FOOTPRINT,
                                                     });
        const float64 measured = GetCell(averages, cell).RelativePower;
        CAPTURE(column, measured, expected);
        CHECK(math::Abs(measured - expected) < GetPowerBound(GetFieldBound(bench), expected));
    }
    // Sixteen samples across the fringes stand for the cell's integral: four are nearer to it than the centre is.
    const wave_test::ReceiverCell bright{ .Column = cells / 2 + 2, .Row = cells / 2 };
    const float64 integral = AverageScreensPower(bench, window, bright, { .AcrossX = 4 * FOOTPRINT, .AcrossY = 2 });
    CHECK(math::Abs(GetCell(averages, bright).RelativePower - integral) <
          math::Abs(GetCell(points, bright).RelativePower - integral));
}

TEST_CASE("The shipped diffraction Worlds switch the direct field at the geometric shadow edges only",
          "[editor][world][virtual-detector][diffraction-worlds]")
{
    struct Transition final
    {
        Experiment World = Experiment::KnifeEdge;
        float64 ShadowXWorld = 0;
        /// +1 when larger x is lit, otherwise -1.
        float64 LitSide = 1;
    };
    constexpr usize TRANSITIONS = 3;
    constexpr float64 STEP_WORLD = 1e-5;
    // The field turns by under 0.03 per millimetre here, so the step moves it by under 1e-3.
    constexpr float64 STEP_TOLERANCE = 1e-3;
    const foundation::StaticArray<Transition, TRANSITIONS> transitions{{
        { .World = Experiment::KnifeEdge, .ShadowXWorld = 0, .LitSide = 1 },
        { .World = Experiment::SingleSlit, .ShadowXWorld = -SLIT_SHADOW_WORLD, .LitSide = 1 },
        { .World = Experiment::SingleSlit, .ShadowXWorld = SLIT_SHADOW_WORLD, .LitSide = -1 },
    }};
    for (const Transition& transition : transitions)
    {
        CAPTURE(transition.World, transition.ShadowXWorld);
        WorldDocument world = OpenWorld(GetWorldPath(transition.World));
        const ScreenBench bench = MakeReference(transition.World);
        const VirtualDetectorCell middle = MeasureAt(world, transition.ShadowXWorld);
        const float64 litXWorld = transition.ShadowXWorld + transition.LitSide * STEP_WORLD;
        const VirtualDetectorCell lit = MeasureAt(world, litXWorld);
        const float64 shadowedXWorld = transition.ShadowXWorld - transition.LitSide * STEP_WORLD;
        const VirtualDetectorCell shadowed = MeasureAt(world, shadowedXWorld);
        CHECK(lit.IsDirectVisible == true);
        CHECK(shadowed.IsDirectVisible == false);
        CHECK(wave_test::ComputeDistance(lit.Field, shadowed.Field) < STEP_TOLERANCE);
        const wave_test::WaveField expected =
            EvaluateScreensField(bench, {transition.ShadowXWorld, 0, WINDOW_DEPTH_WORLD});
        CAPTURE(middle.Field.Real, middle.Field.Imaginary, expected.Real, expected.Imaginary);
        CHECK(wave_test::ComputeDistance(middle.Field, expected) < GetFieldBound(bench));
        if (transition.World == Experiment::KnifeEdge)
        {
            // Half the field and one quarter of the power on the edge of the shadow.
            constexpr float64 QUARTER_POWER = 0.25;
            CHECK(wave_test::ComputeDistance(middle.Field, {0.5, 0}) < GetFieldBound(bench));
            CHECK(math::Abs(middle.RelativePower - QUARTER_POWER) < GetFieldBound(bench));
        }
    }
}

TEST_CASE("The shipped knife edge darkens steadily into its shadow and the slit is symmetric",
          "[editor][world][virtual-detector][diffraction-worlds]")
{
    const usize cells = GENERATE(ODD_CELLS, EVEN_CELLS);
    CAPTURE(cells);
    WorldDocument knife = OpenWorld(GetWorldPath(Experiment::KnifeEdge));
    const DetectorMeasurement shadow = MeasureGrid(knife, { .Cells = cells });
    for (usize row = 0; row < cells; ++row)
    {
        // The knife blocks negative x: no fringes there, and less power in every cell farther from the edge.
        for (usize column = 1; column <= cells / 2; ++column)
        {
            const float64 previous = GetCell(shadow, { .Column = column - 1, .Row = row }).RelativePower;
            REQUIRE(previous < GetCell(shadow, { .Column = column, .Row = row }).RelativePower);
        }
    }
    WorldDocument slit = OpenWorld(GetWorldPath(Experiment::SingleSlit));
    const DetectorMeasurement image = MeasureGrid(slit, { .Cells = cells });
    float64 largestAsymmetry = 0;
    for (usize row = 0; row < cells; ++row)
    {
        for (usize column = 0; column < cells; ++column)
        {
            const VirtualDetectorCell& cell = GetCell(image, { .Column = column, .Row = row });
            const VirtualDetectorCell& acrossX = GetCell(image, { .Column = cells - 1 - column, .Row = row });
            const VirtualDetectorCell& acrossY = GetCell(image, { .Column = column, .Row = cells - 1 - row });
            largestAsymmetry = math::Max(largestAsymmetry, wave_test::ComputeDistance(cell.Field, acrossX.Field));
            largestAsymmetry = math::Max(largestAsymmetry, wave_test::ComputeDistance(cell.Field, acrossY.Field));
        }
    }
    CHECK(largestAsymmetry < SYMMETRY_TOLERANCE);
}

TEST_CASE("The shipped diffraction Worlds save, reopen, move and undo each boundary and the detector",
          "[editor][world][virtual-detector][diffraction-worlds]")
{
    const QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString copy = directory.filePath(QStringLiteral("experiment.world.json"));
    WorldDocument world = OpenWorld(GetWorldPath(Experiment::SingleSlit));
    const DetectorMeasurement shipped = Measure(LoadScene(world));
    SaveWorld(copy, world);
    CHECK(OpenWorld(copy).Draft() == world.Draft());
    RequireEqualCells(shipped, Measure(LoadScene(OpenWorld(copy))));

    // Moving one screen leaves the other, the source and every cell where they were.
    constexpr float64 MOVED_EDGE_WORLD = 0.05;
    Place(world, QStringLiteral("Right screen"), {{QStringLiteral("x"), MOVED_EDGE_WORLD}});
    const DetectorMeasurement widened = Measure(LoadScene(world));
    RequireMeasured(widened);
    CHECK(AreDetectorsEqual(shipped.Detector, widened.Detector) == true);
    ScreenBench bench = MakeReference(Experiment::SingleSlit);
    bench.Screens[1].EdgeXWorld = MOVED_EDGE_WORLD;
    const wave_test::ReceiverWindow window = MakeWindow(ODD_CELLS);
    constexpr usize COLUMN_STRIDE = 12;
    for (usize column = 0; column < ODD_CELLS; column += COLUMN_STRIDE)
    {
        const wave_test::ReceiverCell cell{ .Column = column, .Row = ODD_CELLS / 2 };
        CHECK(GetCell(shipped, cell).PositionWorld == GetCell(widened, cell).PositionWorld);
        CHECK(wave_test::ComputeDistance(GetCell(widened, cell).Field,
                                         EvaluateScreensField(bench, ComputeReceiverCenter(window, cell))) <
              GetFieldBound(bench));
    }

    // Moving the detector by whole cells then reads the same field at the same world positions.
    constexpr usize MOVED_CELLS = 15;
    const float64 cellWorld = WINDOW_SIZE_WORLD / static_cast<float64>(ODD_CELLS);
    Place(world,
          QStringLiteral("Virtual Detector"),
          {{QStringLiteral("x"), static_cast<float64>(MOVED_CELLS) * cellWorld}});
    const DetectorMeasurement moved = Measure(LoadScene(world));
    float64 largestMove = 0;
    for (usize column = 0; column + MOVED_CELLS < ODD_CELLS; ++column)
    {
        const VirtualDetectorCell& before = GetCell(widened, { .Column = column + MOVED_CELLS, .Row = ODD_CELLS / 2 });
        const VirtualDetectorCell& after = GetCell(moved, { .Column = column, .Row = ODD_CELLS / 2 });
        CHECK(math::Abs(before.PositionWorld.X - after.PositionWorld.X) < EXACT_TOLERANCE);
        largestMove = math::Max(largestMove, wave_test::ComputeDistance(before.Field, after.Field));
    }
    CHECK(largestMove < SYMMETRY_TOLERANCE);
    SaveWorld(copy, world);
    RequireEqualCells(moved, Measure(LoadScene(OpenWorld(copy))));

    // Undo takes the detector back first, then the screen.
    REQUIRE(world.Undo() == true);
    RequireEqualCells(widened, Measure(LoadScene(world)));
    REQUIRE(world.Undo() == true);
    RequireEqualCells(shipped, Measure(LoadScene(world)));
    CHECK(world.Draft() == OpenWorld(GetWorldPath(Experiment::SingleSlit)).Draft());
}

TEST_CASE("A saved slit keeps its field while its power response changes",
          "[editor][world][virtual-detector][diffraction-worlds]")
{
    WorldDocument world = OpenWorld(GetWorldPath(Experiment::SingleSlit));
    const DetectorMeasurement uniform =
        MeasureGrid(world, { .Cells = CALIBRATION_CELLS, .Footprint = CALIBRATION_SAMPLES });
    RequireMeasured(uniform);
    REQUIRE(uniform.Detector.Response == renderer::VirtualDetectorResponse::UniformV1);
    EditDetector(world, {{QStringLiteral("response"), QStringLiteral("linearXV1")}});
    const QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString copy = directory.filePath(QStringLiteral("calibrated.world.json"));
    SaveWorld(copy, world);
    const DetectorMeasurement linear = Measure(LoadScene(OpenWorld(copy)));
    RequireMeasured(linear);
    REQUIRE(linear.Detector.Response == renderer::VirtualDetectorResponse::LinearXV1);
    CHECK(AreDetectorsEqual(linear.Detector, uniform.Detector) == false);
    CHECK(HasMatchingDetectorSampling(linear.Detector, uniform.Detector) == true);
    const ScreenBench bench = MakeReference(Experiment::SingleSlit);
    const wave_test::ReceiverWindow window = MakeWindow(CALIBRATION_CELLS);
    const wave_test::CellSamples samples{ .AcrossX = CALIBRATION_SAMPLES, .AcrossY = CALIBRATION_SAMPLES };
    float64 largestChange = 0;
    for (qsizetype index = 0; index < linear.Cells.size(); ++index)
    {
        const VirtualDetectorCell& cell = linear.Cells[index];
        CHECK(cell.PositionWorld == uniform.Cells[index].PositionWorld);
        CHECK(wave_test::ComputeDistance(cell.Field, uniform.Cells[index].Field) == 0);
        largestChange = math::Max(largestChange, math::Abs(cell.RelativePower - uniform.Cells[index].RelativePower));
        const wave_test::ReceiverCell position
        {
            .Column = static_cast<usize>(index) % CALIBRATION_CELLS,
            .Row = static_cast<usize>(index) / CALIBRATION_CELLS,
        };
        const float64 expected = AverageScreensPower(bench, window, position, samples, true);
        CHECK(math::Abs(expected - cell.RelativePower) < GetPowerBound(GetFieldBound(bench), expected));
    }
    CHECK(largestChange > EXACT_TOLERANCE);
    CHECK(CompareDetectors(linear, uniform).LargestPower == largestChange);
    DetectorMeasurement reopened;
    REQUIRE(DecodeDetectorMeasurement(EncodeDetectorMeasurement(linear), reopened).isEmpty() == true);
    CHECK(AreDetectorsEqual(reopened.Detector, linear.Detector) == true);
    RequireEqualCells(linear, reopened);
    CHECK(DescribeDetectorMeasurement(reopened).contains(QStringLiteral("integrated relative power")) == true);
    REQUIRE(world.Undo() == true);
    RequireEqualCells(uniform, Measure(LoadScene(world)));
}

TEST_CASE("Presets in an empty World rebuild both shipped diffraction Worlds",
          "[editor][world][virtual-detector][diffraction-worlds]")
{
    // The steps of "Measure the shipped knife edge and slit" in docs/development/editor-workspace.md.
    constexpr float64 SOURCE_Z_WORLD = 0.5;
    constexpr float64 HALF_SLIT_WORLD = 0.025;
    constexpr float64 HALF_TURN_DEGREES = 180;
    const QString transform = QStringLiteral("transform");
    WorldDocument world = MakeDefaultWorld();
    QString error;
    const QString left = AddPreset(world, QStringLiteral("Analytic Half-Plane"));
    REQUIRE(EditComponent(world, left, transform, {{QStringLiteral("rz"), HALF_TURN_DEGREES}}, error) == true);
    const QString light = AddPreset(world, QStringLiteral("Point Light"));
    REQUIRE(EditComponent(world,
                          light,
                          transform,
                          {{QStringLiteral("x"), 0}, {QStringLiteral("y"), 0}, {QStringLiteral("z"), SOURCE_Z_WORLD}},
                          error) == true);
    AddPreset(world, QStringLiteral("Virtual Detector"));
    EditDetector(world,
                 {{QStringLiteral("width"), WINDOW_SIZE_WORLD},
                  {QStringLiteral("height"), WINDOW_SIZE_WORLD},
                  {QStringLiteral("columns"), static_cast<int>(ODD_CELLS)},
                  {QStringLiteral("rows"), static_cast<int>(ODD_CELLS)}});
    RequireEqualCells(Measure(LoadScene(OpenWorld(GetWorldPath(Experiment::KnifeEdge)))), Measure(LoadScene(world)));

    REQUIRE(EditComponent(world, left, transform, {{QStringLiteral("x"), -HALF_SLIT_WORLD}}, error) == true);
    const QString right = AddPreset(world, QStringLiteral("Analytic Half-Plane"));
    REQUIRE(EditComponent(world, right, transform, {{QStringLiteral("x"), HALF_SLIT_WORLD}}, error) == true);
    RequireEqualCells(Measure(LoadScene(OpenWorld(GetWorldPath(Experiment::SingleSlit)))), Measure(LoadScene(world)));
}

TEST_CASE("Disabling one screen of the shipped slit leaves the shipped knife edge",
          "[editor][world][virtual-detector][diffraction-worlds]")
{
    WorldDocument slit = OpenWorld(GetWorldPath(Experiment::SingleSlit));
    Place(slit, QStringLiteral("Left screen"), {{QStringLiteral("x"), 0}});
    Edit(slit, QStringLiteral("Right screen"), QStringLiteral("analyticSurface"), {{QStringLiteral("enabled"), false}});
    const WorldDocument knife = OpenWorld(GetWorldPath(Experiment::KnifeEdge));
    RequireEqualCells(Measure(LoadScene(knife)), Measure(LoadScene(slit)));
}

namespace
{
/// A cube outside the window's x extent whose shadow falls on it, because the source is farther out still.
WorldDocument MakeBlockedWorld(const QString& geometry)
{
    constexpr float64 SOURCE_X_WORLD = 0.9;
    constexpr float64 CUBE_X_WORLD = 0.66;
    constexpr float64 CUBE_Z_WORLD = 0.1;
    constexpr float64 CUBE_SIZE_WORLD = 0.06;
    WorldDocument world = OpenWorld(GetWorldPath(Experiment::KnifeEdge));
    Place(world, QStringLiteral("Point source"), {{QStringLiteral("x"), SOURCE_X_WORLD}});
    EditDetector(world, {{QStringLiteral("geometry"), geometry}});
    const QString cube = AddPreset(world, QStringLiteral("Cube"));
    QString error;
    REQUIRE(EditComponent(world,
                          cube,
                          QStringLiteral("transform"),
                          {{QStringLiteral("x"), CUBE_X_WORLD},
                           {QStringLiteral("y"), 0},
                           {QStringLiteral("z"), CUBE_Z_WORLD},
                           {QStringLiteral("sx"), CUBE_SIZE_WORLD},
                           {QStringLiteral("sy"), CUBE_SIZE_WORLD},
                           {QStringLiteral("sz"), CUBE_SIZE_WORLD}},
                          error) == true);
    return world;
}
} // namespace

TEST_CASE("Geometry outside the shipped window changes only the cells whose paths it crosses",
          "[editor][world][virtual-detector][diffraction-worlds]")
{
    WorldDocument open = MakeBlockedWorld(QStringLiteral("reject"));
    // Beyond every path from the source to the window or the edge.
    constexpr float64 CLEAR_X_WORLD = 3;
    Place(open, QStringLiteral("Cube"), {{QStringLiteral("x"), CLEAR_X_WORLD}});
    const DetectorMeasurement clear = Measure(LoadScene(open));
    RequireMeasured(clear);
    const DetectorMeasurement rejected = Measure(LoadScene(MakeBlockedWorld(QStringLiteral("reject"))));
    const DetectorMeasurement blocked = Measure(LoadScene(MakeBlockedWorld(QStringLiteral("blockOnly"))));
    RequireMeasured(blocked);
    qsizetype crossed = 0;
    for (qsizetype index = 0; index < clear.Cells.size(); ++index)
    {
        const VirtualDetectorCell& cell = clear.Cells[index];
        if (rejected.Cells[index].Status == VirtualDetectorStatus::Measured)
        {
            REQUIRE(wave_test::ComputeDistance(rejected.Cells[index].Field, cell.Field) == 0);
            REQUIRE(blocked.Cells[index].HasBlockedPath == false);
            continue;
        }
        ++crossed;
        REQUIRE(rejected.Cells[index].Status == VirtualDetectorStatus::UnmodelledGeometry);
        REQUIRE(rejected.Cells[index].RelativePower == 0);
        // The cube takes the direct path; the edge's path passes it and keeps its field.
        REQUIRE(blocked.Cells[index].HasBlockedPath == true);
        REQUIRE(blocked.Cells[index].IsDirectVisible == false);
        REQUIRE(wave_test::ComputeDistance(blocked.Cells[index].Field, cell.DiffractedField) == 0);
    }
    CHECK(crossed > 0);
    CHECK(crossed < clear.Cells.size());
}

#ifdef LUDUS_EDITOR_VIRTUAL_DETECTOR_FIXTURE
namespace
{
constexpr int32 GRAPH_TIMEOUT_MILLISECONDS = 120000;
/// The limits of the detector's GPU parity contract, over the binary64 CPU reference.
constexpr float64 GRAPH_FIELD_TOLERANCE = 1.5e-3;
constexpr float64 GRAPH_POWER_TOLERANCE = 4e-3;
constexpr float64 GRAPH_POSITION_TOLERANCE_WORLD = 1e-6;

/// The cells that the graph measures once it drew `scene`, whose reference supplies the metadata.
DetectorMeasurement
ReadGraph(RenderGraphPreview& inoutGraph, const RenderScene& scene, const DetectorMeasurement& reference)
{
    QByteArray records;
    QString problem;
    bool isOrdered = false;
    bool hasRecords = false;
    const QMetaObject::Connection readable =
        QObject::connect(&inoutGraph, &RenderGraphPreview::ResultsReadable, &inoutGraph, [&]() {
            if (isOrdered == false)
            {
                isOrdered = inoutGraph.RequestDetector(scene.Identity, problem) == RenderGraphDetectorRequest::Ordered;
            }
        });
    const QMetaObject::Connection read =
        QObject::connect(&inoutGraph, &RenderGraphPreview::DetectorRead, &inoutGraph, [&](const QByteArray& bytes) {
            records = bytes;
            hasRecords = true;
        });
    const bool hasRead = QTest::qWaitFor(
        [&inoutGraph, &hasRecords]() {
            inoutGraph.Tick();
            return hasRecords;
        },
        GRAPH_TIMEOUT_MILLISECONDS);
    QObject::disconnect(readable);
    QObject::disconnect(read);
    INFO(problem.toStdString() << " " << inoutGraph.GetDisplayStatus().toStdString());
    REQUIRE(hasRead == true);
    DetectorMeasurement measured;
    if (reference.Detector.Response == renderer::VirtualDetectorResponse::LinearXV1)
    {
        DetectorMeasurement other = reference;
        other.Detector.Response = renderer::VirtualDetectorResponse::UniformV1;
        CHECK(DecodeGraphDetector(records, other, measured).contains(QStringLiteral("response")) == true);
        CHECK(measured.Cells.isEmpty() == true);
    }
    problem = DecodeGraphDetector(records, reference, measured);
    INFO(problem.toStdString());
    REQUIRE(problem.isEmpty() == true);
    return measured;
}
void CheckGraph(const DetectorMeasurement& reference, const DetectorMeasurement& measured)
{
    const DetectorDifference difference = CompareDetectors(reference, measured);
    CHECK(difference.StatusChanges == 0);
    CHECK(difference.PrecisionLimited == 0);
    CHECK(difference.LargestField < GRAPH_FIELD_TOLERANCE);
    CHECK(difference.LargestPower < GRAPH_POWER_TOLERANCE);
    CHECK(difference.LargestDistance < GRAPH_POSITION_TOLERANCE_WORLD);
}
/// Submit `world` with the preview's camera as `revision`.
void Submit(RenderPreview& inoutPreview,
            RenderGraphPreview& inoutGraph,
            const WorldDocument& world,
            const QSize& viewPixels,
            uint64 revision)
{
    QString error;
    renderer::ViewDescription view;
    RenderGraphExtraction extraction;
    REQUIRE(inoutPreview.SetScene(LoadScene(world)) == true);
    REQUIRE(inoutPreview.DescribeConventionalView(static_cast<foundation::uint32>(viewPixels.width()),
                                                  static_cast<foundation::uint32>(viewPixels.height()),
                                                  view,
                                                  error) == true);
    REQUIRE(MakeRenderGraphExtraction(inoutPreview.Scene(), view, revision, extraction, error) == true);
    inoutGraph.SetExtraction(extraction);
}
} // namespace

TEST_CASE("The Virtual detector graph measures the shipped diffraction Worlds as the CPU reference does",
          "[editor][render-graph][world][virtual-detector][diffraction-worlds][gpu][reference-compute]")
{
    constexpr int32 VIEW_PIXELS = 256;
    constexpr float32 CAMERA_Z_WORLD = -4;
    const Experiment experiment = GENERATE(Experiment::KnifeEdge, Experiment::SingleSlit);
    CAPTURE(experiment);
    WorldDocument world = OpenWorld(GetWorldPath(experiment));
    const RenderScene shipped = LoadScene(world);
    RenderPreview preview;
    tests::ShowScene(preview, shipped, CAMERA_Z_WORLD);
    REQUIRE(preview.Start() == true);
    if (preview.AdmitOffscreenDevice() == false)
    {
        SKIP("[capability-unavailable:compute-storage] No offscreen viewport GPU adapter");
    }
    tests::ViewportProjectGraph project;
    QString error;
    const bool hasPresented = project.Present(preview,
                                              QStringLiteral(LUDUS_EDITOR_VIRTUAL_DETECTOR_FIXTURE),
                                              false,
                                              QSize(VIEW_PIXELS, VIEW_PIXELS),
                                              GRAPH_TIMEOUT_MILLISECONDS,
                                              error);
    INFO(error.toStdString());
    REQUIRE(hasPresented == true);
    RenderGraphPreview& graph = *project.GetWorkspace().GetPreviewOrNull();
    const DetectorMeasurement reference = Measure(shipped);
    const DetectorMeasurement measured = ReadGraph(graph, preview.Scene(), reference);
    CheckGraph(reference, measured);

    // Orbit and resize: another image, the same cells.
    const QSize resized(2 * VIEW_PIXELS, VIEW_PIXELS / 2);
    preview.Navigate(0, {120, 45}, 0.5F, false);
    renderer::ViewDescription view;
    REQUIRE(preview.DescribeConventionalView(static_cast<foundation::uint32>(resized.width()),
                                             static_cast<foundation::uint32>(resized.height()),
                                             view,
                                             error) == true);
    uint64 revision = 2;
    graph.SetReferenceSize(resized);
    graph.SetCamera(view, revision);
    const DetectorMeasurement orbited = ReadGraph(graph, preview.Scene(), reference);
    CHECK(graph.GetTargetSize() == resized);
    CHECK(graph.GetPresentedRevision() == revision);
    RequireEqualCells(measured, orbited);

    // Move a boundary and the detector, then undo both.
    const QString screen =
        experiment == Experiment::KnifeEdge ? QStringLiteral("Knife") : QStringLiteral("Left screen");
    constexpr float64 MOVED_EDGE_WORLD = -0.05;
    constexpr float64 MOVED_WINDOW_WORLD = 0.1;
    Place(world, screen, {{QStringLiteral("x"), MOVED_EDGE_WORLD}});
    Place(world, QStringLiteral("Virtual Detector"), {{QStringLiteral("x"), MOVED_WINDOW_WORLD}});
    Submit(preview, graph, world, resized, ++revision);
    const DetectorMeasurement movedReference = Measure(LoadScene(world));
    CheckGraph(movedReference, ReadGraph(graph, preview.Scene(), movedReference));
    REQUIRE(world.Undo() == true);
    REQUIRE(world.Undo() == true);
    Submit(preview, graph, world, resized, ++revision);
    RequireEqualCells(measured, ReadGraph(graph, preview.Scene(), reference));

    // Finite footprints on a grid that leaves room for them.
    static_cast<void>(MeasureGrid(world, { .Cells = ODD_FOOTPRINT_CELLS, .Footprint = 4 }));
    Submit(preview, graph, world, resized, ++revision);
    const DetectorMeasurement averages = Measure(LoadScene(world));
    CheckGraph(averages, ReadGraph(graph, preview.Scene(), averages));

    if (experiment == Experiment::KnifeEdge)
    {
        // A blocker outside the window's extent and out of the camera's sight still blocks its paths.
        for (const QString& geometry : {QStringLiteral("reject"), QStringLiteral("blockOnly")})
        {
            const WorldDocument blockedWorld = MakeBlockedWorld(geometry);
            Submit(preview, graph, blockedWorld, resized, ++revision);
            const DetectorMeasurement blocked = Measure(LoadScene(blockedWorld));
            CheckGraph(blocked, ReadGraph(graph, preview.Scene(), blocked));
        }
    }
    else
    {
        const DetectorMeasurement uniform =
            MeasureGrid(world, { .Cells = CALIBRATION_CELLS, .Footprint = CALIBRATION_SAMPLES });
        Submit(preview, graph, world, resized, ++revision);
        CheckGraph(uniform, ReadGraph(graph, preview.Scene(), uniform));
        EditDetector(world, {{QStringLiteral("response"), QStringLiteral("linearXV1")}});
        const QTemporaryDir directory;
        REQUIRE(directory.isValid() == true);
        const QString copy = directory.filePath(QStringLiteral("calibrated.world.json"));
        SaveWorld(copy, world);
        WorldDocument calibrated = OpenWorld(copy);
        const DetectorMeasurement linear = Measure(LoadScene(calibrated));
        RequireMeasured(linear);
        Submit(preview, graph, calibrated, resized, ++revision);
        const DetectorMeasurement graphLinear = ReadGraph(graph, preview.Scene(), linear);
        CheckGraph(linear, graphLinear);
        preview.Navigate(0, {-60, 20}, 0.5F, false);
        const QSize square(VIEW_PIXELS, VIEW_PIXELS);
        graph.SetReferenceSize(square);
        REQUIRE(preview.DescribeConventionalView(VIEW_PIXELS, VIEW_PIXELS, view, error) == true);
        graph.SetCamera(view, ++revision);
        RequireEqualCells(graphLinear, ReadGraph(graph, preview.Scene(), linear));
        Place(calibrated, QStringLiteral("Virtual Detector"), {{QStringLiteral("x"), MOVED_WINDOW_WORLD}});
        const DetectorMeasurement shifted = Measure(LoadScene(calibrated));
        RequireMeasured(shifted);
        CHECK(shifted.Cells.first().PositionWorld != linear.Cells.first().PositionWorld);
        Submit(preview, graph, calibrated, square, ++revision);
        CheckGraph(shifted, ReadGraph(graph, preview.Scene(), shifted));
    }
}
#endif
} // namespace ludus::editor
