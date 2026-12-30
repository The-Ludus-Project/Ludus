#include "internal/renderer_workspace.h"

#include "internal/world_data_document.h"
#include "internal/world_data_editor.h"
#include "internal/world_data_graph_host.h"
#include "internal/world_data_live_set.h"
#include "internal/world_data_world.h"

#include <ludus/foundation/base/core.h>

#include <QAction>
#include <QHash>
#include <QLabel>
#include <QMap>
#include <QMenu>
#include <QRegularExpression>
#include <QVector>

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
#    include "internal/render_graph_preview.h"
#    include "internal/render_preview.h"
#    include "internal/render_scene.h"
#endif

// World Data on the graph canvas (WD6): the menus and node notes, the context that the World Data window reads, and
// the packed records that the graph preview draws. docs/architecture/render-graph-authoring.md, "World Data inputs".
namespace ludus::editor
{
using namespace foundation;
namespace
{
const QString BUFFER_KIND = QStringLiteral("Buffer");

/// One-based line that opens a struct, or the first line.
[[nodiscard]] int32 FindStructLine(const QByteArray& source, const QString& type)
{
    const QString text = QString::fromUtf8(source);
    const QRegularExpression declaration(QStringLiteral("\\bstruct\\s+%1\\b").arg(QRegularExpression::escape(type)));
    const qsizetype offset = text.indexOf(declaration);
    return offset < 0 ? 1 : static_cast<int32>(text.first(offset).count(QLatin1Char('\n'))) + 1;
}
} // namespace

void RendererWorkspace::SetWorldData(WorldDataDocument& inoutDocument)
{
    LUDUS_REQUIRE(mWorldDataOrNull == nullptr);
    mWorldDataOrNull = &inoutDocument;
    mWorldDataHostOrNull = new WorldDataGraphHost(mDocument, mTooling, this);
    mWorldDataLiveOrNull = new WorldDataLiveSet(inoutDocument, *mWorldDataHostOrNull, this);
    connect(this, &RendererWorkspace::DocumentChanged, this, &RendererWorkspace::refreshWorldDataContext);
    connect(&mCanvas->GetHistory(), &RenderGraphHistory::Changed, this, &RendererWorkspace::refreshWorldDataContext);
    connect(mWorldDataHostOrNull, &WorldDataGraphHost::DocumentEdited, this, [this]() {
        documentEdited(RenderGraphDocumentStatus::Ok);
    });
    connect(mWorldDataHostOrNull,
            &WorldDataGraphHost::EntitiesRequested,
            this,
            &RendererWorkspace::WorldEntitiesRequested);
    connect(mWorldDataHostOrNull,
            &WorldDataGraphHost::RecordTypeRequested,
            this,
            [this](const QString& source, const QString& type) {
                openSourceLine(source, FindStructLine(mDocument.GetDraft(source), type));
            });
    connect(mWorldDataHostOrNull, &WorldDataGraphHost::BuildRequested, this, [this]() {
        if (BuildAndPreview() == false)
        {
            mStatus->setText(QStringLiteral("The graph cannot be built now. Wait for the current job, or fix the "
                                            "problem in the Error List."));
        }
    });
    connect(mWorldDataLiveOrNull, &WorldDataLiveSet::Changed, this, &RendererWorkspace::publishWorldData);
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    connect(mPreviewOrNull, &RenderGraphPreview::WorldDataReady, this, [this]() {
        mHasNewWorldData = true;
        mArePreviewInputsDirty = true;
        mPreviewPump.Wake();
    });
    connect(mPreviewOrNull, &RenderGraphPreview::Changed, this, &RendererWorkspace::refreshWorldDataStates);
    connect(mPreviewOrNull, &RenderGraphPreview::FramePresented, this, &RendererWorkspace::refreshWorldDataStates);
#endif
    refreshWorldDataContext();
}

void RendererWorkspace::SetWorldDataWorld(const WorldDataWorld* worldOrNull,
                                          const QString& key,
                                          const QStringList& selection,
                                          bool isShown)
{
    const QJsonObject draft = worldOrNull != nullptr ? worldOrNull->GetDraft() : QJsonObject();
    if (mWorldDataDraft != draft)
    {
        mWorldDataDraft = draft;
        ++mWorldDataState;
    }
    mIsWorldDataShown = isShown;
    if (mWorldDataHostOrNull != nullptr)
    {
        mWorldDataHostOrNull->SetWorld(worldOrNull, key, selection);
    }
    mArePreviewInputsDirty = true;
    mPreviewPump.Wake();
}

void RendererWorkspace::refreshWorldDataContext()
{
    if (mWorldDataHostOrNull == nullptr)
    {
        return;
    }
    WorldDataGraphContext context;
    context.Graph = GetProjectRootGraphPath();
    context.Configuration = GetConfiguration();
    context.CanvasFile = mCanvas->GetFile();
    context.CanvasConfiguration = mCanvas->GetConfiguration();
    if (context.Graph.isEmpty() == false)
    {
        context.Manifest = manifestFile();
        appendShaderToolArguments(context.ToolArguments);
    }
    mWorldDataHostOrNull->SetContext(context);
}

WorldDataEditor& RendererWorkspace::getWorldDataEditor()
{
    LUDUS_REQUIRE(mWorldDataOrNull != nullptr);
    if (mWorldDataEditorOrNull == nullptr)
    {
        mWorldDataEditorOrNull =
            new WorldDataEditor(*mWorldDataOrNull, *mWorldDataHostOrNull, *mWorldDataLiveOrNull, this);
    }
    return *mWorldDataEditorOrNull;
}

bool RendererWorkspace::NewWorldData(const QString& input)
{
    refreshWorldDataContext();
    if (mWorldDataOrNull == nullptr || mWorldDataHostOrNull->GetGraph().isEmpty() == true)
    {
        const QString problem = QStringLiteral("World Data belongs to a project graph. Save this graph as "
                                               "main.lurender.json in a folder of the project, then try again.");
        mStatus->setText(problem);
        Q_EMIT NodeOperationFailed(problem);
        return false;
    }
    WorldDataEditor& editor = getWorldDataEditor();
    if (editor.ConfirmLeave() == true)
    {
        editor.BeginNew(input);
    }
    editor.show();
    editor.raise();
    editor.activateWindow();
    return true;
}

bool RendererWorkspace::EditWorldData(const QString& entry)
{
    if (mWorldDataOrNull == nullptr)
    {
        return false;
    }
    refreshWorldDataContext();
    WorldDataEditor& editor = getWorldDataEditor();
    const bool isShown = editor.Open(entry);
    editor.show();
    editor.raise();
    editor.activateWindow();
    return isShown;
}

bool RendererWorkspace::ConfirmLeaveWorldData()
{
    return mWorldDataEditorOrNull == nullptr || mWorldDataEditorOrNull->ConfirmLeave();
}

void RendererWorkspace::PopulateWorldDataMenu(QMenu& inoutMenu)
{
    inoutMenu.setToolTipsVisible(true);
    refreshWorldDataContext();
    const QString graph = mWorldDataHostOrNull != nullptr ? mWorldDataHostOrNull->GetGraph() : QString();
    QAction* create = inoutMenu.addAction(QStringLiteral("New World Data..."));
    create->setObjectName(QStringLiteral("worldDataNewAction"));
    create->setEnabled(graph.isEmpty() == false);
    create->setToolTip(graph.isEmpty() == false
                           ? QStringLiteral("Map fields of World entities to the records of a new graph input.")
                           : QStringLiteral("Open a project graph named main.lurender.json first."));
    connect(create, &QAction::triggered, this, [this]() { static_cast<void>(NewWorldData()); });
    if (graph.isEmpty() == true)
    {
        return;
    }
    bool hasSeparator = false;
    for (const WorldDataEntry& entry : mWorldDataOrNull->GetDraft().Entries)
    {
        if (entry.Graph != graph)
        {
            continue;
        }
        if (hasSeparator == false)
        {
            inoutMenu.addSeparator();
            hasSeparator = true;
        }
        addWorldDataEntryAction(inoutMenu, entry.Id, QStringLiteral("Edit %1...").arg(entry.Name));
    }
}

void RendererWorkspace::addWorldDataEntryAction(QMenu& inoutMenu, const QString& entry, const QString& text)
{
    QAction* edit = inoutMenu.addAction(text);
    edit->setObjectName(QStringLiteral("worldDataEdit:") + entry);
    edit->setToolTip(QStringLiteral("Open its selection, mapping and packed records."));
    connect(edit, &QAction::triggered, this, [this, entry]() { static_cast<void>(EditWorldData(entry)); });
}

void RendererWorkspace::addWorldDataActions(QMenu& inoutMenu, const QJsonObject& node)
{
    if (mWorldDataOrNull == nullptr)
    {
        return;
    }
    if (node.isEmpty() == true)
    {
        QMenu* menu = inoutMenu.addMenu(QStringLiteral("World Data"));
        menu->setObjectName(QStringLiteral("worldDataMenu"));
        PopulateWorldDataMenu(*menu);
        return;
    }
    if (node.value(QStringLiteral("kind")).toString() != BUFFER_KIND)
    {
        return;
    }
    refreshWorldDataContext();
    const QStringList inputs = mWorldDataHostOrNull->FindNodeInputs(mSelectedFile,
                                                                    mSelectedConfiguration,
                                                                    node.value(QStringLiteral("id")).toString());
    for (const QString& input : inputs)
    {
        // A Subgraph that several nodes open declares one input for each caller; the name tells them apart.
        const QString suffix = inputs.size() == 1 ? QString() : QStringLiteral(" (%1)").arg(input);
        const WorldDataEntry* boundOrNull = nullptr;
        for (const WorldDataEntry& entry : mWorldDataOrNull->GetDraft().Entries)
        {
            boundOrNull =
                entry.Graph == mWorldDataHostOrNull->GetGraph() && entry.Input == input ? &entry : boundOrNull;
        }
        if (boundOrNull == nullptr)
        {
            QAction* create = inoutMenu.addAction(QStringLiteral("Map World Data%1...").arg(suffix));
            create->setObjectName(QStringLiteral("worldDataMap:") + input);
            create->setToolTip(QStringLiteral("Choose World entities and map their fields to this input's records."));
            connect(create, &QAction::triggered, this, [this, input]() { static_cast<void>(NewWorldData(input)); });
            continue;
        }
        addWorldDataEntryAction(inoutMenu, boundOrNull->Id, QStringLiteral("Edit World Data%1...").arg(suffix));
        const WorldDataSnapshot* snapshotOrNull = mWorldDataLiveOrNull->FindSnapshotOrNull(boundOrNull->Id);
        const QStringList members = snapshotOrNull != nullptr ? snapshotOrNull->Members : QStringList();
        QAction* locate = inoutMenu.addAction(QStringLiteral("Select World Data Sources%1").arg(suffix));
        locate->setObjectName(QStringLiteral("worldDataLocate:") + input);
        locate->setEnabled(members.isEmpty() == false);
        locate->setToolTip(members.isEmpty() == false
                               ? QStringLiteral("Select the entities that this input reads in the World.")
                               : QStringLiteral("No entity of the open World matches."));
        connect(locate, &QAction::triggered, this, [this, members]() {
            if (mWorldDataHostOrNull->SelectEntities(members) == false)
            {
                Q_EMIT NodeOperationFailed(QStringLiteral("These entities are no longer in the open World."));
            }
        });
    }
}

void RendererWorkspace::addWorldDataNotes(const QString& prefix, QMap<QString, RenderGraphScriptNote>& inoutNotes) const
{
    if (mWorldDataLiveOrNull == nullptr || prefix.isEmpty() == true)
    {
        return;
    }
    for (const WorldDataPublication& publication : mWorldDataLiveOrNull->GetPublications())
    {
        if (publication.Input.startsWith(prefix) == false)
        {
            continue;
        }
        // An input inside a Subgraph marks its caller on this canvas.
        const QString node = publication.Input.mid(prefix.size()).section(QLatin1Char('/'), 0, 0);
        const WorldDataSnapshot& snapshot = publication.Preview->GetSnapshot();
        const bool isProblem = snapshot.Problem.isEmpty() == false;
        const QString counts = QStringLiteral("%1 of %2 records").arg(snapshot.ActiveCount).arg(snapshot.Capacity);
        RenderGraphScriptNote& note = inoutNotes[node];
        const bool isFirst = note.Label.isEmpty();
        note.Label = isFirst == false    ? QStringLiteral("World Data and scripts")
                     : isProblem == true ? QStringLiteral("World Data: needs a repair")
                                         : QStringLiteral("World Data: ") + counts;
        const QString explanation = isProblem == true ? snapshot.Problem : QStringLiteral("World Data: ") + counts;
        note.Explanation = isFirst == true ? explanation : note.Explanation + QLatin1Char('\n') + explanation;
        note.IsProblem = note.IsProblem == true || isProblem == true;
    }
}

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
void RendererWorkspace::syncWorldDataPoses(const RenderScene& scene)
{
    if (mWorldDataHostOrNull == nullptr)
    {
        return;
    }
    WorldDataPoses poses;
    for (const PreviewAnalyticSurface& surface : scene.AnalyticSurfaces)
    {
        if (surface.Kind == graphics::renderer::AnalyticSurfaceKind::HalfPlane)
        {
            // Pose columns expose the Transform. Only the covered-direction field applies a reflection.
            math::Affine3 pose = surface.ShapeToWorld;
            if (surface.IsCoveredSideFlipped == true)
            {
                pose.Columns[0] = pose.Columns[0] * -1.0F;
            }
            poses.insert(surface.Id, pose);
        }
    }
    mWorldDataHostOrNull->SetPoses(poses);
    // Join the edit and this sequence tick before the preview can offer the visibility scene.
    mWorldDataLiveOrNull->Flush();
}
#endif

void RendererWorkspace::publishWorldData()
{
    refreshScriptNotes();
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    mArePreviewInputsDirty = true;
    if (mPreviewSourceOrNull == nullptr)
    {
        sendWorldData();
    }
    else if (mPreviewSourceOrNull->HasDevice() == true)
    {
        // ServicePreview sends them with the scene that they belong to.
        mPreviewPump.Start();
        mPreviewPump.Wake();
    }
    refreshWorldDataStates();
#endif
}

QVector<WorldDataRecordSet> RendererWorkspace::makeWorldDataRecords(bool& outHasFailedReplacement)
{
    outHasFailedReplacement = false;
    QVector<WorldDataRecordSet> records;
    for (const WorldDataPublication& publication : mWorldDataLiveOrNull->GetPublications())
    {
        const WorldDataSnapshot& snapshot = publication.Preview->GetSnapshot();
        if (snapshot.Problem.isEmpty() == true)
        {
            mWorldDataStates.insert(publication.Input, mWorldDataState);
        }
        if (snapshot.HasRecords == false || mWorldDataHostOrNull->GetWorldOrNull() == nullptr)
        {
            continue;
        }
        // A problem keeps the last valid records, which describe the drawn World until it changes.
        outHasFailedReplacement =
            outHasFailedReplacement == true || mWorldDataStates.value(publication.Input) != mWorldDataState;
        records.append(
        {
            .Input = publication.Input,
            .Target = mWorldDataHostOrNull->GetShaderTarget(),
            .Key = snapshot.Key,
            .Stride = snapshot.Stride,
            .Capacity = snapshot.Capacity,
            .ActiveCount = snapshot.ActiveCount,
            .Version = snapshot.Version,
            .Records = snapshot.Bytes,
        });
    }
    return records;
}

void RendererWorkspace::sendWorldData()
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mWorldDataLiveOrNull == nullptr)
    {
        return;
    }
    bool hasFailedReplacement = false;
    const QVector<WorldDataRecordSet> records = makeWorldDataRecords(hasFailedReplacement);
    if (records != mSentWorldData || hasFailedReplacement != mHasSentFailedWorldData)
    {
        mSentWorldData = records;
        mHasSentFailedWorldData = hasFailedReplacement;
        mPreviewOrNull->SetWorldData(records, hasFailedReplacement);
        refreshWorldDataStates();
    }
#endif
}

void RendererWorkspace::refreshWorldDataStates()
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    QHash<QString, WorldDataRenderState> states;
    for (const WorldDataPublication& publication : mWorldDataLiveOrNull->GetPublications())
    {
        states.insert(publication.Input, mPreviewOrNull->GetWorldDataState(publication.Input));
    }
    mWorldDataHostOrNull->SetRenderStates(states);
#endif
}
} // namespace ludus::editor
