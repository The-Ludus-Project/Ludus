#include "internal/render_graph_canvas.h"
#include "internal/render_graph_document.h"
#include "internal/render_graph_scene_domains.h"
#include "internal/render_graph_scene_domains_editor.h"
#include "internal/render_graph_scene_participation.h"
#include "internal/renderer_workspace.h"

#include <catch2/catch_test_macros.hpp>

#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QSignalSpy>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTimer>

using namespace ludus::editor;
using namespace ludus::foundation;
namespace format = ludus::content::render_graph_format;
namespace renderer = ludus::graphics::renderer;
namespace
{
const QString ROOT = QStringLiteral("main.lurender.json");
const QString LIBRARY = QStringLiteral("library.lurender.json");
const QString DEFAULT = QStringLiteral("Default");
const QString SCENE = QStringLiteral("scene");
const QString MAIN_PASS = QStringLiteral("Main/color/draw");
const QString SHADOW_PASS = QStringLiteral("Main/shadow/draw");
constexpr uint32 OPAQUE_RECEIVER = format::GetSceneClassBit(format::SceneRole::Receiver, format::SceneClass::Opaque);
constexpr uint32 OPAQUE_BLOCKER = format::GetSceneClassBit(format::SceneRole::Blocker, format::SceneClass::Opaque);

/// Receiver takes opaque and masked objects, Blocker takes none, Surface and Boundary stay undeclared.
uint32 MakeIntent()
{
    const uint32 receiver =
        IncludeSceneClass(IncludeSceneClass(0, format::SceneRole::Receiver, format::SceneClass::Opaque, true),
                          format::SceneRole::Receiver,
                          format::SceneClass::Masked,
                          true);
    return DeclareSceneRole(receiver, format::SceneRole::Blocker, true);
}

void WriteGraph(const QString& path, const QByteArray& source)
{
    const QByteArray canonical = EncodeCanonicalJson(QJsonDocument::fromJson(source).object());
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(canonical) == canonical.size());
}

/// A root graph whose Scene feeds two uses of one library graph.
QString MakeDomainPackage(const QTemporaryDir& project)
{
    const QString package = QDir(project.path()).filePath(QStringLiteral("graphs"));
    REQUIRE(QDir().mkpath(package) == true);
    WriteGraph(QDir(package).filePath(ROOT),
               R"({"version":1,"id":"Main","default":"Default","configurations":[
        {"id":"Default","inputs":[],"outputs":[],"nodes":[{"id":"scene","kind":"Scene"},
            {"id":"color","kind":"Subgraph","asset":"library.lurender.json","configuration":"Default"},
            {"id":"shadow","kind":"Subgraph","asset":"library.lurender.json","configuration":"Default"}],
         "edges":[]}]})");
    WriteGraph(QDir(package).filePath(LIBRARY),
               R"({"version":1,"id":"Library","default":"Default","configurations":[
        {"id":"Default","inputs":[],"outputs":[],"nodes":[{"id":"draw","kind":"Scene"}],"edges":[]}]})");
    return package;
}

void OpenDomainPackage(RendererWorkspace& inoutWorkspace, const QTemporaryDir& project)
{
    const QString package = MakeDomainPackage(project);
    inoutWorkspace.SetProject(project.path(), 1);
    REQUIRE(inoutWorkspace.OpenGraph(QDir(package).filePath(ROOT)) == true);
    inoutWorkspace.SetLivePreview(false);
    inoutWorkspace.resize(1200, 800);
    inoutWorkspace.show();
    QCoreApplication::processEvents();
    REQUIRE(inoutWorkspace.SelectNode(ROOT, DEFAULT, SCENE) == true);
}

QJsonObject GetSceneNode(const RenderGraphDocument& document)
{
    QJsonObject graph;
    REQUIRE(document.GetGraph(ROOT, graph) == true);
    const QJsonArray nodes = graph.value(QStringLiteral("configurations"))
                                 .toArray()
                                 .first()
                                 .toObject()
                                 .value(QStringLiteral("nodes"))
                                 .toArray();
    for (const QJsonValueConstRef node : nodes)
    {
        if (node.toObject().value(QStringLiteral("id")).toString() == SCENE)
        {
            return node.toObject();
        }
    }
    return {};
}

