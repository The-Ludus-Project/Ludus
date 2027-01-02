// Tools > Wildlife Habitat through its dialog: contrasting species on one terrain, authored constraints that survive a
// repaint, barriers with alternates and unresolved corridors, and undoable edits.
#include "internal/habitat_workflow.h"

#include <ludus/foundation/containers/array.hpp>

#include <QAbstractButton>
#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolButton>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace Qt::StringLiterals;
namespace procedural = ludus::content::procedural;
using ludus::editor::HabitatMapView;
using ludus::editor::HabitatPlanningResult;
using ludus::editor::HabitatReportSubject;
using ludus::editor::HabitatTerrainChoice;
using ludus::editor::HabitatTerrainSource;
using ludus::editor::HabitatWorkflow;
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::uint32;
using ludus::foundation::uint64;
using ludus::foundation::usize;

constexpr uint32 SIDE_SAMPLES = 41;
constexpr float32 SPACING_METRES = 10;
/// World X of the western edge; the terrain spans 400 m centred on the origin.
constexpr float64 EDGE_METRES = -200;

/// Two species with opposite needs: grazers keep to the flat west, climbers to the steep east.
constexpr const char* TWO_SPECIES = R"json({
  "schema": 1,
  "id": "habitat.test",
  "revision": 1,
  "seed": 7,
  "sample_stride": 1,
  "species": [
    {
      "id": "climber",
      "minimum_suitability": 0.5,
      "suitability": [{"field": "terrain.slope", "units": "slope_degrees", "points": [[5, 0], [20, 1]]}],
      "maximum_population": 40,
      "movement": {"maximum_slope_degrees": 60, "can_cross_water": false, "reluctance": 1},
      "sites": [{
        "id": "ledge", "kind": "refuge", "minimum_suitability": 0.5, "density_per_hectare": 10,
        "spacing_metres": 80, "radius_metres": 30, "maximum_sites": 2
      }]
    },
    {
      "id": "grazer",
      "minimum_suitability": 0.5,
      "suitability": [{"field": "terrain.slope", "units": "slope_degrees", "points": [[5, 1], [20, 0]]}],
      "maximum_population": 1000,
      "movement": {"maximum_slope_degrees": 45, "can_cross_water": false, "reluctance": 1},
      "sites": [
        {
          "id": "pasture", "kind": "feeding", "minimum_suitability": 0.5, "density_per_hectare": 20,
          "suitability": [{"field": "cover.fraction", "units": "unit_fraction", "points": [[0, 1], [1, 0]]}],
          "spacing_metres": 80, "radius_metres": 30, "maximum_sites": 2
        },
        {
          "id": "shelter", "kind": "refuge", "minimum_suitability": 0.5, "density_per_hectare": 20,
          "spacing_metres": 80, "radius_metres": 30, "maximum_sites": 1
        }
      ],
      "corridors": [
        {"id": "return", "season": "autumn", "from": "pasture", "to": "shelter", "maximum_length_metres": 2000}
      ]
    }
  ],
  "authored_sites": [
    {"id": "west_wood", "species": "grazer", "site": "shelter", "position_metres": [-150, 0]}
  ]
})json";

/// A terrain that is flat in the west and rises eastward. The author can repaint it.
struct Terrain final
{
    float32 RisePerMetre = 0.6F;
    float32 FlatEastMetres = 0;
    bool IsPresent = true;

    [[nodiscard]] HabitatTerrainSource MakeSource()
    {
        HabitatTerrainSource source;
        source.ListTerrains = [this]() {
            return IsPresent == true ? QList<HabitatTerrainChoice>{{ .Key = u"key"_s, .Name = u"Valley"_s }}
                                     : QList<HabitatTerrainChoice>{};
        };
        source.TryBuildFields = [this](const QString& key, procedural::EnvironmentFieldSet& outFields, QString&) {
            REQUIRE(key == u"key"_s);
            ludus::foundation::Array<float32> elevations;
            for (uint32 row = 0; row < SIDE_SAMPLES; ++row)
            {
                for (uint32 column = 0; column < SIDE_SAMPLES; ++column)
                {
                    const float32 x =
                        static_cast<float32>(EDGE_METRES) + (static_cast<float32>(column) * SPACING_METRES);
                    REQUIRE(elevations.TryAdd(x > FlatEastMetres ? (x - FlatEastMetres) * RisePerMetre : 0) == true);
                }
            }
            procedural::EnvironmentTerrainSource terrain{};
            terrain.SourceRevision = 1;
            terrain.Grid =
            {
                .Columns = SIDE_SAMPLES,
                .Rows = SIDE_SAMPLES,
                .SpacingXMetres = SPACING_METRES,
                .SpacingZMetres = SPACING_METRES,
            };
            terrain.WorldOriginXMetres = EDGE_METRES;
            terrain.WorldOriginZMetres = EDGE_METRES;
            terrain.ElevationMetres = elevations.AsView();
            return procedural::TryBuildEnvironmentFieldSet({ .TerrainOrNull = &terrain }, outFields) ==
                   procedural::EnvironmentFieldStatus::Success;
        };
        return source;
    }
};

