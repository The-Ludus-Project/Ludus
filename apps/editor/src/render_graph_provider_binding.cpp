#include "internal/render_graph_provider_binding.h"

#include "internal/render_graph_options.h"
#include "internal/render_graph_pipeline_node.h"
#include "internal/render_graph_shader_includes.h"

#include <ludus/foundation/base/core.h>

#include <utility>

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QList>
#include <QMap>
#include <QRegularExpression>

namespace ludus::editor
{
namespace
{
/// Declaration limits mirrored from ludus_tools.render_graph_query_slots.
constexpr qsizetype MAX_QUERY_SLOTS = 8;
constexpr qsizetype MAX_QUERY_PROVIDERS = 8;
constexpr qsizetype MAX_OPTION_VALUES = LUDUS_EDITOR_OPTIONS_MAX_VALUES;
/// Digits of a source revision that identify it in a comment.
constexpr qsizetype SHORT_REVISION_LENGTH = 12;

qsizetype FindRecord(const QJsonArray& records, const QString& identity)
{
    for (qsizetype index = 0; index < records.size(); ++index)
    {
        if (records.at(index).toObject().value(QStringLiteral("id")).toString() == identity)
        {
            return index;
        }
    }
    return -1;
}

bool IsQueryIdentifier(const QString& name)
{
    static const QRegularExpression IDENTIFIER(QStringLiteral("\\A[A-Za-z][A-Za-z0-9_]{0,62}\\z"));
    return IDENTIFIER.match(name).hasMatch();
}

bool ReadManifest(const RenderGraphSnapshot& snapshot, const QString& file, QJsonObject& outManifest, QString& outError)
{
    const QJsonDocument parsed = QJsonDocument::fromJson(snapshot.Files.value(file));
    if (parsed.isObject() == false)
    {
        outError =
            QStringLiteral("'%1' is missing or is not valid JSON. Repair it in Source, then try again.").arg(file);
        return false;
    }
    outManifest = parsed.object();
    return true;
}

/// Declare the slot and provider a choice needs; outProvider is the bound provider ID.
RenderGraphDocumentStatus
DeclareProvider(QJsonObject& inoutManifest, const QueryProviderChoice& choice, QString& outProvider, QString& outError)
{
    const QString slotsKey = QStringLiteral("query_slots");
    const QString providersKey = QStringLiteral("providers");
    const QString defaultKey = QStringLiteral("default");
    QJsonArray slots = inoutManifest.value(slotsKey).toArray();
    qsizetype slotIndex = FindRecord(slots, choice.SlotId);
    if (slotIndex < 0)
    {
        if (choice.Slot.value(QStringLiteral("id")).toString() != choice.SlotId || choice.SlotId.isEmpty() == true)
        {
            outError = QStringLiteral("The manifest no longer declares query slot '%1'. Refresh the Algorithm Library "
                                      "and choose again.")
                           .arg(choice.SlotId);
            return RenderGraphDocumentStatus::Conflict;
        }
        if (slots.size() >= MAX_QUERY_SLOTS)
        {
            outError = QStringLiteral("The manifest already declares %1 query slots, the limit. Remove an unused slot "
                                      "from query_slots first.")
                           .arg(MAX_QUERY_SLOTS);
            return RenderGraphDocumentStatus::Capacity;
        }
        slots.append(choice.Slot);
        slotIndex = slots.size() - 1;
    }
    QJsonObject slot = slots.at(slotIndex).toObject();
    QJsonArray providers = slot.value(providersKey).toArray();
    outProvider = choice.Provider;
    if (outProvider.isEmpty() == false)
    {
        if (FindRecord(providers, outProvider) < 0)
        {
            outError = QStringLiteral("Query slot '%1' no longer declares provider '%2'. Refresh the Algorithm Library "
                                      "and choose again.")
                           .arg(choice.SlotId, outProvider);
            return RenderGraphDocumentStatus::Conflict;
        }
    }
    else
    {
        outProvider = choice.Declaration.value(QStringLiteral("id")).toString();
        if (IsQueryIdentifier(outProvider) == false)
        {
            outError = QStringLiteral("Enter a provider ID that starts with a letter and uses at most 63 letters, "
                                      "digits and underscores.");
            return RenderGraphDocumentStatus::InvalidEdit;
        }
        if (FindRecord(providers, outProvider) >= 0)
        {
            outError = QStringLiteral("Query slot '%1' already has a provider '%2'. Choose another provider ID.")
                           .arg(choice.SlotId, outProvider);
            return RenderGraphDocumentStatus::Conflict;
        }
        if (providers.size() >= MAX_QUERY_PROVIDERS)
        {
            outError = QStringLiteral("Query slot '%1' already declares %2 providers, the limit. Remove an unused "
                                      "provider from the slot first.")
                           .arg(choice.SlotId)
                           .arg(MAX_QUERY_PROVIDERS);
            return RenderGraphDocumentStatus::Capacity;
        }
        // A second provider makes an implied choice ambiguous. Keep what passes without a choice bind now.
        if (slot.contains(defaultKey) == false && providers.size() <= 1)
        {
            slot.insert(defaultKey,
                        providers.isEmpty() == true
                            ? outProvider
                            : providers.first().toObject().value(QStringLiteral("id")).toString());
        }
        providers.append(choice.Declaration);
        slot.insert(providersKey, providers);
    }
    slots.replace(slotIndex, slot);
    inoutManifest.insert(slotsKey, slots);
    return RenderGraphDocumentStatus::Ok;
}

/// Set one invocation field, through this use's override when a public option exposes it.
bool SetInvocationField(QJsonObject& inoutNode,
                        const QString& field,
                        const QString& value,
                        bool canAddOptionValue,
                        QString& outError)
{
    const QString target = QStringLiteral("invocation.") + field;
    QJsonArray options = inoutNode.value(QStringLiteral("options")).toArray();
    for (qsizetype index = 0; index < options.size(); ++index)
    {
        QJsonObject option = options.at(index).toObject();
        if (option.value(QStringLiteral("target")).toString() != target)
        {
            continue;
        }
        const QString identity = option.value(QStringLiteral("id")).toString();
        QJsonArray values = option.value(QStringLiteral("values")).toArray();
        if (values.contains(value) == false)
        {
            if (canAddOptionValue == false || values.size() >= MAX_OPTION_VALUES)
            {
                outError =
                    QStringLiteral("Public option '%1' sets %2 and does not offer '%3'. Edit or remove the option "
                                   "in the node's Public options, then bind again.")
                        .arg(identity, target, value);
                return false;
            }
            values.append(value);
            option.insert(QStringLiteral("values"), values);
            options.replace(index, option);
            inoutNode.insert(QStringLiteral("options"), options);
        }
        QJsonObject overrides = inoutNode.value(QStringLiteral("overrides")).toObject();
        overrides.insert(identity, value);
        inoutNode.insert(QStringLiteral("overrides"), overrides);
        return true;
    }
    QJsonObject invocation = inoutNode.value(QStringLiteral("invocation")).toObject();
    invocation.insert(field, value);
    inoutNode.insert(QStringLiteral("invocation"), invocation);
    return true;
}

/// Whether binding slot and provider invalidates a public option of node.
bool IsConflictingOption(const QJsonObject& node, // NOLINT(bugprone-easily-swappable-parameters): node, then option
                         const QJsonObject& option,
                         const QString& slot,
                         const QString& provider)
{
    const QString target = option.value(QStringLiteral("target")).toString();
    const QJsonArray values = option.value(QStringLiteral("values")).toArray();
    if (target == QStringLiteral("invocation.type"))
    {
        return values.contains(QStringLiteral("RayTracing"));
    }
    if (target == QStringLiteral("invocation.traversal") || target == QStringLiteral("invocation.query_slot"))
    {
        // Every offered value must resolve, and one binding cannot serve a second traversal or slot.
        const QString kept = target == QStringLiteral("invocation.traversal") ? QStringLiteral("Provider") : slot;
        return values != QJsonArray{kept};
    }
    if (target == QStringLiteral("invocation.query_provider"))
    {
        QJsonObject effective;
        QString error;
        static_cast<void>(ResolveRenderGraphPipelineOptions(node, effective, error));
        const QString previous =
            effective.value(QStringLiteral("invocation")).toObject().value(QStringLiteral("query_slot")).toString();
        return previous != slot || (values.contains(provider) == false && values.size() >= MAX_OPTION_VALUES);
    }
    return target == QStringLiteral("invocation.traversal_source");
}

/// Remove option from node's declarations or use, then every configuration option that forwards it and every
/// Subgraph use that sets one of those. Each removal is described in outRemoved.
void RemovePublicOption(QMap<QString, QByteArray>& inoutFiles,
                        const RenderGraphNodeSelection& owner,
                        const QString& option,
                        QStringList& outRemoved)
{
    const QString optionsKey = QStringLiteral("options");
    const QString overridesKey = QStringLiteral("overrides");
    QList<std::pair<RenderGraphNodeSelection, QString>> pending{{owner, option}};
    for (qsizetype index = 0; index < pending.size(); ++index)
    {
        const RenderGraphNodeSelection node = pending.at(index).first;
        const QString identity = pending.at(index).second;
        const QString label = QStringLiteral("%1 / %2 / %3").arg(node.File, node.Configuration, node.Node);
        QJsonObject graph = QJsonDocument::fromJson(inoutFiles.value(node.File)).object();
        QJsonArray configurations = graph.value(QStringLiteral("configurations")).toArray();
        const qsizetype configurationIndex = FindRecord(configurations, node.Configuration);
        if (configurationIndex < 0)
        {
            continue;
        }
        QJsonObject configuration = configurations.at(configurationIndex).toObject();
        QJsonArray nodes = configuration.value(QStringLiteral("nodes")).toArray();
        const qsizetype nodeIndex = FindRecord(nodes, node.Node);
        if (nodeIndex < 0)
        {
            continue;
        }
        QJsonObject record = nodes.at(nodeIndex).toObject();
        QJsonArray declarations = record.value(optionsKey).toArray();
        const qsizetype declared = FindRecord(declarations, identity);
        if (declared >= 0)
        {
            outRemoved.append(QStringLiteral("%1: public option %2").arg(label, identity));
            declarations.removeAt(declared);
            record.insert(optionsKey, declarations);
            if (declarations.isEmpty() == true)
            {
                record.remove(optionsKey);
            }
        }
        QJsonObject overrides = record.value(overridesKey).toObject();
        if (overrides.contains(identity) == true)
        {
            outRemoved.append(
                QStringLiteral("%1: %2 = %3").arg(label, identity, overrides.value(identity).toVariant().toString()));
            overrides.remove(identity);
            record.insert(overridesKey, overrides);
            if (overrides.isEmpty() == true)
            {
                record.remove(overridesKey);
            }
        }
        nodes.replace(nodeIndex, record);
        configuration.insert(QStringLiteral("nodes"), nodes);
        QJsonArray forwarded = configuration.value(optionsKey).toArray();
        QStringList forwardedIdentities;
        for (qsizetype number = forwarded.size() - 1; number >= 0; --number)
        {
            const QJsonObject candidate = forwarded.at(number).toObject();
            if (candidate.value(QStringLiteral("target")).toString() == node.Node + QLatin1Char('.') + identity)
            {
                forwardedIdentities.append(candidate.value(QStringLiteral("id")).toString());
                outRemoved.append(QStringLiteral("%1 / %2: public option %3")
                                      .arg(node.File, node.Configuration, forwardedIdentities.constLast()));
                forwarded.removeAt(number);
            }
        }
        if (forwardedIdentities.isEmpty() == false)
        {
            configuration.insert(optionsKey, forwarded);
            if (forwarded.isEmpty() == true)
            {
                configuration.remove(optionsKey);
            }
        }
        configurations.replace(configurationIndex, configuration);
        graph.insert(QStringLiteral("configurations"), configurations);
        inoutFiles.insert(node.File, EncodeCanonicalJson(graph));
        if (forwardedIdentities.isEmpty() == true)
        {
            continue;
        }
        for (QMap<QString, QByteArray>::const_iterator file = inoutFiles.constBegin(); file != inoutFiles.constEnd();
             ++file)
        {
            if (file.key().endsWith(QStringLiteral(".lurender.json")) == false)
            {
                continue;
            }
            const QJsonArray callers =
                QJsonDocument::fromJson(file.value()).object().value(QStringLiteral("configurations")).toArray();
            for (const QJsonValueConstRef callerConfiguration : callers)
            {
                const QJsonObject caller = callerConfiguration.toObject();
                for (const QJsonValueConstRef callerNode : caller.value(QStringLiteral("nodes")).toArray())
                {
                    const QJsonObject use = callerNode.toObject();
                    if (use.value(QStringLiteral("kind")).toString() != QStringLiteral("Subgraph") ||
                        use.value(QStringLiteral("asset")).toString() != node.File ||
                        use.value(QStringLiteral("configuration")).toString() != node.Configuration)
                    {
                        continue;
                    }
                    for (const QString& forwardedIdentity : forwardedIdentities)
                    {
                        const std::pair<RenderGraphNodeSelection, QString> next{
                            {file.key(),
                             caller.value(QStringLiteral("id")).toString(),
                             use.value(QStringLiteral("id")).toString()},
                            forwardedIdentity};
                        if (pending.contains(next) == false)
                        {
                            pending.append(next);
                        }
                    }
                }
            }
        }
    }
}

QJsonObject FindGraphNode(const QMap<QString, QByteArray>& files, const RenderGraphNodeSelection& selection)
{
    const QJsonArray configurations =
        QJsonDocument::fromJson(files.value(selection.File)).object().value(QStringLiteral("configurations")).toArray();
    const qsizetype configurationIndex = FindRecord(configurations, selection.Configuration);
    if (configurationIndex < 0)
    {
        return {};
    }
    const QJsonArray nodes = configurations.at(configurationIndex).toObject().value(QStringLiteral("nodes")).toArray();
    const qsizetype nodeIndex = FindRecord(nodes, selection.Node);
    return nodeIndex < 0 ? QJsonObject{} : nodes.at(nodeIndex).toObject();
}

/// An operation belongs to a manifest program shared by every caller. Leave the graph and traversal alone.
bool BindOperation(QJsonObject& inoutManifest, const QJsonObject& node, const QJsonObject& choice, QString& outError)
{
    QJsonObject effective;
    if (ResolveRenderGraphPipelineOptions(node, effective, outError) == false)
    {
        return false;
    }
    const QString programId = choice.value(QStringLiteral("program")).toString();
    bool hasCaller = false;
    for (const QJsonValueConstRef value : effective.value(QStringLiteral("shaders")).toArray())
    {
        const QJsonObject shader = value.toObject();
        if (shader.value(QStringLiteral("stage")).toString() == QStringLiteral("compute") &&
            shader.value(QStringLiteral("program")).toString() == programId)
        {
            hasCaller = true;
        }
    }

    QJsonArray programs = inoutManifest.value(QStringLiteral("programs")).toArray();
    const qsizetype index = FindRecord(programs, programId);
    const QJsonArray operations = inoutManifest.value(QStringLiteral("operations")).toArray();
    const qsizetype declaration = FindRecord(operations, choice.value(QStringLiteral("operation")).toString());
    const QJsonObject before = choice.value(QStringLiteral("before")).toObject();
    const QJsonObject after = choice.value(QStringLiteral("after")).toObject();
    outError = QStringLiteral("The binding for %1 changed or is unavailable. Refresh the Algorithm Library and "
                              "select a compatible provider.")
                   .arg(programId);
    if (hasCaller == false || effective.value(QStringLiteral("kind")).toString() != QStringLiteral("ComputePipeline") ||
        choice.value(QStringLiteral("is_compatible")).toBool() == false || index < 0 || declaration < 0 ||
        before.isEmpty() == true || after.isEmpty() == true)
    {
        return false;
    }
    const QJsonObject operation = operations.at(declaration).toObject();
    QJsonObject program = programs.at(index).toObject();
    if (program.value(QStringLiteral("stage")).toString() != QStringLiteral("compute") ||
        program.value(QStringLiteral("operation")).toObject() != before ||
        operation.value(QStringLiteral("cardinality")).toString() != QStringLiteral("Exclusive") ||
        FindRecord(operation.value(QStringLiteral("providers")).toArray(),
                   choice.value(QStringLiteral("provider")).toString()) < 0)
    {
        return false;
    }
    for (const QString& field : {QStringLiteral("id"), QStringLiteral("version"), QStringLiteral("scene_role")})
    {
        if (before.value(field) != after.value(field))
        {
            return false;
        }
    }
    program.insert(QStringLiteral("operation"), after);
    programs.replace(index, program);
    inoutManifest.insert(QStringLiteral("programs"), programs);
    outError.clear();
    return true;
}

/// Remove every public option of caller that the binding invalidates, with its uses.
QStringList RemoveConflictingOptions(QMap<QString, QByteArray>& inoutFiles,
                                     const RenderGraphNodeSelection& caller,
                                     const QString& slot,
                                     const QString& provider)
{
    QStringList removed;
    const QJsonObject node = FindGraphNode(inoutFiles, caller);
    for (const QJsonValueConstRef value : node.value(QStringLiteral("options")).toArray())
    {
        const QJsonObject option = value.toObject();
        if (IsConflictingOption(node, option, slot, provider) == true)
        {
            RemovePublicOption(inoutFiles, caller, option.value(QStringLiteral("id")).toString(), removed);
        }
    }
    return removed;
}

bool BindNode(QJsonObject& inoutNode, const QString& slot, const QString& provider, QString& outError)
{
    if (UsesRayLaunch(inoutNode) == false)
    {
        outError = QStringLiteral("Select a ray pipeline or scene compute node: only a scene ray pass binds a query "
                                  "provider.");
        return false;
    }
    QJsonObject effective;
    if (ResolveRenderGraphPipelineOptions(inoutNode, effective, outError) == false)
    {
        return false;
    }
    const QJsonObject previous = effective.value(QStringLiteral("invocation")).toObject();
    if (previous.value(QStringLiteral("type")).toString() == QStringLiteral("RayTracing"))
    {
        outError = QStringLiteral("This node runs as Hardware RT, which owns its traversal. Set Invocation type to "
                                  "Compute pipeline in the node's Details, then bind a provider.");
        return false;
    }
    const bool isSameSlot = previous.value(QStringLiteral("query_slot")).toString() == slot;
    if (SetInvocationField(inoutNode, QStringLiteral("traversal"), QStringLiteral("Provider"), false, outError) ==
            false ||
        SetInvocationField(inoutNode, QStringLiteral("query_slot"), slot, false, outError) == false ||
        SetInvocationField(inoutNode, QStringLiteral("query_provider"), provider, isSameSlot, outError) == false)
    {
        return false;
    }
    QJsonObject invocation = inoutNode.value(QStringLiteral("invocation")).toObject();
    invocation.remove(QStringLiteral("traversal_source"));
    inoutNode.insert(QStringLiteral("invocation"), invocation);
    return true;
}

/// Replace the example's opening comment, which describes the engine implementation, and its struct name.
QByteArray MakeProviderSource(const QueryProviderDraft& draft)
{
    QString text = QString::fromUtf8(draft.ExampleText);
    const qsizetype guard = text.indexOf(QStringLiteral("#pragma once"));
    if (guard > 0)
    {
        text.remove(0, guard);
    }
    static const QString WORD = QStringLiteral("\\b%1\\b");
    text.replace(QRegularExpression(WORD.arg(QRegularExpression::escape(draft.ExampleType))), draft.Type);
    return QStringLiteral("// Project-owned query provider copied from %1 (source revision %2).\n"
                          "// Edit it freely: the original is unchanged.\n%3")
        .arg(draft.ExampleId, draft.ExampleRevision.left(SHORT_REVISION_LENGTH), text)
        .toUtf8();
}
} // namespace

QStringList ListProviderBindingRemovals(const RenderGraphSnapshot& snapshot,
                                        const RenderGraphNodeSelection& caller,
                                        const QueryProviderChoice& choice)
{
    if (choice.Operation.isEmpty() == false)
    {
        return {};
    }
    QMap<QString, QByteArray> files = snapshot.Files;
    return RemoveConflictingOptions(files,
                                    caller,
                                    choice.SlotId,
                                    choice.Provider.isEmpty() == false
                                        ? choice.Provider
                                        : choice.Declaration.value(QStringLiteral("id")).toString());
}

RenderGraphDocumentStatus BindQueryProvider(RenderGraphSnapshot& inoutSnapshot,
                                            const QString& manifest,
                                            const RenderGraphNodeSelection& caller,
                                            const QueryProviderChoice& choice,
                                            QString& outError)
{
    outError.clear();
    QJsonObject build;
    if (ReadManifest(inoutSnapshot, manifest, build, outError) == false)
    {
        return RenderGraphDocumentStatus::Malformed;
    }
    if (choice.Operation.isEmpty() == false)
    {
        if (BindOperation(build, FindGraphNode(inoutSnapshot.Files, caller), choice.Operation, outError) == false)
        {
            return RenderGraphDocumentStatus::Conflict;
        }
        inoutSnapshot.Files.insert(manifest, EncodeCanonicalJson(build));
        return RenderGraphDocumentStatus::Ok;
    }
    QString provider;
    const RenderGraphDocumentStatus declared = DeclareProvider(build, choice, provider, outError);
    if (declared != RenderGraphDocumentStatus::Ok)
    {
        return declared;
    }
    QMap<QString, QByteArray> files = inoutSnapshot.Files;
    const QStringList removed = RemoveConflictingOptions(files, caller, choice.SlotId, provider);
    if (removed.isEmpty() == false && choice.ShouldRemoveOptions == false)
    {
        outError = QStringLiteral("Public options select another traversal for this pass. Bind it from the Algorithm "
                                  "Library and confirm their removal: %1.")
                       .arg(removed.join(QStringLiteral("; ")));
        return RenderGraphDocumentStatus::Conflict;
    }
    QJsonObject graph = QJsonDocument::fromJson(files.value(caller.File)).object();
    QJsonArray configurations = graph.value(QStringLiteral("configurations")).toArray();
    const qsizetype configurationIndex = FindRecord(configurations, caller.Configuration);
    QJsonObject configuration = configurations.at(configurationIndex < 0 ? 0 : configurationIndex).toObject();
    QJsonArray nodes = configuration.value(QStringLiteral("nodes")).toArray();
    const qsizetype nodeIndex = configurationIndex < 0 ? -1 : FindRecord(nodes, caller.Node);
    if (nodeIndex < 0)
    {
        outError = QStringLiteral("Node '%1' is no longer in %2 of %3. Select the pass again, then bind.")
                       .arg(caller.Node, caller.Configuration, caller.File);
        return RenderGraphDocumentStatus::NotFound;
    }
    QJsonObject node = nodes.at(nodeIndex).toObject();
    // Removing a public invocation type must not switch this pass to the type below its override.
    QJsonObject effective;
    if (ResolveRenderGraphPipelineOptions(FindGraphNode(inoutSnapshot.Files, caller), effective, outError) == false)
    {
        return RenderGraphDocumentStatus::InvalidEdit;
    }
    const QJsonValue type = effective.value(QStringLiteral("invocation")).toObject().value(QStringLiteral("type"));
    if (removed.isEmpty() == false && type.isString() == true)
    {
        QJsonObject invocation = node.value(QStringLiteral("invocation")).toObject();
        invocation.insert(QStringLiteral("type"), type);
        node.insert(QStringLiteral("invocation"), invocation);
    }
    if (BindNode(node, choice.SlotId, provider, outError) == false)
    {
        return RenderGraphDocumentStatus::InvalidEdit;
    }
    nodes.replace(nodeIndex, node);
    configuration.insert(QStringLiteral("nodes"), nodes);
    configurations.replace(configurationIndex, configuration);
    graph.insert(QStringLiteral("configurations"), configurations);
    files.insert(manifest, EncodeCanonicalJson(build));
    files.insert(caller.File, EncodeCanonicalJson(graph));
    if (ValidateRenderGraphOptionInterfaces(files, outError) == false)
    {
        return RenderGraphDocumentStatus::InvalidEdit;
    }
    inoutSnapshot.Files = foundation::Move(files);
    return RenderGraphDocumentStatus::Ok;
}

RenderGraphDocumentStatus CreateQueryProviderDraft(RenderGraphSnapshot& inoutSnapshot,
                                                   const QString& manifest,
                                                   const QueryProviderDraft& draft,
                                                   const RenderGraphNodeSelection& caller,
                                                   QString& outError)
{
    outError.clear();
    if (draft.Source.endsWith(QStringLiteral(".luslh")) == false ||
        IsProvidedRenderGraphLuslHeader(QFileInfo(draft.Source).fileName()) == true)
    {
        outError = QStringLiteral("Enter a new .luslh file name that is not an SDK header, such as "
                                  "main_shaders/my_queries.luslh.");
        return RenderGraphDocumentStatus::InvalidEdit;
    }
    if (inoutSnapshot.Files.contains(draft.Source) == true)
    {
        outError = QStringLiteral("'%1' already exists in the package. Choose another file name.").arg(draft.Source);
        return RenderGraphDocumentStatus::Conflict;
    }
    if (IsQueryIdentifier(draft.Type) == false || draft.Type == draft.ExampleType)
    {
        outError = QStringLiteral("Enter a new struct type name, other than %1, that starts with a letter and uses at "
                                  "most 63 letters, digits and underscores.")
                       .arg(draft.ExampleType);
        return RenderGraphDocumentStatus::InvalidEdit;
    }
    QJsonObject build;
    if (ReadManifest(inoutSnapshot, manifest, build, outError) == false)
    {
        return RenderGraphDocumentStatus::Malformed;
    }
    for (const QJsonValueConstRef slot : build.value(QStringLiteral("query_slots")).toArray())
    {
        for (const QJsonValueConstRef provider : slot.toObject().value(QStringLiteral("providers")).toArray())
        {
            if (provider.toObject().value(QStringLiteral("type")).toString() == draft.Type)
            {
                outError = QStringLiteral("Provider '%1' already uses the type %2. Choose another struct type name.")
                               .arg(provider.toObject().value(QStringLiteral("id")).toString(), draft.Type);
                return RenderGraphDocumentStatus::Conflict;
            }
        }
    }
    QueryProviderChoice choice
    {
        .SlotId = draft.SlotId,
        .Slot = draft.Slot,
        .Provider = {},
        .Declaration = {},
        .ShouldRemoveOptions = draft.ShouldRemoveOptions,
    };
    for (const QString& field : {QStringLiteral("resources"), QStringLiteral("requires"), QStringLiteral("profiles")})
    {
        if (draft.ExampleDeclaration.contains(field) == true)
        {
            choice.Declaration.insert(field, draft.ExampleDeclaration.value(field));
        }
    }
    choice.Declaration.insert(QStringLiteral("id"), draft.Provider);
    choice.Declaration.insert(QStringLiteral("type"), draft.Type);
    choice.Declaration.insert(QStringLiteral("source"), draft.Source);
    RenderGraphSnapshot candidate = inoutSnapshot;
    candidate.Files.insert(draft.Source, MakeProviderSource(draft));
    if (caller.Node.isEmpty() == false)
    {
        const RenderGraphDocumentStatus status = BindQueryProvider(candidate, manifest, caller, choice, outError);
        if (status != RenderGraphDocumentStatus::Ok)
        {
            return status;
        }
    }
    else
    {
        QString provider;
        const RenderGraphDocumentStatus status = DeclareProvider(build, choice, provider, outError);
        if (status != RenderGraphDocumentStatus::Ok)
        {
            return status;
        }
        candidate.Files.insert(manifest, EncodeCanonicalJson(build));
    }
    inoutSnapshot = foundation::Move(candidate);
    return RenderGraphDocumentStatus::Ok;
}

RenderGraphDocumentStatus SetQuerySlotDefault(RenderGraphSnapshot& inoutSnapshot,
                                              // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): documented IDs
                                              const QString& manifest,
                                              const QString& slot,
                                              const QString& provider,
                                              QString& outError)
{
    outError.clear();
    QJsonObject build;
    if (ReadManifest(inoutSnapshot, manifest, build, outError) == false)
    {
        return RenderGraphDocumentStatus::Malformed;
    }
    QJsonArray slots = build.value(QStringLiteral("query_slots")).toArray();
    const qsizetype index = FindRecord(slots, slot);
    QJsonObject record = slots.at(index < 0 ? 0 : index).toObject();
    if (index < 0 || FindRecord(record.value(QStringLiteral("providers")).toArray(), provider) < 0)
    {
        outError = QStringLiteral("Query slot '%1' does not declare provider '%2'. Bind or create it in the slot "
                                  "first.")
                       .arg(slot, provider);
        return RenderGraphDocumentStatus::NotFound;
    }
    record.insert(QStringLiteral("default"), provider);
    slots.replace(index, record);
    build.insert(QStringLiteral("query_slots"), slots);
    inoutSnapshot.Files.insert(manifest, EncodeCanonicalJson(build));
    return RenderGraphDocumentStatus::Ok;
}
} // namespace ludus::editor