uint32 ReadIntent(const RenderGraphDocument& document)
{
    uint32 intent = 0;
    QString problem;
    REQUIRE(ReadRenderGraphSceneIntent(GetSceneNode(document), intent, problem) == true);
    return intent;
}

/// Open the Scene node's canvas menu and run onMenu while it is open.
template <typename MenuStep>
void WithSceneMenu(RendererWorkspace& inoutWorkspace, MenuStep onMenu)
{
    RenderGraphCanvas& canvas = inoutWorkspace.GetCanvas();
    canvas.resetTransform();
    canvas.centerOn(canvas.GetNodePosition(SCENE));
    bool hasOpened = false;
    QTimer::singleShot(0, &inoutWorkspace, [&inoutWorkspace, &hasOpened, onMenu]() {
        QMenu* menuOrNull = inoutWorkspace.findChild<QMenu*>(QStringLiteral("renderGraphNodeMenu"));
        REQUIRE(menuOrNull != nullptr);
        hasOpened = true;
        menuOrNull->close();
        onMenu(*menuOrNull);
    });
    const QPoint point = canvas.mapFromScene(canvas.GetNodePosition(SCENE) + QPointF(30, 10));
    QContextMenuEvent context(QContextMenuEvent::Mouse, point, canvas.viewport()->mapToGlobal(point));
    QCoreApplication::sendEvent(canvas.viewport(), &context);
    CHECK(hasOpened == true);
}

QAction& GetAction(QMenu& inoutMenu, const char* name)
{
    QAction* actionOrNull = inoutMenu.findChild<QAction*>(QString::fromLatin1(name));
    REQUIRE(actionOrNull != nullptr);
    return *actionOrNull;
}

renderer::SceneParticipationRecord MakeRecord(format::SceneRole role, renderer::SceneParticipation status, uint32 pass)
{
    renderer::SceneParticipationRecord record;
    record.Role = role;
    record.Class = format::SceneClass::Opaque;
    record.Status = status;
    record.Pass = pass;
    return record;
}
} // namespace

TEST_CASE("A Scene node's domains round-trip through the intent word", "[editor][render-graph][scene-domains]")
{
    const QJsonObject bare{{QStringLiteral("id"), SCENE}, {QStringLiteral("kind"), QStringLiteral("Scene")}};
    uint32 intent = 1;
    QString problem = QStringLiteral("stale");
    REQUIRE(ReadRenderGraphSceneIntent(bare, intent, problem) == true);
    CHECK(intent == 0);
    CHECK(problem.isEmpty() == true);

    const QJsonObject declared = WithRenderGraphSceneIntent(bare, MakeIntent());
    const QJsonObject domains = declared.value(QLatin1String(RENDER_GRAPH_SCENE_DOMAINS_FIELD)).toObject();
    CHECK(domains.keys() ==
          QStringList{GetSceneRoleField(format::SceneRole::Blocker), GetSceneRoleField(format::SceneRole::Receiver)});
    CHECK(domains.value(GetSceneRoleField(format::SceneRole::Blocker)).toArray().isEmpty() == true);
    CHECK(domains.value(GetSceneRoleField(format::SceneRole::Receiver)).toArray() ==
          QJsonArray{QStringLiteral("Opaque"), QStringLiteral("Masked")});
    REQUIRE(ReadRenderGraphSceneIntent(declared, intent, problem) == true);
    CHECK(intent == MakeIntent());
    CHECK(WithRenderGraphSceneIntent(declared, 0) == bare);

    // A role that no longer has its declaration keeps none of its classes.
    CHECK(DeclareSceneRole(MakeIntent(), format::SceneRole::Receiver, false) ==
          DeclareSceneRole(0, format::SceneRole::Blocker, true));

    for (const char* invalid : {R"({"receiver":["Opaque","Opaque"]})",
                                R"({"receiver":["Water"]})",
                                R"({"receiver":"Opaque"})",
                                R"({"caster":["Opaque"]})",
                                R"({"boundary":["Field"]})",
                                R"({})"})
    {
        INFO(invalid);
        QJsonObject node = bare;
        node.insert(QLatin1String(RENDER_GRAPH_SCENE_DOMAINS_FIELD), QJsonDocument::fromJson(invalid).object());
        intent = MakeIntent();
        CHECK(ReadRenderGraphSceneIntent(node, intent, problem) == false);
        CHECK(intent == MakeIntent());
        CHECK(problem.isEmpty() == false);
    }
}