template <typename WidgetType>
[[nodiscard]] WidgetType& Find(const QWidget& parent, const QString& name)
{
    WidgetType* widget = parent.findChild<WidgetType*>(name);
    REQUIRE(widget != nullptr);
    return *widget;
}

/// A project with one recipe, planned over a terrain in a shown dialog.
struct Fixture final
{
    Fixture() : Path(QDir(Directory.path()).filePath(u"valley.habitat.json"_s))
    {
        QFile file(Path);
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        REQUIRE(file.write(TWO_SPECIES) > 0);
        file.close();
        Workflow = new HabitatWorkflow(nullptr, Directory.path(), Ground.MakeSource());
        Workflow->show();
    }
    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;
    ~Fixture()
    {
        delete Workflow;
    }

    void RequirePlan() const
    {
        const bool isPlanned = Workflow->Plan();
        INFO(Workflow->GetStatusText().toStdString());
        REQUIRE(isPlanned == true);
    }
    [[nodiscard]] const procedural::HabitatPlan& GetPlan() const
    {
        REQUIRE(Workflow->GetResult() != nullptr);
        return Workflow->GetResult()->Plan;
    }
    void ChooseSpecies(const QString& species) const
    {
        QComboBox& choices = Find<QComboBox>(*Workflow, u"habitatSpecies"_s);
        REQUIRE(choices.findText(species) >= 0);
        choices.setCurrentIndex(choices.findText(species));
        Q_EMIT choices.activated(choices.currentIndex());
    }
    [[nodiscard]] QString GetReport() const
    {
        const QListWidget& list = Find<QListWidget>(*Workflow, u"habitatReport"_s);
        QStringList lines;
        for (int row = 0; row < list.count(); ++row)
        {
            lines.append(list.item(row)->text());
        }
        return lines.join(u'\n');
    }
    void Click(const QString& name) const
    {
        Find<QPushButton>(*Workflow, name).click();
    }
    /// Drag on the map between two World positions with a tool.
    void Draw(const QString& tool, procedural::HabitatPoint start, procedural::HabitatPoint end) const
    {
        Find<QToolButton>(*Workflow, tool).click();
        HabitatMapView& map = Find<HabitatMapView>(*Workflow, u"habitatMap"_s);
        QTest::mousePress(&map, Qt::LeftButton, Qt::NoModifier, map.GetWidgetPosition(start).toPoint());
        QTest::mouseMove(&map, map.GetWidgetPosition(end).toPoint());
        QTest::mouseRelease(&map, Qt::LeftButton, Qt::NoModifier, map.GetWidgetPosition(end).toPoint());
    }
    [[nodiscard]] usize FindProposal(std::string_view rule) const
    {
        const procedural::HabitatPlan& plan = GetPlan();
        for (usize i = 0; i < plan.GetSites().GetSize(); ++i)
        {
            const procedural::HabitatSite& site = plan.GetSites()[i];
            if (site.IsAuthored == false && plan.GetRules()[site.Rule].Id.GetView() == rule)
            {
                return i;
            }
        }
        FAIL("The rule has no proposal.");
        return 0;
    }
    [[nodiscard]] bool HasSite(uint64 key) const
    {
        for (const procedural::HabitatSite& site : GetPlan().GetSites())
        {
            if (site.Key == key)
            {
                return true;
            }
        }
        return false;
    }

