#include "widget_fixture.h"

#include "internal/render_graph_light_transport.h"
#include "internal/render_graph_light_transport_editor.h"
#include "internal/renderer_workspace.h"

#include <catch2/catch_test_macros.hpp>

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QLabel>
#include <QMenu>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTimer>

#include "design_tokens.h"

#include <QFormLayout>
#include <QImage>
#include <QScrollArea>
#include <QScrollBar>
#include <QTest>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>

using namespace ludus::editor;
using namespace ludus::foundation;
namespace
{
const QString ROOT = QStringLiteral("main.lurender.json");
const QString LIBRARY = QStringLiteral("library.lurender.json");
const QString DEFAULT = QStringLiteral("Default");
const QString GEOMETRIC = QStringLiteral("Geometric");
const QString DIFFRACTED = QStringLiteral("Diffracted");

void WriteGraph(const QString& path, const QByteArray& source)
{
    const QByteArray canonical = EncodeCanonicalJson(QJsonDocument::fromJson(source).object());
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(canonical) == canonical.size());
}

QString MakeTransportPackage(const QTemporaryDir& project)
{
    const QString package = QDir(project.path()).filePath(QStringLiteral("graphs"));
    REQUIRE(QDir().mkpath(package) == true);
    const QByteArray bytes = R"({"version":1,"id":"Main","default":"Default","configurations":[
        {"id":"Default","inputs":[],"outputs":[],"nodes":[],"edges":[]},
        {"id":"Geometric","inputs":[],"outputs":[],"nodes":[],"edges":[]},
        {"id":"Diffracted","inputs":[],"outputs":[],"nodes":[],"edges":[]}]})";
    const QByteArray library = R"({"version":1,"id":"Library","default":"Default","configurations":[
        {"id":"Default","inputs":[],"outputs":[],"nodes":[],"edges":[]},
        {"id":"Other","inputs":[],"outputs":[],"nodes":[],"edges":[]}]})";
    WriteGraph(QDir(package).filePath(ROOT), bytes);
    WriteGraph(QDir(package).filePath(LIBRARY), library);
    return package;
}

RenderGraphLightTransport ReadTransport(const RenderGraphDocument& document, const QString& file = ROOT)
{
    QJsonObject graph;
    REQUIRE(document.GetGraph(file, graph) == true);
    return ReadRenderGraphLightTransport(graph);
}

bool HasDeclaration(const RenderGraphDocument& document, const QString& file = ROOT)
{
    QJsonObject graph;
    REQUIRE(document.GetGraph(file, graph) == true);
    return graph.contains(QStringLiteral("light_transport"));
}

void OpenTransportPackage(RendererWorkspace& inoutWorkspace, const QTemporaryDir& project)
{
    const QString package = MakeTransportPackage(project);
    inoutWorkspace.SetProject(project.path(), 1);
    REQUIRE(inoutWorkspace.OpenGraph(QDir(package).filePath(ROOT)) == true);
    inoutWorkspace.SetLivePreview(false);
    inoutWorkspace.resize(1200, 800);
    inoutWorkspace.show();
    QCoreApplication::processEvents();
    REQUIRE(inoutWorkspace.SelectNode(ROOT, GEOMETRIC, {}) == true);
}

void OpenCanvasMenu(RendererWorkspace& inoutWorkspace)
{
    RenderGraphCanvas& canvas = inoutWorkspace.GetCanvas();
    const QPoint point = canvas.viewport()->rect().bottomRight() - QPoint(20, 20);
    QContextMenuEvent context(QContextMenuEvent::Mouse, point, canvas.viewport()->mapToGlobal(point));
    QCoreApplication::sendEvent(canvas.viewport(), &context);
}

void IgnoreDialog(QDialog& inoutDialog)
{
    static_cast<void>(inoutDialog);
}