TEST_CASE("A declaration suggested from passes leaves unproved and unserved roles undeclared",
          "[editor][render-graph][scene-domains]")
{
    const uint32 raster = ReadRenderGraphSceneService(
        QJsonDocument::fromJson(R"({"receiver":{"classes":["Opaque"],"quality":"Exact"}})").object());
    const uint32 shadow = ReadRenderGraphSceneService(
        QJsonDocument::fromJson(R"({"blocker":{"classes":["Opaque"],"quality":"Approximate"}})").object());
    const uint32 kernel = ReadRenderGraphSceneService(
        QJsonDocument::fromJson(R"({"surface":{"classes":[],"quality":"Unproved"}})").object());
    CHECK(raster == OPAQUE_RECEIVER);
    CHECK(shadow == (OPAQUE_BLOCKER | format::GetSceneApproximateBit(format::SceneRole::Blocker)));
    CHECK(format::IsSceneServiceUnproved(kernel, format::SceneRole::Surface) == true);
    const uint32 suggested = MakeSceneIntentFromServices({raster, shadow, kernel});
    CHECK(suggested ==
          IncludeSceneClass(IncludeSceneClass(0, format::SceneRole::Receiver, format::SceneClass::Opaque, true),
                            format::SceneRole::Blocker,
                            format::SceneClass::Opaque,
                            true));
    CHECK(MakeSceneIntentFromServices({}) == 0);
    // The cook never lists classes for a use it cannot establish; such a record is not trusted.
    CHECK(ReadRenderGraphSceneService(
              QJsonDocument::fromJson(R"({"surface":{"classes":["Opaque"],"quality":"Unproved"}})").object()) == 0);
}

TEST_CASE("An operation ID resolves to its node through nested graphs", "[editor][render-graph][scene-domains]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    OpenDomainPackage(workspace, project);
    RenderGraphOperationSource source;
    REQUIRE(FindRenderGraphOperationSource(workspace.GetDocument(), DEFAULT, SHADOW_PASS, source) == true);
    REQUIRE(source.Path.size() == 2);
    CHECK(source.Path.last().File == LIBRARY);
    CHECK(source.Path.last().Instance == QStringLiteral("shadow"));
    CHECK(source.Node == QStringLiteral("draw"));
    REQUIRE(workspace.GetCanvas().GetHistory().VisitNodePath(source.Path, source.Node) == true);
    CHECK(workspace.GetCanvas().GetSelectedNodes() == QStringList{QStringLiteral("draw")});

    REQUIRE(FindRenderGraphOperationSource(workspace.GetDocument(), DEFAULT, QStringLiteral("Main/scene"), source) ==
            true);
    CHECK(source.Path.size() == 1);
    for (const QString& stale : {QStringLiteral("Main/removed/draw"),
                                 QStringLiteral("Main/scene/draw"),
                                 QStringLiteral("Main/shadow/removed"),
                                 QStringLiteral("Other/scene"),
                                 QStringLiteral("Main"),
                                 QString()})
    {
        INFO(stale.toStdString());
        RenderGraphOperationSource untouched = source;
        CHECK(FindRenderGraphOperationSource(workspace.GetDocument(), DEFAULT, stale, untouched) == false);
        CHECK(untouched.Node == source.Node);
    }
}