    QTemporaryDir Directory;
    QString Path;
    Terrain Ground;
    HabitatWorkflow* Workflow; ///< Created once the recipe file exists.
};

/// Answer the next message box with Cancel or its destructive button.
void AnswerNextDialog(bool shouldDiscard, bool& outWasPrompted)
{
    outWasPrompted = false;
    QTimer::singleShot(0, [shouldDiscard, &outWasPrompted]() {
        QMessageBox* boxOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (boxOrNull == nullptr)
        {
            return;
        }
        outWasPrompted = true;
        for (QAbstractButton* button : boxOrNull->buttons())
        {
            const bool isDiscard = boxOrNull->buttonRole(button) == QMessageBox::DestructiveRole;
            if (isDiscard == shouldDiscard)
            {
                button->click();
                return;
            }
        }
    });
}
} // namespace

TEST_CASE("Wildlife Habitat explains two contrasting species on one terrain", "[editor][habitat]")
{
    const Fixture fixture;
    fixture.RequirePlan();
    const procedural::HabitatPlan& plan = fixture.GetPlan();
    REQUIRE(plan.GetSpecies().GetSize() == 2);
    const usize west = plan.GetLattice().FindNearestNode(-150, 100);
    const usize east = plan.GetLattice().FindNearestNode(150, 100);
    CHECK(plan.GetNodes(0)[west].State == procedural::HabitatNodeState::Unsuitable);
    CHECK(plan.GetNodes(0)[east].State == procedural::HabitatNodeState::Reachable);
    CHECK(plan.GetNodes(1)[west].State == procedural::HabitatNodeState::Reachable);
    CHECK(plan.GetNodes(1)[east].State == procedural::HabitatNodeState::Unsuitable);

    fixture.ChooseSpecies(u"climber"_s);
    CHECK(fixture.GetReport().contains(u"Limited by terrain.slope"_s) == true);
    CHECK(fixture.GetReport().contains(u"ledge (refuge)"_s) == true);
    fixture.ChooseSpecies(u"grazer"_s);
    const QString report = fixture.GetReport();
    INFO(report.toStdString());
    CHECK(report.contains(u"Limited by terrain.slope"_s) == true);
    CHECK(report.contains(u"Ignored without an input: cover.fraction"_s) == true);
    CHECK(report.contains(u"authored as west_wood"_s) == true);
    CHECK(report.contains(u"return (autumn)"_s) == true);

    // A click names the factor that limits the ground, and the map draws both kinds of ground.
    HabitatMapView& map = Find<HabitatMapView>(*fixture.Workflow, u"habitatMap"_s);
    QTest::mouseClick(&map,
                      Qt::LeftButton,
                      Qt::NoModifier,
                      map.GetWidgetPosition({ .XMetres = 150, .ZMetres = 100 }).toPoint());
    const QString inspection = Find<QPlainTextEdit>(*fixture.Workflow, u"habitatInspection"_s).toPlainText();
    INFO(inspection.toStdString());
    CHECK(inspection.contains(u"unsuitable"_s) == true);
    CHECK(inspection.contains(u"terrain.slope"_s) == true);
    CHECK(inspection.contains(u"← limit"_s) == true);
    const QImage image = map.grab().toImage();
    const float64 ratio = image.devicePixelRatio();
    const QColor good = image.pixelColor((map.GetWidgetPosition(
    {
        .XMetres = -105,
        .ZMetres = 185,
    }) *
                                          ratio)
                                             .toPoint());
    const QColor bad = image.pixelColor((map.GetWidgetPosition({ .XMetres = 105, .ZMetres = 185 }) * ratio).toPoint());
    CHECK(good.green() > good.red());
    CHECK(good.rgb() != bad.rgb());
}

