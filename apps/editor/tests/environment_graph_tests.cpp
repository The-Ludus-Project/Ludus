#include "internal/environment_graph.h"

#include "internal/biome_files.h"
#include "internal/environment_graph_document.h"

#include <ludus/content/procedural/biome/biome_source.h>
#include <ludus/content/procedural/environment/environment_fields.h>
#include <ludus/foundation/containers/array.hpp>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFrame>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::content::procedural;
using ludus::editor::EnvironmentGraph;
using ludus::editor::ToView;
using ludus::foundation::Array;

constexpr char RECIPE[] = R"({"schema":1,"id":"recipe.valley","revision":1,"constraints":[]})";
constexpr char FOREST[] = R"({"schema":2,"id":"biome.forest","revision":1,"weight":1,
"suitability":[{"field":"terrain.elevation","units":"metres","points":[[0,1],[200,0]]}]})";
constexpr char RIDGE[] = R"({"schema":2,"id":"biome.ridge","revision":1,"weight":1,"suitability":[]})";

void WriteFile(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}

QByteArray ReadFile(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

struct Project final
{
    QTemporaryDir Root;
    QString Recipe = Root.filePath(QStringLiteral("valley.biomerecipe.json"));
    QString Forest = Root.filePath(QStringLiteral("forest.biome.json"));
    QString Ridge = Root.filePath(QStringLiteral("ridge.biome.json"));

    Project()
    {
        REQUIRE(Root.isValid() == true);
        WriteFile(Recipe, RECIPE);
        WriteFile(Forest, FOREST);
        WriteFile(Ridge, RIDGE);
    }

    [[nodiscard]] BiomeClassifier LoadHeadless() const
    {
        Array<BiomeDefinition> library;
        BiomeSourceReport report;
        for (const QString& path : {Ridge, Forest})
        {
            BiomeDefinition definition;
            REQUIRE(TryReadBiomeDefinitionSource(ToView(ReadFile(path)), definition, report) == BiomeStatus::Success);
            REQUIRE(library.TryAdd(definition) == true);
        }
        BiomeClassificationRecipe recipe;
        REQUIRE(TryReadBiomeRecipeSource(ToView(ReadFile(Recipe)), recipe, report) == BiomeStatus::Success);
        BiomeClassifier classifier;
        BiomeDiagnostics diagnostics;
        REQUIRE(TryCreateBiomeClassifier(library.AsView(), recipe, classifier, diagnostics) == BiomeStatus::Success);
        return classifier;
    }
};

BiomeClassification Classify(const BiomeClassifier& classifier)
{
    // EG2 has no random draws. Hold the terrain generator seed fixed across all three readings.
    QRandomGenerator random(3465);
    EnvironmentTerrainSource source;
    source.SourceRevision = 1;
    source.Grid = { .Columns = 9, .Rows = 9, .SpacingXMetres = 10, .SpacingZMetres = 10 };
    Array<float32> elevations;
    for (uint32 i = 0; i < source.Grid.Columns * source.Grid.Rows; ++i)
    {
        REQUIRE(elevations.TryAdd(static_cast<float32>(random.bounded(200))) == true);
    }
    source.ElevationMetres = elevations.AsView();
    EnvironmentFieldSet fields;
    REQUIRE(TryBuildEnvironmentFieldSet({ .TerrainOrNull = &source }, fields) == EnvironmentFieldStatus::Success);
    BiomeClassification result;
    BiomeClassificationFailure failure;
    REQUIRE(classifier.TryClassify(fields, fields.GetDomainRegion(), result, failure) ==
            BiomeClassificationStatus::Success);
    return result;
}

template <typename Widget>
Widget* Find(QWidget& inoutParent, const QString& name = {})
{
    Widget* widgetOrNull =
        name.isEmpty() == true ? inoutParent.findChild<Widget*>() : inoutParent.findChild<Widget*>(name);
    REQUIRE(widgetOrNull != nullptr);
    return widgetOrNull;
}

QFrame* GetRule(EnvironmentGraph& inoutGraph, const QString& id)
{
    return Find<QFrame>(inoutGraph, id);
}

void Select(QComboBox& inoutBox, const QString& text)
{
    const int row = inoutBox.findText(text);
    REQUIRE(row >= 0);
    inoutBox.setCurrentIndex(row);
    inoutBox.activated(row);
}

void Click(EnvironmentGraph& inoutGraph, const QString& action)
{
    for (QPushButton* button : inoutGraph.findChildren<QPushButton*>())
    {
        if (button->text() == action)
        {
            REQUIRE(button->isEnabled() == true);
            button->click();
            return;
        }
    }
    FAIL("Action missing");
}
} // namespace