/// Open the canvas background menu and trigger one of its actions by object name. When
/// hasDialog is true, onDialog runs while the action's modal Render Modes dialog is open.
template <typename DialogStep>
void TriggerCanvasAction(RendererWorkspace& inoutWorkspace, const QString& action, bool hasDialog, DialogStep onDialog)
{
    QTimer::singleShot(0, &inoutWorkspace, [&inoutWorkspace, action, hasDialog, onDialog]() {
        QMenu* menuOrNull = inoutWorkspace.findChild<QMenu*>(QStringLiteral("renderGraphBackgroundMenu"));
        REQUIRE(menuOrNull != nullptr);
        QAction* actionOrNull = menuOrNull->findChild<QAction*>(action);
        REQUIRE(actionOrNull != nullptr);
        REQUIRE(actionOrNull->isEnabled() == true);
        menuOrNull->close();
        if (hasDialog == true)
        {
            QTimer::singleShot(0, &inoutWorkspace, [&inoutWorkspace, onDialog]() {
                QDialog* dialogOrNull =
                    inoutWorkspace.findChild<QDialog*>(QStringLiteral("renderGraphRenderModesDialog"));
                REQUIRE(dialogOrNull != nullptr);
                onDialog(*dialogOrNull);
                dialogOrNull->reject();
            });
        }
        actionOrNull->trigger();
    });
    OpenCanvasMenu(inoutWorkspace);
}

void ChooseInCombo(QWidget& inoutParent, const QString& comboBox, const QString& configuration)
{
    QComboBox* choicesOrNull = inoutParent.findChild<QComboBox*>(comboBox);
    REQUIRE(choicesOrNull != nullptr);
    const int32 index = configuration.isEmpty() == true ? 0 : choicesOrNull->findData(configuration);
    REQUIRE(index >= 0);
    choicesOrNull->setCurrentIndex(index);
}
} // namespace

TEST_CASE("Render-mode assignment clears with None and swaps a taken configuration",
          "[editor][render-graph][light-transport]")
{
    const RenderGraphLightTransport mapped{ .Rgb = GEOMETRIC, .Wave = DIFFRACTED };
    CHECK(AssignRenderGraphLightTransport(mapped, RenderGraphLightTransportMode::Rgb, DEFAULT) ==
          RenderGraphLightTransport{ .Rgb = DEFAULT, .Wave = DIFFRACTED });
    CHECK(AssignRenderGraphLightTransport(mapped, RenderGraphLightTransportMode::Rgb, DIFFRACTED) ==
          RenderGraphLightTransport{ .Rgb = DIFFRACTED, .Wave = GEOMETRIC });
    CHECK(AssignRenderGraphLightTransport(mapped, RenderGraphLightTransportMode::Wave, GEOMETRIC) ==
          RenderGraphLightTransport{ .Rgb = DIFFRACTED, .Wave = GEOMETRIC });
    CHECK(AssignRenderGraphLightTransport(mapped, RenderGraphLightTransportMode::Wave, {}).IsEmpty() == true);
    const RenderGraphLightTransport half =
        AssignRenderGraphLightTransport({}, RenderGraphLightTransportMode::Wave, DIFFRACTED);
    CHECK(half == RenderGraphLightTransport{ .Rgb = {}, .Wave = DIFFRACTED });
    // Choosing the taken name for the other mode swaps it out, leaving that mode unset.
    CHECK(AssignRenderGraphLightTransport(half, RenderGraphLightTransportMode::Rgb, DIFFRACTED) ==
          RenderGraphLightTransport{ .Rgb = DIFFRACTED, .Wave = {} });
    const QStringList configurations{DEFAULT, GEOMETRIC, DIFFRACTED};
    CHECK(IsRenderGraphLightTransportUsable(mapped, configurations) == true);
    CHECK(IsRenderGraphLightTransportUsable({ .Rgb = GEOMETRIC, .Wave = GEOMETRIC }, configurations) == false);
    CHECK(IsRenderGraphLightTransportUsable({ .Rgb = GEOMETRIC, .Wave = QStringLiteral("Missing") }, configurations) ==
          false);
    CHECK(IsRenderGraphLightTransportUsable(half, configurations) == false);
}

