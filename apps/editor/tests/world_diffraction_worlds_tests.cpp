// The shipped virtual detector Worlds in tests/scenes/diffraction/virtual-detector (issues 4165 and 4167): what they
// hold, how they save and edit, and their measured fields against wave_screens_reference.h, which shares no code with
// the detector.

#include "../../../modules/graphics/renderer/tests/wave_fresnel_reference.h"
#include "../../../modules/graphics/renderer/tests/wave_screens_reference.h"
#include "internal/detector_measurement.h"
#include "internal/render_graph_extraction.h"
#include "internal/render_graph_preview.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/world_document.h"
#include "internal/world_virtual_detector.h"
#include "internal/world_workspace.h"
#include "viewport_project_graph.h"
#include "virtual_detector_world.h"

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/analytic_surface.hpp>
#include <ludus/graphics/renderer/virtual_detector.hpp>

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QItemSelectionModel>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QObject>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QScopedPointer>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QTreeWidget>
#include <QWidget>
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
/// The double slit's openings: two of 40 mm, centred 100 mm from the axis, with 160 mm of screen between them.
constexpr float64 DOUBLE_SLIT_INNER_WORLD = 0.08;
constexpr float64 DOUBLE_SLIT_OUTER_WORLD = 0.12;
/// Where the straight rays past the double slit's edges meet the window: three times farther out.
constexpr float64 DOUBLE_SHADOW_INNER_WORLD = 0.24;
constexpr float64 DOUBLE_SHADOW_OUTER_WORLD = 0.36;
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
/// docs/development/render-graph-diffraction-templates.md, "Measure a field on a virtual detector".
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
    DoubleSlit,
};
QString GetWorldPath(Experiment experiment)
{
    const QString name = experiment == Experiment::KnifeEdge    ? QStringLiteral("knife-edge")
                         : experiment == Experiment::SingleSlit ? QStringLiteral("single-slit")
                                                                : QStringLiteral("double-slit");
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
    if (experiment == Experiment::DoubleSlit)
    {
        bench.Screens[0] = { .EdgeXWorld = -DOUBLE_SLIT_OUTER_WORLD, .IsCoveringPositiveX = false };
        bench.Screens[1] = { .EdgeXWorld = -DOUBLE_SLIT_INNER_WORLD, .IsCoveringPositiveX = true };
        bench.Screens[2] = { .EdgeXWorld = DOUBLE_SLIT_INNER_WORLD, .IsCoveringPositiveX = false };
        bench.Screens[3] = { .EdgeXWorld = DOUBLE_SLIT_OUTER_WORLD, .IsCoveringPositiveX = true };
        bench.ScreenCount = 4;
        bench.OpeningCount = 2;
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
/// Require that a graph drawing `scene` reads exactly the bench's edges: places, opaque sides and distinct identities.
void RequireBoundaries(const RenderScene& scene, const ScreenBench& bench)
{
    const renderer::ViewDescription view;
    RenderGraphExtraction extraction;
    QString error;
    const bool isExtracted = MakeRenderGraphExtraction(scene, view, 1, extraction, error);
    INFO(error.toStdString());
    REQUIRE(isExtracted == true);
    const foundation::BorrowedView<const renderer::AnalyticSurface> surfaces = extraction.ShaderInputs.AnalyticSurfaces;
    usize boundary = 0;
    for (foundation::uint32 surface = 0; surface < surfaces.GetSize(); ++surface)
    {
        const foundation::uint32 edgeCount = renderer::GetAnalyticEdgeCount(surfaces[surface]);
        const bool isMask = surfaces[surface].Kind == renderer::AnalyticSurfaceKind::PlanarMask;
        for (foundation::uint32 index = 0; index < edgeCount; ++index)
        {
            renderer::AnalyticEdge edge;
            REQUIRE(boundary < bench.ScreenCount);
            REQUIRE(renderer::TryGetAnalyticEdge(surfaces, surface, index, edge) == true);
            CAPTURE(boundary);
            CHECK(edge.SourceId == scene.AnalyticSurfaces[static_cast<qsizetype>(surface)].SourceId);
            // 2 * opening + end for a mask with both ends of each opening, and always 1 for a half-plane.
            CHECK(edge.BoundaryId == (isMask == true ? index : 1U));
            CHECK(math::Abs(edge.PointWorld.X - bench.Screens[boundary].EdgeXWorld) < EXACT_TOLERANCE);
            CHECK((edge.OpaqueSideWorld.X > 0) == bench.Screens[boundary].IsCoveringPositiveX);
            ++boundary;
        }
    }
    CHECK(boundary == bench.ScreenCount);
}
} // namespace

TEST_CASE("The shipped diffraction Worlds hold only their boundaries, source and detector",
          "[editor][world][virtual-detector][diffraction-worlds]")
{
    const Experiment experiment = GENERATE(Experiment::KnifeEdge, Experiment::SingleSlit, Experiment::DoubleSlit);
    const WorldDocument world = OpenWorld(GetWorldPath(experiment));
    // Two half-planes make the slit; one mask holds all four edges of the double slit.
    const qsizetype screens = experiment == Experiment::SingleSlit ? 2 : 1;
    const QJsonObject draft = world.Draft();
    CHECK(draft.value(QStringLiteral("version")).toInt() == 1);
    CHECK(draft.contains(QStringLiteral("scene")) == false);
    CHECK(draft.value(QStringLiteral("entities")).toArray().size() == screens + 2);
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
    const Experiment experiment = GENERATE(Experiment::KnifeEdge, Experiment::SingleSlit, Experiment::DoubleSlit);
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
            const float64 incoherentPower = EvaluateIncoherentPower(bench, positionWorld);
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
    const Experiment experiment = GENERATE(Experiment::KnifeEdge, Experiment::SingleSlit, Experiment::DoubleSlit);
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
    // The double slit's bright cells lie around x = 0.3 m, behind an opening.
    constexpr float64 BRIGHT_WORLD = 0.3;
    const usize brightColumn =
        experiment == Experiment::DoubleSlit
            ? static_cast<usize>((BRIGHT_WORLD / WINDOW_SIZE_WORLD + 0.5) * static_cast<float64>(cells))
            : cells / 2 + 2;
    const wave_test::ReceiverCell bright{ .Column = brightColumn, .Row = cells / 2 };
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
    constexpr usize TRANSITIONS = 7;
    constexpr float64 STEP_WORLD = 1e-5;
    // The field turns by under 0.03 per millimetre here, so the step moves it by under 1e-3.
    constexpr float64 STEP_TOLERANCE = 1e-3;
    const foundation::StaticArray<Transition, TRANSITIONS> transitions{{
        { .World = Experiment::KnifeEdge, .ShadowXWorld = 0, .LitSide = 1 },
        { .World = Experiment::SingleSlit, .ShadowXWorld = -SLIT_SHADOW_WORLD, .LitSide = 1 },
        { .World = Experiment::SingleSlit, .ShadowXWorld = SLIT_SHADOW_WORLD, .LitSide = -1 },
        { .World = Experiment::DoubleSlit, .ShadowXWorld = -DOUBLE_SHADOW_OUTER_WORLD, .LitSide = 1 },
        { .World = Experiment::DoubleSlit, .ShadowXWorld = -DOUBLE_SHADOW_INNER_WORLD, .LitSide = -1 },
        { .World = Experiment::DoubleSlit, .ShadowXWorld = DOUBLE_SHADOW_INNER_WORLD, .LitSide = 1 },
        { .World = Experiment::DoubleSlit, .ShadowXWorld = DOUBLE_SHADOW_OUTER_WORLD, .LitSide = -1 },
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

TEST_CASE("The shipped knife edge darkens steadily into its shadow and both slit Worlds are symmetric",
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
    for (const Experiment experiment : {Experiment::SingleSlit, Experiment::DoubleSlit})
    {
        CAPTURE(experiment);
        WorldDocument slit = OpenWorld(GetWorldPath(experiment));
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
    const Experiment experiment = GENERATE(Experiment::SingleSlit, Experiment::DoubleSlit);
    WorldDocument world = OpenWorld(GetWorldPath(experiment));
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
    const ScreenBench bench = MakeReference(experiment);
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

TEST_CASE("The shipped double slit changes only the screen of the shipped single slit",
          "[editor][world][virtual-detector][diffraction-worlds][planar-mask]")
{
    const QJsonArray single =
        OpenWorld(GetWorldPath(Experiment::SingleSlit)).Draft().value(QStringLiteral("entities")).toArray();
    const QJsonArray both =
        OpenWorld(GetWorldPath(Experiment::DoubleSlit)).Draft().value(QStringLiteral("entities")).toArray();
    // The point source and the detector end both files, with their identities.
    REQUIRE(single.size() == 4);
    REQUIRE(both.size() == 3);
    CHECK(both[1] == single[2]);
    CHECK(both[2] == single[3]);
}

TEST_CASE("The shipped diffraction Worlds give the renderer one, two and four edges",
          "[editor][world][virtual-detector][diffraction-worlds][planar-mask]")
{
    struct Count final
    {
        Experiment World = Experiment::KnifeEdge;
        usize Edges = 0;
    };
    const foundation::StaticArray<Count, 3> counts{{
        { .World = Experiment::KnifeEdge, .Edges = 1 },
        { .World = Experiment::SingleSlit, .Edges = 2 },
        { .World = Experiment::DoubleSlit, .Edges = 4 },
    }};
    for (const Count& count : counts)
    {
        CAPTURE(count.World);
        CHECK(MakeReference(count.World).ScreenCount == count.Edges);
        RequireBoundaries(LoadScene(OpenWorld(GetWorldPath(count.World))), MakeReference(count.World));
    }
}

TEST_CASE("A light off the axis moves the direct bands and the field still follows the exact solution",
          "[editor][world][virtual-detector][diffraction-worlds]")
{
    const Experiment experiment = GENERATE(Experiment::KnifeEdge, Experiment::SingleSlit, Experiment::DoubleSlit);
    CAPTURE(experiment);
    constexpr float64 SOURCE_X_WORLD = 0.03;
    constexpr float64 SOURCE_Y_WORLD = 0.05;
    constexpr float64 STEP_WORLD = 1e-5;
    WorldDocument world = OpenWorld(GetWorldPath(experiment));
    Place(world,
          QStringLiteral("Point source"),
          {{QStringLiteral("x"), SOURCE_X_WORLD}, {QStringLiteral("y"), SOURCE_Y_WORLD}});
    ScreenBench bench = MakeReference(experiment);
    bench.SourceWorld = {SOURCE_X_WORLD, SOURCE_Y_WORLD, SOURCE_DEPTH_WORLD};
    const DetectorMeasurement measurement = Measure(LoadScene(world));
    RequireMeasured(measurement);
    const wave_test::ReceiverWindow window = MakeWindow(ODD_CELLS);
    constexpr usize COLUMN_STRIDE = 5;
    for (const usize row : {usize{0}, ODD_CELLS / 2})
    {
        for (usize column = 0; column < ODD_CELLS; column += COLUMN_STRIDE)
        {
            const wave_test::ReceiverCell position{ .Column = column, .Row = row };
            const wave_test::WaveField expected = EvaluateScreensField(bench, ComputeReceiverCenter(window, position));
            const VirtualDetectorCell& cell = GetCell(measurement, position);
            CAPTURE(row, column, cell.Field.Real, cell.Field.Imaginary, expected.Real, expected.Imaginary);
            CHECK(wave_test::ComputeDistance(cell.Field, expected) < GetFieldBound(bench));
        }
    }
    // The straight ray through an edge at x lands at 3 x - 2 s for a light at s.
    for (usize index = 0; index < bench.ScreenCount; ++index)
    {
        const wave_test::Screen& screen = bench.Screens[index];
        const float64 shadowXWorld = 3 * screen.EdgeXWorld - 2 * SOURCE_X_WORLD;
        const float64 litSide = screen.IsCoveringPositiveX == true ? -1 : 1;
        CAPTURE(index, shadowXWorld);
        CHECK(MeasureAt(world, shadowXWorld + litSide * STEP_WORLD).IsDirectVisible == true);
        CHECK(MeasureAt(world, shadowXWorld - litSide * STEP_WORLD).IsDirectVisible == false);
    }
}

TEST_CASE("Refining the double slit's footprint converges to the cell's exact mean power",
          "[editor][world][virtual-detector][diffraction-worlds][planar-mask]")
{
    // Two by two cells with four samples each hold the samples of one cell with sixteen. The identity holds in every
    // cell of any grid, so a coarse one is enough.
    constexpr usize WHOLE_CELLS = 20;
    WorldDocument world = OpenWorld(GetWorldPath(Experiment::DoubleSlit));
    const DetectorMeasurement parts = MeasureGrid(world, { .Cells = 2 * WHOLE_CELLS, .Footprint = 2 });
    const DetectorMeasurement wholes = MeasureGrid(world, { .Cells = WHOLE_CELLS, .Footprint = 4 });
    RequireMeasured(parts);
    RequireMeasured(wholes);
    float64 largestChange = 0;
    for (usize row = 0; row < WHOLE_CELLS; ++row)
    {
        for (usize column = 0; column < WHOLE_CELLS; ++column)
        {
            float64 power = 0;
            for (usize part = 0; part < 4; ++part)
            {
                power += GetCell(parts, { .Column = 2 * column + part % 2, .Row = 2 * row + part / 2 }).RelativePower;
            }
            const float64 whole = GetCell(wholes, { .Column = column, .Row = row }).RelativePower;
            largestChange = math::Max(largestChange, math::Abs(whole - power / 4));
        }
    }
    CHECK(largestChange < EXACT_TOLERANCE);

    foundation::StaticArray<DetectorMeasurement, 3> levels;
    usize footprint = 1;
    for (DetectorMeasurement& level : levels)
    {
        level = MeasureGrid(world, { .Cells = EVEN_FOOTPRINT_CELLS, .Footprint = footprint });
        RequireMeasured(level);
        footprint *= 2;
    }
    // Each halving of the sample spacing divides a midpoint sum's error by about four.
    constexpr usize FINE_SAMPLES = 24;
    constexpr usize COLUMN_STRIDE = 5;
    const ScreenBench bench = MakeReference(Experiment::DoubleSlit);
    const wave_test::ReceiverWindow window = MakeWindow(EVEN_FOOTPRINT_CELLS);
    foundation::StaticArray<float64, 3> squaredErrors{};
    for (usize column = 2; column < EVEN_FOOTPRINT_CELLS; column += COLUMN_STRIDE)
    {
        const wave_test::ReceiverCell cell{ .Column = column, .Row = EVEN_FOOTPRINT_CELLS / 2 };
        const float64 integral = AverageScreensPower(bench, window, cell, { .AcrossX = FINE_SAMPLES, .AcrossY = 1 });
        for (usize level = 0; level < levels.GetSize(); ++level)
        {
            const float64 error = GetCell(levels[level], cell).RelativePower - integral;
            squaredErrors[level] += error * error;
        }
    }
    CAPTURE(squaredErrors[0], squaredErrors[1], squaredErrors[2]);
    // At least three times smaller per halving, so nine times smaller squared.
    constexpr float64 SQUARED_REDUCTION = 9;
    CHECK(squaredErrors[1] * SQUARED_REDUCTION < squaredErrors[0]);
    CHECK(squaredErrors[2] * SQUARED_REDUCTION < squaredErrors[1]);
}

TEST_CASE("The paraxial double slit is a separate approximation of the shipped World",
          "[editor][world][virtual-detector][diffraction-worlds][planar-mask]")
{
    // Fresnel-Kirchhoff keeps only the quadratic phase of each path; docs/architecture/scene-source-format.md reports
    // its difference. It is no reference for this window, whose rays leave the axis by up to 15 degrees.
    constexpr float64 SMALLEST_DIFFERENCE = 0.01;
    constexpr float64 LARGEST_DIFFERENCE = 0.5;
    constexpr usize COLUMN_STRIDE = 10;
    const DetectorMeasurement measurement = Measure(LoadScene(OpenWorld(GetWorldPath(Experiment::DoubleSlit))));
    const ScreenBench bench = MakeReference(Experiment::DoubleSlit);
    // Fresnel numbers per metre on the screen: sqrt(2 / (lambda L)) with L = 0.5 * 1 / (0.5 + 1).
    const float64 scale = math::Sqrt(2 * 3 / WAVELENGTH_WORLD);
    float64 largestDifference = 0;
    for (usize column = 0; column < ODD_CELLS; column += COLUMN_STRIDE)
    {
        const VirtualDetectorCell& cell = GetCell(measurement, { .Column = column, .Row = ODD_CELLS / 2 });
        const float64 crossingXWorld = cell.PositionWorld.X / 3;
        wave_test::WaveField paraxial{static_cast<float64>(bench.OpeningCount), 0};
        for (usize index = 0; index < bench.ScreenCount; ++index)
        {
            const wave_test::Screen& screen = bench.Screens[index];
            const float64 side = screen.IsCoveringPositiveX == true ? -1 : 1;
            const wave_test::WaveField field =
                wave_test::EvaluateFresnelEdge(side * (screen.EdgeXWorld - crossingXWorld) * scale);
            paraxial = {paraxial.Real + field.Real - 1, paraxial.Imaginary + field.Imaginary};
        }
        largestDifference = math::Max(largestDifference, wave_test::ComputeDistance(cell.Field, paraxial));
    }
    CAPTURE(largestDifference);
    CHECK(largestDifference > SMALLEST_DIFFERENCE);
    CHECK(largestDifference < LARGEST_DIFFERENCE);
}

TEST_CASE("Editing the double slit's gap, width and screen reaches the renderer after save and reopen",
          "[editor][world][virtual-detector][diffraction-worlds][planar-mask]")
{
    const QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString copy = directory.filePath(QStringLiteral("double-slit.world.json"));
    const QString screen = QStringLiteral("Double-slit screen");
    const QString surface = QStringLiteral("analyticSurface");
    WorldDocument world = OpenWorld(GetWorldPath(Experiment::DoubleSlit));
    const QByteArray shippedIdentity = LoadScene(world).Identity;
    ScreenBench bench = MakeReference(Experiment::DoubleSlit);
    const auto checkSaved = [&]() {
        SaveWorld(copy, world);
        const RenderScene scene = LoadScene(OpenWorld(copy));
        CHECK(scene.Identity != shippedIdentity);
        RequireBoundaries(scene, bench);
        const DetectorMeasurement measurement = Measure(scene);
        RequireMeasured(measurement);
        RequireEqualCells(Measure(LoadScene(world)), measurement);
        constexpr usize COLUMN_STRIDE = 12;
        for (usize column = 0; column < ODD_CELLS; column += COLUMN_STRIDE)
        {
            const wave_test::ReceiverCell cell{ .Column = column, .Row = ODD_CELLS / 2 };
            CAPTURE(column);
            CHECK(wave_test::ComputeDistance(
                      GetCell(measurement, cell).Field,
                      EvaluateScreensField(bench, ComputeReceiverCenter(MakeWindow(ODD_CELLS), cell))) <
                  GetFieldBound(bench));
        }
    };
    // A 120 mm gap between the same outer ends.
    constexpr float64 NARROW_GAP_WORLD = 0.06;
    Edit(world,
         screen,
         surface,
         {{QStringLiteral("opening1End"), -NARROW_GAP_WORLD}, {QStringLiteral("opening2Begin"), NARROW_GAP_WORLD}});
    bench.Screens[1].EdgeXWorld = -NARROW_GAP_WORLD;
    bench.Screens[2].EdgeXWorld = NARROW_GAP_WORLD;
    checkSaved();
    // One wider opening.
    constexpr float64 WIDE_END_WORLD = 0.14;
    Edit(world, screen, surface, {{QStringLiteral("opening2End"), WIDE_END_WORLD}});
    bench.Screens[3].EdgeXWorld = WIDE_END_WORLD;
    checkSaved();
    // The Transform moves the mask and stretches its openings.
    constexpr float64 MOVED_WORLD = 0.02;
    constexpr float64 STRETCH = 1.25;
    Place(world, screen, {{QStringLiteral("x"), MOVED_WORLD}, {QStringLiteral("sx"), STRETCH}});
    for (wave_test::Screen& edge : bench.Screens)
    {
        edge.EdgeXWorld = MOVED_WORLD + STRETCH * edge.EdgeXWorld;
    }
    checkSaved();
    for (usize edit = 0; edit < 3; ++edit)
    {
        REQUIRE(world.Undo() == true);
    }
    CHECK(LoadScene(world).Identity == shippedIdentity);
    CHECK(world.Draft() == OpenWorld(GetWorldPath(Experiment::DoubleSlit)).Draft());
}

TEST_CASE("Refused edits of the double slit keep the accepted measurement",
          "[editor][world][virtual-detector][diffraction-worlds][planar-mask]")
{
    constexpr int32 WAIT_MILLISECONDS = 60000;
    constexpr float32 CAMERA_Z_WORLD = 10;
    WorldDocument world = OpenWorld(GetWorldPath(Experiment::DoubleSlit));
    const RenderScene accepted = LoadScene(world);
    const DetectorMeasurement reference = Measure(accepted);
    RenderPreview preview;
    tests::ShowScene(preview, accepted, CAMERA_Z_WORLD);
    const QScopedPointer<QWidget> view(CreateDetectorView(&preview, nullptr));
    const QPushButton* save = view->findChild<QPushButton*>(QStringLiteral("saveDetector"));
    const QPlainTextEdit* report = view->findChild<QPlainTextEdit*>(QStringLiteral("detectorReport"));
    REQUIRE(save != nullptr);
    REQUIRE(report != nullptr);
    view->findChild<QPushButton*>(QStringLiteral("measureDetector"))->click();
    REQUIRE(QTest::qWaitFor([save]() { return save->isEnabled(); }, WAIT_MILLISECONDS) == true);
    const QString measured = report->toPlainText();
    CHECK(measured.contains(QStringLiteral("14641 of 14641 cells measured")) == true);
    const QJsonObject draft = world.Draft();
    const QString key = FindEntity(world, QStringLiteral("Double-slit screen"));
    struct Refusal final
    {
        QString Field;
        float64 Value = 0;
        QString Repair;
    };
    const foundation::StaticArray<Refusal, 4> refusals{{
        // The gap closes: the openings touch, then overlap.
        {QStringLiteral("opening2Begin"), -DOUBLE_SLIT_INNER_WORLD, QStringLiteral("Openings 1 and 2 touch at -0.08")},
        {QStringLiteral("opening2Begin"), -0.1, QStringLiteral("Set Opening 2 begin above -0.08")},
        // A width without extent, then an inverted one.
        {QStringLiteral("opening1End"), -DOUBLE_SLIT_OUTER_WORLD, QStringLiteral("Set Opening 1 end above -0.12")},
        {QStringLiteral("opening2End"), 0, QStringLiteral("Set Opening 2 end above 0.08")},
    }};
    for (const Refusal& refusal : refusals)
    {
        QString error;
        CHECK(EditComponent(world, key, QStringLiteral("analyticSurface"), {{refusal.Field, refusal.Value}}, error) ==
              false);
        INFO(error.toStdString());
        CHECK(error.contains(refusal.Repair) == true);
        CHECK(world.Draft() == draft);
        CHECK(world.Dirty() == false);
        // The viewport reloads the World after each command, refused or not.
        const RenderScene scene = LoadScene(world);
        CHECK(scene.Identity == accepted.Identity);
        RequireEqualCells(reference, Measure(scene));
        tests::ShowScene(preview, scene, CAMERA_Z_WORLD);
        QCoreApplication::processEvents();
        CHECK(save->isEnabled() == true);
        CHECK(report->toPlainText() == measured);
    }
    // An accepted edit does make it stale.
    Edit(world,
         QStringLiteral("Double-slit screen"),
         QStringLiteral("analyticSurface"),
         {{QStringLiteral("opening2End"), 0.14}});
    REQUIRE(preview.SetScene(LoadScene(world)) == true);
    REQUIRE(QTest::qWaitFor([save]() { return save->isEnabled() == false; }, WAIT_MILLISECONDS) == true);
    CHECK(report->toPlainText().contains(QStringLiteral("Measure again")) == true);
}

TEST_CASE("Properties edits the double slit in a copy of the shipped project and refuses a closed gap",
          "[editor][world][inspector][virtual-detector][diffraction-worlds][planar-mask]")
{
    constexpr int32 WAIT_MILLISECONDS = 60000;
    constexpr int32 WORKSPACE_WIDTH = 1200;
    constexpr int32 WORKSPACE_HEIGHT = 900;
    const QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QDir source(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/scenes/diffraction/virtual-detector"));
    const QDir project(QFileInfo(directory.path()).canonicalFilePath());
    REQUIRE(project.mkpath(QStringLiteral("authoring")) == true);
    const QStringList files{QStringLiteral("CMakeLists.txt"),
                            QStringLiteral("CMakePresets.json"),
                            QStringLiteral("ludus.project.json"),
                            QStringLiteral("authoring/knife-edge.world.json"),
                            QStringLiteral("authoring/single-slit.world.json"),
                            QStringLiteral("authoring/double-slit.world.json")};
    for (const QString& file : files)
    {
        REQUIRE(QFile::copy(source.filePath(file), project.filePath(file)) == true);
    }
    const QString path = project.filePath(files.last());
    WorldWorkspace workspace;
    workspace.SetProject(project.path(), 1);
    // The controls open on their own from the clean project.
    for (const Experiment experiment : {Experiment::KnifeEdge, Experiment::SingleSlit, Experiment::DoubleSlit})
    {
        CAPTURE(experiment);
        const QString name = QFileInfo(GetWorldPath(experiment)).fileName();
        REQUIRE(workspace.Open(project.filePath(QStringLiteral("authoring/") + name)) == true);
        RequireBoundaries(LoadScene(workspace.Document()), MakeReference(experiment));
    }
    workspace.resize(WORKSPACE_WIDTH, WORKSPACE_HEIGHT);
    workspace.show();
    QTreeWidget* entitiesOrNull = workspace.findChild<QTreeWidget*>(QStringLiteral("worldEntities"));
    REQUIRE(entitiesOrNull != nullptr);
    const QList<QTreeWidgetItem*> screens =
        entitiesOrNull->findItems(QStringLiteral("Double-slit screen"), Qt::MatchExactly | Qt::MatchRecursive);
    REQUIRE(screens.size() == 1);
    entitiesOrNull->setCurrentItem(screens.first(), 0, QItemSelectionModel::ClearAndSelect);
    const auto type = [&workspace](const QString& field, const QString& value) {
        QLineEdit* editOrNull =
            workspace.window()->findChild<QLineEdit*>(QStringLiteral("worldField:analyticSurface/") + field);
        REQUIRE(editOrNull != nullptr);
        editOrNull->selectAll();
        QTest::keyClicks(editOrNull, value);
    };
    const auto apply = [&workspace]() {
        QPushButton* applyOrNull = workspace.window()->findChild<QPushButton*>(QStringLiteral("worldApply"));
        REQUIRE(applyOrNull != nullptr);
        REQUIRE(applyOrNull->isEnabled() == true);
        applyOrNull->click();
    };
    const QJsonObject accepted = workspace.Document().Draft();
    const DetectorMeasurement shipped = Measure(LoadScene(workspace.Document()));
    const QString firstEnd = QStringLiteral("opening1End");
    const QString secondBegin = QStringLiteral("opening2Begin");
    // The openings would overlap: Apply reports the repair and keeps the World.
    type(firstEnd, QStringLiteral("0.09"));
    apply();
    CHECK(workspace.Document().Draft() == accepted);
    CHECK(workspace.Document().CanUndo() == false);
    const QLabel* statusOrNull = workspace.findChild<QLabel*>(QStringLiteral("worldStatus"));
    REQUIRE(statusOrNull != nullptr);
    INFO(statusOrNull->text().toStdString());
    CHECK(statusOrNull->text().contains(QStringLiteral("Set Opening 2 begin above 0.09")) == true);
    RequireEqualCells(shipped, Measure(LoadScene(workspace.Document())));
    // Repair the value in place, then narrow the gap from the other side too.
    type(firstEnd, QStringLiteral("-0.06"));
    type(secondBegin, QStringLiteral("0.06"));
    apply();
    REQUIRE(workspace.Dirty() == true);
    REQUIRE(workspace.Save() == true);
    REQUIRE(QTest::qWaitFor([&workspace]() { return workspace.Dirty() == false; }, WAIT_MILLISECONDS) == true);
    workspace.StopPreview();
    constexpr float64 NARROW_GAP_WORLD = 0.06;
    ScreenBench bench = MakeReference(Experiment::DoubleSlit);
    bench.Screens[1].EdgeXWorld = -NARROW_GAP_WORLD;
    bench.Screens[2].EdgeXWorld = NARROW_GAP_WORLD;
    const RenderScene saved = LoadScene(OpenWorld(path));
    RequireBoundaries(saved, bench);
    RequireEqualCells(Measure(LoadScene(workspace.Document())), Measure(saved));
}

TEST_CASE("Presets in an empty World rebuild the shipped diffraction Worlds",
          "[editor][world][virtual-detector][diffraction-worlds]")
{
    // The steps of "Measure the shipped diffraction Worlds" in docs/development/editor-workspace.md.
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

    const QString mask = AddPreset(world, QStringLiteral("Analytic Planar Mask"));
    REQUIRE(world.RemoveEntity(left, error) == true);
    REQUIRE(world.RemoveEntity(right, error) == true);
    REQUIRE(EditComponent(world,
                          mask,
                          QStringLiteral("analyticSurface"),
                          {{QStringLiteral("maskOpenings"), 2},
                           {QStringLiteral("opening1Begin"), -DOUBLE_SLIT_OUTER_WORLD},
                           {QStringLiteral("opening1End"), -DOUBLE_SLIT_INNER_WORLD}},
                          error) == true);
    RequireEqualCells(Measure(LoadScene(OpenWorld(GetWorldPath(Experiment::DoubleSlit)))), Measure(LoadScene(world)));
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
    const Experiment experiment = GENERATE(Experiment::KnifeEdge, Experiment::SingleSlit, Experiment::DoubleSlit);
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
    const QString screen = experiment == Experiment::KnifeEdge    ? QStringLiteral("Knife")
                           : experiment == Experiment::SingleSlit ? QStringLiteral("Left screen")
                                                                  : QStringLiteral("Double-slit screen");
    constexpr float64 MOVED_EDGE_WORLD = -0.05;
    constexpr float64 MOVED_WINDOW_WORLD = 0.1;
    Place(world, screen, {{QStringLiteral("x"), MOVED_EDGE_WORLD}});
    Place(world, QStringLiteral("Virtual Detector"), {{QStringLiteral("x"), MOVED_WINDOW_WORLD}});
    Submit(preview, graph, world, resized, ++revision);
    const DetectorMeasurement movedReference = Measure(LoadScene(world));
    // Until the edited World is drawn, its cells are not available; the old World's are not handed out for it.
    QString problem;
    CHECK(graph.RequestDetector(preview.Scene().Identity, problem) == RenderGraphDetectorRequest::Waiting);
    const DetectorMeasurement movedCells = ReadGraph(graph, preview.Scene(), movedReference);
    CheckGraph(movedReference, movedCells);
    CHECK(movedCells.SourceGeneration == revision);
    CHECK(movedCells.SourceGeneration != orbited.SourceGeneration);
    CHECK(graph.RequestDetector(shipped.Identity, problem) == RenderGraphDetectorRequest::Waiting);
    REQUIRE(world.Undo() == true);
    REQUIRE(world.Undo() == true);
    Submit(preview, graph, world, resized, ++revision);
    RequireEqualCells(measured, ReadGraph(graph, preview.Scene(), reference));

    // Finite footprints on a grid that leaves room for them.
    static_cast<void>(MeasureGrid(world, { .Cells = ODD_FOOTPRINT_CELLS, .Footprint = 4 }));
    Submit(preview, graph, world, resized, ++revision);
    const DetectorMeasurement averages = Measure(LoadScene(world));
    CheckGraph(averages, ReadGraph(graph, preview.Scene(), averages));

    if (experiment == Experiment::DoubleSlit)
    {
        // Close the gap by half and widen one opening. Nothing of the earlier measurements may remain.
        WorldDocument edited = OpenWorld(GetWorldPath(experiment));
        const QString surface = QStringLiteral("analyticSurface");
        constexpr float64 HALF_GAP_WORLD = 0.04;
        constexpr float64 WIDE_END_WORLD = 0.14;
        Edit(edited,
             screen,
             surface,
             {{QStringLiteral("opening1End"), -HALF_GAP_WORLD},
              {QStringLiteral("opening2Begin"), HALF_GAP_WORLD},
              {QStringLiteral("opening2End"), WIDE_END_WORLD}});
        Submit(preview, graph, edited, resized, ++revision);
        const DetectorMeasurement editedReference = Measure(LoadScene(edited));
        const DetectorMeasurement editedCells = ReadGraph(graph, preview.Scene(), editedReference);
        CheckGraph(editedReference, editedCells);
        // A refused edit submits the accepted World again, and drawing it again adds nothing to its cells.
        CHECK(EditComponent(edited,
                            FindEntity(edited, screen),
                            surface,
                            {{QStringLiteral("opening2Begin"), -HALF_GAP_WORLD}},
                            error) == false);
        for (usize frame = 0; frame < 2; ++frame)
        {
            Submit(preview, graph, edited, resized, ++revision);
            RequireEqualCells(editedCells, ReadGraph(graph, preview.Scene(), editedReference));
        }
    }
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
