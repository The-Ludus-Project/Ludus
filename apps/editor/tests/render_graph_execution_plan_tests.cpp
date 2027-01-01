#include "internal/render_graph_comments.h"
#include "internal/render_graph_execution_plan.h"
#include "internal/render_graph_live_build.h"
#include "internal/render_graph_navigation.h"
#include "internal/renderer_workspace.h"
#include "render_graph_plan_policy.h"

#include <catch2/catch_test_macros.hpp>

#include <QAccessible>
#include <QAction>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QGraphicsScene>
#include <QGraphicsSimpleTextItem>
#include <QJsonDocument>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QProcess>
#include <QProcessEnvironment>
#include <QPushButton>
#include <QSignalSpy>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTreeWidget>

using namespace ludus::editor;
using namespace ludus::foundation;
namespace
{
QString GetRoot()
{
    return QStringLiteral("main.lurender.json");
}
QString GetDefault()
{
    return QStringLiteral("Default");
}

QJsonObject OpenWorkspace(RendererWorkspace& inoutWorkspace, const QTemporaryDir& temporary)
{
    const QString root = QDir(temporary.path()).filePath(QStringLiteral("project"));
    QProcess compiler;
    compiler.setWorkingDirectory(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT));
    compiler.start(QStringLiteral(LUDUS_EDITOR_TEST_PYTHON),
                   {QStringLiteral("-c"),
                    QStringLiteral(R"PY(
import sys,json,copy
from pathlib import Path
sys.path.insert(0,'scripts/python')
from ludus_tools import render_graph as graph
root=Path(sys.argv[1]); path=graph.new_workspace(root,output='offscreen')
value=json.loads(path.read_text()); config=value['configurations'][0]
second=copy.deepcopy(next(n for n in config['nodes'] if n['id']=='raster')); second['id']='second'
config['nodes'].append(second)
config['edges'] += [{'from': ('raster.'+edge['to'].split('.')[1] if edge['to'] in ('raster.color','raster.depth') else edge['from']),
                     'to':'second.'+edge['to'].split('.')[1]}
                    for edge in list(config['edges']) if edge['to'].startswith('raster.')]
for edge in config['edges']:
    if edge['to']=='output.texture': edge['from']='second.color'
unused=copy.deepcopy(next(n for n in config['nodes'] if n['id']=='color')); unused['id']='unused'
config['nodes'].append(unused)
dormant=copy.deepcopy(second); dormant['id']='dormant'; config['nodes'].append(dormant)
positions={'scene':(0,0),'color':(300,0),'depth':(300,200),'camera':(600,0),
           'raster':(900,0),'second':(1200,0),'output':(1500,0),'unused':(0,440),'dormant':(900,440)}
config['layout']={'positions':[{'node':n['id'],'x':positions.get(n['id'],(0,200))[0],
                              'y':positions.get(n['id'],(0,200))[1]} for n in config['nodes']]}
path.write_text(json.dumps(value))
print(json.dumps(graph.compile_graph(path)))
)PY"),
                    root});
    REQUIRE(compiler.waitForFinished() == true);
    INFO(compiler.readAllStandardError().constData());
    REQUIRE(compiler.exitCode() == 0);
    const QJsonObject plan = QJsonDocument::fromJson(compiler.readAllStandardOutput()).object();
    REQUIRE(plan.value(QStringLiteral("passes")).toArray().size() == 3);
    inoutWorkspace.SetProject(root, 1);
    REQUIRE(inoutWorkspace.OpenGraph(QDir(root).filePath(GetRoot())) == true);
    inoutWorkspace.SetLivePreview(false);
    inoutWorkspace.resize(1450, 900);
    inoutWorkspace.show();
    QCoreApplication::processEvents();
    inoutWorkspace.SetChromeVisible(false);
    return plan;
}
RenderGraphJobResult MakeResult(RendererWorkspace& inoutWorkspace, const QJsonObject& plan)
{
    RenderGraphJobResult result;
    result.IsSuccessful = true;
    result.Request.ProjectEpoch = 1;
    result.Request.Action = QStringLiteral("dump");
    result.Request.Revision = inoutWorkspace.GetDocument().GetRevision();
    const QComboBox* configurationOrNull =
        inoutWorkspace.findChild<QComboBox*>(QStringLiteral("renderGraphConfiguration"));
    REQUIRE(configurationOrNull != nullptr);
    result.Request.InputIdentity = ComputeRenderGraphBuildIdentity(inoutWorkspace.GetDocument(),
                                                                   configurationOrNull->currentText(),
                                                                   RenderGraphSource::Draft);
    result.Payload.insert(QStringLiteral("plan"), plan);
    return result;
}
void Refresh(RendererWorkspace& inoutWorkspace)
{
    const QComboBox* configurationOrNull =
        inoutWorkspace.findChild<QComboBox*>(QStringLiteral("renderGraphConfiguration"));
    REQUIRE(configurationOrNull != nullptr);
    inoutWorkspace.GetCanvas().GetExecutionPlan().Refresh(configurationOrNull->currentText());
}
QJsonObject MakeFrame(const QString& identity, const QRectF& bounds)
{
    return SetRenderGraphCommentBounds({{QStringLiteral("id"), identity},
                                        {QStringLiteral("title"), identity},
                                        {QStringLiteral("notes"), QStringLiteral("Pipeline stage")},
                                        {QStringLiteral("colour"), QStringLiteral("#547FA3")}},
                                       bounds);
}
RenderGraphViewState SelectTrace(RenderGraphCanvas& inoutCanvas)
{
    RenderGraphViewState state = inoutCanvas.CaptureViewState();
    state.Selection = {QStringLiteral("raster"), QStringLiteral("second")};
    state.Trace = RenderGraphTraceDirection::Upstream;
    state.Zoom = 0.8;
    state.CentreScene = QPointF(700, 200);
    REQUIRE(inoutCanvas.RestoreViewState(state) == true);
    return inoutCanvas.CaptureViewState();
}
void CheckView(const RenderGraphCanvas& canvas, const RenderGraphViewState& expected)
{
    const RenderGraphViewState actual = canvas.CaptureViewState();
    CHECK(actual.Selection == expected.Selection);
    CHECK(actual.Trace == expected.Trace);
    CHECK(actual.Zoom == expected.Zoom);
    CHECK(actual.RevealedFrames == expected.RevealedFrames);
    CHECK(qAbs(actual.CentreScene.x() - expected.CentreScene.x()) < 1);
    CHECK(qAbs(actual.CentreScene.y() - expected.CentreScene.y()) < 1);
}
QGraphicsItem* FindItemOrNull(const RenderGraphCanvas& canvas, const QString& identity)
{
    for (QGraphicsItem* item : canvas.scene()->items())
    {
        if (item->data(0).toString() == identity)
        {
            return item;
        }
    }
    return nullptr;
}
QTreeWidget& GetOperations(RendererWorkspace& inoutWorkspace)
{
    QTreeWidget* treeOrNull = inoutWorkspace.findChild<QTreeWidget*>(QStringLiteral("renderGraphPlanOperations"));
    REQUIRE(treeOrNull != nullptr);
    return *treeOrNull;
}
} // namespace