TEST_CASE("Render modes set, change and clear as undoable edits that Save publishes",
          "[editor][render-graph][light-transport]")
{
    QTemporaryDir project;
    const QString package = MakeTransportPackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT) == RenderGraphDocumentStatus::Ok);
    const QByteArray original = document.GetDraft(ROOT);
    const QByteArray library = document.GetDraft(LIBRARY);
    QString error = QStringLiteral("stale");
    REQUIRE(document.SetLightTransport(ROOT, { .Rgb = GEOMETRIC, .Wave = DIFFRACTED }, error) ==
            RenderGraphDocumentStatus::Ok);
    CHECK(error.isEmpty() == true);
    CHECK(document.GetRevision() == 1);
    CHECK(ReadTransport(document) == RenderGraphLightTransport{ .Rgb = GEOMETRIC, .Wave = DIFFRACTED });
    const QByteArray mapped = document.GetDraft(ROOT);
    // The same mapping again is not a new history step.
    REQUIRE(document.SetLightTransport(ROOT, { .Rgb = GEOMETRIC, .Wave = DIFFRACTED }, error) ==
            RenderGraphDocumentStatus::Ok);
    CHECK(document.GetRevision() == 1);
    REQUIRE(document.SetLightTransport(ROOT, { .Rgb = DEFAULT, .Wave = GEOMETRIC }, error) ==
            RenderGraphDocumentStatus::Ok);
    CHECK(ReadTransport(document) == RenderGraphLightTransport{ .Rgb = DEFAULT, .Wave = GEOMETRIC });
    REQUIRE(document.SetLightTransport(ROOT, {}, error) == RenderGraphDocumentStatus::Ok);
    CHECK(HasDeclaration(document) == false);
    CHECK(document.GetDraft(ROOT) == original);
    CHECK(document.GetRevision() == 3);
    // Clearing an absent declaration changes nothing.
    REQUIRE(document.SetLightTransport(ROOT, {}, error) == RenderGraphDocumentStatus::Ok);
    CHECK(document.GetRevision() == 3);
    CHECK(document.GetDraft(LIBRARY) == library);

    REQUIRE(document.Undo() == true);
    CHECK(ReadTransport(document) == RenderGraphLightTransport{ .Rgb = DEFAULT, .Wave = GEOMETRIC });
    REQUIRE(document.Undo() == true);
    CHECK(document.GetDraft(ROOT) == mapped);
    REQUIRE(document.Redo() == true);
    REQUIRE(document.Undo() == true);
    CHECK(document.GetSaved(ROOT) == original);

    QStringList savedFiles;
    REQUIRE(document.Save(savedFiles) == RenderGraphDocumentStatus::Ok);
    CHECK(savedFiles == QStringList{ROOT});
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(package, ROOT) == RenderGraphDocumentStatus::Ok);
    CHECK(reopened.GetDraft(ROOT) == mapped);
    CHECK(ReadTransport(reopened) == RenderGraphLightTransport{ .Rgb = GEOMETRIC, .Wave = DIFFRACTED });
    CHECK(mapped == EncodeCanonicalJson(QJsonDocument::fromJson(mapped).object()));
}

TEST_CASE("Invalid render modes preserve the draft and name the repair", "[editor][render-graph][light-transport]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakeTransportPackage(project), ROOT) == RenderGraphDocumentStatus::Ok);
    QString error;
    REQUIRE(document.SetLightTransport(ROOT, { .Rgb = GEOMETRIC, .Wave = DIFFRACTED }, error) ==
            RenderGraphDocumentStatus::Ok);
    QString file = ROOT;
    RenderGraphLightTransport transport;
    RenderGraphDocumentStatus expected = RenderGraphDocumentStatus::InvalidEdit;
    QString repair;
    SECTION("the same configuration for both modes")
    {
        transport = { .Rgb = DEFAULT, .Wave = DEFAULT };
        repair = QStringLiteral("Choose a different configuration");
    }
    SECTION("only one mode")
    {
        transport = { .Rgb = DEFAULT, .Wave = {} };
        repair = QStringLiteral("Choose both");
    }
    SECTION("a name that is not a configuration of the file")
    {
        transport = { .Rgb = DEFAULT, .Wave = QStringLiteral("Other") };
        repair = QStringLiteral("Choose one of: Default, Geometric, Diffracted");
    }
    SECTION("a missing file")
    {
        file = QStringLiteral("missing.lurender.json");
        transport = { .Rgb = DEFAULT, .Wave = GEOMETRIC };
        expected = RenderGraphDocumentStatus::NotFound;
        repair = QStringLiteral("Open a render graph");
    }
    const QByteArray before = document.GetDraft(ROOT);
    const uint64 revision = document.GetRevision();
    error.clear();
    CHECK(document.SetLightTransport(file, transport, error) == expected);
    INFO(error.toStdString());
    CHECK(error.contains(repair) == true);
    CHECK(document.GetDraft(ROOT) == before);
    CHECK(document.GetRevision() == revision);
}