TEST_CASE("Canvas Details declares scene domains with Properties hidden, then undoes, saves and reopens",
          "[editor][render-graph][scene-domains]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    OpenDomainPackage(workspace, project);
    QWidget* properties = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(properties != nullptr);
    properties->hide();
    RenderGraphDocument& document = workspace.GetDocument();
    const QByteArray original = document.GetDraft(ROOT);

    WithSceneMenu(workspace, [&workspace, &document](QMenu& inoutMenu) {
        // Nothing draws this graph yet, so there is no declaration to suggest and none to clear.
        CHECK(GetAction(inoutMenu, "renderGraphDeclareSceneDomainsAction").isEnabled() == false);
        CHECK(GetAction(inoutMenu, "renderGraphClearSceneDomainsAction").isEnabled() == false);
        QTimer::singleShot(0, &workspace, [&workspace, &document]() {
            QDialog* dialogOrNull = workspace.findChild<QDialog*>(QStringLiteral("renderGraphNodeEditor"));
            REQUIRE(dialogOrNull != nullptr);
            // Opening the field is not an error.
            QLabel* errorOrNull = dialogOrNull->findChild<QLabel*>(QStringLiteral("renderGraphNodeError"));
            REQUIRE(errorOrNull != nullptr);
            CHECK(errorOrNull->text().isEmpty() == true);
            for (const char* control : {"renderGraphSceneClass_receiver_Opaque",
                                        "renderGraphSceneClass_receiver_Masked",
                                        "renderGraphSceneRole_blocker"})
            {
                QCheckBox* boxOrNull = dialogOrNull->findChild<QCheckBox*>(QString::fromLatin1(control));
                REQUIRE(boxOrNull != nullptr);
                boxOrNull->click();
            }
            CHECK(ReadIntent(document) == MakeIntent());
            dialogOrNull->reject();
        });
        GetAction(inoutMenu, "renderGraphEditSceneDomains").trigger();
    });
    CHECK(properties->isVisible() == false);
    CHECK(ReadIntent(document) == MakeIntent());
    CHECK(document.GetRevision() == 3);

    WithSceneMenu(workspace, [](QMenu& inoutMenu) {
        QAction& clear = GetAction(inoutMenu, "renderGraphClearSceneDomainsAction");
        CHECK(clear.isEnabled() == true);
        clear.trigger();
    });
    CHECK(document.GetDraft(ROOT) == original);
    workspace.Undo();
    CHECK(ReadIntent(document) == MakeIntent());
    workspace.Redo();
    CHECK(ReadIntent(document) == 0);
    workspace.Undo();
    REQUIRE(workspace.Save() == true);
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(document.GetPackageRoot(), ROOT) == RenderGraphDocumentStatus::Ok);
    CHECK(ReadIntent(reopened) == MakeIntent());
}

TEST_CASE("Properties shows and repairs a Scene declaration that the cooker would reject",
          "[editor][render-graph][scene-domains]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    OpenDomainPackage(workspace, project);
    RenderGraphDocument& document = workspace.GetDocument();
    QJsonObject broken = GetSceneNode(document);
    broken.insert(QLatin1String(RENDER_GRAPH_SCENE_DOMAINS_FIELD),
                  QJsonObject{{QStringLiteral("receiver"), QJsonArray{QStringLiteral("Water")}}});
    QString error;
    REQUIRE(document.ReplaceNode(ROOT, DEFAULT, broken, &error) == RenderGraphDocumentStatus::Ok);
    REQUIRE(workspace.SelectNode(ROOT, DEFAULT, QString()) == true);
    REQUIRE(workspace.SelectNode(ROOT, DEFAULT, SCENE) == true);
    QWidget* properties = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(properties != nullptr);
    RenderGraphSceneDomainsEditor* editorOrNull =
        properties->findChild<RenderGraphSceneDomainsEditor*>(QStringLiteral("renderGraphSceneDomainsEditor"));
    REQUIRE(editorOrNull != nullptr);
    QLabel* messageOrNull = editorOrNull->findChild<QLabel*>(QStringLiteral("renderGraphSceneDomainsMessage"));
    REQUIRE(messageOrNull != nullptr);
    CHECK(messageOrNull->text().contains(QStringLiteral("Choose its classes again")) == true);
    QCheckBox* opaqueOrNull =
        editorOrNull->findChild<QCheckBox*>(QStringLiteral("renderGraphSceneClass_receiver_Opaque"));
    REQUIRE(opaqueOrNull != nullptr);
    opaqueOrNull->click();
    CHECK(ReadIntent(document) == IncludeSceneClass(0, format::SceneRole::Receiver, format::SceneClass::Opaque, true));
    workspace.Undo();
    CHECK(GetSceneNode(document) == broken);
}

