#include "internal/renderer_workspace.h"

#include "internal/render_graph_scene_domains.h"
#include "internal/render_graph_scene_domains_editor.h"
#include "internal/render_graph_scene_participation.h"

#include <QAction>
#include <QFormLayout>
#include <QJsonObject>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QTimer>

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
#    include "internal/render_graph_preview.h"
#    include "internal/render_graph_targets.h"
#endif

// Scene domains per role: the Scene node's declaration, edited from Properties, node Details and the canvas menu
// through one document edit, and the Scene participation panel that explains one World object of the drawing graph.
// docs/development/render-graph-scene-shaders.md, "Declare scene domains per role".
namespace ludus::editor
{
using namespace foundation;
namespace format = content::render_graph_format;
namespace renderer = graphics::renderer;
namespace
{
const QString SCENE_KIND = QStringLiteral("Scene");
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
/// Digits of a build identity that tell two builds apart in a message.
constexpr qsizetype SHORT_IDENTITY_LENGTH = 12;
/// Camera motion changes participation every frame; the panel follows it four times per second.
constexpr int64 PARTICIPATION_INTERVAL_MILLISECONDS = 250;
#endif
} // namespace

uint32 RendererWorkspace::findSuggestedSceneIntent() const
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mPreviewOrNull != nullptr && mIsDefaultPreview == false &&
        mPreviewOrNull->GetActiveSource().RootFile == mDocument.GetRootGraph())
    {
        const RenderGraphTargetCatalogue& catalogue = mPreviewOrNull->GetTargetCatalogue();
        RenderGraphOperationSource source;
        if (FindRenderGraphOperationSource(mDocument,
                                           mPreviewOrNull->GetActiveSource().Configuration,
                                           catalogue.SceneNode,
                                           source) == true &&
            source.Path.last().File == mSelectedFile && source.Path.last().Configuration == mSelectedConfiguration &&
            source.Node == mSelectedNode)
        {
            return MakeSceneIntentFromServices(catalogue.SceneServices);
        }
    }
#endif
    return 0;
}

bool RendererWorkspace::applySceneIntent(uint32 intent, RenderGraphSceneDomainsEditor* editOriginOrNull)
{
    const QJsonObject node = selectedNode();
    QString error;
    RenderGraphDocumentStatus status = RenderGraphDocumentStatus::NotFound;
    if (node.value(QStringLiteral("kind")).toString() != SCENE_KIND)
    {
        error = QStringLiteral("Select the graph's Scene node to edit its domains.");
    }
    else if (WithRenderGraphSceneIntent(node, intent) == node)
    {
        return true;
    }
    else
    {
        status = mDocument.ReplaceNode(mSelectedFile,
                                       mSelectedConfiguration,
                                       WithRenderGraphSceneIntent(node, intent),
                                       &error);
    }
    if (status != RenderGraphDocumentStatus::Ok)
    {
        if (error.isEmpty() == true)
        {
            error = QStringLiteral("The Scene's domains could not be changed. Resolve the external source conflict or "
                                   "the reported source error first. The draft was preserved.");
        }
        mStatus->setText(error);
        if (editOriginOrNull != nullptr)
        {
            editOriginOrNull->ShowProblem(error);
        }
        Q_EMIT NodeOperationFailed(error);
        return false;
    }
    // Properties keeps its own controls; an edit from Details or the canvas refreshes the Properties copy.
    documentEdited(status,
                   editOriginOrNull == nullptr || mInspector->isAncestorOf(editOriginOrNull) == false,
                   editOriginOrNull);
    mStatus->setText(intent == 0 ? QStringLiteral("Cleared the Scene's domains. Undo restores them; Save publishes.")
                                 : QStringLiteral("Changed the Scene's domains. The next build checks them. Undo "
                                                  "restores the previous ones; Save publishes."));
    return true;
}