TEST_CASE("Configuration lifecycle edits keep render modes consistent", "[editor][render-graph][light-transport]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakeTransportPackage(project), ROOT) == RenderGraphDocumentStatus::Ok);
    QString error;
    REQUIRE(document.SetLightTransport(ROOT, { .Rgb = GEOMETRIC, .Wave = DIFFRACTED }, error) ==
            RenderGraphDocumentStatus::Ok);
    const RenderGraphLightTransport mapped{ .Rgb = GEOMETRIC, .Wave = DIFFRACTED };
    SECTION("deleting a mapped configuration clears both modes in the same undo step")
    {
        const uint64 revision = document.GetRevision();
        REQUIRE(document.RemoveConfiguration(ROOT, DIFFRACTED, error) == RenderGraphDocumentStatus::Ok);
        CHECK(document.GetRevision() == revision + 1);
        CHECK(HasDeclaration(document) == false);
        REQUIRE(document.Undo() == true);
        CHECK(ReadTransport(document) == mapped);
    }
    SECTION("deleting an unmapped configuration keeps them")
    {
        REQUIRE(document.RemoveConfiguration(ROOT, DEFAULT, error) == RenderGraphDocumentStatus::Ok);
        CHECK(ReadTransport(document) == mapped);
    }
    SECTION("a duplicated configuration is not mapped")
    {
        REQUIRE(document.DuplicateConfiguration(ROOT, DIFFRACTED, QStringLiteral("DiffractedCopy"), error) ==
                RenderGraphDocumentStatus::Ok);
        CHECK(ReadTransport(document) == mapped);
    }
    SECTION("a duplicated graph keeps the mapping for its copied configurations")
    {
        QString asset;
        REQUIRE(document.DuplicateGraph(ROOT, QStringLiteral("MainCopy"), asset, error) ==
                RenderGraphDocumentStatus::Ok);
        CHECK(ReadTransport(document, asset) == mapped);
        CHECK(ReadTransport(document) == mapped);
    }
}

TEST_CASE("Canvas menu sets swaps and clears render modes with Properties hidden",
          "[editor][render-graph][light-transport][selection]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    OpenTransportPackage(workspace, project);
    QWidget* properties = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(properties != nullptr);
    properties->hide();
    RenderGraphDocument& document = workspace.GetDocument();
    QSignalSpy changed(&workspace, &RendererWorkspace::DocumentChanged);

    // Without a Wave configuration, Use as RGB Mode asks for one in the Render Modes dialog.
    TriggerCanvasAction(workspace, QStringLiteral("renderGraphUseAsRgbMode"), true, [](QDialog& inoutDialog) {
        QComboBox* rgbOrNull = inoutDialog.findChild<QComboBox*>(QStringLiteral("renderGraphRgbMode"));
        REQUIRE(rgbOrNull != nullptr);
        CHECK(rgbOrNull->currentData().toString() == GEOMETRIC);
        QLabel* messageOrNull = inoutDialog.findChild<QLabel*>(QStringLiteral("renderGraphLightTransportMessage"));
        REQUIRE(messageOrNull != nullptr);
        CHECK(messageOrNull->text().contains(QStringLiteral("Choose a Wave configuration")) == true);
        ChooseInCombo(inoutDialog, QStringLiteral("renderGraphWaveMode"), DIFFRACTED);
    });
    CHECK(properties->isVisible() == false);
    CHECK(ReadTransport(document) == RenderGraphLightTransport{ .Rgb = GEOMETRIC, .Wave = DIFFRACTED });
    CHECK(document.GetRevision() == 1);
    CHECK(changed.isEmpty() == false);
    CHECK(workspace.GetStatusText().contains(QStringLiteral("Render mode")) == true);

    // Use as Wave Mode on the RGB configuration swaps the two in one step.
    TriggerCanvasAction(workspace, QStringLiteral("renderGraphUseAsWaveMode"), false, IgnoreDialog);
    CHECK(ReadTransport(document) == RenderGraphLightTransport{ .Rgb = DIFFRACTED, .Wave = GEOMETRIC });
    CHECK(document.GetRevision() == 2);

    TriggerCanvasAction(workspace, QStringLiteral("renderGraphClearRenderModes"), false, IgnoreDialog);
    CHECK(HasDeclaration(document) == false);
    workspace.Undo();
    CHECK(ReadTransport(document) == RenderGraphLightTransport{ .Rgb = DIFFRACTED, .Wave = GEOMETRIC });
    workspace.Undo();
    CHECK(ReadTransport(document) == RenderGraphLightTransport{ .Rgb = GEOMETRIC, .Wave = DIFFRACTED });
    workspace.Redo();
    CHECK(ReadTransport(document) == RenderGraphLightTransport{ .Rgb = DIFFRACTED, .Wave = GEOMETRIC });

    // A request the document rejects is reported inside the dialog, with its repair.
    TriggerCanvasAction(
        workspace,
        QStringLiteral("renderGraphEditRenderModes"),
        true,
        [&document](QDialog& inoutDialog) {
            QString error;
            REQUIRE(document.RemoveConfiguration(ROOT, DEFAULT, error) == RenderGraphDocumentStatus::Ok);
            ChooseInCombo(inoutDialog, QStringLiteral("renderGraphRgbMode"), DEFAULT);
            QLabel* messageOrNull = inoutDialog.findChild<QLabel*>(QStringLiteral("renderGraphLightTransportMessage"));
            REQUIRE(messageOrNull != nullptr);
            CHECK(messageOrNull->text().contains(QStringLiteral("no configuration named Default")) == true);
            CHECK(messageOrNull->text().contains(QStringLiteral("Choose one of")) == true);
        });
    CHECK(ReadTransport(document) == RenderGraphLightTransport{ .Rgb = DIFFRACTED, .Wave = GEOMETRIC });
    CHECK(workspace.GetStatusText().contains(QStringLiteral("no configuration named Default")) == true);

    REQUIRE(workspace.Save() == true);
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(document.GetPackageRoot(), ROOT) == RenderGraphDocumentStatus::Ok);
    CHECK(ReadTransport(reopened) == RenderGraphLightTransport{ .Rgb = DIFFRACTED, .Wave = GEOMETRIC });
}

