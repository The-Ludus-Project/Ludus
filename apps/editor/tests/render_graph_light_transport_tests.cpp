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