TEST_CASE("execution overlay uses real compiler activity and exact serial ordinals without changing graph or view",
          "[editor][render-graph][execution-plan]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    const QJsonObject plan = OpenWorkspace(workspace, project);
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    const RenderGraphViewState view = SelectTrace(canvas);
    const QByteArray before = workspace.GetDocument().GetDraft(GetRoot());
    const uint64 revision = workspace.GetDocument().GetRevision();
    const int32 visits = canvas.GetHistory().GetEntryCount();
    workspace.AcceptResult(MakeResult(workspace, plan));
    RenderGraphExecutionPlan& overlay = canvas.GetExecutionPlan();
    CHECK(overlay.GetFreshness() == RenderGraphPlanFreshness::Current);
    CHECK(overlay.GetNodeAnnotation(QStringLiteral("raster")).Orders == QVector<int32>{1});
    CHECK(overlay.GetNodeAnnotation(QStringLiteral("second")).Orders == QVector<int32>{2});
    CHECK(overlay.GetNodeAnnotation(QStringLiteral("output")).Orders == QVector<int32>{3});
    CHECK(overlay.GetNodeAnnotation(QStringLiteral("scene")).Label == QStringLiteral("Active value"));
    CHECK(overlay.GetNodeAnnotation(QStringLiteral("unused")).IsPruned == true);
    CHECK(overlay.GetNodeAnnotation(QStringLiteral("dormant")).IsPruned == true);
    CHECK(GetOperations(workspace).topLevelItemCount() == 3);
    CHECK(overlay.GetNodeAnnotation(QStringLiteral("#outputs")).HasActivity == false);
    QSignalSpy refreshed(&overlay, &RenderGraphExecutionPlan::Changed);
    Refresh(workspace);
    Refresh(workspace);
    CHECK(refreshed.isEmpty() == true);
    QSignalSpy selection(&canvas, &RenderGraphCanvas::NodesSelected);
    const QPointF position = canvas.GetNodePosition(QStringLiteral("raster"));
    QAction* toggleOrNull = canvas.findChild<QAction*>(QStringLiteral("renderGraphExecutionPlanOverlay"));
    REQUIRE(toggleOrNull != nullptr);
    toggleOrNull->trigger();
    REQUIRE(FindItemOrNull(canvas, QStringLiteral("#plan-badge:raster")) != nullptr);
    CHECK(FindItemOrNull(canvas, QStringLiteral("#plan-badge:raster"))->isVisible() == true);
    CHECK(FindItemOrNull(canvas, QStringLiteral("unused"))->opacity() < 1);
    overlay.SetEnabled(false);
    CHECK(FindItemOrNull(canvas, QStringLiteral("#plan-badge:raster"))->isVisible() == false);
    CHECK(selection.isEmpty() == true);
    CheckView(canvas, view);
    CHECK(canvas.GetNodePosition(QStringLiteral("raster")) == position);
    CHECK(canvas.GetHistory().GetEntryCount() == visits);
    CHECK(workspace.GetDocument().GetDraft(GetRoot()) == before);
    CHECK(workspace.GetDocument().GetRevision() == revision);
}

TEST_CASE("execution overlay summarizes collapsed stages and retains saved bounds and tracing through undo",
          "[editor][render-graph][execution-plan]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    const QJsonObject plan = OpenWorkspace(workspace, project);
    REQUIRE(workspace.GetDocument().ReplaceCommentFrames(
                GetRoot(),
                GetDefault(),
                {MakeFrame(QStringLiteral("Rendering"), QRectF(850, -100, 1000, 400)),
                 MakeFrame(QStringLiteral("Unused"), QRectF(-40, 360, 1200, 330))}) == RenderGraphDocumentStatus::Ok);
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    canvas.Rebuild();
    canvas.GetComments().SetCollapsed(QStringLiteral("Rendering"), true);
    canvas.GetComments().SetCollapsed(QStringLiteral("Unused"), true);
    const RenderGraphViewState view = SelectTrace(canvas);
    const QByteArray before = workspace.GetDocument().GetDraft(GetRoot());
    workspace.AcceptResult(MakeResult(workspace, plan));
    canvas.GetExecutionPlan().SetEnabled(true);
    const RenderGraphPlanAnnotation active = canvas.GetExecutionPlan().GetStageAnnotation(
        {QStringLiteral("raster"), QStringLiteral("second"), QStringLiteral("output")});
    CHECK(active.Orders == QVector<int32>{1, 2, 3});
    CHECK(active.Label.contains(QStringLiteral("3 passes")) == true);
    CHECK(
        canvas.GetExecutionPlan().GetStageAnnotation({QStringLiteral("unused"), QStringLiteral("dormant")}).IsPruned ==
        true);
    CHECK(FindItemOrNull(canvas, QStringLiteral("raster"))->isVisible() == false);
    CHECK(FindItemOrNull(canvas, QStringLiteral("#comment:Unused"))->opacity() < 1);
    CHECK(workspace.GetDocument().GetDraft(GetRoot()) == before);
    CheckView(canvas, view);
    canvas.GetComments().SetCollapsed(QStringLiteral("Rendering"), false);
    workspace.Undo();
    CHECK(workspace.GetDocument().GetDraft(GetRoot()) == before);
    CHECK(FindItemOrNull(canvas, QStringLiteral("raster"))->isVisible() == false);
    CHECK(canvas.GetExecutionPlan().GetFreshness() == RenderGraphPlanFreshness::Current);
    CheckView(canvas, view);
    const QString captures = qEnvironmentVariable("LUDUS_EDITOR_GRAPH_PLAN_CAPTURE");
    if (captures.isEmpty() == false)
    {
        REQUIRE(QDir().mkpath(captures) == true);
        canvas.FitGraph();
        QCoreApplication::processEvents();
        REQUIRE(canvas.grab().save(QDir(captures).filePath(QStringLiteral("execution-plan-stages.png"))) == true);
    }
}

