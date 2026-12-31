#include "internal/render_graph_provider_inventory.h"

#include <ludus/foundation/base/core.h>

#include <algorithm>

#include <QRegularExpression>
#include <QSet>

namespace ludus::editor
{
using namespace foundation;
namespace
{
/// Digits of a source revision shown in a summary; the full revision stays in the inventory.
constexpr qsizetype SHORT_REVISION_LENGTH = 12;

QString GetText(const QJsonObject& record, const char* field)
{
    return record.value(QLatin1StringView(field)).toString();
}

QStringList GetTexts(const QJsonObject& record, const char* field)
{
    return record.value(QLatin1StringView(field)).toVariant().toStringList();
}

QString JoinOrNone(const QStringList& values, const QString& none)
{
    return values.isEmpty() == true ? none : values.join(QStringLiteral(", "));
}

QString DescribeUse(const QJsonObject& instance)
{
    return QStringLiteral("%1: %2").arg(GetText(instance, "root_configuration"), GetText(instance, "instance"));
}

QJsonObject FindSlot(const QJsonObject& inventory, const QString& slot)
{
    for (const QJsonValueConstRef value : inventory.value(QStringLiteral("slots")).toArray())
    {
        if (GetText(value.toObject(), "id") == slot)
        {
            return value.toObject();
        }
    }
    return {};
}

/// The slot declaration the manifest needs when the inventory only proposes it.
QJsonObject MakeSlotDeclaration(const QJsonObject& inventory, const QString& slot)
{
    const QJsonObject record = FindSlot(inventory, slot);
    if (record.isEmpty() == true || record.value(QStringLiteral("is_declared")).toBool() == true)
    {
        return {};
    }
    QJsonObject declaration{{QStringLiteral("providers"), QJsonArray{}}};
    for (const QString& field : {QStringLiteral("id"),
                                 QStringLiteral("interface"),
                                 QStringLiteral("role"),
                                 QStringLiteral("stage"),
                                 QStringLiteral("resources")})
    {
        declaration.insert(field, record.value(field));
    }
    return declaration;
}

void AddLine(QStringList& inoutLines, const QString& label, const QString& text)
{
    if (text.isEmpty() == false)
    {
        inoutLines.append(QStringLiteral("%1: %2").arg(label, text));
    }
}

void AddKernelEvidence(QStringList& inoutLines, const QJsonObject& kernels)
{
    for (const QString& profile : kernels.keys())
    {
        AddLine(inoutLines, profile, kernels.value(profile).toVariant().toStringList().join(QLatin1Char(' ')));
    }
}
} // namespace

QList<QueryProviderCaller> ListQueryProviderCallers(const QJsonObject& inventory)
{
    QList<QueryProviderCaller> callers;
    for (const QJsonValueConstRef value : inventory.value(QStringLiteral("callers")).toArray())
    {
        const QJsonObject record = value.toObject();
        QueryProviderCaller caller;
        caller.Node = {GetText(record, "source"), GetText(record, "configuration"), GetText(record, "node")};
        caller.Slot = GetText(record, "slot");
        caller.IsBindable = record.value(QStringLiteral("is_bindable")).toBool();
        caller.Message = GetText(record, "message");
        QStringList bound;
        for (const QJsonValueConstRef instanceValue : record.value(QStringLiteral("instances")).toArray())
        {
            const QJsonObject instance = instanceValue.toObject();
            caller.Uses.append(DescribeUse(instance));
            const QJsonObject failure = instance.value(QStringLiteral("failure")).toObject();
            const QString implementation = GetText(instance, "implementation");
            if (failure.isEmpty() == false && caller.Failure.isEmpty() == true)
            {
                caller.Failure = QStringLiteral("%1 cannot resolve %2: %3")
                                     .arg(DescribeUse(instance), GetText(failure, "path"), GetText(failure, "message"));
            }
            else if (implementation.isEmpty() == false && bound.contains(implementation) == false)
            {
                bound.append(implementation);
                caller.Slot = GetText(instance, "slot");
                caller.Provider = GetText(instance, "provider");
            }
        }
        const QString traversal = GetText(record, "traversal");
        const QString state = caller.Failure.isEmpty() == false ? QStringLiteral("unresolved provider")
                              : bound.isEmpty() == false        ? bound.join(QStringLiteral(", "))
                              : traversal.isEmpty() == false    ? traversal
                                                                : QStringLiteral("Automatic");
        caller.Label = QStringLiteral("%1 / %2 / %3 — %4")
                           .arg(caller.Node.File, caller.Node.Configuration, caller.Node.Node, state);
        callers.append(caller);
    }
    return callers;
}

QList<QueryProviderRow> ListQueryProviderRows(const QJsonObject& inventory, const QueryProviderCaller* callerOrNull)
{
    QList<QueryProviderRow> rows;
    for (const QJsonValueConstRef value : inventory.value(QStringLiteral("implementations")).toArray())
    {
        const QJsonObject implementation = value.toObject();
        for (const QJsonValueConstRef compatibilityValue :
             implementation.value(QStringLiteral("compatibility")).toArray())
        {
            QueryProviderRow row;
            row.Implementation = implementation;
            row.Compatibility = compatibilityValue.toObject();
            row.Id = GetText(implementation, "id");
            row.Package = GetText(implementation, "package");
            row.Slot = GetText(row.Compatibility, "slot");
            row.Provider = GetText(row.Compatibility, "provider");
            row.IsCompatible = row.Compatibility.value(QStringLiteral("is_compatible")).toBool();
            row.IsReadOnly = implementation.value(QStringLiteral("is_read_only")).toBool();
            for (const QJsonValueConstRef declarationValue :
                 implementation.value(QStringLiteral("declarations")).toArray())
            {
                const QJsonObject declaration = declarationValue.toObject();
                if (GetText(declaration, "slot") == row.Slot && GetText(declaration, "provider") == row.Provider)
                {
                    row.IsDeclared = true;
                    row.IsDefault = declaration.value(QStringLiteral("is_default")).toBool();
                }
            }
            row.IsBound = callerOrNull != nullptr && row.IsDeclared == true && callerOrNull->Slot == row.Slot &&
                          callerOrNull->Provider == row.Provider;
            rows.append(row);
        }
    }
    for (const QJsonValueConstRef value : inventory.value(QStringLiteral("operation_choices")).toArray())
    {
        const QJsonObject operation = value.toObject();
        bool isAffected = callerOrNull == nullptr;
        for (const QJsonValueConstRef use : operation.value(QStringLiteral("callers")).toArray())
        {
            const QJsonObject instance = use.toObject();
            if (callerOrNull != nullptr && GetText(instance, "source") == callerOrNull->Node.File &&
                GetText(instance, "configuration") == callerOrNull->Node.Configuration &&
                GetText(instance, "node") == callerOrNull->Node.Node)
            {
                isAffected = true;
            }
        }
        if (isAffected == false)
        {
            continue;
        }
        QueryProviderRow row;
        row.IsOperation = true;
        row.Implementation = operation;
        row.Implementation.insert(QStringLiteral("manifest"), inventory.value(QStringLiteral("manifest")));
        row.Compatibility = operation;
        row.Id = GetText(operation, "id");
        row.Package = GetText(operation, "package");
        row.Provider = GetText(operation, "provider");
        row.Slot = QStringLiteral("%1 / %2").arg(GetText(operation, "program"), GetText(operation, "operation"));
        if (GetText(operation, "class").isEmpty() == false)
        {
            row.Slot += QStringLiteral(" / %1 / %2").arg(GetText(operation, "role"), GetText(operation, "class"));
        }
        row.IsCompatible = operation.value(QStringLiteral("is_compatible")).toBool();
        row.IsBound = callerOrNull != nullptr && operation.value(QStringLiteral("is_bound")).toBool();
        rows.append(row);
    }

    const QJsonObject collections = inventory.value(QStringLiteral("query_collections")).toObject();
    const QJsonObject groups = collections.value(QStringLiteral("operations")).toObject();
    for (const QString& role : groups.keys())
    {
        const QJsonObject group = groups.value(role).toObject();
        QueryProviderRow row;
        row.IsCollection = true;
        row.IsCompatible = true;
        row.Id = GetText(group, "id");
        row.Package = GetText(inventory, "package");
        row.Slot = role;
        row.Implementation = collections;
        row.Implementation.insert(QStringLiteral("generation"),
                                  inventory.value(QStringLiteral("published_generation")));
        rows.append(row);
    }
    std::stable_sort(rows.begin(), rows.end(), [](const QueryProviderRow& left, const QueryProviderRow& right) {
        return left.IsCompatible == true && right.IsCompatible == false;
    });
    return rows;
}

QString DescribeQueryProviderState(const QueryProviderRow& row)
{
    if (row.IsCollection == true)
    {
        return QStringLiteral("Published collection · read-only");
    }
    if (row.IsOperation == true)
    {
        return row.IsBound == true        ? QStringLiteral("Draft binding")
               : row.IsCompatible == true ? QStringLiteral("Available")
                                          : QStringLiteral("Rejected");
    }
    if (row.IsCompatible == false)
    {
        return QStringLiteral("Missing %1").arg(GetText(row.Compatibility, "requirement"));
    }
    QStringList parts;
    if (row.IsBound == true)
    {
        parts.append(QStringLiteral("Bound"));
    }
    if (row.IsDefault == true)
    {
        parts.append(QStringLiteral("slot default"));
    }
    parts.append(GetText(row.Compatibility, "state") == QStringLiteral("Passed")
                     ? QStringLiteral("compatible, source checked")
                     : QStringLiteral("compatible, source not checked"));
    return parts.join(QStringLiteral(" · "));
}

QString DescribeQueryProviderEvidence(const QueryProviderRow& row)
{
    if (row.IsCollection == true)
    {
        return GetText(row.Implementation, "generation").left(SHORT_REVISION_LENGTH);
    }
    QStringList compiled;
    for (const QJsonValueConstRef value : row.Implementation.value(QStringLiteral("compiled")).toArray())
    {
        const QJsonObject record = value.toObject();
        compiled.append(
            GetTexts(record, "profiles").join(QLatin1Char('+')) +
            (record.value(QStringLiteral("is_current")).toBool() == true ? QString() : QStringLiteral(" (stale)")));
    }
    QStringList measured;
    for (const QJsonValueConstRef value : row.Implementation.value(QStringLiteral("measured")).toArray())
    {
        const QJsonObject record = value.toObject();
        measured.append(QStringLiteral("%1 %2%3").arg(
            GetText(record, "backend"),
            GetText(record, "result"),
            record.value(QStringLiteral("is_current")).toBool() == true ? QString() : QStringLiteral(" (stale)")));
    }
    return QStringLiteral("Compiled: %1 · Measured: %2")
        .arg(JoinOrNone(compiled, QStringLiteral("not yet")), JoinOrNone(measured, QStringLiteral("no evidence")));
}

QStringList ListQueryProviderUses(const QueryProviderRow& row)
{
    QStringList uses;
    for (const QJsonValueConstRef value : row.Implementation.value(QStringLiteral("callers")).toArray())
    {
        const QString use = DescribeUse(value.toObject());
        if (uses.contains(use) == false)
        {
            uses.append(use);
        }
    }
    return uses;
}

QStringList ListQuerySlotDefaultUses(const QJsonObject& inventory, const QString& slot)
{
    QStringList uses;
    for (const QJsonValueConstRef callerValue : inventory.value(QStringLiteral("callers")).toArray())
    {
        for (const QJsonValueConstRef value : callerValue.toObject().value(QStringLiteral("instances")).toArray())
        {
            const QJsonObject instance = value.toObject();
            if (GetText(instance, "slot") == slot && GetText(instance, "choice").isEmpty() == true)
            {
                uses.append(DescribeUse(instance));
            }
        }
    }
    return uses;
}

QString DescribeQueryProvider(const QueryProviderRow& row)
{
    const QJsonObject& item = row.Implementation;
    QStringList lines{row.Id};
    if (row.IsCollection == true)
    {
        const QJsonObject group = item.value(QStringLiteral("operations")).toObject().value(row.Slot).toObject();
        const QJsonObject members = item.value(QStringLiteral("members")).toObject();
        AddLine(lines, QStringLiteral("Published generation"), GetText(item, "generation"));
        AddLine(lines, QStringLiteral("Scene role"), row.Slot);
        AddLine(lines, QStringLiteral("Stage"), GetText(item, "stage"));
        AddLine(lines, QStringLiteral("Requires"), GetTexts(item, "capabilities").join(QStringLiteral(", ")));
        AddLine(lines, QStringLiteral("Reducer"), GetText(group, "reducer"));
        AddLine(lines, QStringLiteral("Empty result"), GetText(group, "empty"));
        AddLine(lines, QStringLiteral("Failure"), GetText(group, "failure"));
        QStringList implementations;
        for (const QString& name : GetTexts(group, "providers"))
        {
            const QJsonObject member = members.value(name).toObject();
            implementations.append(GetText(member, "implementation") + QStringLiteral(" (") +
                                   JoinOrNone(GetTexts(member, "resources"), QStringLiteral("no resources")) +
                                   QLatin1Char(')'));
        }
        AddLine(lines, QStringLiteral("SDK members"), JoinOrNone(implementations, QStringLiteral("empty")));
        for (const QJsonValueConstRef value : item.value(QStringLiteral("callers")).toArray())
        {
            const QJsonObject caller = value.toObject();
            AddLine(lines,
                    GetText(caller, "program"),
                    GetText(caller, "configuration") + QStringLiteral(" / ") + GetText(caller, "caller"));
            AddLine(lines, QStringLiteral("Graph"), GetText(caller, "source"));
            AddKernelEvidence(lines, caller.value(QStringLiteral("kernels")).toObject());
        }
        lines.append(
            QStringLiteral("Read-only package inventory. Rebuild after editing the collection in the manifest."));
        return lines.join(QLatin1Char('\n'));
    }
    if (row.IsOperation == true)
    {
        AddLine(lines, QStringLiteral("Manifest program"), GetText(item, "program"));
        AddLine(lines, QStringLiteral("Project manifest"), GetText(item, "manifest"));
        AddLine(lines, QStringLiteral("Draft binding"), row.Slot);
        AddLine(lines, QStringLiteral("Dependency path"), GetText(item, "path"));
        AddLine(lines, QStringLiteral("Cause and repair"), GetText(item, "message"));
        AddLine(lines, QStringLiteral("Source"), GetText(item, "source"));
        AddLine(lines, QStringLiteral("Type"), GetText(item, "type"));
        AddLine(lines, QStringLiteral("Stage"), GetText(item, "stage"));
        AddLine(lines,
                QStringLiteral("Measure"),
                QStringLiteral("%1 (%2), %3 space")
                    .arg(GetText(item, "measure"), GetText(item, "units"), GetText(item, "space")));
        AddLine(lines, QStringLiteral("Requires"), GetTexts(item, "capabilities").join(QStringLiteral(", ")));
        AddLine(lines,
                QStringLiteral("Source check"),
                item.value(QStringLiteral("source_checked")).toBool() == false
                    ? QStringLiteral("Unavailable. Select an SDK with bin/luslc.")
                : row.IsCompatible == true ? QStringLiteral("Passed")
                                           : QStringLiteral("Binding rejected"));
        AddLine(lines, QStringLiteral("Declared targets"), GetTexts(item, "profiles").join(QStringLiteral(", ")));
        AddLine(lines, QStringLiteral("Affected callers"), ListQueryProviderUses(row).join(QLatin1Char('\n')));
        AddLine(lines, QStringLiteral("Source revision"), GetText(item, "revision"));
        AddLine(lines, QStringLiteral("Specialization"), GetText(item, "key"));
        lines.append(DescribeQueryProviderEvidence(row));
        for (const QJsonValueConstRef value : item.value(QStringLiteral("compiled")).toArray())
        {
            const QJsonObject record = value.toObject();
            AddLine(lines, QStringLiteral("Published generation"), GetText(record, "generation"));
            for (const QJsonValueConstRef target : record.value(QStringLiteral("kernels")).toArray())
            {
                AddKernelEvidence(lines, target.toObject());
            }
        }
        lines.append(QStringLiteral(
            "Binding changes every caller of this manifest program. Build to check LUSL and preview the draft."));
        return lines.join(QLatin1Char('\n'));
    }
    AddLine(lines, QStringLiteral("Summary"), GetText(item, "summary"));
    if (row.IsCompatible == false)
    {
        AddLine(lines, QStringLiteral("Not compatible with slot"), row.Slot);
        AddLine(lines, QStringLiteral("Missing requirement"), GetText(row.Compatibility, "requirement"));
        AddLine(lines, QStringLiteral("Dependency path"), GetText(row.Compatibility, "path"));
        AddLine(lines, QStringLiteral("Cause and repair"), GetText(row.Compatibility, "message"));
    }
    lines.append(QString());
    AddLine(lines,
            QStringLiteral("Owner"),
            row.IsReadOnly == true ? QStringLiteral("%1 (installed SDK, read-only)").arg(row.Package)
                                   : QStringLiteral("%1 (this project)").arg(row.Package));
    AddLine(lines, QStringLiteral("Source"), GetText(item, "source"));
    AddLine(lines, QStringLiteral("Source revision"), GetText(item, "revision").left(SHORT_REVISION_LENGTH));
    AddLine(lines, QStringLiteral("Type"), GetText(item, "type"));
    AddLine(lines, QStringLiteral("Interface"), GetText(item, "interface"));
    AddLine(lines, QStringLiteral("Interface source"), GetText(item, "interface_source"));
    AddLine(lines, QStringLiteral("Slot"), row.Slot + QLatin1Char('.') + row.Provider);
    AddLine(lines, QStringLiteral("Role"), GetText(item, "role"));
    AddLine(lines, QStringLiteral("Stage"), GetText(item, "stage"));
    AddLine(lines, QStringLiteral("Resources"), JoinOrNone(GetTexts(item, "resources"), QStringLiteral("none")));
    AddLine(lines, QStringLiteral("Requires slots"), GetTexts(item, "requires").join(QStringLiteral(", ")));
    AddLine(lines, QStringLiteral("Targets"), JoinOrNone(GetTexts(item, "profiles"), QStringLiteral("none")));
    AddLine(lines, QStringLiteral("Result"), GetText(item, "result"));
    AddLine(lines, QStringLiteral("Fixture"), GetText(item, "fixture"));
    lines.append(QString());
    const QString state = GetText(row.Compatibility, "state");
    AddLine(lines,
            QStringLiteral("Source check"),
            state == QStringLiteral("Passed")   ? QStringLiteral("passed for this draft")
            : state == QStringLiteral("Failed") ? QStringLiteral("failed for this draft")
                                                : QStringLiteral("not run"));
    const QJsonArray compiled = item.value(QStringLiteral("compiled")).toArray();
    for (const QJsonValueConstRef value : compiled)
    {
        const QJsonObject record = value.toObject();
        AddLine(lines,
                QStringLiteral("Compiled"),
                QStringLiteral("%1 in generation %2%3")
                    .arg(GetTexts(record, "profiles").join(QStringLiteral(", ")),
                         GetText(record, "generation").left(SHORT_REVISION_LENGTH),
                         record.value(QStringLiteral("is_current")).toBool() == true
                             ? QString()
                             : QStringLiteral(", from an older source revision")));
    }
    if (compiled.isEmpty() == true)
    {
        AddLine(lines, QStringLiteral("Compiled"), QStringLiteral("not in the current build. Build the graph."));
    }
    const QJsonArray measured = item.value(QStringLiteral("measured")).toArray();
    for (const QJsonValueConstRef value : measured)
    {
        const QJsonObject record = value.toObject();
        AddLine(lines,
                QStringLiteral("Measured"),
                QStringLiteral("%1 on %2 %3 (%4), %5, record %6%7")
                    .arg(GetText(record, "result"),
                         GetText(record, "backend"),
                         GetText(record, "device"),
                         GetText(record, "capability"),
                         GetText(record, "date"),
                         GetText(record, "record"),
                         record.value(QStringLiteral("is_current")).toBool() == true
                             ? QString()
                             : QStringLiteral(". It measured an older source revision")));
    }
    if (measured.isEmpty() == true)
    {
        AddLine(lines,
                QStringLiteral("Measured"),
                QStringLiteral("no recorded run. Compilation does not show that the results are correct."));
    }
    const QStringList uses = ListQueryProviderUses(row);
    lines.append(QString());
    AddLine(lines,
            QStringLiteral("Used by"),
            uses.isEmpty() == true
                ? QStringLiteral("no pass")
                : QStringLiteral("%1 pass(es)\n  ").arg(uses.size()) + uses.join(QStringLiteral("\n  ")));
    return lines.join(QLatin1Char('\n'));
}

QueryProviderChoice MakeQueryProviderChoice(const QJsonObject& inventory, const QueryProviderRow& row)
{
    QueryProviderChoice choice;
    if (row.IsOperation == true)
    {
        choice.Operation = row.Implementation;
        return choice;
    }
    choice.SlotId = row.Slot;
    choice.Slot = MakeSlotDeclaration(inventory, row.Slot);
    if (row.IsDeclared == true)
    {
        choice.Provider = row.Provider;
    }
    else
    {
        choice.Declaration = row.Compatibility.value(QStringLiteral("declaration")).toObject();
    }
    return choice;
}

QueryProviderDraft MakeQueryProviderDraft(const QJsonObject& inventory,
                                          const QueryProviderRow& row,
                                          const QByteArray& exampleText,
                                          const QStringList& packageFiles)
{
    QueryProviderDraft draft;
    draft.SlotId = row.Slot;
    draft.Slot = MakeSlotDeclaration(inventory, row.Slot);
    draft.ExampleText = row.IsReadOnly == true ? GetText(row.Implementation, "text").toUtf8() : exampleText;
    draft.ExampleType = GetText(row.Implementation, "type");
    draft.ExampleId = row.Id;
    draft.ExampleRevision = GetText(row.Implementation, "revision");
    draft.ExampleDeclaration.insert(QStringLiteral("resources"), row.Implementation.value(QStringLiteral("resources")));
    if (GetTexts(row.Implementation, "requires").isEmpty() == false)
    {
        draft.ExampleDeclaration.insert(QStringLiteral("requires"),
                                        row.Implementation.value(QStringLiteral("requires")));
    }
    const QJsonObject slot = FindSlot(inventory, row.Slot);
    if (row.IsReadOnly == false && GetTexts(row.Implementation, "profiles") != GetTexts(slot, "profiles"))
    {
        draft.ExampleDeclaration.insert(QStringLiteral("profiles"),
                                        row.Implementation.value(QStringLiteral("profiles")));
    }
    const QStringList providers = GetTexts(slot, "providers");
    QSet<QString> types;
    for (const QJsonValueConstRef value : inventory.value(QStringLiteral("implementations")).toArray())
    {
        types.insert(GetText(value.toObject(), "type"));
    }
    QString folder = GetText(inventory, "manifest");
    folder.chop(QStringLiteral(".lushader.json").size());
    const QString name = GetText(row.Implementation, "name");
    static const QRegularExpression WORD_START(QStringLiteral("([a-z0-9])([A-Z])"));
    const QString fileName = QString(name).replace(WORD_START, QStringLiteral("\\1_\\2")).toLower();
    for (int32 number = 1;; ++number)
    {
        const QString suffix = number == 1 ? QString() : QString::number(number);
        draft.Provider = QStringLiteral("My") + name + suffix;
        draft.Type = draft.Provider + QStringLiteral("Queries");
        draft.Source = QStringLiteral("%1_shaders/my_%2%3_queries.luslh").arg(folder, fileName, suffix);
        if (providers.contains(draft.Provider) == false && types.contains(draft.Type) == false &&
            packageFiles.contains(draft.Source) == false)
        {
            return draft;
        }
    }
}
} // namespace ludus::editor