TEST_CASE("Participation rows combine an object's equal parts and name their passes",
          "[editor][render-graph][scene-domains]")
{
    const QVector<RenderGraphParticipationRow> rows = MakeRenderGraphParticipationRows(
        {MakeRecord(format::SceneRole::Blocker, renderer::SceneParticipation::Covered, 1),
         MakeRecord(format::SceneRole::Receiver, renderer::SceneParticipation::Covered, 0),
         MakeRecord(format::SceneRole::Receiver, renderer::SceneParticipation::Covered, 0)},
        {MAIN_PASS, SHADOW_PASS});
    REQUIRE(rows.size() == 2);
    CHECK(rows[0].Record.Role == format::SceneRole::Receiver);
    CHECK(rows[0].MemberCount == 2);
    CHECK(rows[0].Pass == MAIN_PASS);
    CHECK(rows[1].Pass == SHADOW_PASS);
}

TEST_CASE("The participation panel separates culling, exclusion, approximation and missing support",
          "[editor][render-graph][scene-domains]")
{
    RenderGraphSceneParticipationView view;
    view.resize(500, 400);
    view.show();
    renderer::SceneParticipationRecord culled =
        MakeRecord(format::SceneRole::Receiver, renderer::SceneParticipation::Covered, 0);
    culled.IsOutsideView = true;
    culled.SourceId = 17;
    culled.HasBounds = true;
    culled.BoundsWorld = {{4, 0, 0}, {5, 1, 1}};
    culled.Preparation.InputCount = 9;
    culled.Preparation.Retained = 2;
    renderer::SceneParticipationRecord approximate =
        MakeRecord(format::SceneRole::Blocker, renderer::SceneParticipation::Covered, 1);
    approximate.IsApproximate = true;
    approximate.IsOutsideView = true;
    renderer::SceneParticipationRecord excluded =
        MakeRecord(format::SceneRole::Surface, renderer::SceneParticipation::IntentionallyExcluded, format::ABSENT);
    excluded.IsDeclared = true;
    renderer::SceneParticipationRecord unsupported =
        MakeRecord(format::SceneRole::Boundary, renderer::SceneParticipation::Unsupported, format::ABSENT);
    unsupported.IsDeclared = true;
    RenderGraphParticipationSnapshot snapshot;
    snapshot.HasGraph = true;
    snapshot.Plan = QStringLiteral("Drawing: main#Default, build 12, World revision 7");
    snapshot.Replacement = QStringLiteral("Not drawing yet: the new build failed");
    snapshot.ObjectId = QStringLiteral("house");
    snapshot.ObjectName = QStringLiteral("House");
    snapshot.Members = 4;
    snapshot.HasCameraCandidates = true;
    snapshot.Drawing =
        MakeRenderGraphParticipationRows({culled, approximate, excluded, unsupported}, {MAIN_PASS, SHADOW_PASS});
    view.SetSnapshot(snapshot);

    QTableWidget* rowsOrNull = view.findChild<QTableWidget*>(QStringLiteral("renderGraphParticipationRows"));
    QPushButton* openOrNull = view.findChild<QPushButton*>(QStringLiteral("renderGraphParticipationOpenPass"));
    QPushButton* repairOrNull = view.findChild<QPushButton*>(QStringLiteral("renderGraphParticipationRepair"));
    QLabel* planOrNull = view.findChild<QLabel*>(QStringLiteral("renderGraphParticipationPlan"));
    QLabel* replacementOrNull = view.findChild<QLabel*>(QStringLiteral("renderGraphParticipationReplacement"));
    REQUIRE((rowsOrNull != nullptr && openOrNull != nullptr && repairOrNull != nullptr && planOrNull != nullptr &&
             replacementOrNull != nullptr));
    // The plan that draws stays named while its replacement fails.
    CHECK(planOrNull->text() == snapshot.Plan);
    CHECK(replacementOrNull->isVisible() == true);
    REQUIRE(rowsOrNull->rowCount() == 4);
    CHECK(rowsOrNull->item(0, 1)->text().contains(QStringLiteral("culled")) == true);
    QLabel* detailOrNull = view.findChild<QLabel*>(QStringLiteral("renderGraphParticipationDetail"));
    REQUIRE(detailOrNull != nullptr);
    CHECK(detailOrNull->text().contains(QStringLiteral("Source 17 has World bounds (4, 0, 0) to (5, 1, 1) m")) == true);
    CHECK(detailOrNull->text().contains(QStringLiteral("2 of 9")) == true);
    QPushButton* inspectOrNull = view.findChild<QPushButton*>(QStringLiteral("renderGraphInspectCamera"));
    REQUIRE(inspectOrNull != nullptr);
    REQUIRE(inspectOrNull->isVisible() == true);
    QSignalSpy inspections(&view, &RenderGraphSceneParticipationView::CameraExampleRequested);
    inspectOrNull->click();
    CHECK(inspections.size() == 1);
    CHECK(rowsOrNull->item(1, 1)->text().contains(QStringLiteral("approximate")) == true);
    CHECK(rowsOrNull->item(1, 1)->text().contains(QStringLiteral("culled")) == false);
    CHECK(rowsOrNull->item(2, 1)->text() == QStringLiteral("Intentionally excluded"));
    CHECK(rowsOrNull->item(3, 1)->text() == QStringLiteral("Unsupported"));

    QSignalSpy passes(&view, &RenderGraphSceneParticipationView::PassRequested);
    QSignalSpy repairs(&view, &RenderGraphSceneParticipationView::RepairRequested);
    rowsOrNull->setCurrentCell(1, 0);
    CHECK(repairOrNull->isVisible() == false);
    openOrNull->click();
    REQUIRE(passes.size() == 1);
    CHECK(passes.first().first().toString() == SHADOW_PASS);
    rowsOrNull->setCurrentCell(2, 0);
    CHECK(openOrNull->isEnabled() == false);
    CHECK(repairOrNull->text().startsWith(QStringLiteral("Include Opaque")) == true);
    repairOrNull->click();
    rowsOrNull->setCurrentCell(3, 0);
    CHECK(repairOrNull->text().startsWith(QStringLiteral("Exclude Opaque")) == true);
    repairOrNull->click();
    REQUIRE(repairs.size() == 2);
    CHECK(repairs.first().last().toBool() == true);
    CHECK(repairs.last().last().toBool() == false);
}