TEST_CASE("Canvas render-mode actions are disabled outside the root graph", "[editor][render-graph][light-transport]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    OpenTransportPackage(workspace, project);
    REQUIRE(workspace.SelectNode(LIBRARY, DEFAULT, {}) == true);
    bool isEnabled = true;
    QString toolTip;
    QTimer::singleShot(0, &workspace, [&workspace, &isEnabled, &toolTip]() {
        QMenu* menuOrNull = workspace.findChild<QMenu*>(QStringLiteral("renderGraphBackgroundMenu"));
        REQUIRE(menuOrNull != nullptr);
        QAction* actionOrNull = menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphUseAsRgbMode"));
        REQUIRE(actionOrNull != nullptr);
        isEnabled = actionOrNull->isEnabled();
        toolTip = actionOrNull->toolTip();
        menuOrNull->close();
    });
    OpenCanvasMenu(workspace);
    CHECK(isEnabled == false);
    CHECK(toolTip.contains(ROOT) == true);
    CHECK(workspace.UseSelectedConfigurationAs(RenderGraphLightTransportMode::Rgb) == false);
    CHECK(workspace.GetDocument().GetRevision() == 0);
}

TEST_CASE("Properties render modes share the document edit and keep a half choice pending",
          "[editor][render-graph][light-transport]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    OpenTransportPackage(workspace, project);
    QWidget* properties = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(properties != nullptr);
    RenderGraphLightTransportEditor* editorOrNull =
        properties->findChild<RenderGraphLightTransportEditor*>(QStringLiteral("renderGraphLightTransportEditor"));
    REQUIRE(editorOrNull != nullptr);
    RenderGraphDocument& document = workspace.GetDocument();
    ChooseInCombo(*editorOrNull, QStringLiteral("renderGraphWaveMode"), DIFFRACTED);
    CHECK(document.GetRevision() == 0);
    QLabel* messageOrNull = editorOrNull->findChild<QLabel*>(QStringLiteral("renderGraphLightTransportMessage"));
    REQUIRE(messageOrNull != nullptr);
    CHECK(messageOrNull->text().contains(QStringLiteral("Choose an RGB configuration")) == true);
    ChooseInCombo(*editorOrNull, QStringLiteral("renderGraphRgbMode"), GEOMETRIC);
    CHECK(ReadTransport(document) == RenderGraphLightTransport{ .Rgb = GEOMETRIC, .Wave = DIFFRACTED });
    CHECK(document.GetRevision() == 1);
    // None clears both modes.
    ChooseInCombo(*editorOrNull, QStringLiteral("renderGraphWaveMode"), {});
    CHECK(HasDeclaration(document) == false);
    QComboBox* rgbOrNull = editorOrNull->findChild<QComboBox*>(QStringLiteral("renderGraphRgbMode"));
    REQUIRE(rgbOrNull != nullptr);
    CHECK(rgbOrNull->currentIndex() == 0);
    // Undo refreshes Properties from the document.
    workspace.Undo();
    RenderGraphLightTransportEditor* refreshedOrNull =
        properties->findChild<RenderGraphLightTransportEditor*>(QStringLiteral("renderGraphLightTransportEditor"));
    REQUIRE(refreshedOrNull != nullptr);
    CHECK(refreshedOrNull->GetChoice() == RenderGraphLightTransport{ .Rgb = GEOMETRIC, .Wave = DIFFRACTED });
}