TEST_CASE("Plan navigation resolves repeated library instances and restores views with Back and Forward",
          "[editor][render-graph][execution-plan]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    const QJsonObject plan = OpenWorkspace(workspace, project);
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    const RenderGraphViewState root = SelectTrace(canvas);
    const QByteArray before = workspace.GetDocument().GetDraft(GetRoot());
    workspace.AcceptResult(MakeResult(workspace, plan));
    canvas.GetExecutionPlan().SetEnabled(true);
    REQUIRE(canvas.GetExecutionPlan().RevealOperation(1) == true);
    CHECK(canvas.GetFile() == QStringLiteral("rasterize.lurender.json"));
    CHECK(canvas.GetHistory().GetPath().last().Instance == QStringLiteral("raster"));
    CHECK(canvas.GetSelectedNodes() == QStringList{QStringLiteral("draw")});
    CHECK(canvas.GetExecutionPlan().GetNodeAnnotation(QStringLiteral("draw")).Orders == QVector<int32>{1});
    CHECK(canvas.CaptureViewState().Trace == root.Trace);
    REQUIRE(canvas.GetExecutionPlan().RevealOperation(2) == true);
    CHECK(canvas.GetHistory().GetPath().last().Instance == QStringLiteral("second"));
    CHECK(canvas.GetExecutionPlan().GetNodeAnnotation(QStringLiteral("draw")).Orders == QVector<int32>{2});
    REQUIRE(canvas.GetHistory().Back() == true);
    CHECK(canvas.GetHistory().GetPath().last().Instance == QStringLiteral("raster"));
    CHECK(canvas.GetExecutionPlan().GetNodeAnnotation(QStringLiteral("draw")).Orders == QVector<int32>{1});
    REQUIRE(canvas.GetHistory().Back() == true);
    CheckView(canvas, root);
    REQUIRE(canvas.GetHistory().Forward() == true);
    CHECK(canvas.GetHistory().GetPath().last().Instance == QStringLiteral("raster"));
    CHECK(workspace.GetDocument().GetDraft(GetRoot()) == before);
}

TEST_CASE("Native accessibility activation switches the graph view to the accepted Plan",
          "[editor][render-graph][execution-plan]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    const QJsonObject plan = OpenWorkspace(workspace, project);
    workspace.AcceptResult(MakeResult(workspace, plan));
    workspace.SetChromeVisible(true);
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    QTabWidget* viewsOrNull = workspace.findChild<QTabWidget*>(QStringLiteral("renderGraphViews"));
    QPushButton* planModeOrNull = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphModePlan"));
    QPushButton* canvasModeOrNull = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphModeCanvas"));
    REQUIRE(viewsOrNull != nullptr);
    REQUIRE(planModeOrNull != nullptr);
    REQUIRE(canvasModeOrNull != nullptr);
    REQUIRE(viewsOrNull->currentWidget() == &canvas);

    QAccessibleInterface* modeOrNull = QAccessible::queryAccessibleInterface(planModeOrNull);
    REQUIRE(modeOrNull != nullptr);
    QAccessibleActionInterface* actionsOrNull = modeOrNull->actionInterface();
    REQUIRE(actionsOrNull != nullptr);
    const QString toggle = QAccessibleActionInterface::toggleAction();
    REQUIRE(actionsOrNull->actionNames().contains(toggle) == true);
    actionsOrNull->doAction(toggle);
    CHECK(planModeOrNull->isChecked() == true);
    CHECK(viewsOrNull->currentWidget() == canvas.GetExecutionPlan().GetPage());
    CHECK(canvas.GetExecutionPlan().GetPage()->isVisible() == true);

    canvasModeOrNull->click();
    CHECK(viewsOrNull->currentWidget() == &canvas);
    CHECK(canvasModeOrNull->isChecked() == true);
}

TEST_CASE("Plan page activation reveals a collapsed node through shared canvas history with Properties hidden",
          "[editor][render-graph][execution-plan]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    const QJsonObject plan = OpenWorkspace(workspace, project);
    REQUIRE(workspace.GetDocument().ReplaceCommentFrames(
                GetRoot(),
                GetDefault(),
                {MakeFrame(QStringLiteral("Rendering"), QRectF(850, -100, 1000, 400)),
                 MakeFrame(QStringLiteral("Unused"), QRectF(-40, 360, 1200, 330))}) == RenderGraphDocumentStatus::Ok);
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    canvas.Rebuild();
    canvas.GetComments().SetCollapsed(QStringLiteral("Rendering"), true);
    canvas.GetComments().SetCollapsed(QStringLiteral("Unused"), true);
    canvas.GetComments().RevealNode(QStringLiteral("unused"));
    const RenderGraphViewState before = SelectTrace(canvas);
    workspace.AcceptResult(MakeResult(workspace, plan));
    QTabWidget* viewsOrNull = workspace.findChild<QTabWidget*>(QStringLiteral("renderGraphViews"));
    REQUIRE(viewsOrNull != nullptr);
    viewsOrNull->setCurrentWidget(canvas.GetExecutionPlan().GetPage());
    QTreeWidget& operations = GetOperations(workspace);
    operations.setCurrentItem(operations.topLevelItem(2));
    QPushButton* revealOrNull = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphRevealPlanOperation"));
    REQUIRE(revealOrNull != nullptr);
    REQUIRE(revealOrNull->isEnabled() == true);
    revealOrNull->click();
    CHECK(viewsOrNull->currentWidget() == &canvas);
    CHECK(FindItemOrNull(canvas, QStringLiteral("output"))->isVisible() == true);
    CHECK(canvas.GetSelectedNodes() == QStringList{QStringLiteral("output")});
    CHECK(canvas.CaptureViewState().RevealedFrames ==
          QStringList{QStringLiteral("Unused"), QStringLiteral("Rendering")});
    REQUIRE(canvas.GetHistory().Back() == true);
    CheckView(canvas, before);
    CHECK(FindItemOrNull(canvas, QStringLiteral("output"))->isVisible() == false);
}