void RendererWorkspace::populateSceneDomains(const QJsonObject& node, QFormLayout& outFields, QWidget& inoutParent)
{
    uint32 intent = 0;
    QString problem;
    static_cast<void>(ReadRenderGraphSceneIntent(node, intent, problem));
    RenderGraphSceneDomainsEditor* editor =
        new RenderGraphSceneDomainsEditor(intent, findSuggestedSceneIntent(), problem, &inoutParent);
    connect(editor, &RenderGraphSceneDomainsEditor::IntentEdited, this, [this, editor](uint32 edited) {
        static_cast<void>(applySceneIntent(edited, editor));
    });
    QLabel* label = new QLabel(QStringLiteral("Scene domains"), &inoutParent);
    label->setToolTip(QStringLiteral("Which objects this Scene supplies to each role. A build checks declared roles."));
    outFields.addRow(label);
    outFields.addRow(editor);
}

void RendererWorkspace::addSceneDomainActions(QMenu& inoutMenu, const QJsonObject& node)
{
    if (node.value(QStringLiteral("kind")).toString() != SCENE_KIND)
    {
        return;
    }
    QMenu* menu = inoutMenu.addMenu(QStringLiteral("Scene Domains"));
    menu->setObjectName(QStringLiteral("renderGraphSceneDomainsMenu"));
    menu->setToolTipsVisible(true);
    const bool canEdit = CanCreateSubgraph();
    QAction* edit = menu->addAction(QStringLiteral("Edit Scene Domains..."));
    edit->setObjectName(QStringLiteral("renderGraphEditSceneDomains"));
    edit->setEnabled(canEdit);
    edit->setToolTip(QStringLiteral("Choose the classes that the Scene supplies to each role."));
    connect(edit, &QAction::triggered, this, [this]() {
        editNodeOnCanvas({}, QString::fromLatin1(RENDER_GRAPH_SCENE_DOMAINS_FIELD));
    });
    const uint32 suggested = findSuggestedSceneIntent();
    QAction* declare = menu->addAction(QStringLiteral("Declare Used Roles"));
    declare->setObjectName(QStringLiteral("renderGraphDeclareSceneDomainsAction"));
    declare->setEnabled(canEdit == true && suggested != 0);
    declare->setToolTip(suggested != 0 ? QStringLiteral("Declare the roles and classes that the drawing graph serves.")
                                       : QStringLiteral("Build and preview this graph first."));
    connect(declare, &QAction::triggered, this, [this, suggested]() {
        static_cast<void>(applySceneIntent(suggested, nullptr));
    });
    QAction* clear = menu->addAction(QStringLiteral("Clear Scene Domains"));
    clear->setObjectName(QStringLiteral("renderGraphClearSceneDomainsAction"));
    clear->setEnabled(canEdit == true && node.contains(QLatin1String(RENDER_GRAPH_SCENE_DOMAINS_FIELD)) == true);
    connect(clear, &QAction::triggered, this, [this]() { static_cast<void>(applySceneIntent(0, nullptr)); });
}

void RendererWorkspace::setupSceneParticipation()
{
    mSceneParticipation->hide();
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    connect(mSceneParticipation, &RenderGraphSceneParticipationView::CameraExampleRequested, this, [this]() {
        const QString id = mPreviewOrNull != nullptr ? mPreviewOrNull->FindCameraExample() : QString();
        if (id.isEmpty() == true)
        {
            mSceneParticipation->ShowProblem(QStringLiteral("No selectable camera receiver. Draw a World with a "
                                                            "static mesh and try again."));
            return;
        }
        ShowObjectParticipation(id, id);
    });
#endif
    connect(mSceneParticipation,
            &RenderGraphSceneParticipationView::PassRequested,
            this,
            [this](const QString& operation) { static_cast<void>(RevealDrawingOperation(operation)); });
    connect(mSceneParticipation,
            &RenderGraphSceneParticipationView::ObjectRequested,
            this,
            &RendererWorkspace::WorldObjectRequested);
    connect(mSceneParticipation, &RenderGraphSceneParticipationView::DomainsRequested, this, [this]() {
        if (revealDrawingScene() == true)
        {
            editNodeOnCanvas({}, QString::fromLatin1(RENDER_GRAPH_SCENE_DOMAINS_FIELD));
        }
    });
    connect(mSceneParticipation,
            &RenderGraphSceneParticipationView::RepairRequested,
            this,
            &RendererWorkspace::repairSceneRole);
}