TEST_CASE("A rejected site names the authored limits that rejected it", "[editor][habitat]")
{
    // The hand-placed shelter stands on ground too steep for grazers, so every candidate it rejects scores higher.
    const Fixture fixture;
    QString text = fixture.Workflow->GetSourceText();
    fixture.Workflow->ReplaceSourceText(
        text.replace(u"\"position_metres\": [-150, 0]"_s, u"\"position_metres\": [40, 0]"_s));
    fixture.RequirePlan();
    const procedural::HabitatPlan& plan = fixture.GetPlan();
    bool hasUnsuitableShelter = false;
    for (const procedural::HabitatSite& site : plan.GetSites())
    {
        hasUnsuitableShelter = hasUnsuitableShelter == true || (site.IsAuthored == true && site.IsSuitable == false);
    }
    REQUIRE(hasUnsuitableShelter == true);
    const procedural::HabitatRuleSummary& shelter = plan.GetRules()[plan.GetRules().GetSize() - 1];
    REQUIRE(shelter.Id.GetView() == "shelter");
    REQUIRE(shelter.TooCloseCandidates > 0);
    REQUIRE(shelter.OverLimitCandidates > 0);

    fixture.ChooseSpecies(u"grazer"_s);
    const QString report = fixture.GetReport();
    INFO(report.toStdString());
    CHECK(report.contains(u"%1 closer than spacing_metres (80 m) to a site already placed, %2 over maximum_sites (1)."_s
                              .arg(shelter.TooCloseCandidates)
                              .arg(shelter.OverLimitCandidates)) == true);
    // Each rule quotes its own limits.
    CHECK(report.contains(u"over maximum_sites (2)."_s) == true);
}

TEST_CASE("Kept, removed and forbidden ground survives a repaint of the terrain", "[editor][habitat]")
{
    Fixture fixture;
    fixture.RequirePlan();
    fixture.ChooseSpecies(u"grazer"_s);
    const QString original = fixture.Workflow->GetSourceText();

    const usize kept = fixture.FindProposal("pasture");
    const procedural::HabitatPoint position = fixture.GetPlan().GetSites()[kept].PositionMetres;
    fixture.Workflow->SelectResult(HabitatReportSubject::Site, kept);
    fixture.Click(u"habitatKeepSite"_s);
    INFO(fixture.Workflow->GetStatusText().toStdString());
    CHECK(fixture.Workflow->GetSourceText().contains(u"\"site_1\""_s) == true);

    const usize removed = fixture.FindProposal("pasture");
    const uint64 removedKey = fixture.GetPlan().GetSites()[removed].Key;
    fixture.Workflow->SelectResult(HabitatReportSubject::Site, removed);
    fixture.Click(u"habitatRemoveSite"_s);
    CHECK(fixture.HasSite(removedKey) == false);

    fixture.Draw(u"habitatNoSpawn"_s, { .XMetres = -200, .ZMetres = 120 }, { .XMetres = -100, .ZMetres = 200 });
    CHECK(fixture.Workflow->GetSourceText().contains(u"\"no_spawn_1\""_s) == true);

    // Repaint: less of the west stays flat and the slope steepens.
    fixture.Ground.FlatEastMetres = -60;
    fixture.Ground.RisePerMetre = 0.9F;
    fixture.RequirePlan();
    const procedural::HabitatPlan& plan = fixture.GetPlan();
    bool isKept = false;
    for (const procedural::HabitatSite& site : plan.GetSites())
    {
        isKept = isKept == true ||
                 (site.AuthoredId.GetView() == "site_1" && site.PositionMetres.XMetres == position.XMetres &&
                  site.PositionMetres.ZMetres == position.ZMetres);
        CHECK((site.IsAuthored == true || site.PositionMetres.XMetres > -100 || site.PositionMetres.ZMetres < 120));
    }
    CHECK(isKept == true);
    CHECK(fixture.HasSite(removedKey) == false);
    const usize forbidden = plan.GetLattice().FindNearestNode(-150, 150);
    CHECK(plan.GetNodes(0)[forbidden].State != procedural::HabitatNodeState::Reachable);
    CHECK(plan.GetNodes(1)[forbidden].State == procedural::HabitatNodeState::NoSpawn);

    // Every map edit is one undo step.
    fixture.Click(u"habitatUndo"_s);
    fixture.Click(u"habitatUndo"_s);
    fixture.Click(u"habitatUndo"_s);
    CHECK(fixture.Workflow->GetSourceText() == original);
    fixture.Ground = Terrain{};
    fixture.RequirePlan();
    CHECK(fixture.HasSite(removedKey) == true);
}