TEST_CASE("plan freshness excludes layout and survives failed jobs with unverified and unavailable labels",
          "[editor][render-graph][execution-plan]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    const QJsonObject plan = OpenWorkspace(workspace, project);
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    RenderGraphExecutionPlan& overlay = canvas.GetExecutionPlan();
    CHECK(overlay.GetFreshness() == RenderGraphPlanFreshness::Unavailable);
    const RenderGraphJobResult accepted = MakeResult(workspace, plan);
    workspace.AcceptResult(accepted);
    REQUIRE(workspace.GetDocument().MoveNodes(GetRoot(), GetDefault(), {{QStringLiteral("raster"), 950, 20}}) ==
            RenderGraphDocumentStatus::Ok);
    canvas.Rebuild();
    Refresh(workspace);
    CHECK(overlay.GetFreshness() == RenderGraphPlanFreshness::Current);
    QString error;
    REQUIRE(workspace.GetDocument().RenameNode(GetRoot(),
                                               GetDefault(),
                                               QStringLiteral("unused"),
                                               QStringLiteral("new_unused"),
                                               error) == RenderGraphDocumentStatus::Ok);
    canvas.Rebuild();
    Refresh(workspace);
    CHECK(overlay.GetFreshness() == RenderGraphPlanFreshness::Stale);
    CHECK(overlay.GetNodeAnnotation(QStringLiteral("new_unused")).IsPruned == false);
    CHECK(overlay.GetNodeAnnotation(QStringLiteral("new_unused")).Label.contains(QStringLiteral("stale")) == true);
    CHECK(overlay.GetNodeAnnotation(QStringLiteral("raster")).Orders == QVector<int32>{1});
    RenderGraphJobResult failed = MakeResult(workspace, plan);
    failed.IsSuccessful = false;
    failed.Code = QStringLiteral("InvalidGraph");
    workspace.AcceptResult(failed);
    CHECK(GetOperations(workspace).topLevelItemCount() == 3);
    failed.IsCancelled = true;
    workspace.AcceptResult(failed);
    CHECK(GetOperations(workspace).topLevelItemCount() == 3);
    // The workspace never publishes a plan whose inputs it cannot match to the current sources; the stale plan stays.
    RenderGraphJobResult unverified = accepted;
    unverified.Request.InputIdentity.clear();
    workspace.AcceptResult(unverified);
    CHECK(overlay.GetFreshness() == RenderGraphPlanFreshness::Stale);
    CHECK(overlay.GetNodeAnnotation(QStringLiteral("raster")).Orders == QVector<int32>{1});
    // The overlay itself labels a plan without an input identity as unverified.
    overlay.SetResult(unverified);
    CHECK(overlay.GetFreshness() == RenderGraphPlanFreshness::Unverified);
    CHECK(overlay.GetNodeAnnotation(QStringLiteral("new_unused")).HasActivity == false);
    overlay.Reset();
    CHECK(overlay.GetFreshness() == RenderGraphPlanFreshness::Unavailable);
}

TEST_CASE("missing provenance and malformed plans never replace the last accepted model or navigate changed owners",
          "[editor][render-graph][execution-plan]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    const QJsonObject plan = OpenWorkspace(workspace, project);
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    workspace.AcceptResult(MakeResult(workspace, plan));
    for (const QString& key : {QStringLiteral("activity"), QStringLiteral("source"), QStringLiteral("version")})
    {
        QJsonObject malformed = plan;
        malformed.remove(key);
        workspace.AcceptResult(MakeResult(workspace, malformed));
        CHECK(GetOperations(workspace).topLevelItemCount() == 3);
        CHECK(canvas.GetExecutionPlan().GetNodeAnnotation(QStringLiteral("raster")).Orders == QVector<int32>{1});
    }
    QJsonArray tooMany;
    const QJsonValue operation = plan.value(QStringLiteral("passes")).toArray().first();
    for (int32 index = 0; index <= plan_policy::MAX_PASSES; ++index)
    {
        tooMany.append(operation);
    }
    QJsonObject oversized = plan;
    oversized.insert(QStringLiteral("passes"), tooMany);
    workspace.AcceptResult(MakeResult(workspace, oversized));
    CHECK(GetOperations(workspace).topLevelItemCount() == 3);
    const RenderGraphViewState before = SelectTrace(canvas);
    const int32 visits = canvas.GetHistory().GetEntryCount();
    QString error;
    REQUIRE(workspace.GetDocument().RenameNode(GetRoot(),
                                               GetDefault(),
                                               QStringLiteral("raster"),
                                               QStringLiteral("renamed"),
                                               error) == RenderGraphDocumentStatus::Ok);
    Refresh(workspace);
    CHECK(canvas.GetExecutionPlan().RevealOperation(1) == false);
    CHECK(canvas.GetHistory().GetEntryCount() == visits);
    CheckView(canvas, before);
    CHECK(canvas.GetExecutionPlan().RevealOperation(0) == false);
    CHECK(canvas.GetExecutionPlan().RevealOperation(4) == false);
}

TEST_CASE("direct library views cannot borrow a caller's execution order and package results select one root plan",
          "[editor][render-graph][execution-plan]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    const QJsonObject plan = OpenWorkspace(workspace, project);
    RenderGraphJobResult result = MakeResult(workspace, plan);
    result.Payload = {{QStringLiteral("plans"), QJsonArray{plan}}};
    workspace.AcceptResult(result);
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    REQUIRE(canvas.GetExecutionPlan().RevealOperation(1) == true);
    canvas.ShowConfiguration(GetRoot(), GetDefault());
    canvas.ShowConfiguration(QStringLiteral("rasterize.lurender.json"), QStringLiteral("ColorAndDepth"));
    CHECK(canvas.GetExecutionPlan().GetNodeAnnotation(QStringLiteral("draw")).HasActivity == false);
    CHECK(canvas.GetExecutionPlan().GetNodeAnnotation(QStringLiteral("draw")).Label ==
          QStringLiteral("Plan unavailable"));
    REQUIRE(canvas.GetExecutionPlan().RevealOperation(2) == true);
    CHECK(canvas.GetHistory().GetPath().last().Instance == QStringLiteral("second"));
}

namespace
{
constexpr int32 PLAN_JOB_TIMEOUT_MILLISECONDS = 10000;

QByteArray RunPlanTool(const QStringList& arguments)
{
    QProcess compiler;
    const QString root = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("PYTHONPATH"), QDir(root).filePath(QStringLiteral("scripts/python")));
    environment.insert(QStringLiteral("PYTHONDONTWRITEBYTECODE"), QStringLiteral("1"));
    compiler.setProcessEnvironment(environment);
    compiler.setWorkingDirectory(root);
    compiler.start(QStringLiteral(LUDUS_EDITOR_TEST_PYTHON), arguments);
    REQUIRE(compiler.waitForFinished(PLAN_JOB_TIMEOUT_MILLISECONDS) == true);
    INFO(compiler.readAllStandardError().constData());
    REQUIRE(compiler.exitCode() == 0);
    return compiler.readAllStandardOutput();
}