bool RendererWorkspace::revealDrawingScene()
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    return mPreviewOrNull != nullptr && RevealDrawingOperation(mPreviewOrNull->GetTargetCatalogue().SceneNode) == true;
#else
    return false;
#endif
}

bool RendererWorkspace::RevealDrawingOperation(const QString& operation)
{
    QString problem = QStringLiteral("No project graph draws the World. Open a graph and build it with Live Preview.");
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mPreviewOrNull != nullptr &&
        mPreviewOrNull->GetSceneParticipationReport(renderer::SceneExtraction::Drawing).SceneRevision != 0)
    {
        const RenderGraphPreviewSource& drawing = mPreviewOrNull->GetActiveSource();
        RenderGraphOperationSource source;
        if (mIsDefaultPreview == true)
        {
            problem = QStringLiteral("The engine's default graph draws this World, so there is no project node to "
                                     "open. Create or open a render graph for this World to change it.");
        }
        else if (drawing.RootFile != mDocument.GetRootGraph())
        {
            problem =
                QStringLiteral("The drawing graph is %1. Open that graph to see its nodes.").arg(drawing.RootFile);
        }
        else if (FindRenderGraphOperationSource(mDocument, drawing.Configuration, operation, source) == false ||
                 mCanvas->GetHistory().VisitNodePath(source.Path, source.Node) == false)
        {
            problem = QStringLiteral("%1 is no longer in the draft: a node or Subgraph on its path was renamed or "
                                     "removed after this build. Build the graph again to update the panel.")
                          .arg(operation.isEmpty() == true ? QStringLiteral("The node") : operation);
        }
        else
        {
            Q_EMIT GraphWorkspaceRequested();
            FocusActiveView();
            return true;
        }
    }
#else
    static_cast<void>(operation);
#endif
    mStatus->setText(problem);
    mSceneParticipation->ShowProblem(problem);
    return false;
}

void RendererWorkspace::repairSceneRole(format::SceneRole role, format::SceneClass sceneClass, bool isIncluded)
{
    if (revealDrawingScene() == false)
    {
        return;
    }
    uint32 intent = 0;
    QString problem;
    if (ReadRenderGraphSceneIntent(selectedNode(), intent, problem) == false)
    {
        mSceneParticipation->ShowProblem(problem);
        return;
    }
    if (isIncluded == false)
    {
        // Excluding removes an authored choice, so name it and keep Cancel as the default.
        QMessageBox question(QMessageBox::Question,
                             QStringLiteral("Exclude from Scene Role"),
                             QStringLiteral("Remove %1 from the %2 role of Scene %3?\n\nThe graph will no longer be "
                                            "expected to use %1 objects in this role, for every object of the World.")
                                 .arg(GetSceneClassName(sceneClass), GetSceneRoleName(role), mSelectedNode),
                             QMessageBox::Cancel,
                             this);
        question.setObjectName(QStringLiteral("renderGraphExcludeSceneClass"));
        const QPushButton* exclude = question.addButton(QStringLiteral("Exclude"), QMessageBox::AcceptRole);
        question.setDefaultButton(QMessageBox::Cancel);
        static_cast<void>(question.exec());
        if (question.clickedButton() != exclude)
        {
            return;
        }
    }
    if (applySceneIntent(IncludeSceneClass(intent, role, sceneClass, isIncluded), nullptr) == false)
    {
        mSceneParticipation->ShowProblem(mStatus->text());
    }
}