TEST_CASE("A barrier on the map yields an alternate or an explicit unresolved corridor", "[editor][habitat]")
{
    const Fixture fixture;
    fixture.RequirePlan();
    fixture.ChooseSpecies(u"grazer"_s);
    const auto findStatus = // ludus-style: inferred-type: closure
        [&fixture](procedural::HabitatCorridorStatus status) {
            for (const procedural::HabitatCorridor& corridor : fixture.GetPlan().GetCorridors())
            {
                if (corridor.Status == status)
                {
                    return true;
                }
            }
            return false;
        };
    REQUIRE(fixture.GetPlan().GetCorridors().IsEmpty() == false);
    CHECK(findStatus(procedural::HabitatCorridorStatus::Open) == true);
    procedural::HabitatPoint from{};
    for (const procedural::HabitatCorridor& corridor : fixture.GetPlan().GetCorridors())
    {
        from = fixture.GetPlan().GetSites()[corridor.FromSite].PositionMetres;
    }
    // Close to the refuge, a short barrier leaves a way around; one across the terrain does not.
    const float64 middleX = (from.XMetres - 150) / 2;
    const float64 middleZ = from.ZMetres / 2;
    const bool isEastWest = qAbs(from.XMetres + 150) > qAbs(from.ZMetres);
    const float64 half = 25;
    const uint64 suitable = fixture.GetPlan().GetSpecies()[1].Habitat.SuitableNodes;
    if (isEastWest == true)
    {
        fixture.Draw(u"habitatBarrier"_s,
                     { .XMetres = middleX + 3, .ZMetres = middleZ - half },
                     { .XMetres = middleX + 3, .ZMetres = middleZ + half });
    }
    else
    {
        fixture.Draw(u"habitatBarrier"_s,
                     { .XMetres = middleX - half, .ZMetres = middleZ + 3 },
                     { .XMetres = middleX + half, .ZMetres = middleZ + 3 });
    }
    INFO(fixture.GetReport().toStdString());
    CHECK(findStatus(procedural::HabitatCorridorStatus::Alternate) == true);
    CHECK(fixture.GetReport().contains(u"Barrier barrier_1 crosses the direct"_s) == true);
    fixture.Click(u"habitatUndo"_s);
    CHECK(findStatus(procedural::HabitatCorridorStatus::Alternate) == false);

    if (isEastWest == true)
    {
        fixture.Draw(u"habitatBarrier"_s,
                     { .XMetres = middleX + 3, .ZMetres = -200 },
                     { .XMetres = middleX + 3, .ZMetres = 200 });
    }
    else
    {
        fixture.Draw(u"habitatBarrier"_s,
                     { .XMetres = -200, .ZMetres = middleZ + 3 },
                     { .XMetres = 200, .ZMetres = middleZ + 3 });
    }
    INFO(fixture.GetReport().toStdString());
    CHECK(findStatus(procedural::HabitatCorridorStatus::Unresolved) == true);
    const procedural::HabitatSpeciesSummary& grazer = fixture.GetPlan().GetSpecies()[1];
    // The barrier changes reachability, never eligibility.
    CHECK(grazer.Habitat.SuitableNodes == suitable);
    CHECK(grazer.DisconnectedNodes > 0);
    CHECK(fixture.GetReport().contains(u"suitable but disconnected. Barrier barrier_1"_s) == true);
    CHECK(fixture.GetReport().contains(u"Unresolved: no route leads around it."_s) == true);
}