TEST_CASE("A field without an edge model is explained and never offered to the Boundary role",
          "[editor][render-graph][scene-domains][bounded-field]")
{
    // The Scene editor refuses the choice, and keeps the same class available as a blocker.
    RenderGraphSceneDomainsEditor editor(0, 0, {}, nullptr);
    const QCheckBox* boundaryOrNull =
        editor.findChild<QCheckBox*>(QStringLiteral("renderGraphSceneClass_boundary_Field"));
    const QCheckBox* blockerOrNull =
        editor.findChild<QCheckBox*>(QStringLiteral("renderGraphSceneClass_blocker_Field"));
    REQUIRE((boundaryOrNull != nullptr && blockerOrNull != nullptr));
    CHECK(boundaryOrNull->isEnabled() == false);
    CHECK(boundaryOrNull->toolTip().contains(QStringLiteral("no edge feature model")) == true);
    CHECK(blockerOrNull->isEnabled() == true);

    renderer::SceneParticipationRecord missing =
        MakeRecord(format::SceneRole::Boundary, renderer::SceneParticipation::Unsupported, format::ABSENT);
    missing.Class = format::SceneClass::Field;
    renderer::SceneParticipationRecord blocker =
        MakeRecord(format::SceneRole::Blocker, renderer::SceneParticipation::Covered, 0);
    blocker.Class = format::SceneClass::Field;
    CHECK(DescribeSceneParticipation(missing, {}).contains(QStringLiteral("still blocks light")) == true);
    CHECK(DescribeSceneParticipation(missing, {}).contains(QStringLiteral("Exclude from diffraction")) == true);
    renderer::SceneParticipationRecord excluded = missing;
    excluded.Status = renderer::SceneParticipation::IntentionallyExcluded;
    excluded.IsDeclared = true;
    CHECK(DescribeSceneParticipation(excluded, {}).contains(QStringLiteral("no diffracting edges")) == true);

    // No change to the Scene's domains can supply the capability, so the panel offers none.
    RenderGraphSceneParticipationView view;
    view.show();
    RenderGraphParticipationSnapshot snapshot;
    snapshot.HasGraph = true;
    snapshot.ObjectId = QStringLiteral("field");
    snapshot.Members = 1;
    snapshot.Drawing = MakeRenderGraphParticipationRows({blocker, excluded}, {MAIN_PASS});
    view.SetSnapshot(snapshot);
    QTableWidget* rowsOrNull = view.findChild<QTableWidget*>(QStringLiteral("renderGraphParticipationRows"));
    const QPushButton* repairOrNull = view.findChild<QPushButton*>(QStringLiteral("renderGraphParticipationRepair"));
    REQUIRE((rowsOrNull != nullptr && repairOrNull != nullptr));
    REQUIRE(rowsOrNull->rowCount() == 2);
    CHECK(rowsOrNull->item(0, 1)->text() == QStringLiteral("Covered"));
    rowsOrNull->setCurrentCell(1, 0);
    CHECK(repairOrNull->isVisible() == false);
}