TEST_CASE("Deleting a mapped configuration reports the cleared render modes",
          "[editor][render-graph][light-transport][configuration-delete]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    OpenTransportPackage(workspace, project);
    REQUIRE(workspace.SetLightTransport({ .Rgb = GEOMETRIC, .Wave = DIFFRACTED }) == true);
    REQUIRE(workspace.SelectNode(ROOT, DIFFRACTED, {}) == true);
    REQUIRE(workspace.RemoveSelectedConfiguration() == true);
    CHECK(workspace.GetStatusText().contains(QStringLiteral("cleared the render modes")) == true);
    CHECK(HasDeclaration(workspace.GetDocument()) == false);
    workspace.Undo();
    CHECK(ReadTransport(workspace.GetDocument()) == RenderGraphLightTransport{ .Rgb = GEOMETRIC, .Wave = DIFFRACTED });
}

TEST_CASE("Tree refreshes announce the complete configuration list", "[editor][render-graph][light-transport]")
{
    // The World viewport's Render mode menu rebuilds from GetConfigurations() on DocumentChanged and hides
    // itself when fewer than two remain. A refresh that only re-renders the tree (a selection, or the preview
    // device's profile when a World opens) must not announce its half-built list, or the menu stays hidden.
    QTemporaryDir project;
    RendererWorkspace workspace({});
    OpenTransportPackage(workspace, project);
    REQUIRE(workspace.SetLightTransport({ .Rgb = GEOMETRIC, .Wave = DIFFRACTED }) == true);
    const QStringList expected{DEFAULT, GEOMETRIC, DIFFRACTED};
    REQUIRE(workspace.GetConfigurations() == expected);
    QStringList incomplete;
    int32 announcements = 0;
    QObject::connect(&workspace, &RendererWorkspace::DocumentChanged, &workspace, [&]() {
        ++announcements;
        const QStringList configurations = workspace.GetConfigurations();
        if (configurations != expected)
        {
            incomplete.append(QLatin1Char('[') + configurations.join(QStringLiteral(", ")) + QLatin1Char(']'));
        }
    });
    REQUIRE(workspace.SelectNode(ROOT, DIFFRACTED, {}) == true);
    REQUIRE(workspace.SelectNode(LIBRARY, DEFAULT, {}) == true);
    CHECK(announcements > 0);
    INFO(incomplete.join(QStringLiteral(" ")).toStdString());
    CHECK(incomplete.isEmpty() == true);
    CHECK(workspace.GetConfigurations() == expected);
}