int32 FindResourceRow(const QListWidget& resources, const QString& qualified)
{
    for (int32 index = 0; index < resources.count(); ++index)
    {
        if (resources.item(index)->text().startsWith(qualified + QStringLiteral(" [")) == true)
        {
            return index;
        }
    }
    FAIL("Missing qualified resource " << qualified.toStdString());
    return -1;
}

void CheckResourceRows(QListWidget& inoutResources, const QListWidget& displayedUses, const QJsonObject& cli)
{
    const QJsonArray operations =
        cli.value(QStringLiteral("plan")).toObject().value(QStringLiteral("passes")).toArray();
    const QJsonArray rows = cli.value(QStringLiteral("resource_uses")).toArray();
    REQUIRE(inoutResources.count() == rows.size());
    for (const QJsonValueConstRef value : rows)
    {
        const QJsonObject row = value.toObject();
        const int32 resource = FindResourceRow(inoutResources, row.value(QStringLiteral("resource")).toString());
        inoutResources.setCurrentRow(resource);
        const QJsonArray uses = row.value(QStringLiteral("uses")).toArray();
        const QJsonArray roots = row.value(QStringLiteral("roots")).toArray();
        CHECK(displayedUses.count() == uses.size() + roots.size());
        if (uses.isEmpty() == true)
        {
            CHECK(inoutResources.item(resource)->text().contains(QStringLiteral("No pass use")) == true);
        }
        for (int32 index = 0; index < uses.size(); ++index)
        {
            const QJsonObject use = uses.at(index).toObject();
            const int32 ordinal = use.value(QStringLiteral("operation")).toInt();
            const QString operation = operations.at(ordinal).toObject().value(QStringLiteral("id")).toString();
            const QString label = displayedUses.item(index)->text();
            CHECK(label.contains(QStringLiteral("#%1 ").arg(ordinal + 1)) == true);
            CHECK(label.contains(operation) == true);
            if (use.contains(QStringLiteral("read")) == true)
            {
                CHECK(label.contains(QStringLiteral("Reads @%1").arg(use.value(QStringLiteral("read")).toInt())) ==
                      true);
            }
            if (use.contains(QStringLiteral("write")) == true)
            {
                CHECK(label.contains(QStringLiteral("Writes @%1").arg(use.value(QStringLiteral("write")).toInt())) ==
                      true);
            }
        }
        for (int32 index = 0; index < roots.size(); ++index)
        {
            const QJsonObject root = roots.at(index).toObject();
            const QString label = displayedUses.item(static_cast<int32>(uses.size()) + index)->text();
            CHECK(label.contains(root.value(QStringLiteral("id")).toString()) == true);
            CHECK(label.contains(root.value(QStringLiteral("kind")).toString() + QStringLiteral(" root reads")) ==
                  true);
            CHECK(label.contains(QStringLiteral("@%1").arg(root.value(QStringLiteral("version")).toInt())) == true);
        }
    }
}
} // namespace

