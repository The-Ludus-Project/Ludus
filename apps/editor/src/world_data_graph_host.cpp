#include "internal/world_data_graph_host.h"

#include "internal/controller.h"
#include "internal/render_graph_shader_structs.h"
#include "internal/world_data_world.h"

#include <ludus/foundation/base/core.h>

#include <QCryptographicHash>
#include <QDir>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QtGlobal>

namespace ludus::editor
{
using namespace foundation;
namespace
{
const QString GRAPH_SUFFIX = QStringLiteral(".lurender.json");
/// The graph compiler accepts World Data records only from shared headers of this kind.
const QString RECORD_SUFFIX = QStringLiteral(".luslh");
const QString BUFFER_KIND = QStringLiteral("Buffer");
const QString SUBGRAPH_KIND = QStringLiteral("Subgraph");
const QString SHADER_STRUCT = QStringLiteral("shader_struct");
const QString EXTERNAL_INPUT = QStringLiteral("external_input");
/// Declaration version that scripts/python/ludus_tools/render_graph_buffers.py reads.
constexpr int32 EXTERNAL_INPUT_VERSION = 1;
/// Deepest expanded Subgraph that the graph compiler admits (render_graph.py MAX_DEPTH).
constexpr int32 MAX_SUBGRAPH_DEPTH = 8;

[[nodiscard]] QString GetText(const QJsonObject& object, const char* key)
{
    return object.value(QLatin1StringView(key)).toString();
}

[[nodiscard]] QJsonObject FindById(const QJsonArray& values, const QString& id)
{
    for (const QJsonValueConstRef value : values)
    {
        const QJsonObject object = value.toObject();
        if (GetText(object, "id") == id)
        {
            return object;
        }
    }
    return {};
}

[[nodiscard]] QJsonArray GetArray(const QJsonObject& object, const char* key)
{
    return object.value(QLatin1StringView(key)).toArray();
}

/// Node ID from a label: ASCII letters, digits and underscores, starting with a letter.
[[nodiscard]] QString MakeNodeId(const QString& label)
{
    QString id;
    for (const QChar character : label)
    {
        const bool isLetter = (character >= QLatin1Char('a') && character <= QLatin1Char('z')) ||
                              (character >= QLatin1Char('A') && character <= QLatin1Char('Z'));
        const bool isDigit = character >= QLatin1Char('0') && character <= QLatin1Char('9');
        if (isLetter == true || (isDigit == true && id.isEmpty() == false))
        {
            id += character;
        }
        else if (id.isEmpty() == false && id.endsWith(QLatin1Char('_')) == false)
        {
            id += QLatin1Char('_');
        }
    }
    while (id.endsWith(QLatin1Char('_')) == true)
    {
        id.chop(1);
    }
    // Room for the number that makes the ID unique.
    constexpr qsizetype NUMBER_LENGTH = 4;
    id.truncate(RenderGraphDocument::MAX_IDENTIFIER_LENGTH - NUMBER_LENGTH);
    return id.isEmpty() == true ? QStringLiteral("world_data") : id;
}

[[nodiscard]] QString DescribeRefusal(RenderGraphDocumentStatus status, const QString& error)
{
    if (error.isEmpty() == false)
    {
        return error;
    }
    switch (status)
    {
        case RenderGraphDocumentStatus::Capacity:
            return QStringLiteral("The graph has no room for another node. Remove an unused node, then apply again.");
        case RenderGraphDocumentStatus::Conflict:
        case RenderGraphDocumentStatus::Locked:
            return QStringLiteral("The graph's files changed on disk. Resolve the conflict in the Renderer tab, then "
                                  "apply again.");
        default:
            return QStringLiteral("The graph could not be edited. Fix the source error that the Renderer tab reports, "
                                  "then apply again.");
    }
}
} // namespace

WorldDataGraphHost::WorldDataGraphHost(RenderGraphDocument& inoutDocument,
                                       const ToolingPaths& tooling,
                                       QObject* parentOrNull)
    : WorldDataHost(parentOrNull), mDocument(inoutDocument), mTooling(tooling)
{
    connect(&mJob, &RenderGraphJob::Finished, this, &WorldDataGraphHost::finishReflection);
}

WorldDataGraphHost::~WorldDataGraphHost()
{
    mJob.disconnect(this);
    mJob.Cancel();
}

void WorldDataGraphHost::SetContext(const WorldDataGraphContext& context)
{
    const uint64 revision = mDocument.GetRevision();
    if (mHasContext == true && context == mContext && revision == mRevision)
    {
        return;
    }
    const bool hasChangedTools = context.ToolArguments != mContext.ToolArguments ||
                                 context.Manifest != mContext.Manifest || context.Graph != mContext.Graph;
    mHasContext = true;
    mContext = context;
    mRevision = revision;
    mInputs.clear();
    mSources.clear();
    if (hasChangedTools == true)
    {
        mLayouts.clear();
        mQueue.clear();
        // The job stays active until its process exits. A request made before that must not wait for its result.
        mActive = {};
        mJob.Cancel();
    }
    QJsonObject root;
    if (mContext.Graph.isEmpty() == false && mDocument.GetGraph(mDocument.GetRootGraph(), root) == true)
    {
        mSources = hashSources();
        // The viewport configuration declares first. Another configuration adds the inputs that only it has.
        QStringList configurations{mContext.Configuration};
        for (const QJsonValueConstRef value : GetArray(root, "configurations"))
        {
            configurations.append(GetText(value.toObject(), "id"));
        }
        configurations.removeDuplicates();
        for (const QString& configuration : configurations)
        {
            collect(mInputs, mDocument.GetRootGraph(), configuration, GetText(root, "id"), 0);
        }
    }
    Q_EMIT GraphChanged();
}

void WorldDataGraphHost::collect(QList<Declared>& inoutInputs,
                                 const QString& file,
                                 const QString& configuration,
                                 const QString& prefix,
                                 int32 depth) const
{
    QJsonObject graph;
    if (depth > MAX_SUBGRAPH_DEPTH || mDocument.GetGraph(file, graph) == false)
    {
        return;
    }
    for (const QJsonValueConstRef value : GetArray(FindById(GetArray(graph, "configurations"), configuration), "nodes"))
    {
        const QJsonObject node = value.toObject();
        const QString id = GetText(node, "id");
        const QString name = prefix + QLatin1Char('/') + id;
        const QString kind = GetText(node, "kind");
        if (kind == SUBGRAPH_KIND)
        {
            // Asset paths are relative to the package root, as the canvas opens them.
            collect(inoutInputs, GetText(node, "asset"), GetText(node, "configuration"), name, depth + 1);
            continue;
        }
        const QJsonObject record = node.value(SHADER_STRUCT).toObject();
        if (kind != BUFFER_KIND || record.contains(EXTERNAL_INPUT) == false)
        {
            continue;
        }
        bool isKnown = false;
        for (const Declared& declared : inoutInputs)
        {
            isKnown = isKnown == true || declared.Input.Name == name;
        }
        if (isKnown == false)
        {
            inoutInputs.append(
            {
                .Input =
                {
                    .Name = name,
                    .Source = GetText(record, "source"),
                    .Type = GetText(record, "type"),
                    .Capacity = record.value(QLatin1StringView("count")).toInt(),
                },
                .Location = { .File = file, .Configuration = configuration, .Node = id },
            });
        }
    }
}

void WorldDataGraphHost::SetWorld(const WorldDataWorld* worldOrNull, const QString& key, const QStringList& selection)
{
    // The caller reports every draft edit, which this cannot see in the pointer.
    mWorldOrNull = worldOrNull;
    mWorldKey = worldOrNull != nullptr ? key : QString();
    mSelection = worldOrNull != nullptr ? selection : QStringList();
    Q_EMIT WorldChanged();
}

void WorldDataGraphHost::SetPoses(const WorldDataPoses& poses)
{
    if (mPoses == poses)
    {
        return;
    }
    mPoses = poses;
    Q_EMIT WorldChanged();
}

bool WorldDataGraphHost::AddProvider(const WorldDataProvider& provider)
{
    if (provider.Id.isEmpty() == true || provider.ProviderOrNull == nullptr)
    {
        return false;
    }
    for (const WorldDataProvider& connected : mProviders)
    {
        if (connected.Id == provider.Id)
        {
            return false;
        }
    }
    mProviders.append(provider);
    Q_EMIT ProvidersChanged();
    return true;
}

void WorldDataGraphHost::RemoveProvider(const QString& id)
{
    const qsizetype removed =
        mProviders.removeIf([&id](const WorldDataProvider& provider) { return provider.Id == id; });
    if (removed != 0)
    {
        Q_EMIT ProvidersChanged();
    }
}

void WorldDataGraphHost::SetRenderStates(const QHash<QString, WorldDataRenderState>& states)
{
    if (mRenderStates == states)
    {
        return;
    }
    mRenderStates = states;
    Q_EMIT RenderStateChanged();
}

bool WorldDataGraphHost::FindInput(const QString& input, WorldDataInputLocation& outLocation) const
{
    for (const Declared& declared : mInputs)
    {
        if (declared.Input.Name == input)
        {
            outLocation = declared.Location;
            return true;
        }
    }
    return false;
}

QStringList
WorldDataGraphHost::FindNodeInputs(const QString& file, const QString& configuration, const QString& node) const
{
    QStringList names;
    QJsonObject graph;
    for (const Declared& declared : mInputs)
    {
        // A configuration that repeats an input shares its name with the one that declares it first.
        const bool isSameGraph = declared.Location.File == file && declared.Location.Node == node;
        if (isSameGraph == true &&
            (declared.Location.Configuration == configuration || file == mDocument.GetRootGraph()))
        {
            names.append(declared.Input.Name);
        }
    }
    if (names.isEmpty() == false && mDocument.GetGraph(file, graph) == true)
    {
        const QJsonObject shown =
            FindById(GetArray(FindById(GetArray(graph, "configurations"), configuration), "nodes"), node);
        if (shown.value(SHADER_STRUCT).toObject().contains(EXTERNAL_INPUT) == false)
        {
            return {};
        }
    }
    return names;
}

bool WorldDataGraphHost::SelectEntities(const QStringList& entities)
{
    QStringList existing;
    for (const QString& entity : entities)
    {
        if (mWorldOrNull != nullptr && mWorldOrNull->GetEntityName(entity).isEmpty() == false)
        {
            existing.append(entity);
        }
    }
    if (existing.isEmpty() == true)
    {
        return false;
    }
    Q_EMIT EntitiesRequested(existing);
    return true;
}

QList<WorldDataInput> WorldDataGraphHost::ListInputs() const
{
    QList<WorldDataInput> inputs;
    for (const Declared& declared : mInputs)
    {
        inputs.append(declared.Input);
    }
    return inputs;
}

QList<WorldDataRecordType> WorldDataGraphHost::ListRecordTypes() const
{
    QList<WorldDataRecordType> types;
    if (mContext.Graph.isEmpty() == true)
    {
        return types;
    }
    for (const QString& file : mDocument.GetFiles())
    {
        if (file.endsWith(RECORD_SUFFIX) == false)
        {
            continue;
        }
        for (const QString& type : FindDeclaredShaderStructs(mDocument.GetDraft(file)))
        {
            types.append({ .Source = file, .Type = type });
        }
    }
    return types;
}

void WorldDataGraphHost::findNewNodePlace(QString& outFile, QString& outConfiguration) const
{
    // A node of a Subgraph would add an input to each of its callers, so a new input joins the root graph.
    outFile = mDocument.GetRootGraph();
    outConfiguration = mContext.CanvasFile == outFile && mContext.CanvasConfiguration.isEmpty() == false
                           ? mContext.CanvasConfiguration
                           : mContext.Configuration;
}

QString WorldDataGraphHost::MakeInputName(const QString& label) const
{
    QString file;
    QString configuration;
    findNewNodePlace(file, configuration);
    QJsonObject graph;
    if (mContext.Graph.isEmpty() == true || mDocument.GetGraph(file, graph) == false)
    {
        return {};
    }
    // An ID that another configuration uses would join two different inputs under one name.
    QSet<QString> used;
    for (const QJsonValueConstRef value : GetArray(graph, "configurations"))
    {
        for (const QJsonValueConstRef node : GetArray(value.toObject(), "nodes"))
        {
            used.insert(GetText(node.toObject(), "id"));
        }
    }
    const QString base = MakeNodeId(label);
    QString id = base;
    for (int32 number = 2; used.contains(id) == true; ++number)
    {
        id = base + QLatin1Char('_') + QString::number(number);
    }
    return GetText(graph, "id") + QLatin1Char('/') + id;
}

bool WorldDataGraphHost::ApplyInput(const WorldDataInput& input, QString& outError)
{
    for (const Declared& declared : mInputs)
    {
        if (declared.Input == input)
        {
            return true;
        }
    }
    if (mContext.Graph.isEmpty() == true)
    {
        outError = QStringLiteral("Open the render graph that reads this World Data, then apply again.");
        return false;
    }
    WorldDataInputLocation location;
    const bool isExisting = FindInput(input.Name, location);
    if (isExisting == false)
    {
        findNewNodePlace(location.File, location.Configuration);
        location.Node = input.Name.section(QLatin1Char('/'), -1);
    }
    QJsonObject graph;
    if (mDocument.GetGraph(location.File, graph) == false)
    {
        outError =
            QStringLiteral("%1 cannot be read. Fix its JSON in the Renderer tab, then apply again.").arg(location.File);
        return false;
    }
    const QJsonArray nodes = GetArray(FindById(GetArray(graph, "configurations"), location.Configuration), "nodes");
    QJsonObject node = FindById(nodes, location.Node);
    if (isExisting == false && node.isEmpty() == false)
    {
        outError = QStringLiteral("The graph already has a node named %1. Rename the World Data, then apply again.")
                       .arg(location.Node);
        return false;
    }
    // Other keys, such as a version or label from a newer Editor, stay as they are.
    QJsonObject record = node.value(SHADER_STRUCT).toObject();
    record.insert(QStringLiteral("source"), input.Source);
    record.insert(QStringLiteral("type"), input.Type);
    record.insert(QStringLiteral("count"), input.Capacity);
    record.insert(QStringLiteral("world_data"), true);
    if (record.contains(EXTERNAL_INPUT) == false)
    {
        record.insert(EXTERNAL_INPUT, QJsonObject{{QStringLiteral("version"), EXTERNAL_INPUT_VERSION}});
    }
    node.insert(QStringLiteral("kind"), BUFFER_KIND);
    node.insert(QStringLiteral("id"), location.Node);
    node.insert(SHADER_STRUCT, record);
    QString error;
    const RenderGraphDocumentStatus status =
        isExisting == true ? mDocument.ReplaceNode(location.File, location.Configuration, node, &error)
                           : mDocument.AddNode(location.File, location.Configuration, node);
    if (status != RenderGraphDocumentStatus::Ok)
    {
        outError = DescribeRefusal(status, error);
        return false;
    }
    SetContext(mContext);
    Q_EMIT DocumentEdited();
    return true;
}

void WorldDataGraphHost::OpenRecordType(const WorldDataRecordType& type)
{
    Q_EMIT RecordTypeRequested(type.Source, type.Type);
}

void WorldDataGraphHost::RebuildGraph()
{
    Q_EMIT BuildRequested();
}

QString WorldDataGraphHost::GetShaderTarget() const
{
    // The viewport's device follows BackendSelection::Auto, which selects one backend for each platform.
#if defined(Q_OS_WASM)
    return QStringLiteral("wgsl");
#elif defined(Q_OS_MACOS)
    return QStringLiteral("metal");
#elif defined(Q_OS_WIN)
    return QStringLiteral("dxil");
#else
    return QStringLiteral("spirv");
#endif
}

QByteArray WorldDataGraphHost::hashSources() const
{
    // A record can include other headers, and the manifest can define its preprocessor values. Graph edits, such as
    // moving a node, leave every layout as it is.
    QCryptographicHash hash(QCryptographicHash::Sha256);
    for (const QString& file : mDocument.GetFiles())
    {
        if (file.endsWith(GRAPH_SUFFIX) == true)
        {
            continue;
        }
        const BorrowedView<const char> bytes = mDocument.GetDraftView(file);
        hash.addData(file.toUtf8());
        hash.addData(QByteArray(1, '\0'));
        hash.addData(QByteArray::number(static_cast<qulonglong>(bytes.GetSize())));
        hash.addData(QByteArray(1, '\0'));
        hash.addData(QByteArrayView(bytes.GetDataOrNull(), static_cast<qsizetype>(bytes.GetSize())));
    }
    return hash.result();
}

WorldDataLayout WorldDataGraphHost::GetLayout(const WorldDataInput& input)
{
    WorldDataLayout layout;
    layout.Source = input.Source;
    layout.Type = input.Type;
    layout.Capacity = input.Capacity;
    if (input.Source.isEmpty() == true || input.Type.isEmpty() == true || mContext.Graph.isEmpty() == true)
    {
        layout.Problem = QStringLiteral("Choose the shader struct of one record.");
        return layout;
    }
    if (mDocument.GetFiles().contains(input.Source) == false ||
        FindDeclaredShaderStructs(mDocument.GetDraft(input.Source)).contains(input.Type) == false)
    {
        layout.Problem = QStringLiteral("%1 no longer defines struct %2. Restore it, or choose another struct in "
                                        "Output Layout.")
                             .arg(input.Source, input.Type);
        return layout;
    }
    const RecordKey key{input.Source, input.Type};
    const QHash<RecordKey, Reflected>::const_iterator found = mLayouts.constFind(key);
    if (found != mLayouts.cend() && found->Sources == mSources)
    {
        layout = found->Layout;
        layout.Capacity = input.Capacity;
        return layout;
    }
    const bool isRunning = mJob.IsActive() == true && mActive == key && mActiveSources == mSources;
    if (isRunning == false && mQueue.contains(key) == false)
    {
        mQueue.append(key);
        // A later pass starts the job, so a caller never receives LayoutChanged from inside this call.
        QMetaObject::invokeMethod(this, &WorldDataGraphHost::startReflection, Qt::QueuedConnection);
    }
    return layout;
}

void WorldDataGraphHost::startReflection()
{
    if (mJob.IsActive() == true || mQueue.isEmpty() == true)
    {
        return;
    }
    mActive = mQueue.takeFirst();
    mActiveSources = mSources;
    const QString root = mTemporary.filePath(QStringLiteral("draft"));
    if (mTemporary.isValid() == false || QDir(root).removeRecursively() == false || QDir().mkpath(root) == false ||
        mDocument.WriteSnapshot(root) != RenderGraphDocumentStatus::Ok)
    {
        failReflection(QStringLiteral("The graph's draft could not be copied for layout reflection. Free some "
                                      "temporary disk space, then edit the struct again."));
        return;
    }
    RenderGraphJobRequest request;
    request.Request = ++mRequest;
    request.Revision = mRevision;
    request.Action = QStringLiteral("buffer-layout");
    request.Arguments = {QDir(root).filePath(mContext.Manifest),
                         QStringLiteral("--root"),
                         root,
                         QStringLiteral("--source"),
                         mActive.first,
                         QStringLiteral("--type"),
                         mActive.second};
    request.Arguments += mContext.ToolArguments;
    if (mJob.Start(mTooling, request) == false)
    {
        failReflection(QStringLiteral("The project's shader tools are unavailable, so the struct's layout is unknown. "
                                      "Run the project's setup, or set the tools in Render Graph Build Settings."));
    }
}

void WorldDataGraphHost::finishReflection(const RenderGraphJobResult& result)
{
    if (result.Request.Request != mRequest || result.IsCancelled == true)
    {
        startReflection();
        return;
    }
    if (result.IsSuccessful == false)
    {
        failReflection(result.Message.trimmed().section(QLatin1Char('\n'), 0, 0));
        return;
    }
    Reflected reflected{ .Sources = mActiveSources, .Layout = {} };
    reflected.Layout.Source = mActive.first;
    reflected.Layout.Type = mActive.second;
    ReadWorldDataLayout(result.Payload.value(QStringLiteral("buffer_layout")).toObject(), reflected.Layout);
    mLayouts.insert(mActive, reflected);
    Q_EMIT LayoutChanged();
    startReflection();
}

void WorldDataGraphHost::failReflection(const QString& problem)
{
    Reflected reflected{ .Sources = mActiveSources, .Layout = {} };
    reflected.Layout.Source = mActive.first;
    reflected.Layout.Type = mActive.second;
    reflected.Layout.Problem =
        problem.isEmpty() == true ? QStringLiteral("The project tools could not read the struct.") : problem;
    mLayouts.insert(mActive, reflected);
    Q_EMIT LayoutChanged();
    if (mQueue.isEmpty() == false)
    {
        QMetaObject::invokeMethod(this, &WorldDataGraphHost::startReflection, Qt::QueuedConnection);
    }
}

WorldDataRenderState WorldDataGraphHost::GetRenderState(const QString& input) const
{
    return mRenderStates.value(input);
}
} // namespace ludus::editor