TEST_CASE("Environment graph edits shared biome sources entirely on the canvas", "[editor][biome][environment-graph]")
{
    Project project;
    const QString forest = QStringLiteral("biome.forest");
    const QString ridge = QStringLiteral("biome.ridge");
    const QString elevation = QStringLiteral("terrain.elevation");
    const QString relief = QStringLiteral("terrain.local_relief");
    const QString slope = QStringLiteral("terrain.slope");
    const QString base = QStringLiteral("base");
    const QString diagnostic = QStringLiteral("nodeDiagnostic");
    const GenerationDigest preset = Classify(project.LoadHeadless()).GetDigest();
    EnvironmentGraph graph(nullptr, project.Root.path());
    graph.show();
    QApplication::processEvents();
    REQUIRE(Classify(graph.GetDocument().GetClassifier()).GetDigest() == preset);
    Select(*Find<QComboBox>(*GetRule(graph, ridge), QStringLiteral("connect")), elevation);
    const GenerationDigest connected = graph.GetDocument().GetClassifier().GetDigest();
    Select(*Find<QComboBox>(*GetRule(graph, ridge), elevation), slope);
    QLabel* failure = Find<QLabel>(*GetRule(graph, ridge), diagnostic);
    CHECK(failure->isVisible() == true);
    CHECK(failure->text().contains(QStringLiteral("metres")) == true);
    CHECK(failure->text().contains(QStringLiteral("Choose")) == true);
    CHECK(graph.GetDocument().GetClassifier().GetDigest() == connected);
    Select(*Find<QComboBox>(*GetRule(graph, ridge), elevation), relief);
    CHECK(Find<QLabel>(*GetRule(graph, ridge), diagnostic)->isHidden() == true);
    CHECK(graph.GetDocument().GetClassifier().IsChannelUsed(EnvironmentFieldChannel::LocalRelief) == true);
    Select(*Find<QComboBox>(*GetRule(graph, ridge), relief), QStringLiteral("Remove curve"));
    CHECK(Classify(graph.GetDocument().GetClassifier()).GetDigest() == preset);
    Click(graph, QStringLiteral("Undo"));
    CHECK(graph.GetDocument().GetClassifier().IsChannelUsed(EnvironmentFieldChannel::LocalRelief) == true);
    Click(graph, QStringLiteral("Redo"));
    CHECK(graph.GetDocument().GetClassifier().IsChannelUsed(EnvironmentFieldChannel::LocalRelief) == false);

    Select(*Find<QComboBox>(*GetRule(graph, ridge), base), forest);
    const GenerationDigest inherited = graph.GetDocument().GetClassifier().GetDigest();
    Select(*Find<QComboBox>(*GetRule(graph, forest), base), ridge);
    failure = Find<QLabel>(*GetRule(graph, forest), diagnostic);
    CHECK(failure->isVisible() == true);
    CHECK(failure->text().contains(QStringLiteral("cycle")) == true);
    CHECK(failure->text().contains(QStringLiteral("Remove")) == true);
    CHECK(graph.GetDocument().GetClassifier().GetDigest() == inherited);
    Select(*Find<QComboBox>(*GetRule(graph, forest), QStringLiteral("connect")), slope);
    CHECK(Find<QLabel>(*GetRule(graph, forest), diagnostic)->isHidden() == true);
    CHECK(graph.GetDocument().GetClassifier().GetBiomes()[1].Suitability.GetSize() == 2);

    bool hasPointError = false;
    QTimer::singleShot(0, [&hasPointError]() {
        QWidget* modalOrNull = QApplication::activeModalWidget();
        if (modalOrNull == nullptr)
        {
            return;
        }
        const QList<QLineEdit*> fields = modalOrNull->findChildren<QLineEdit*>();
        QDialogButtonBox* buttons = Find<QDialogButtonBox>(*modalOrNull);
        fields.last()->setText(QStringLiteral("2"));
        buttons->button(QDialogButtonBox::Ok)->click();
        hasPointError = Find<QLabel>(*modalOrNull, QStringLiteral("nodeDiagnostic"))->isVisible();
        fields.last()->setText(QStringLiteral("0.75"));
        buttons->button(QDialogButtonBox::Ok)->click();
    });
    Find<QPushButton>(*GetRule(graph, forest), QStringLiteral("points.terrain.slope"))->click();
    CHECK(hasPointError == true);
    CHECK(graph.GetDocument().GetDefinitions()[0].Suitability[1].Points[1].Suitability == 0.75);
    Find<QCheckBox>(*GetRule(graph, ridge))->click();
    QFrame* output = GetRule(graph, QStringLiteral("@recipe"));
    QLineEdit* weight = Find<QLineEdit>(*output, QStringLiteral("weight.biome.ridge"));
    weight->selectAll();
    QTest::keyClicks(weight, QStringLiteral("2"));
    QTest::keyClick(weight, Qt::Key_Return);
    Select(*Find<QComboBox>(*GetRule(graph, QStringLiteral("@recipe")), QStringLiteral("fallback")), forest);
    CHECK(graph.GetDocument().GetDefinitions()[1].Weight == 2);
    QApplication::processEvents();
    const QString capture = qEnvironmentVariable("LUDUS_GRAPH_CAPTURE");
    if (capture.isEmpty() == false)
    {
        REQUIRE(graph.grab().save(capture) == true);
    }
    Click(graph, QStringLiteral("Save"));
    REQUIRE(graph.GetDocument().IsModified() == false);
    const BiomeClassification edited = Classify(graph.GetDocument().GetClassifier());
    CHECK(edited.GetDigest() != preset);
    CHECK(Classify(project.LoadHeadless()).GetDigest() == edited.GetDigest());
    EnvironmentGraph reopened(nullptr, project.Root.path());
    CHECK(reopened.GetDocument().IsWeightExposed(ridge) == true);
    CHECK(reopened.GetDocument().GetRecipe().Fallback.GetView() == "biome.forest");
    CHECK(reopened.GetDocument().GetDefinitions()[1].Base.GetView() == "biome.forest");
    CHECK(Classify(reopened.GetDocument().GetClassifier()).GetDigest() == edited.GetDigest());
}