TEST_CASE("Plan follows CLI declared resource uses by keyboard through exact repeated instances",
          "[editor][render-graph][execution-plan]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString package = QDir(project.path()).filePath(QStringLiteral("graph"));
    static_cast<void>(RunPlanTool({QStringLiteral("tests/fixtures/render_graph_plan_uses.py"), package}));
    const QString root = QDir(package).filePath(GetRoot());
    const QJsonObject cli = QJsonDocument::fromJson(RunPlanTool({QStringLiteral("-m"),
                                                                 QStringLiteral("ludus_tools"),
                                                                 QStringLiteral("--json"),
                                                                 QStringLiteral("render-graph"),
                                                                 QStringLiteral("dump"),
                                                                 root,
                                                                 QStringLiteral("--resource-uses")}))
                                .object();
    REQUIRE(cli.value(QStringLiteral("resource_uses")).isArray() == true);
    RendererWorkspace workspace(
        {QStringLiteral(LUDUS_EDITOR_TEST_PYTHON), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(root) == true);
    workspace.SetLivePreview(false);
    workspace.resize(1450, 900);
    workspace.show();
    workspace.SetChromeVisible(false);
    QCoreApplication::processEvents();
    QSignalSpy finished(&workspace, &RendererWorkspace::JobFinished);
    REQUIRE(workspace.Validate() == true);
    REQUIRE(finished.wait(PLAN_JOB_TIMEOUT_MILLISECONDS) == true);
    INFO(workspace.GetLastResult().Message.toStdString());
    REQUIRE(workspace.GetLastResult().IsSuccessful == true);
    CHECK(workspace.GetLastResult().Payload == cli);
    const uint64 revision = workspace.GetLastResult().Request.Revision;

    QListWidget* resourcesOrNull = workspace.findChild<QListWidget*>(QStringLiteral("renderGraphPlanResources"));
    QListWidget* usesOrNull = workspace.findChild<QListWidget*>(QStringLiteral("renderGraphPlanResourceUses"));
    QListWidget* linksOrNull = workspace.findChild<QListWidget*>(QStringLiteral("renderGraphPlanOperationUses"));
    QTabWidget* viewsOrNull = workspace.findChild<QTabWidget*>(QStringLiteral("renderGraphViews"));
    QTabWidget* planViewsOrNull = workspace.findChild<QTabWidget*>(QStringLiteral("renderGraphPlanViews"));
    const QLabel* stateOrNull = workspace.findChild<QLabel*>(QStringLiteral("renderGraphPlanPageState"));
    const QLabel* selectionOrNull = workspace.findChild<QLabel*>(QStringLiteral("renderGraphPlanResourceSelection"));
    const QPushButton* revealOrNull = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphRevealResourceUse"));
    REQUIRE(resourcesOrNull != nullptr);
    REQUIRE(usesOrNull != nullptr);
    REQUIRE(linksOrNull != nullptr);
    REQUIRE(viewsOrNull != nullptr);
    REQUIRE(planViewsOrNull != nullptr);
    REQUIRE(stateOrNull != nullptr);
    REQUIRE(selectionOrNull != nullptr);
    REQUIRE(revealOrNull != nullptr);
    CHECK(stateOrNull->text().contains(
              QStringLiteral("Accepted configuration Default · draft revision %1").arg(revision)) == true);
    CheckResourceRows(*resourcesOrNull, *usesOrNull, cli);

    RenderGraphCanvas& canvas = workspace.GetCanvas();
    QWidget* planPage = canvas.GetExecutionPlan().GetPage();
    viewsOrNull->setCurrentWidget(planPage);
    const int32 resourcesPageIndex = 1;
    planViewsOrNull->setCurrentIndex(resourcesPageIndex);
    const int32 texture = FindResourceRow(*resourcesOrNull, QStringLiteral("Main/lighting/visibility"));
    const int32 sibling = FindResourceRow(*resourcesOrNull, QStringLiteral("Main/otherLighting/visibility"));
    const int32 buffer = FindResourceRow(*resourcesOrNull, QStringLiteral("Main/lighting/table"));
    CHECK(resourcesOrNull->item(texture)->text().contains(QStringLiteral("First #1, last #17")) == true);
    CHECK(resourcesOrNull->item(texture)->text().contains(QStringLiteral("Pass uses (6), roots (1)")) == true);
    CHECK(resourcesOrNull->item(sibling)->text().contains(QStringLiteral("First #10, last #13")) == true);
    resourcesOrNull->setCurrentRow(buffer);
    CHECK(usesOrNull->item(1)->text().contains(QStringLiteral("Reads @1, Writes @2")) == true);
    const int32 direct = FindResourceRow(*resourcesOrNull, QStringLiteral("Main/direct"));
    resourcesOrNull->setCurrentRow(direct);
    REQUIRE(usesOrNull->count() == 2);
    CHECK(usesOrNull->item(0)->text().contains(QStringLiteral("Export root reads Main/direct@0")) == true);
    usesOrNull->setCurrentRow(1);
    CHECK(selectionOrNull->text().contains(QStringLiteral("Main/output/directInterface")) == true);
    CHECK(selectionOrNull->text().contains(QStringLiteral("no authored operation to reveal")) == true);
    CHECK(revealOrNull->isEnabled() == false);
    resourcesOrNull->setCurrentRow(texture);
    resourcesOrNull->setFocus();
    QTest::keyClick(resourcesOrNull, Qt::Key_Return);
    REQUIRE(usesOrNull->currentRow() == 0);
    // The Cocoa test window can be inactive while preserving its next focus target.
    CHECK(workspace.focusWidget() == usesOrNull);
    CHECK(selectionOrNull->text().contains(
              QStringLiteral("Writes @1 Main/lighting/visibility · #1 Raster Main/lighting/raster")) == true);
    const RenderGraphViewState before = canvas.CaptureViewState();
    REQUIRE(revealOrNull->isEnabled() == true);
    QTest::keyClick(usesOrNull, Qt::Key_Return);
    REQUIRE(viewsOrNull->currentWidget() == &canvas);
    CHECK(canvas.GetHistory().GetPath().last().Instance == QStringLiteral("lighting"));
    CHECK(canvas.GetSelectedNodes() == QStringList{QStringLiteral("raster")});
    REQUIRE(canvas.GetHistory().Back() == true);
    CheckView(canvas, before);
    viewsOrNull->setCurrentWidget(planPage);
    CHECK(usesOrNull->currentRow() == 0);

    // The two identically named consumers can be chosen with the canvas and Properties hidden.
    const int32 firstConsumerIndex = 4;
    const int32 lastConsumerIndex = 5;
    usesOrNull->setCurrentRow(firstConsumerIndex);
    QTest::keyClick(usesOrNull, Qt::Key_Down);
    REQUIRE(usesOrNull->currentRow() == lastConsumerIndex);
    QAccessibleInterface* accessibleOrNull = QAccessible::queryAccessibleInterface(usesOrNull);
    REQUIRE(accessibleOrNull != nullptr);
    CHECK(accessibleOrNull->role() == QAccessible::List);
    QAccessibleTableInterface* tableOrNull = accessibleOrNull->tableInterface();
    REQUIRE(tableOrNull != nullptr);
    const QList<QAccessibleInterface*> selected = tableOrNull->selectedCells();
    REQUIRE(selected.size() == 1);
    CHECK(selected.first()->text(QAccessible::Name).contains(QStringLiteral("Main/readerB/sample")) == true);
    QTest::keyClick(usesOrNull, Qt::Key_Return);
    REQUIRE(viewsOrNull->currentWidget() == &canvas);
    CHECK(canvas.GetHistory().GetPath().last().Instance == QStringLiteral("readerB"));
    CHECK(canvas.GetSelectedNodes() == QStringList{QStringLiteral("sample")});
    REQUIRE(canvas.GetHistory().Back() == true);

    // Start at the Export operation, follow its root to the exact version and
    // return to the operation's declared resource links after another pane.
    viewsOrNull->setCurrentWidget(planPage);
    QTreeWidget& operations = GetOperations(workspace);
    planViewsOrNull->setCurrentIndex(0);
    const int32 visibilityExportIndex = 4;
    operations.setCurrentItem(operations.topLevelItem(visibilityExportIndex));
    REQUIRE(linksOrNull->count() == 1);
    CHECK(linksOrNull->item(0)->text() == QStringLiteral("Export root reads Main/lighting/visibility@1"));
    linksOrNull->setCurrentRow(0);
    QTest::keyClick(linksOrNull, Qt::Key_Return);
    REQUIRE(planViewsOrNull->currentIndex() == resourcesPageIndex);
    CHECK(resourcesOrNull->currentRow() == texture);
    CHECK(usesOrNull->currentRow() == usesOrNull->count() - 1);
    QPushButton* writerOrNull = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphResourceWriter"));
    REQUIRE(writerOrNull != nullptr);
    REQUIRE(writerOrNull->isEnabled() == true);
    writerOrNull->setFocus();
    QTest::keyClick(writerOrNull, Qt::Key_Space);
    CHECK(usesOrNull->currentRow() == 0);
    const int32 readerBIndex = 16;
    planViewsOrNull->setCurrentIndex(0);
    CHECK(operations.currentItem() == operations.topLevelItem(visibilityExportIndex));
    CHECK(linksOrNull->currentRow() == 0);
    operations.setCurrentItem(operations.topLevelItem(readerBIndex));
    REQUIRE(linksOrNull->count() == 2);
    CHECK(linksOrNull->item(0)->text().contains(QStringLiteral("Reads @1 Main/lighting/visibility")) == true);
    CHECK(linksOrNull->item(1)->text().contains(QStringLiteral("Writes @1 Main/readerBColor")) == true);

    planViewsOrNull->setCurrentIndex(resourcesPageIndex);
    usesOrNull->setCurrentRow(lastConsumerIndex);
    viewsOrNull->setCurrentWidget(&canvas);
    RenderGraphDocument& document = workspace.GetDocument();
    QString error;
    REQUIRE(document.RenameNode(GetRoot(),
                                GetDefault(),
                                QStringLiteral("readerB"),
                                QStringLiteral("changedReader"),
                                error) == RenderGraphDocumentStatus::Ok);
    REQUIRE(document.Disconnect(GetRoot(),
                                GetDefault(),
                                QStringLiteral("lighting.visibility"),
                                QStringLiteral("changedReader.color")) == RenderGraphDocumentStatus::Ok);
    REQUIRE(workspace.Validate() == true);
    REQUIRE(finished.wait(PLAN_JOB_TIMEOUT_MILLISECONDS) == true);
    REQUIRE(workspace.GetLastResult().IsSuccessful == false);
    viewsOrNull->setCurrentWidget(planPage);
    CHECK(usesOrNull->currentRow() == lastConsumerIndex);
    CHECK(stateOrNull->text().contains(QStringLiteral("Stale plan · latest job failed")) == true);
    CHECK(stateOrNull->text().contains(QStringLiteral("draft revision %1").arg(revision)) == true);
    CHECK(selectionOrNull->text().contains(QStringLiteral("Canvas target unavailable")) == true);
    const QList<QAccessibleInterface*> retained = tableOrNull->selectedCells();
    REQUIRE(retained.size() == 1);
    CHECK(retained.first()->text(QAccessible::Description).contains(QStringLiteral("Stale plan")) == true);
    CHECK(retained.first()->text(QAccessible::Description).contains(QStringLiteral("Canvas target unavailable")) ==
          true);
    CHECK(revealOrNull->isEnabled() == false);
    REQUIRE(workspace.Validate() == true);
    workspace.CancelJob();
    if (workspace.GetLastResult().IsCancelled == false)
    {
        REQUIRE(finished.wait(PLAN_JOB_TIMEOUT_MILLISECONDS) == true);
    }
    CHECK(workspace.GetLastResult().IsCancelled == true);
    CHECK(stateOrNull->text().contains(QStringLiteral("Stale plan · latest job cancelled")) == true);
    CHECK(usesOrNull->currentRow() == lastConsumerIndex);
    CheckResourceRows(*resourcesOrNull, *usesOrNull, cli);
}

TEST_CASE("Plan operations remain available when the optional resource report is absent or malformed",
          "[editor][render-graph][execution-plan]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    const QJsonObject plan = OpenWorkspace(workspace, project);
    const QLabel* summaryOrNull = workspace.findChild<QLabel*>(QStringLiteral("renderGraphPlanResourceSummary"));
    REQUIRE(summaryOrNull != nullptr);
    RenderGraphJobResult result = MakeResult(workspace, plan);
    workspace.AcceptResult(result);
    CHECK(GetOperations(workspace).topLevelItemCount() == 3);
    CHECK(summaryOrNull->text().contains(QStringLiteral("no supported resource-use report")) == true);
    result.Payload.insert(QStringLiteral("resource_uses"), QJsonArray{QJsonObject{}});
    workspace.AcceptResult(result);
    CHECK(GetOperations(workspace).topLevelItemCount() == 3);
    CHECK(summaryOrNull->text().contains(QStringLiteral("no supported resource-use report")) == true);
    result.Payload.remove(QStringLiteral("resource_uses"));
    result.Payload.insert(QStringLiteral("resource_uses_omitted"), true);
    workspace.AcceptResult(result);
    CHECK(GetOperations(workspace).topLevelItemCount() == 3);
    CHECK(summaryOrNull->text().contains(QStringLiteral("Editor response budget")) == true);
}

namespace
{
QRect GetWidgetBounds(const QWidget& widget, const QWidget& ancestor)
{
    return {widget.mapTo(&ancestor, QPoint(0, 0)), widget.size()};
}
} // namespace

TEST_CASE("Plan view shows a compact status when a plan becomes stale or a later validation fails",
          "[editor][render-graph][execution-plan][layout]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    const QJsonObject plan = OpenWorkspace(workspace, project);
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    RenderGraphExecutionPlan& overlay = canvas.GetExecutionPlan();
    QWidget* page = overlay.GetPage();
    QTabWidget* viewsOrNull = workspace.findChild<QTabWidget*>(QStringLiteral("renderGraphViews"));
    QTreeWidget* outlineOrNull = workspace.findChild<QTreeWidget*>(QStringLiteral("renderGraphTree"));
    QLabel* statusOrNull = workspace.findChild<QLabel*>(QStringLiteral("renderGraphPlanPageState"));
    REQUIRE(viewsOrNull != nullptr);
    REQUIRE(outlineOrNull != nullptr);
    REQUIRE(statusOrNull != nullptr);
    viewsOrNull->setCurrentWidget(page);
    QCoreApplication::processEvents();
    CHECK(statusOrNull->isVisible() == false);
    const QRect initialPage = GetWidgetBounds(*page, workspace);
    const QRect initialOutline = GetWidgetBounds(*outlineOrNull, workspace);

    const RenderGraphJobResult accepted = MakeResult(workspace, plan);
    workspace.AcceptResult(accepted);
    QCoreApplication::processEvents();
    REQUIRE(overlay.GetFreshness() == RenderGraphPlanFreshness::Current);
    CHECK(statusOrNull->isVisible() == true);
    CHECK(statusOrNull->text().startsWith(QStringLiteral("Current plan")) == true);
    CHECK(statusOrNull->text().contains(
              QStringLiteral("Accepted configuration Default · draft revision %1").arg(accepted.Request.Revision)) ==
          true);

    SECTION("A later validation fails")
    {
        RenderGraphJobResult failed = MakeResult(workspace, plan);
        failed.IsSuccessful = false;
        failed.Code = QStringLiteral("InvalidGraph");
        workspace.AcceptResult(failed);
        QCoreApplication::processEvents();
        CHECK(overlay.GetFreshness() == RenderGraphPlanFreshness::Current);
        CHECK(statusOrNull->isVisible() == true);
        CHECK(statusOrNull->text().contains(QStringLiteral("latest job failed")) == true);
        CHECK(statusOrNull->toolTip().contains(QStringLiteral("latest job failed")) == true);

        workspace.AcceptResult(MakeResult(workspace, plan));
        CHECK(statusOrNull->text().contains(QStringLiteral("latest job failed")) == false);
        failed.IsCancelled = true;
        workspace.AcceptResult(failed);
        CHECK(statusOrNull->isVisible() == true);
        CHECK(statusOrNull->text().contains(QStringLiteral("latest job cancelled")) == true);
    }
    SECTION("Editing the graph makes the plan stale")
    {
        QString error;
        REQUIRE(workspace.GetDocument().RenameNode(GetRoot(),
                                                   GetDefault(),
                                                   QStringLiteral("unused"),
                                                   QStringLiteral("new_unused"),
                                                   error) == RenderGraphDocumentStatus::Ok);
        canvas.Rebuild();
        Refresh(workspace);
        QCoreApplication::processEvents();
        REQUIRE(overlay.GetFreshness() == RenderGraphPlanFreshness::Stale);
        CHECK(statusOrNull->isVisible() == true);
        CHECK(statusOrNull->text().startsWith(QStringLiteral("Stale plan")) == true);
        CHECK(statusOrNull->toolTip().contains(QStringLiteral("Accepted configuration Default")) == true);

        RenderGraphJobResult failed = MakeResult(workspace, plan);
        failed.IsSuccessful = false;
        workspace.AcceptResult(failed);
        CHECK(statusOrNull->isVisible() == true);
        CHECK(statusOrNull->text().startsWith(QStringLiteral("Stale plan · latest job failed")) == true);
    }

    QCoreApplication::processEvents();
    CHECK(GetOperations(workspace).topLevelItemCount() == 3);
    CHECK(statusOrNull->wordWrap() == false);
    const int32 rowHeight = statusOrNull->height();
    CHECK(rowHeight > 0);
    CHECK(rowHeight == statusOrNull->fontMetrics().height());
    CHECK(GetWidgetBounds(*page, workspace) == initialPage);
    CHECK(GetWidgetBounds(*outlineOrNull, workspace) == initialOutline);

    // Narrowing the plan must not make a long status widen the page or wrap onto more lines.
    constexpr int32 NARROW_WORKSPACE_WIDTH = 760;
    constexpr int32 WORKSPACE_HEIGHT = 900;
    workspace.resize(NARROW_WORKSPACE_WIDTH, WORKSPACE_HEIGHT);
    QCoreApplication::processEvents();
    CHECK(statusOrNull->isVisible() == true);
    CHECK(statusOrNull->height() == rowHeight);
    CHECK(page->rect().contains(GetWidgetBounds(*statusOrNull, *page)) == true);

    const QRect narrowPlan = GetWidgetBounds(*viewsOrNull, workspace);
    for (int32 index = 0; index < viewsOrNull->count(); ++index)
    {
        const QString name = viewsOrNull->tabText(index);
        if (name == QStringLiteral("Canvas") || name == QStringLiteral("Scripts") ||
            name == QStringLiteral("Variables"))
        {
            viewsOrNull->setCurrentIndex(index);
            QCoreApplication::processEvents();
            INFO(name.toStdString());
            CHECK(GetWidgetBounds(*viewsOrNull, workspace) == narrowPlan);
        }
    }
    viewsOrNull->setCurrentWidget(page);
    overlay.Reset();
    QCoreApplication::processEvents();
    CHECK(statusOrNull->isVisible() == false);
}

TEST_CASE("Plan view shows the cause and repair when revealing an operation fails",
          "[editor][render-graph][execution-plan][layout]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    const QJsonObject plan = OpenWorkspace(workspace, project);
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    RenderGraphExecutionPlan& overlay = canvas.GetExecutionPlan();
    QWidget* page = overlay.GetPage();
    QTabWidget* viewsOrNull = workspace.findChild<QTabWidget*>(QStringLiteral("renderGraphViews"));
    QLabel* statusOrNull = workspace.findChild<QLabel*>(QStringLiteral("renderGraphPlanPageState"));
    REQUIRE(viewsOrNull != nullptr);
    REQUIRE(statusOrNull != nullptr);
    workspace.AcceptResult(MakeResult(workspace, plan));
    viewsOrNull->setCurrentWidget(page);
    QCoreApplication::processEvents();
    const QRect initialPage = GetWidgetBounds(*page, workspace);

    QString error;
    REQUIRE(workspace.GetDocument().RenameNode(GetRoot(),
                                               GetDefault(),
                                               QStringLiteral("raster"),
                                               QStringLiteral("renamed"),
                                               error) == RenderGraphDocumentStatus::Ok);
    Refresh(workspace);
    REQUIRE(overlay.RevealOperation(1) == false);
    QCoreApplication::processEvents();
    CHECK(statusOrNull->isVisible() == true);
    CHECK(viewsOrNull->currentWidget() == page);
    CHECK(statusOrNull->text().startsWith(
              QStringLiteral("Plan target unavailable. Its source node or exact caller binding changed.")) == true);
    CHECK(statusOrNull->text().contains(QStringLiteral("Validate the current graph to update the plan.")) == true);
    CHECK(statusOrNull->toolTip().contains(QStringLiteral("Plan target unavailable.")) == true);
    CHECK(statusOrNull->toolTip().contains(QStringLiteral("Validate the current graph to update the plan.")) == true);
    CHECK(GetWidgetBounds(*page, workspace) == initialPage);

    REQUIRE(workspace.GetDocument().Undo() == true);
    canvas.Rebuild();
    Refresh(workspace);
    REQUIRE(overlay.RevealOperation(1) == true);
    CHECK(statusOrNull->text().contains(QStringLiteral("Plan target unavailable")) == false);
    CHECK(statusOrNull->toolTip().contains(QStringLiteral("Plan target unavailable")) == false);
}

TEST_CASE("Plan view reports a failure even when no plan has been accepted",
          "[editor][render-graph][execution-plan][layout]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    const QJsonObject plan = OpenWorkspace(workspace, project);
    RenderGraphExecutionPlan& overlay = workspace.GetCanvas().GetExecutionPlan();
    QTabWidget* viewsOrNull = workspace.findChild<QTabWidget*>(QStringLiteral("renderGraphViews"));
    QLabel* statusOrNull = workspace.findChild<QLabel*>(QStringLiteral("renderGraphPlanPageState"));
    REQUIRE(viewsOrNull != nullptr);
    REQUIRE(statusOrNull != nullptr);
    viewsOrNull->setCurrentWidget(overlay.GetPage());
    RenderGraphJobResult failed = MakeResult(workspace, plan);
    failed.IsSuccessful = false;
    overlay.SetResult(failed);
    QCoreApplication::processEvents();
    CHECK(statusOrNull->isVisible() == true);
    CHECK(statusOrNull->text() == QStringLiteral("Plan unavailable · latest job failed."));
    overlay.Reset();
    CHECK(statusOrNull->isVisible() == false);
}