TEST_CASE("Graph properties headers keep their position and chevron side when expanded",
          "[editor][render-graph][graph-properties][usability]")
{
    constexpr int32 PROPERTIES_WIDTH = 460;
    constexpr int32 PROPERTIES_HEIGHT = 760;
    constexpr int32 NARROW_PROPERTIES_WIDTH = 280;

    QTemporaryDir project;
    const QString package = MakeTransportPackage(project);
    WriteGraph(QDir(package).filePath(QStringLiteral("main.lushader.json")),
               R"json({"version":1,"id":"Build","profiles":["metal"],"settings":[
      {"id":"EXPOSURE","label":"Exposure","type":"Float32","minimum":0,"maximum":100,"value":1},
      {"id":"SHADOWS","label":"Shadows","type":"Bool","value":true}],"programs":[],"schemas":[]})json");

    RendererWorkspace workspace({});
    QWidget properties;
    QVBoxLayout* layout = new QVBoxLayout(&properties);
    layout->setContentsMargins(0, 0, 0, 0);
    QScrollArea* inspectorOrNull = qobject_cast<QScrollArea*>(workspace.TakeInspectorPanel(&properties));
    REQUIRE(inspectorOrNull != nullptr);
    layout->addWidget(inspectorOrNull);
    inspectorOrNull->show();
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(ROOT)) == true);
    workspace.SetLivePreview(false);
    REQUIRE(workspace.SelectNode(ROOT, DEFAULT, {}) == true);
    properties.resize(PROPERTIES_WIDTH, PROPERTIES_HEIGHT);
    properties.show();
    properties.activateWindow();
    const auto settle = []() {
        QApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QApplication::processEvents();
    };
    settle();

    QToolButton* settingsOrNull = properties.findChild<QToolButton*>(QStringLiteral("renderGraphToggleSettings"));
    QToolButton* modesOrNull = properties.findChild<QToolButton*>(QStringLiteral("renderGraphToggleRenderModes"));
    QWidget* settingsContentOrNull = properties.findChild<QWidget*>(QStringLiteral("renderGraphSettingsEditor"));
    QWidget* modesContentOrNull = properties.findChild<QWidget*>(QStringLiteral("renderGraphLightTransportEditor"));
    REQUIRE(settingsOrNull != nullptr);
    REQUIRE(modesOrNull != nullptr);
    REQUIRE(settingsContentOrNull != nullptr);
    REQUIRE(modesContentOrNull != nullptr);
    QWidget* panel = inspectorOrNull->widget();
    REQUIRE(panel != nullptr);
    settingsOrNull->setChecked(false);
    modesOrNull->setChecked(false);
    settle();

    // The chevron is the first ink drawn from the left. Everything further right up to the title area is separated
    // from a full header's centre, so compare the rendered columns on either side.
    const auto checkChevron = [](QToolButton& inoutHeader, bool isExpanded) {
        CHECK(inoutHeader.arrowType() == (isExpanded == true ? Qt::DownArrow : Qt::RightArrow));
    };

    struct SectionCase final
    {
        QToolButton* Header;
        QWidget* Content;
    };
    for (const SectionCase entry : {SectionCase{ .Header = settingsOrNull, .Content = settingsContentOrNull },
                                    SectionCase{ .Header = modesOrNull, .Content = modesContentOrNull }})
    {
        QToolButton& header = *entry.Header;
        INFO(header.text().toStdString());
        settle();
        const QRect collapsed(header.mapTo(panel, QPoint()), header.size());
        const QMargins margins = panel->layout()->contentsMargins();
        CHECK(collapsed.x() == margins.left());
        CHECK(collapsed.width() == panel->width() - margins.left() - margins.right());
        checkChevron(header, false);

        // Render the chevron region and the corresponding region at the far right before and after expanding.
        const QImage before = RenderWidgetAtLogicalSize(header);
        const QColor background = before.pixelColor(before.width() - 2, before.height() / 2);
        const auto countInk = [&](const QImage& image, const QRect& region) {
            int32 count = 0;
            for (int32 y = 0; y < image.height(); ++y)
            {
                for (int32 x = std::max(0, region.x()); x < std::min(image.width(), region.x() + region.width()); ++x)
                {
                    if (image.pixelColor(x, y) != background)
                    {
                        ++count;
                    }
                }
            }
            return count;
        };
        const int32 chevronWidth = design::SPACING_LARGE + design::SPACING_EXTRA_SMALL;
        const int32 titleEnd = chevronWidth + design::SPACING_EXTRA_SMALL +
                               header.fontMetrics().horizontalAdvance(header.text()) + design::SPACING_SMALL;
        CHECK(countInk(before, QRect(0, 0, chevronWidth, before.height())) > 0);
        CHECK(countInk(before, QRect(titleEnd, 0, before.width() - titleEnd, before.height())) == 0);

        header.setFocus(Qt::TabFocusReason);
        QTest::keyClick(&header, Qt::Key_Space);
        settle();
        CHECK(header.isChecked() == true);
        CHECK(entry.Content->isVisible() == true);
        const QRect expanded(header.mapTo(panel, QPoint()), header.size());
        CHECK(expanded == collapsed);
        checkChevron(header, true);
        header.clearFocus();
        settle();

        const QImage after = RenderWidgetAtLogicalSize(header);
        CHECK(countInk(after, QRect(0, 0, chevronWidth, after.height())) > 0);
        CHECK(countInk(after, QRect(titleEnd, 0, after.width() - titleEnd, after.height())) == 0);
        const QRect chevronArea(0, 0, chevronWidth, before.height());
        CHECK(before.copy(chevronArea) != after.copy(chevronArea));
        const QRect titleArea(chevronWidth, 0, before.width() - chevronWidth, before.height());
        // The title begins at the same place whether the chevron points right or down.
        const auto findFirstInk = [&](const QImage& image) {
            for (int32 x = titleArea.left(); x < image.width(); ++x)
            {
                for (int32 y = 0; y < image.height(); ++y)
                {
                    if (image.pixelColor(x, y) != background)
                    {
                        return x;
                    }
                }
            }
            return -1;
        };
        CHECK(findFirstInk(before) == findFirstInk(after));

        properties.activateWindow();
        header.setFocus(Qt::TabFocusReason);
        settle();
        REQUIRE(header.hasFocus() == true);
        const QImage focused = RenderWidgetAtLogicalSize(header);
        CHECK(focused != after);
        CHECK(QRect(header.mapTo(panel, QPoint()), header.size()) == collapsed);
        const QRect focusedChevron(0, 0, chevronWidth, header.height() - design::SPACING_EXTRA_SMALL);
        CHECK(focused.copy(focusedChevron) == after.copy(focusedChevron));
    }

    // Both sections are expanded now and share one form grid.
    QComboBox* rgbOrNull = properties.findChild<QComboBox*>(QStringLiteral("renderGraphRgbMode"));
    QComboBox* waveOrNull = properties.findChild<QComboBox*>(QStringLiteral("renderGraphWaveMode"));
    QWidget* exposureOrNull = properties.findChild<QWidget*>(QStringLiteral("renderGraphSetting_EXPOSURE"));
    QLabel* helpOrNull = properties.findChild<QLabel*>(QStringLiteral("renderGraphLightTransportMessage"));
    QLabel* summaryOrNull = properties.findChild<QLabel*>(QStringLiteral("renderGraphSummary"));
    QWidget* separatorOrNull = properties.findChild<QWidget*>(QStringLiteral("renderGraphSummarySeparator"));
    REQUIRE(rgbOrNull != nullptr);
    REQUIRE(waveOrNull != nullptr);
    REQUIRE(exposureOrNull != nullptr);
    REQUIRE(helpOrNull != nullptr);
    REQUIRE(summaryOrNull != nullptr);
    REQUIRE(separatorOrNull != nullptr);
    const auto getX = [panel](const QWidget& widget) { return widget.mapTo(panel, QPoint()).x(); };
    const auto getY = [panel](const QWidget& widget) { return widget.mapTo(panel, QPoint()).y(); };
    CHECK(getX(*rgbOrNull) == getX(*waveOrNull));
    CHECK(getX(*rgbOrNull) == getX(*exposureOrNull));
    CHECK(rgbOrNull->width() == waveOrNull->width());
    CHECK(getX(*helpOrNull) == getX(*rgbOrNull));
    CHECK(getY(*helpOrNull) >= getY(*waveOrNull) + waveOrNull->height());
    CHECK(separatorOrNull->isVisible() == true);
    CHECK(getY(*separatorOrNull) >= getY(*modesContentOrNull) + modesContentOrNull->height());
    CHECK(getY(*summaryOrNull) >= getY(*separatorOrNull) + separatorOrNull->height());

    properties.resize(NARROW_PROPERTIES_WIDTH, PROPERTIES_HEIGHT);
    settle();
    INFO("panel " << panel->width() << ", viewport " << inspectorOrNull->viewport()->width() << ", minimum "
                  << panel->minimumSizeHint().width() << "/" << panel->minimumWidth() << ", vertical scrollbar "
                  << inspectorOrNull->verticalScrollBar()->isVisible());
    CHECK(inspectorOrNull->horizontalScrollBar()->maximum() == 0);
    CHECK(settingsOrNull->width() == modesOrNull->width());
    CHECK(getX(*settingsOrNull) == panel->layout()->contentsMargins().left());

    // Clicking the far end of the full-width header collapses the section as well.
    QTest::mouseClick(modesOrNull,
                      Qt::LeftButton,
                      Qt::NoModifier,
                      QPoint(modesOrNull->width() - design::SPACING_SMALL, modesOrNull->height() / 2));
    settle();
    CHECK(modesOrNull->isChecked() == false);
    CHECK(modesContentOrNull->isVisible() == false);
    CHECK(modesOrNull->arrowType() == Qt::RightArrow);
}