TEST_CASE("Ground cut off from every refuge is hatched, not only orange", "[editor][habitat]")
{
    const Fixture fixture;
    fixture.RequirePlan();
    fixture.ChooseSpecies(u"grazer"_s);
    HabitatMapView& map = Find<HabitatMapView>(*fixture.Workflow, u"habitatMap"_s);
    // Count the plain and patterned cells of one state; sites, routes and the barrier cross a few of them.
    struct CellCount final
    {
        usize Plain = 0;
        usize Patterned = 0;
    };
    const auto countCells = // ludus-style: inferred-type: closure
        [&fixture, &map](procedural::HabitatNodeState state) {
            const QImage image = map.grab().toImage();
            const float64 ratio = image.devicePixelRatio();
            const procedural::HabitatLattice& lattice = fixture.GetPlan().GetLattice();
            const ludus::foundation::BorrowedView<const procedural::HabitatNode> nodes = fixture.GetPlan().GetNodes(1);
            const float64 spacing = static_cast<float64>(SPACING_METRES);
            const QPointF halfCell = (map.GetWidgetPosition({ .XMetres = spacing, .ZMetres = spacing }) -
                                      map.GetWidgetPosition({ .XMetres = 0, .ZMetres = 0 })) *
                                     (ratio / 2);
            CellCount count;
            for (usize node = 0; node < nodes.GetSize(); ++node)
            {
                const usize column = node % lattice.Columns;
                const usize row = node / lattice.Columns;
                if (nodes[node].State != state || column == 0 || row == 0 || column + 1 == lattice.Columns ||
                    row + 1 == lattice.Rows)
                {
                    continue;
                }
                const QPointF centre =
                    map.GetWidgetPosition(lattice.GetSamplePosition(lattice.GetNodeSample(node))) * ratio;
                // Stay a pixel inside the cell, clear of its neighbours' colours.
                const QRect cell = QRectF(centre - halfCell, centre + halfCell).toAlignedRect().adjusted(2, 2, -2, -2);
                bool isPlain = true;
                for (int y = cell.top(); y <= cell.bottom(); ++y)
                {
                    for (int x = cell.left(); x <= cell.right(); ++x)
                    {
                        isPlain = isPlain == true && image.pixel(x, y) == image.pixel(cell.topLeft());
                    }
                }
                count.Plain += isPlain == true ? 1 : 0;
                count.Patterned += isPlain == true ? 0 : 1;
            }
            return count;
        };
    CHECK(countCells(procedural::HabitatNodeState::Disconnected).Patterned == 0);

    // A barrier just east of every refuge cuts off the rest of the flat ground.
    float64 eastMetres = EDGE_METRES;
    for (const procedural::HabitatSite& site : fixture.GetPlan().GetSites())
    {
        const bool isRefuge =
            fixture.GetPlan().GetRules()[site.Rule].Kind == procedural::HabitatSiteKind::Refuge && site.Species == 1;
        eastMetres = isRefuge == true ? qMax(eastMetres, site.PositionMetres.XMetres) : eastMetres;
    }
    constexpr float64 CLEARANCE_METRES = 15;
    const float64 barrier = eastMetres + CLEARANCE_METRES;
    INFO("barrier at X " << barrier);
    fixture.Draw(u"habitatBarrier"_s, { .XMetres = barrier, .ZMetres = -200 }, { .XMetres = barrier, .ZMetres = 200 });
    REQUIRE(fixture.GetPlan().GetSpecies()[1].DisconnectedNodes > 0);
    const CellCount cutOff = countCells(procedural::HabitatNodeState::Disconnected);
    const CellCount reachable = countCells(procedural::HabitatNodeState::Reachable);
    INFO("cut off: " << cutOff.Plain << " plain, " << cutOff.Patterned << " patterned; reachable: " << reachable.Plain
                     << " plain, " << reachable.Patterned << " patterned");
    CHECK(cutOff.Patterned > 0);
    CHECK(cutOff.Plain == 0);
    CHECK(reachable.Plain > reachable.Patterned);
}

TEST_CASE("The map is operable from the keyboard", "[editor][habitat]")
{
    const Fixture fixture;
    fixture.RequirePlan();
    HabitatMapView& map = Find<HabitatMapView>(*fixture.Workflow, u"habitatMap"_s);
    QTest::keyClick(&map, Qt::Key_Return);
    CHECK(Find<QPlainTextEdit>(*fixture.Workflow, u"habitatInspection"_s)
              .toPlainText()
              .startsWith(u"Node (0.0, 0.0) m"_s) == true);
    Find<QToolButton>(*fixture.Workflow, u"habitatBarrier"_s).click();
    QTest::keyClick(&map, Qt::Key_Return);
    QTest::keyClick(&map, Qt::Key_Escape);
    CHECK(fixture.Workflow->isVisible() == true);
    QTest::keyClick(&map, Qt::Key_Return);
    QTest::keyClick(&map, Qt::Key_Down);
    QTest::keyClick(&map, Qt::Key_Down);
    QTest::keyClick(&map, Qt::Key_Return);
    REQUIRE(fixture.GetPlan().GetBarriers().GetSize() == 1);
    CHECK(fixture.Workflow->GetResult()->Planner.GetRecipe().Barriers[0].Points[1].ZMetres == 20);
}