void RendererWorkspace::ShowObjectParticipation(const QString& objectId, const QString& name)
{
    mParticipationObject = objectId;
    mParticipationName = name.isEmpty() == true ? objectId : name;
    mParticipationIdentity.clear();
    refreshSceneParticipation();
    mSceneParticipation->setFocus(Qt::OtherFocusReason);
    // The rows may have changed the panel's height, so scroll the hosting dock after its layout has run.
    QTimer::singleShot(0, mSceneParticipation, [this]() {
        for (QWidget* ancestor = mSceneParticipation->parentWidget(); ancestor != nullptr;
             ancestor = ancestor->parentWidget())
        {
            if (QScrollArea* scroll = qobject_cast<QScrollArea*>(ancestor); scroll != nullptr)
            {
                scroll->ensureWidgetVisible(mSceneParticipation);
                return;
            }
        }
    });
}

void RendererWorkspace::refreshSceneParticipation()
{
    RenderGraphParticipationSnapshot snapshot;
    snapshot.ObjectId = mParticipationObject;
    snapshot.ObjectName = mParticipationName;
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mPreviewOrNull != nullptr)
    {
        const QByteArray identity =
            mPreviewOrNull->GetParticipationIdentity() + '\n' + mPreviewOrNull->GetActiveSource().Generation + '\n' +
            (mIsDefaultPreview == true ? '1' : '0') + '\n' + mPreviewOrNull->GetDisplayStatus().toUtf8();
        const bool isFirst = mParticipationIdentity.isEmpty();
        if (identity == mParticipationIdentity || (isFirst == false && mParticipationTimer.isValid() == true &&
                                                   mParticipationTimer.elapsed() < PARTICIPATION_INTERVAL_MILLISECONDS))
        {
            return;
        }
        mParticipationIdentity = identity;
        mParticipationTimer.start();
        const renderer::SceneParticipationReport drawing =
            mPreviewOrNull->GetSceneParticipationReport(renderer::SceneExtraction::Drawing);
        const renderer::SceneParticipationReport latest =
            mPreviewOrNull->GetSceneParticipationReport(renderer::SceneExtraction::Latest);
        const RenderGraphPreviewSource& source = mPreviewOrNull->GetActiveSource();
        snapshot.HasGraph = drawing.SceneRevision != 0;
        snapshot.Members = drawing.Members;
        for (usize pass = 0; pass < drawing.PassCount; ++pass)
        {
            if (drawing.Passes[pass].Preparation.InputCount > 0)
            {
                snapshot.HasCameraCandidates = true;
                break;
            }
        }
        snapshot.PendingMembers = drawing.PendingMembers;
        snapshot.HasNewerExtraction = latest.SceneRevision != drawing.SceneRevision;
        snapshot.Plan =
            mIsDefaultPreview == true || source.RootFile.isEmpty() == true
                ? QStringLiteral("Drawing: engine default graph, World revision %1").arg(drawing.SceneRevision)
                : QStringLiteral("Drawing: %1#%2, build %3, World revision %4")
                      .arg(source.RootFile,
                           source.Configuration,
                           QString::fromLatin1(source.Generation.first(
                               qMin(SHORT_IDENTITY_LENGTH, static_cast<qsizetype>(source.Generation.size())))))
                      .arg(drawing.SceneRevision);
        const QString waiting = mPreviewOrNull->GetDisplayStatus();
        if (snapshot.HasGraph == true && waiting.isEmpty() == false)
        {
            snapshot.Replacement = QStringLiteral("Not drawing yet: %1").arg(waiting);
        }
        if (mParticipationObject.isEmpty() == false)
        {
            static_cast<void>(mPreviewOrNull->GetObjectParticipation(renderer::SceneExtraction::Drawing,
                                                                     mParticipationObject,
                                                                     snapshot.Drawing));
            static_cast<void>(mPreviewOrNull->GetObjectParticipation(renderer::SceneExtraction::Latest,
                                                                     mParticipationObject,
                                                                     snapshot.Latest));
        }
    }
#endif
    mSceneParticipation->SetSnapshot(snapshot);
    // With neither a drawing graph nor an object it has nothing to say, so the lists around it keep the space.
    mSceneParticipation->setVisible(snapshot.HasGraph == true || mParticipationObject.isEmpty() == false);
}
} // namespace ludus::editor