TEST_CASE("The participation panel is one hint until an object is chosen and then fits a narrow dock",
          "[editor][render-graph][scene-domains][layout]")
{
    constexpr int32 NARROW_DOCK_WIDTH = 240;
    RenderGraphSceneParticipationView view;
    view.resize(NARROW_DOCK_WIDTH, 400);
    view.show();
    for (const QPushButton* button : view.findChildren<QPushButton*>())
    {
        INFO(button->objectName().toStdString());
        CHECK(button->isVisible() == false);
    }
    RenderGraphParticipationSnapshot snapshot;
    snapshot.HasGraph = true;
    snapshot.Plan = QStringLiteral("Drawing: main.lurender.json#Default, build 0123456789ab, World revision 7");
    snapshot.ObjectId = QStringLiteral("house");
    snapshot.HasNewerExtraction = true;
    renderer::SceneParticipationRecord unsupported =
        MakeRecord(format::SceneRole::Receiver, renderer::SceneParticipation::Unsupported, format::ABSENT);
    unsupported.IsDeclared = true;
    unsupported.Class = format::SceneClass::Transparent;
    snapshot.Members = 1;
    snapshot.Drawing = MakeRenderGraphParticipationRows({unsupported}, {});
    view.SetSnapshot(snapshot);
    QCoreApplication::processEvents();
    CHECK(view.minimumSizeHint().width() <= NARROW_DOCK_WIDTH);
}

TEST_CASE("The participation panel tells an empty World from one that is still loading",
          "[editor][render-graph][scene-domains]")
{
    RenderGraphSceneParticipationView view;
    QLabel* objectOrNull = view.findChild<QLabel*>(QStringLiteral("renderGraphParticipationObject"));
    REQUIRE(objectOrNull != nullptr);
    RenderGraphParticipationSnapshot snapshot;
    snapshot.HasGraph = true;
    view.SetSnapshot(snapshot);
    CHECK(objectOrNull->text().contains(QStringLiteral("has no objects.")) == true);
    snapshot.PendingMembers = 2;
    view.SetSnapshot(snapshot);
    CHECK(objectOrNull->text().contains(QStringLiteral("2 are still loading")) == true);
}