TEST_CASE("Moving a recipe node only writes layout and preserves cook inputs", "[editor][biome][environment-graph]")
{
    Project project;
    const QString id = QStringLiteral("biome.forest");
    EnvironmentGraph graph(nullptr, project.Root.path());
    graph.show();
    QApplication::processEvents();
    const BiomeClassification preset = Classify(project.LoadHeadless());
    QFrame* node = GetRule(graph, id);
    const QPoint start = node->pos();
    QLabel* header = Find<QLabel>(*node, QStringLiteral("dragHeader"));
    QWidget* canvas = node->parentWidget();
    const QPoint press = header->mapTo(canvas, header->rect().center());
    const QPoint delta(25, 12);
    QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, press);
    QTest::mouseMove(canvas, press + delta);
    QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, press + delta);
    REQUIRE(node->pos() == start + delta);
    Click(graph, QStringLiteral("Undo"));
    CHECK(GetRule(graph, id)->pos() == start);
    Click(graph, QStringLiteral("Redo"));
    Click(graph, QStringLiteral("Save"));
    REQUIRE(graph.GetDocument().IsModified() == false);
    CHECK(ReadFile(project.Forest) == FOREST);
    CHECK(ReadFile(project.Ridge) == RIDGE);
    CHECK(ReadFile(project.Recipe) == RECIPE);
    EnvironmentGraph reopened(nullptr, project.Root.path());
    CHECK(GetRule(reopened, id)->pos() == start + delta);
    const BiomeClassification result = Classify(reopened.GetDocument().GetClassifier());
    CHECK(result.GetInputKey() == preset.GetInputKey());
    CHECK(result.GetDigest() == preset.GetDigest());
    CHECK(Classify(project.LoadHeadless()).GetDigest() == preset.GetDigest());
}

TEST_CASE("A stale library prevents publishing any graph edits", "[editor][biome][environment-graph]")
{
    Project project;
    ludus::editor::EnvironmentGraphDocument document;
    REQUIRE(document.Open(QDir(project.Root.path()), project.Recipe) == true);
    BiomeDefinition definition = document.GetDefinitions()[0];
    definition.Weight = 2;
    REQUIRE(document.SetRule(0, definition) == true);
    WriteFile(project.Ridge, QByteArray(RIDGE) + "\n");
    CHECK(document.Save() == false);
    CHECK(document.GetError().contains(QStringLiteral("changed on disk")) == true);
    CHECK(ReadFile(project.Forest) == FOREST);
    CHECK(document.IsModified() == true);
    CHECK(document.Undo() == true);
    CHECK(document.IsModified() == false);
}
