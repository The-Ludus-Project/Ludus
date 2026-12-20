#include "internal/graph_bindings.h"

#include <ludus/foundation/base/core.h>

#include <QJsonArray>
#include <QJsonValue>

namespace ludus::editor
{
namespace
{
constexpr foundation::int32 BINDINGS_VERSION = 1;

[[nodiscard]] QString GetTargetField(GraphBindingTarget kind)
{
    return kind == GraphBindingTarget::World ? QStringLiteral("world") : QStringLiteral("scene");
}

[[nodiscard]] QStringList ReadStrings(const QJsonValue& value)
{
    QStringList strings;
    for (const QJsonValue item : value.toArray())
    {
        strings.append(item.toString());
    }
    return strings;
}

[[nodiscard]] bool ReadChoice(const QJsonValue& value, GraphBindingChoice& outChoice)
{
    const QJsonObject object = value.toObject();
    const QJsonObject defaultChoice = object.value(QStringLiteral("default")).toObject();
    if (object.value(QStringLiteral("allowed")).isArray() == false || defaultChoice.isEmpty() == true)
    {
        return false;
    }
    outChoice.Allowed = ReadStrings(object.value(QStringLiteral("allowed")));
    outChoice.DefaultGraph = defaultChoice.value(QStringLiteral("graph")).toString();
    outChoice.DefaultConfiguration = defaultChoice.value(QStringLiteral("configuration")).toString();
    return true;
}

[[nodiscard]] QJsonObject WriteChoice(const GraphBindingChoice& choice)
{
    return QJsonObject{
        {QStringLiteral("allowed"), QJsonArray::fromStringList(choice.Allowed)},
        {QStringLiteral("default"),
         QJsonObject{{QStringLiteral("graph"), choice.DefaultGraph},
                     {QStringLiteral("configuration"), choice.DefaultConfiguration}}},
    };
}

[[nodiscard]] GraphBindingRootInfo ReadRootInfo(const QString& key, const QJsonObject& object)
{
    GraphBindingRootInfo info;
    info.Key = key;
    info.Path = object.value(QStringLiteral("root")).toString();
    info.DefaultConfiguration = object.value(QStringLiteral("default")).toString();
    info.Configurations = ReadStrings(object.value(QStringLiteral("configurations")));
    info.Error = object.value(QStringLiteral("error")).toString();
    return info;
}

[[nodiscard]] QString DescribeDefault(const GraphBindingChoice& choice)
{
    return choice.DefaultGraph + QStringLiteral(" / ") + choice.DefaultConfiguration;
}

/// The mutable choice of a scope that owns one: shared, or its row. Null for an inheriting target.
[[nodiscard]] GraphBindingChoice* FindOwnChoiceOrNull(GraphBindings& inoutBindings, const GraphBindingScope& scope)
{
    if (scope.IsShared() == true)
    {
        return &inoutBindings.Shared;
    }
    for (GraphBindingRow& row : inoutBindings.Targets)
    {
        if (row.Target == scope)
        {
            return &row.Choice;
        }
    }
    return nullptr;
}

/// A starting configuration for a graph: Engine Raster's, the reported root default, else empty.
[[nodiscard]] QString
GetRootDefaultConfiguration(const GraphBindingProject& project, const GraphBindings& bindings, const QString& key)
{
    if (key == GetEngineRasterGraphKey())
    {
        return GetEngineRasterConfiguration();
    }
    const GraphBindingRootInfo* infoOrNull = project.FindRootByPathOrNull(bindings.GetRootPath(key));
    if (infoOrNull == nullptr)
    {
        infoOrNull = project.FindRootOrNull(key);
    }
    return infoOrNull != nullptr ? infoOrNull->DefaultConfiguration : QString();
}

[[nodiscard]] bool ContainsScope(const QVector<GraphBindingScope>& scopes, const GraphBindingScope& scope)
{
    for (const GraphBindingScope& item : scopes)
    {
        if (item == scope)
        {
            return true;
        }
    }
    return false;
}

[[nodiscard]] QString GetGraphFolderName(const QString& rootPath)
{
    const QStringList parts = rootPath.split(QLatin1Char('/'));
    return parts.size() >= 2 ? parts.at(parts.size() - 2) : rootPath;
}

/// A key the tools accept (a letter, then up to 62 letters, digits, - or _) from a package folder name.
[[nodiscard]] QString MakeGraphKey(const QString& folder)
{
    QString key;
    for (const QChar character : folder)
    {
        const bool isAccepted = character.unicode() < QChar(0x80).unicode() &&
                                (character.isLetterOrNumber() == true || character == QLatin1Char('_'));
        key.append(isAccepted == true ? character.toLower() : QLatin1Char('-'));
    }
    while (key.contains(QStringLiteral("--")) == true)
    {
        key.replace(QStringLiteral("--"), QStringLiteral("-"));
    }
    while (key.startsWith(QLatin1Char('-')) == true || key.startsWith(QLatin1Char('_')) == true)
    {
        key.remove(0, 1);
    }
    if (key.isEmpty() == true || key.at(0).isLetter() == false)
    {
        key.prepend(QStringLiteral("graph-"));
    }
    constexpr qsizetype MAX_KEY_CHARACTERS = 63;
    key.truncate(MAX_KEY_CHARACTERS);
    while (key.endsWith(QLatin1Char('-')) == true || key.endsWith(QLatin1Char('_')) == true)
    {
        key.chop(1);
    }
    return key;
}
/// Declare a root keeping keys sorted, as the saved file (sorted JSON keys) reads back.
void DeclareGraphRoot(GraphBindings& inoutBindings, const QString& key, const QString& path)
{
    qsizetype position = 0;
    while (position < inoutBindings.Graphs.size() && QString::compare(inoutBindings.Graphs.at(position).Key, key) < 0)
    {
        ++position;
    }
    inoutBindings.Graphs.insert(position, GraphBindingRoot{ .Key = key, .Path = path });
}

[[nodiscard]] bool RequirePresent(const GraphBindings& bindings, QString& outError)
{
    if (bindings.IsPresent == false)
    {
        outError = QStringLiteral("This project has no graph bindings yet. Choose Set Up Bindings first.");
        return false;
    }
    return true;
}
} // namespace

QString GetEngineRasterGraphKey()
{
    return QStringLiteral("engine:raster");
}

QString GetEngineRasterConfiguration()
{
    return QStringLiteral("Default");
}

QString GetGraphBindingsFileName()
{
    return QStringLiteral("ludus.rendering.json");
}

QString GetGraphBindingScopeKey(const GraphBindingScope& scope)
{
    if (scope.IsShared() == true)
    {
        return QStringLiteral("shared");
    }
    return GetTargetField(scope.Kind) + QLatin1Char(':') + scope.Path;
}

bool ParseGraphBindingScopeKey(const QString& key, GraphBindingScope& outScope)
{
    if (key == QStringLiteral("shared"))
    {
        outScope = {};
        return true;
    }
    const qsizetype separator = key.indexOf(QLatin1Char(':'));
    if (separator <= 0 || separator + 1 >= key.size())
    {
        return false;
    }
    const QString kind = key.left(separator);
    if (kind != QStringLiteral("world") && kind != QStringLiteral("scene"))
    {
        return false;
    }
    outScope.Kind = kind == QStringLiteral("world") ? GraphBindingTarget::World : GraphBindingTarget::Scene;
    outScope.Path = key.mid(separator + 1);
    return true;
}

QString DescribeGraphBindingScope(const GraphBindingScope& scope)
{
    if (scope.IsShared() == true)
    {
        return QStringLiteral("Shared choices");
    }
    return (scope.Kind == GraphBindingTarget::World ? QStringLiteral("World ") : QStringLiteral("Scene ")) + scope.Path;
}

QString GraphBindings::GetRootPath(const QString& key) const
{
    for (const GraphBindingRoot& root : Graphs)
    {
        if (root.Key == key)
        {
            return root.Path;
        }
    }
    return {};
}

QString GraphBindings::FindKey(const QString& rootPath) const
{
    for (const GraphBindingRoot& root : Graphs)
    {
        if (root.Path == rootPath)
        {
            return root.Key;
        }
    }
    return {};
}

const GraphBindingRow* GraphBindings::FindRowOrNull(const GraphBindingScope& scope) const
{
    if (scope.IsShared() == true)
    {
        return nullptr;
    }
    for (const GraphBindingRow& row : Targets)
    {
        if (row.Target == scope)
        {
            return &row;
        }
    }
    return nullptr;
}

const GraphBindingChoice& GraphBindings::GetEffectiveChoice(const GraphBindingScope& scope) const
{
    const GraphBindingRow* rowOrNull = FindRowOrNull(scope);
    return rowOrNull != nullptr ? rowOrNull->Choice : Shared;
}

bool GraphBindings::IsKnownGraph(const QString& key) const
{
    return key == GetEngineRasterGraphKey() || GetRootPath(key).isEmpty() == false;
}

const GraphBindingRootInfo* GraphBindingProject::FindRootOrNull(const QString& key) const
{
    for (const GraphBindingRootInfo& info : Roots)
    {
        if (info.Key == key)
        {
            return &info;
        }
    }
    for (const GraphBindingRootInfo& info : Candidates)
    {
        if (info.Key == key)
        {
            return &info;
        }
    }
    return nullptr;
}

const GraphBindingRootInfo* GraphBindingProject::FindRootByPathOrNull(const QString& path) const
{
    if (path.isEmpty() == true)
    {
        return nullptr;
    }
    for (const QVector<GraphBindingRootInfo>* list : {&Roots, &Candidates})
    {
        for (const GraphBindingRootInfo& info : *list)
        {
            if (info.Path == path)
            {
                return &info;
            }
        }
    }
    return nullptr;
}

QVector<GraphBindingScope> GraphBindingProject::GetTargets() const
{
    QVector<GraphBindingScope> targets;
    targets.reserve(Worlds.size() + Scenes.size());
    for (const QString& world : Worlds)
    {
        targets.append(GraphBindingScope{ .Kind = GraphBindingTarget::World, .Path = world });
    }
    for (const QString& scene : Scenes)
    {
        targets.append(GraphBindingScope{ .Kind = GraphBindingTarget::Scene, .Path = scene });
    }
    return targets;
}

bool ParseGraphBindings(const QJsonObject& document, GraphBindings& outBindings, QString& outError)
{
    if (document.value(QStringLiteral("version")).toInt() != BINDINGS_VERSION)
    {
        outError = QStringLiteral("Only graph bindings version 1 can be edited here. Edit %1 as text or restore it.")
                       .arg(GetGraphBindingsFileName());
        return false;
    }
    GraphBindings bindings;
    bindings.IsPresent = true;
    const QJsonObject graphs = document.value(QStringLiteral("graphs")).toObject();
    for (QJsonObject::const_iterator it = graphs.constBegin(); it != graphs.constEnd(); ++it)
    {
        DeclareGraphRoot(bindings, it.key(), it.value().toString());
    }
    if (ReadChoice(document.value(QStringLiteral("shared")), bindings.Shared) == false)
    {
        outError = QStringLiteral("The shared choices need an allowed list and a default. Edit %1 as text or "
                                  "restore it.")
                       .arg(GetGraphBindingsFileName());
        return false;
    }
    for (const QJsonValue value : document.value(QStringLiteral("targets")).toArray())
    {
        const QJsonObject object = value.toObject();
        GraphBindingRow row;
        const bool isWorld = object.contains(QStringLiteral("world"));
        row.Target.Kind = isWorld == true ? GraphBindingTarget::World : GraphBindingTarget::Scene;
        row.Target.Path = object.value(GetTargetField(row.Target.Kind)).toString();
        if (row.Target.Path.isEmpty() == true || ReadChoice(object, row.Choice) == false)
        {
            outError = QStringLiteral("Target %1 needs a world or scene path, an allowed list and a default. Edit %2 "
                                      "as text or restore it.")
                           .arg(bindings.Targets.size())
                           .arg(GetGraphBindingsFileName());
            return false;
        }
        bindings.Targets.append(row);
    }
    outBindings = foundation::Move(bindings);
    return true;
}

QJsonObject WriteGraphBindings(const GraphBindings& bindings)
{
    QJsonObject graphs;
    for (const GraphBindingRoot& root : bindings.Graphs)
    {
        graphs.insert(root.Key, root.Path);
    }
    QJsonArray targets;
    for (const GraphBindingRow& row : bindings.Targets)
    {
        QJsonObject object = WriteChoice(row.Choice);
        object.insert(GetTargetField(row.Target.Kind), row.Target.Path);
        targets.append(object);
    }
    return QJsonObject{
        {QStringLiteral("version"), BINDINGS_VERSION},
        {QStringLiteral("graphs"), graphs},
        {QStringLiteral("shared"), WriteChoice(bindings.Shared)},
        {QStringLiteral("targets"), targets},
    };
}

bool ParseGraphBindingProject(const QJsonObject& payload,
                              GraphBindingProject& outProject,
                              GraphBindings& outSaved,
                              QString& outError)
{
    if (payload.value(QStringLiteral("version")).toInt() != BINDINGS_VERSION ||
        payload.value(QStringLiteral("proposal")).isObject() == false)
    {
        outError = QStringLiteral("The project tools returned an unexpected bindings report. Update the editor's "
                                  "tooling checkout.");
        return false;
    }
    GraphBindingProject project;
    const QJsonObject roots = payload.value(QStringLiteral("roots")).toObject();
    for (QJsonObject::const_iterator it = roots.constBegin(); it != roots.constEnd(); ++it)
    {
        project.Roots.append(ReadRootInfo(it.key(), it.value().toObject()));
    }
    for (const QJsonValue value : payload.value(QStringLiteral("candidates")).toArray())
    {
        const QJsonObject object = value.toObject();
        project.Candidates.append(ReadRootInfo(object.value(QStringLiteral("key")).toString(), object));
    }
    project.Worlds = ReadStrings(payload.value(QStringLiteral("worlds")));
    project.Scenes = ReadStrings(payload.value(QStringLiteral("scenes")));
    project.IsTruncated = payload.value(QStringLiteral("truncated")).toBool();
    const QJsonObject error = payload.value(QStringLiteral("error")).toObject();
    project.ErrorField = error.value(QStringLiteral("field")).toString();
    project.ErrorMessage = error.value(QStringLiteral("message")).toString();
    if (ParseGraphBindings(payload.value(QStringLiteral("proposal")).toObject(), project.Proposal, outError) == false)
    {
        return false;
    }
    GraphBindings saved;
    if (payload.value(QStringLiteral("present")).toBool() == true)
    {
        const QJsonObject document = payload.value(QStringLiteral("document")).toObject();
        QString shapeError;
        if (document.isEmpty() == true || ParseGraphBindings(document, saved, shapeError) == false)
        {
            // The file exists but cannot be shown as a draft. Keep the tools' explanation; never fall back to
            // discovery, which would silently change what every World uses.
            saved = GraphBindings{};
            saved.IsPresent = true;
            if (project.ErrorMessage.isEmpty() == true)
            {
                project.ErrorField = QStringLiteral("document");
                project.ErrorMessage = foundation::Move(shapeError);
            }
        }
    }
    outProject = foundation::Move(project);
    outSaved = foundation::Move(saved);
    return true;
}

bool CustomizeGraphBindingTarget(GraphBindings& inoutBindings, const GraphBindingScope& target, QString& outError)
{
    if (RequirePresent(inoutBindings, outError) == false)
    {
        return false;
    }
    if (target.IsShared() == true || inoutBindings.FindRowOrNull(target) != nullptr)
    {
        outError = QStringLiteral("%1 already has its own choices.").arg(DescribeGraphBindingScope(target));
        return false;
    }
    inoutBindings.Targets.append(GraphBindingRow{ .Target = target, .Choice = inoutBindings.Shared });
    return true;
}

bool UseSharedGraphChoices(GraphBindings& inoutBindings, const GraphBindingScope& target, QString& outError)
{
    for (qsizetype i = 0; i < inoutBindings.Targets.size(); ++i)
    {
        if (inoutBindings.Targets.at(i).Target == target)
        {
            inoutBindings.Targets.removeAt(i);
            return true;
        }
    }
    outError = QStringLiteral("%1 already uses the shared choices.").arg(DescribeGraphBindingScope(target));
    return false;
}

bool AddGraphChoice(GraphBindings& inoutBindings,
                    const GraphBindingScope& scope,
                    const QString& key,
                    const QString& rootPath,
                    QString& outError)
{
    if (RequirePresent(inoutBindings, outError) == false)
    {
        return false;
    }
    GraphBindings candidate = inoutBindings;
    if (candidate.IsKnownGraph(key) == false)
    {
        if (rootPath.isEmpty() == true || key.isEmpty() == true)
        {
            outError = QStringLiteral("Choose a project graph root to add.");
            return false;
        }
        const QString existing = candidate.FindKey(rootPath);
        if (existing.isEmpty() == false)
        {
            outError = QStringLiteral("%1 is already declared as %2. Add %2 instead.").arg(rootPath, existing);
            return false;
        }
        DeclareGraphRoot(candidate, key, rootPath);
    }
    GraphBindingChoice* choiceOrNull = FindOwnChoiceOrNull(candidate, scope);
    if (choiceOrNull == nullptr)
    {
        outError = QStringLiteral("%1 uses the shared choices. Choose Customize first, or edit the shared choices.")
                       .arg(DescribeGraphBindingScope(scope));
        return false;
    }
    if (choiceOrNull->Allowed.contains(key) == true)
    {
        outError = QStringLiteral("%1 can already select %2.").arg(DescribeGraphBindingScope(scope), key);
        return false;
    }
    choiceOrNull->Allowed.append(key);
    inoutBindings = foundation::Move(candidate);
    return true;
}

bool RemoveGraphChoice(GraphBindings& inoutBindings,
                       const GraphBindingScope& scope,
                       const QString& key,
                       QString& outError)
{
    GraphBindingChoice* choiceOrNull = FindOwnChoiceOrNull(inoutBindings, scope);
    if (choiceOrNull == nullptr || choiceOrNull->Allowed.contains(key) == false)
    {
        outError = QStringLiteral("%1 does not list %2.").arg(DescribeGraphBindingScope(scope), key);
        return false;
    }
    if (choiceOrNull->Allowed.size() == 1)
    {
        outError = QStringLiteral("%1 is the only choice of %2. Add another graph and make it the default first.")
                       .arg(key, DescribeGraphBindingScope(scope));
        return false;
    }
    if (choiceOrNull->DefaultGraph == key)
    {
        outError = QStringLiteral("%1 is the default of %2. Make another graph the default first.")
                       .arg(key, DescribeGraphBindingScope(scope));
        return false;
    }
    choiceOrNull->Allowed.removeAll(key);
    return true;
}

bool SetDefaultGraphChoice(GraphBindings& inoutBindings,
                           const GraphBindingScope& scope,
                           const QString& key,
                           const QString& configuration,
                           QString& outError)
{
    GraphBindingChoice* choiceOrNull = FindOwnChoiceOrNull(inoutBindings, scope);
    if (choiceOrNull == nullptr || choiceOrNull->Allowed.contains(key) == false)
    {
        outError =
            QStringLiteral("Add %1 to %2 before making it the default.").arg(key, DescribeGraphBindingScope(scope));
        return false;
    }
    if (configuration.isEmpty() == true)
    {
        outError = QStringLiteral("Choose a configuration of %1 to start with.").arg(key);
        return false;
    }
    if (choiceOrNull->DefaultGraph == key && choiceOrNull->DefaultConfiguration == configuration)
    {
        outError = QStringLiteral("%1 / %2 is already the default.").arg(key, configuration);
        return false;
    }
    choiceOrNull->DefaultGraph = key;
    choiceOrNull->DefaultConfiguration = configuration;
    return true;
}

bool RetargetGraphBinding(GraphBindings& inoutBindings,
                          const GraphBindingScope& from,
                          const GraphBindingScope& to,
                          QString& outError)
{
    if (to.IsShared() == true || inoutBindings.FindRowOrNull(to) != nullptr)
    {
        outError = QStringLiteral("%1 already has its own choices. Choose a target without a row.")
                       .arg(DescribeGraphBindingScope(to));
        return false;
    }
    for (GraphBindingRow& row : inoutBindings.Targets)
    {
        if (row.Target == from)
        {
            row.Target = to;
            return true;
        }
    }
    outError = QStringLiteral("%1 has no row to move.").arg(DescribeGraphBindingScope(from));
    return false;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a graph key, then the root path it names
bool RebindGraphRoot(GraphBindings& inoutBindings, const QString& key, const QString& rootPath, QString& outError)
{
    const QString existing = inoutBindings.FindKey(rootPath);
    if (existing.isEmpty() == false)
    {
        outError = QStringLiteral("%1 is already declared as %2.").arg(rootPath, existing);
        return false;
    }
    for (GraphBindingRoot& root : inoutBindings.Graphs)
    {
        if (root.Key == key)
        {
            root.Path = rootPath;
            return true;
        }
    }
    outError = QStringLiteral("%1 is not a declared project graph.").arg(key);
    return false;
}

bool RemoveGraphRoot(GraphBindings& inoutBindings, const QString& key, QString& outError)
{
    QVector<GraphBindingScope> blocking;
    const auto inspect = [&blocking, &key](const GraphBindingScope& scope, const GraphBindingChoice& choice) {
        if (choice.DefaultGraph == key || (choice.Allowed.size() == 1 && choice.Allowed.first() == key))
        {
            blocking.append(scope);
        }
    };
    inspect({}, inoutBindings.Shared);
    for (const GraphBindingRow& row : inoutBindings.Targets)
    {
        inspect(row.Target, row.Choice);
    }
    if (blocking.isEmpty() == false)
    {
        outError = QStringLiteral("%1 starts these lists. Choose another default for each first:\n%2")
                       .arg(key, DescribeGraphBindingScopes(blocking));
        return false;
    }
    bool isDeclared = false;
    for (qsizetype i = 0; i < inoutBindings.Graphs.size(); ++i)
    {
        if (inoutBindings.Graphs.at(i).Key == key)
        {
            inoutBindings.Graphs.removeAt(i);
            isDeclared = true;
            break;
        }
    }
    if (isDeclared == false)
    {
        outError = QStringLiteral("%1 is not a declared project graph.").arg(key);
        return false;
    }
    inoutBindings.Shared.Allowed.removeAll(key);
    for (GraphBindingRow& row : inoutBindings.Targets)
    {
        row.Choice.Allowed.removeAll(key);
    }
    return true;
}

QVector<GraphBindingUse>
FindGraphBindingUses(const GraphBindings& bindings, const QString& key, const QVector<GraphBindingScope>& knownTargets)
{
    QVector<GraphBindingUse> uses;
    const auto add = [&uses, &key](const GraphBindingScope& scope, const GraphBindingChoice& choice, bool isInherited) {
        if (choice.Allowed.contains(key) == true)
        {
            const bool isDefault = choice.DefaultGraph == key;
            uses.append(GraphBindingUse
            {
                .Scope = scope,
                .IsInherited = isInherited,
                .IsDefault = isDefault,
                .Configuration = isDefault == true ? choice.DefaultConfiguration : QString(),
            });
        }
    };
    add({}, bindings.Shared, false);
    for (const GraphBindingRow& row : bindings.Targets)
    {
        add(row.Target, row.Choice, false);
    }
    for (const GraphBindingScope& target : knownTargets)
    {
        if (bindings.FindRowOrNull(target) == nullptr)
        {
            add(target, bindings.Shared, true);
        }
    }
    return uses;
}

QVector<GraphBindingScope>
FindGraphConfigurationUses(const GraphBindings& bindings, const QString& key, const QString& configuration)
{
    QVector<GraphBindingScope> scopes;
    if (bindings.IsPresent == false)
    {
        return scopes;
    }
    if (bindings.Shared.DefaultGraph == key && bindings.Shared.DefaultConfiguration == configuration)
    {
        scopes.append(GraphBindingScope{});
    }
    for (const GraphBindingRow& row : bindings.Targets)
    {
        if (row.Choice.DefaultGraph == key && row.Choice.DefaultConfiguration == configuration)
        {
            scopes.append(row.Target);
        }
    }
    return scopes;
}

QStringList FindGraphRootsAt(const GraphBindings& bindings, const QString& path)
{
    QStringList keys;
    if (path.isEmpty() == true)
    {
        return keys;
    }
    for (const GraphBindingRoot& root : bindings.Graphs)
    {
        if (root.Path == path || root.Path.startsWith(path + QLatin1Char('/')) == true)
        {
            keys.append(root.Key);
        }
    }
    return keys;
}

QString GetAvailableGraphKey(const GraphBindings& bindings, const QString& proposedKey)
{
    const auto isTaken = [&bindings](const QString& key) {
        for (const GraphBindingRoot& root : bindings.Graphs)
        {
            if (root.Key.compare(key, Qt::CaseInsensitive) == 0)
            {
                return true;
            }
        }
        return key.compare(GetEngineRasterGraphKey(), Qt::CaseInsensitive) == 0;
    };
    QString key = proposedKey;
    for (foundation::int32 suffix = 2; isTaken(key) == true; ++suffix)
    {
        key = proposedKey + QLatin1Char('-') + QString::number(suffix);
    }
    return key;
}

QString ProposeGraphKey(const GraphBindings& bindings, const GraphBindingProject& project, const QString& rootPath)
{
    QString declared = bindings.FindKey(rootPath);
    if (declared.isEmpty() == false)
    {
        return declared;
    }
    const GraphBindingRootInfo* infoOrNull = project.FindRootByPathOrNull(rootPath);
    return GetAvailableGraphKey(bindings,
                                infoOrNull != nullptr && infoOrNull->Key.isEmpty() == false
                                    ? infoOrNull->Key
                                    : MakeGraphKey(GetGraphFolderName(rootPath)));
}

QString DescribeGraphBindingScopes(const QVector<GraphBindingScope>& scopes)
{
    QStringList lines;
    for (const GraphBindingScope& scope : scopes)
    {
        lines.append(DescribeGraphBindingScope(scope));
    }
    return lines.join(QLatin1Char('\n'));
}

GraphBindingPlan
PlanGraphBinding(const GraphBindings& bindings, const GraphBindingProject& project, const GraphBindingRequest& request)
{
    GraphBindingPlan plan;
    const GraphBindings base = bindings.IsPresent == true ? bindings : project.Proposal;
    plan.Result = base;
    plan.Result.IsPresent = true;
    GraphBindings& result = plan.Result;
    if (request.Key.isEmpty() == true)
    {
        plan.Error = QStringLiteral("Choose a graph to bind.");
        return plan;
    }
    if (result.IsKnownGraph(request.Key) == false)
    {
        const QString existing = result.FindKey(request.RootPath);
        if (request.RootPath.isEmpty() == true || existing.isEmpty() == false)
        {
            plan.Error = existing.isEmpty() == true
                             ? QStringLiteral("Open the graph's package root (main.lurender.json) to bind it.")
                             : QStringLiteral("%1 is already declared as %2.").arg(request.RootPath, existing);
            return plan;
        }
        DeclareGraphRoot(result, request.Key, request.RootPath);
    }
    if (request.Selected.isEmpty() == true)
    {
        plan.Error = QStringLiteral("Select at least one World, scene or the shared choices.");
        return plan;
    }
    QString configuration = request.Configuration;
    if (request.ShouldMakeDefault == true && configuration.isEmpty() == true)
    {
        configuration = GetRootDefaultConfiguration(project, result, request.Key);
        if (configuration.isEmpty() == true)
        {
            plan.Error = QStringLiteral("Choose the configuration %1 starts with.").arg(request.Key);
            return plan;
        }
    }

    const bool isSharedSelected = ContainsScope(request.Selected, GraphBindingScope{});
    const bool doesSharedLose =
        request.IsExclusive == true && isSharedSelected == false && base.Shared.Allowed.contains(request.Key) == true;
    const bool isAllowedBySharedAfter =
        (base.Shared.Allowed.contains(request.Key) == true || isSharedSelected == true) && doesSharedLose == false;
    // A selected target that inherits keeps inheriting when the shared choices already give it the requested
    // result. Otherwise it gets its own row, starting from its current (shared) choices, so nothing else changes.
    for (const GraphBindingScope& scope : request.Selected)
    {
        if (scope.IsShared() == true || result.FindRowOrNull(scope) != nullptr)
        {
            continue;
        }
        const bool hasSameDefault =
            request.ShouldMakeDefault == false || isSharedSelected == true ||
            (base.Shared.DefaultGraph == request.Key && base.Shared.DefaultConfiguration == configuration);
        if (isAllowedBySharedAfter == false || hasSameDefault == false)
        {
            result.Targets.append(GraphBindingRow{ .Target = scope, .Choice = base.Shared });
        }
    }
    for (const GraphBindingScope& scope : request.Selected)
    {
        GraphBindingChoice* choiceOrNull = FindOwnChoiceOrNull(result, scope);
        if (choiceOrNull == nullptr)
        {
            continue;
        }
        if (choiceOrNull->Allowed.contains(request.Key) == false)
        {
            choiceOrNull->Allowed.append(request.Key);
        }
        if (request.ShouldMakeDefault == true)
        {
            choiceOrNull->DefaultGraph = request.Key;
            choiceOrNull->DefaultConfiguration = configuration;
        }
    }
    if (request.IsExclusive == true)
    {
        QVector<GraphBindingScope> owners;
        if (isSharedSelected == false)
        {
            owners.append(GraphBindingScope{});
        }
        for (const GraphBindingRow& row : result.Targets)
        {
            if (ContainsScope(request.Selected, row.Target) == false)
            {
                owners.append(row.Target);
            }
        }
        for (const GraphBindingScope& scope : owners)
        {
            GraphBindingChoice* choiceOrNull = FindOwnChoiceOrNull(result, scope);
            if (choiceOrNull == nullptr || choiceOrNull->Allowed.contains(request.Key) == false)
            {
                continue;
            }
            choiceOrNull->Allowed.removeAll(request.Key);
            if (choiceOrNull->DefaultGraph != request.Key && choiceOrNull->Allowed.isEmpty() == false)
            {
                continue;
            }
            QString replacement;
            for (const QPair<QString, QString>& item : request.Replacements)
            {
                if (item.first == GetGraphBindingScopeKey(scope))
                {
                    replacement = item.second;
                }
            }
            const QString replacementConfiguration = GetRootDefaultConfiguration(project, result, replacement);
            if (replacement.isEmpty() == true || replacement == request.Key ||
                result.IsKnownGraph(replacement) == false || replacementConfiguration.isEmpty() == true)
            {
                plan.MissingReplacements.append(scope);
                continue;
            }
            if (choiceOrNull->Allowed.contains(replacement) == false)
            {
                choiceOrNull->Allowed.append(replacement);
            }
            choiceOrNull->DefaultGraph = replacement;
            choiceOrNull->DefaultConfiguration = replacementConfiguration;
        }
    }

    // Report every scope whose access or starting choice changes, including targets that only inherit.
    QVector<GraphBindingScope> scopes{GraphBindingScope{}};
    const auto addScope = [&scopes](const GraphBindingScope& scope) {
        if (ContainsScope(scopes, scope) == false)
        {
            scopes.append(scope);
        }
    };
    for (const GraphBindingRow& row : base.Targets)
    {
        addScope(row.Target);
    }
    for (const GraphBindingRow& row : result.Targets)
    {
        addScope(row.Target);
    }
    for (const GraphBindingScope& target : project.GetTargets())
    {
        addScope(target);
    }
    const bool doesSharedNeedReplacement = ContainsScope(plan.MissingReplacements, GraphBindingScope{});
    for (const GraphBindingScope& scope : scopes)
    {
        const GraphBindingChoice& before = base.GetEffectiveChoice(scope);
        const GraphBindingChoice& after = result.GetEffectiveChoice(scope);
        GraphBindingChange change;
        change.Scope = scope;
        change.IsInheritedBefore = scope.IsShared() == false && base.FindRowOrNull(scope) == nullptr;
        change.IsInheritedAfter = scope.IsShared() == false && result.FindRowOrNull(scope) == nullptr;
        change.WasAvailable = before.Allowed.contains(request.Key);
        change.IsAvailable = after.Allowed.contains(request.Key);
        change.DefaultBefore = DescribeDefault(before);
        change.DefaultAfter = DescribeDefault(after);
        change.IsReplacementNeeded = ContainsScope(plan.MissingReplacements, scope) == true ||
                                     (change.IsInheritedAfter == true && doesSharedNeedReplacement == true);
        if (change.WasAvailable != change.IsAvailable || change.DefaultBefore != change.DefaultAfter ||
            change.IsInheritedBefore != change.IsInheritedAfter || change.IsReplacementNeeded == true)
        {
            plan.Changes.append(change);
        }
    }
    return plan;
}
} // namespace ludus::editor