TEST_CASE("A failed plan names its repair and keeps the last map", "[editor][habitat]")
{
    Fixture fixture;
    fixture.RequirePlan();
    const QString valid = fixture.Workflow->GetSourceText();
    const uint64 suitable = fixture.GetPlan().GetSpecies()[0].Habitat.SuitableNodes;
    QString broken = valid;
    fixture.Workflow->ReplaceSourceText(broken.replace(u"\"kind\": \"refuge\""_s, u"\"kind\": \"feeding\""_s));
    CHECK(Find<QLabel>(*fixture.Workflow, u"habitatStale"_s).isHidden() == false);
    CHECK(fixture.Workflow->Plan() == false);
    INFO(fixture.Workflow->GetStatusText().toStdString());
    CHECK(fixture.Workflow->GetStatusText().contains(u"no refuge rule"_s) == true);
    CHECK(fixture.Workflow->GetStatusText().contains(u"Add a site rule of kind refuge"_s) == true);
    CHECK(fixture.GetPlan().GetSpecies()[0].Habitat.SuitableNodes == suitable);

    // An edit on the outdated map is refused rather than applied to different text.
    fixture.Workflow->SelectResult(HabitatReportSubject::Site, 0);
    CHECK(fixture.Workflow->RemoveSelectedSite() == false);
    CHECK(fixture.Workflow->GetStatusText().contains(u"Choose Plan"_s) == true);

    fixture.Workflow->ReplaceSourceText(valid);
    fixture.Ground.IsPresent = false;
    CHECK(fixture.Workflow->Plan() == false);
    CHECK(fixture.Workflow->GetStatusText().contains(u"has no terrain"_s) == true);
}

TEST_CASE("A biome preference needs a biome recipe of the project", "[editor][habitat]")
{
    const Fixture fixture;
    QString text = fixture.Workflow->GetSourceText();
    text.replace(u"\"maximum_population\": 40"_s,
                 u"\"biomes\": [{\"biome\": \"biome.dry_upland\", \"suitability\": 1}], \"maximum_population\": 40"_s);
    fixture.Workflow->ReplaceSourceText(text);
    CHECK(fixture.Workflow->Plan() == false);
    INFO(fixture.Workflow->GetStatusText().toStdString());
    CHECK(fixture.Workflow->GetStatusText().contains(u"Choose a biome recipe"_s) == true);
}

TEST_CASE("A new recipe plans at once, saves canonically and asks before losing edits", "[editor][habitat]")
{
    QTemporaryDir directory;
    Terrain terrain;
    HabitatWorkflow workflow(nullptr, directory.path(), terrain.MakeSource());
    workflow.show();
    CHECK(workflow.Plan() == false);
    CHECK(workflow.GetStatusText().contains(u"Choose New"_s) == true);
    const QString path = QDir(directory.path()).filePath(u"wildlife"_s);
    REQUIRE(workflow.CreateSource(path) == true);
    CHECK(QFile::exists(path + u".habitat.json"_s) == true);
    CHECK(workflow.CreateSource(path) == false);
    const bool isPlanned = workflow.Plan();
    INFO(workflow.GetStatusText().toStdString());
    REQUIRE(isPlanned == true);
    // The example supports animals, so the first plan shows a population and not only zeros.
    CHECK(workflow.GetResult()->Plan.GetSites().IsEmpty() == false);
    CHECK(workflow.GetResult()->Plan.GetSpecies()[0].PopulationLimit > 0);

    QString edited = workflow.GetSourceText();
    workflow.ReplaceSourceText(edited.replace(u"\"seed\": 1,"_s, u"\"seed\":   2,"_s));
    bool wasPrompted = false;
    AnswerNextDialog(false, wasPrompted);
    workflow.close();
    CHECK(wasPrompted == true);
    CHECK(workflow.isVisible() == true);
    REQUIRE(workflow.SaveSelectedSource() == true);
    CHECK(workflow.GetSourceText().contains(u"\"seed\": 2,"_s) == true);

    workflow.ReplaceSourceText(workflow.GetSourceText() + u"\n"_s);
    AnswerNextDialog(true, wasPrompted);
    workflow.close();
    CHECK(wasPrompted == true);
    CHECK(workflow.isVisible() == false);
}
