#include "internal/render_graph_variables.h"

namespace ludus::editor
{
using namespace foundation;
namespace
{
/// Shared with ludus_tools/render_variables.py.
constexpr int32 VARIABLE_DOCUMENT_VERSION = 2;
constexpr qsizetype MAX_VARIABLES = 64;
constexpr qsizetype MAX_WATCHES = 32;
constexpr qsizetype MAX_LABEL_CHARACTERS = 128;
constexpr int64 MAX_VARIABLE_BYTES = 4096;
constexpr int64 COUNT_BYTES = 4;

const QString ID = QStringLiteral("id");
const QString TYPE = QStringLiteral("type");
const QString SCOPE = QStringLiteral("scope");
const QString UNIT = QStringLiteral("unit");
const QString DEFAULT = QStringLiteral("default");
const QString BOUNDS = QStringLiteral("bounds");
const QString READERS = QStringLiteral("readers");
const QString WRITER = QStringLiteral("writer");
const QString CARRY = QStringLiteral("carry");
const QString FIELD = QStringLiteral("field");
const QString ACCESS = QStringLiteral("access");
const QString BINDINGS = QStringLiteral("bindings");
const QString WATCH = QStringLiteral("watch");
const QString CADENCE = QStringLiteral("cadence");
const QString PORTS = QStringLiteral("ports");
const QString VARIABLES = QStringLiteral("variables");
const QString SOURCES = QStringLiteral("sources");
const QString ATTACHMENTS = QStringLiteral("attachments");
const QString ENTITY = QStringLiteral("entity");
const QString COMPONENT = QStringLiteral("component");
const QString COLLECTION = QStringLiteral("collection");
const QString COMPONENTS = QStringLiteral("components");
const QString CHANGES = QStringLiteral("changes");
const QString SETTING = QStringLiteral("setting");
const QString HOST = QStringLiteral("host");
const QString INPUTS_CHANGED = QStringLiteral("InputsChanged");
const QString BOOLEAN = QStringLiteral("Boolean");

[[nodiscard]] QString GetAccessName(RenderVariableAccess access)
{
    return access == RenderVariableAccess::Write      ? QStringLiteral("Write")
           : access == RenderVariableAccess::Previous ? QStringLiteral("Previous")
                                                      : QStringLiteral("Read");
}

[[nodiscard]] qsizetype FindRow(const QJsonArray& rows, const QString& id)
{
    for (qsizetype index = 0; index < rows.size(); ++index)
    {
        if (rows.at(index).toObject().value(ID).toString() == id)
        {
            return index;
        }
    }
    return -1;
}

[[nodiscard]] QStringList ReadStrings(const QJsonValue& value)
{
    QStringList strings;
    for (const QJsonValueConstRef item : value.toArray())
    {
        strings.append(item.toString());
    }
    return strings;
}

[[nodiscard]] QJsonArray WriteSorted(QStringList values)
{
    values.sort();
    values.removeDuplicates();
    return QJsonArray::fromStringList(values);
}

[[nodiscard]] RenderVariable ReadVariable(const QJsonObject& row, const QString& owner)
{
    RenderVariable variable;
    variable.Id = row.value(ID).toString();
    variable.Namespace = row.value(QStringLiteral("namespace")).toString();
    variable.Name = row.value(QStringLiteral("name")).toString();
    variable.Type = row.value(TYPE);
    variable.Scope = row.value(SCOPE).toString();
    variable.Unit = row.value(UNIT).toString();
    variable.Default = row.value(DEFAULT);
    variable.Bounds = row.value(BOUNDS).toArray();
    variable.Readers = ReadStrings(row.value(READERS));
    variable.Writer = row.value(WRITER).toString();
    variable.Owner = owner;
    const QJsonObject link = row.value(FIELD).toObject();
    if (link.isEmpty() == false)
    {
        variable.Field =
        {
            .Variable = variable.Id,
            .Entity = link.value(ENTITY).toString(),
            .Component = link.value(COMPONENT).toString(),
            .Field = link.value(FIELD).toString(),
        };
    }
    const QJsonObject carry = row.value(CARRY).toObject();
    variable.CarryFrom = carry.value(QStringLiteral("from")).toString();
    variable.ShouldResetOnMissing = carry.value(QStringLiteral("missing")).toString() != QStringLiteral("Keep");
    return variable;
}

[[nodiscard]] QJsonObject WriteVariable(const RenderVariable& variable)
{
    QJsonObject row{
        {ID, variable.Id},
        {QStringLiteral("namespace"), variable.Namespace},
        {QStringLiteral("name"), variable.Name},
        {TYPE, variable.Type},
        {SCOPE, variable.Scope},
        {DEFAULT, variable.Default},
        {READERS, WriteSorted(variable.Readers)},
        {WRITER, variable.Writer.isEmpty() == true ? QJsonValue() : QJsonValue(variable.Writer)},
    };
    if (variable.Unit.isEmpty() == false)
    {
        row.insert(UNIT, variable.Unit);
    }
    if (variable.Bounds.isEmpty() == false)
    {
        row.insert(BOUNDS, variable.Bounds);
    }
    if (variable.Field.Entity.isEmpty() == false)
    {
        row.insert(FIELD,
                   QJsonObject{{ENTITY, variable.Field.Entity},
                               {COMPONENT, variable.Field.Component},
                               {FIELD, variable.Field.Field}});
    }
    if (variable.CarryFrom.isEmpty() == false)
    {
        row.insert(
            CARRY,
            QJsonObject{{QStringLiteral("from"), variable.CarryFrom},
                        {QStringLiteral("missing"),
                         variable.ShouldResetOnMissing == true ? QStringLiteral("Reset") : QStringLiteral("Keep")}});
    }
    return row;
}

[[nodiscard]] QJsonObject WriteBinding(const RenderVariable& variable, RenderVariableAccess access)
{
    return {{ID, variable.Id},
            {TYPE, variable.Type},
            {SCOPE, variable.Scope},
            {UNIT, variable.Unit},
            {ACCESS, GetAccessName(access)}};
}

/// Sidecar rows being edited.
struct Draft final
{
    QJsonObject Document;
    QJsonArray Variables;
    QJsonArray Attachments;
};

[[nodiscard]] bool OpenDraft(const RenderGraphScriptFiles& files, Draft& outDraft, QString& outError)
{
    if (ReadRenderScriptDocument(files, outDraft.Document, outError) == false)
    {
        return false;
    }
    outDraft.Document.insert(QStringLiteral("version"), VARIABLE_DOCUMENT_VERSION);
    if (outDraft.Document.contains(SOURCES) == false)
    {
        outDraft.Document.insert(SOURCES, QJsonArray{});
    }
    outDraft.Variables = outDraft.Document.value(VARIABLES).toArray();
    outDraft.Attachments = outDraft.Document.value(ATTACHMENTS).toArray();
    return true;
}

[[nodiscard]] bool SaveDraft(RenderGraphScriptFiles& inoutFiles, Draft& inoutDraft, QString& outError)
{
    inoutDraft.Document.insert(VARIABLES, inoutDraft.Variables);
    inoutDraft.Document.insert(ATTACHMENTS, inoutDraft.Attachments);
    if (WriteRenderScriptDocument(inoutFiles, inoutDraft.Document, outError) == false)
    {
        return false;
    }
    outError.clear();
    return true;
}

/// The C++ file that declares id, or empty.
[[nodiscard]] QString FindSourceOwner(const Draft& draft, const QString& id)
{
    for (const QJsonValueConstRef value : draft.Document.value(SOURCES).toArray())
    {
        const QJsonObject source = value.toObject();
        if (FindRow(source.value(VARIABLES).toArray(), id) >= 0)
        {
            return source.value(QStringLiteral("path")).toString();
        }
    }
    return {};
}

/// Row of a declaration this Editor may change. Negative with the reason otherwise.
[[nodiscard]] qsizetype FindEditable(const Draft& draft, const QString& id, QString& outError)
{
    const qsizetype index = FindRow(draft.Variables, id);
    if (index < 0)
    {
        const QString owner = FindSourceOwner(draft, id);
        outError = owner.isEmpty() == true
                       ? QStringLiteral("The variable %1 is no longer in the project.").arg(id)
                       : QStringLiteral("%1 declares %2. Edit its ludus-variable-v1 line there, then choose Build & "
                                        "Apply in View > Logic.")
                             .arg(owner, id);
    }
    return index;
}

[[nodiscard]] bool CheckVariable(const Draft& draft, const RenderVariable& variable, QString& outError)
{
    if (variable.Name.trimmed() != variable.Name || variable.Name.isEmpty() == true ||
        variable.Name.size() > MAX_LABEL_CHARACTERS || variable.Unit.trimmed() != variable.Unit ||
        variable.Unit.size() > MAX_LABEL_CHARACTERS)
    {
        outError = QStringLiteral("Enter a name of 1 to 128 characters without spaces at its ends.");
        return false;
    }
    for (const QJsonValueConstRef value : draft.Variables)
    {
        const RenderVariable other = ReadVariable(value.toObject(), {});
        if (other.Id != variable.Id && other.Namespace.compare(variable.Namespace, Qt::CaseInsensitive) == 0 &&
            other.Name.compare(variable.Name, Qt::CaseInsensitive) == 0)
        {
            outError = QStringLiteral("%1 already has a variable named %2. Choose another name.")
                           .arg(variable.Namespace, variable.Name);
            return false;
        }
    }
    if (GetRenderVariableScopes().contains(variable.Scope) == false ||
        GetRenderVariableBytes(variable.Type) > MAX_VARIABLE_BYTES)
    {
        outError = QStringLiteral("Choose a listed scope and a type of at most 4096 bytes.");
        return false;
    }
    const bool isBoolean = variable.Type == QJsonValue(BOOLEAN);
    if (variable.Default.isNull() == true)
    {
        if (variable.Writer.isEmpty() == true)
        {
            outError = QStringLiteral("Nothing writes %1 yet, so it needs a default. Enter one, or give it a writer.")
                           .arg(variable.Name);
            return false;
        }
    }
    else if (variable.Type.isString() == true && variable.Default.isBool() != isBoolean)
    {
        outError = isBoolean == true ? QStringLiteral("A Boolean default is On or Off.")
                                     : QStringLiteral("Enter a number as the default.");
        return false;
    }
    if (variable.Bounds.isEmpty() == false)
    {
        const float64 minimum = variable.Bounds.at(0).toDouble();
        const float64 maximum = variable.Bounds.at(1).toDouble();
        if (variable.Type.isString() == false || isBoolean == true || minimum > maximum ||
            (variable.Default.isNull() == false &&
             (variable.Default.toDouble() < minimum || variable.Default.toDouble() > maximum)))
        {
            outError = QStringLiteral("Order the bounds and keep the default between them. Bounds need a number type.");
            return false;
        }
    }
    if (variable.Field.Entity.isEmpty() == false &&
        (variable.Writer.isEmpty() == false || variable.Scope != QStringLiteral("Target") ||
         variable.CarryFrom.isEmpty() == false || variable.Type.isString() == false))
    {
        outError = QStringLiteral("A variable that follows a World field has World scope, a scalar type and no "
                                  "writer. Remove the field link first.");
        return false;
    }
    if (variable.CarryFrom.isEmpty() == false &&
        (variable.Writer.isEmpty() == false || variable.Default.isNull() == true ||
         (variable.Scope != QStringLiteral("View") && variable.Scope != QStringLiteral("Target"))))
    {
        outError = QStringLiteral("A value carried from the last completed render has Camera view or World scope, a "
                                  "default and no writer.");
        return false;
    }
    return true;
}

[[nodiscard]] QVector<RenderEventBinding> ReadBindings(const QJsonObject& row)
{
    QVector<RenderEventBinding> bindings;
    for (const QJsonValueConstRef value : row.value(BINDINGS).toArray())
    {
        const QJsonObject binding = value.toObject();
        const QString access = binding.value(ACCESS).toString();
        bindings.append(
        {
            .Variable = binding.value(ID).toString(),
            .Access = access == QStringLiteral("Write")      ? RenderVariableAccess::Write
                      : access == QStringLiteral("Previous") ? RenderVariableAccess::Previous
                                                             : RenderVariableAccess::Read,
        });
    }
    return bindings;
}

[[nodiscard]] QString GetTitleOf(const Draft& draft, const QString& id)
{
    const qsizetype index = FindRow(draft.Variables, id);
    return index < 0 ? id : ReadVariable(draft.Variables.at(index).toObject(), {}).Name;
}

/// Give a variable without any source of values a default, so removing its writer leaves a valid draft.
void EnsureDefault(RenderVariable& inoutVariable)
{
    if (inoutVariable.Writer.isEmpty() == false || inoutVariable.Default.isNull() == false ||
        inoutVariable.Type.isString() == false)
    {
        return;
    }
    const float64 minimum = inoutVariable.Bounds.isEmpty() == true ? 0 : inoutVariable.Bounds.at(0).toDouble();
    const float64 maximum = inoutVariable.Bounds.isEmpty() == true ? 0 : inoutVariable.Bounds.at(1).toDouble();
    inoutVariable.Default =
        inoutVariable.Type == QJsonValue(BOOLEAN)
            ? QJsonValue(false)
            : QJsonValue(inoutVariable.Bounds.isEmpty() == true ? 0.0 : qBound(minimum, 0.0, maximum));
}
} // namespace

QString DescribeRenderVariableAccess(RenderVariableAccess access)
{
    switch (access)
    {
        case RenderVariableAccess::Read:
            return QStringLiteral("Reads");
        case RenderVariableAccess::Previous:
            return QStringLiteral("Reads previous");
        case RenderVariableAccess::Write:
            return QStringLiteral("Writes");
        case RenderVariableAccess::None:
            break;
    }
    return QStringLiteral("Does not use");
}

QString RenderVariable::GetTitle() const
{
    return QStringLiteral("%1 / %2").arg(Namespace, Name);
}

QString RenderEvent::GetTrigger() const
{
    return Attachment.Ports.isEmpty() == true
               ? Attachment.Cadence
               : GetRenderScriptTrigger(Attachment.Ports.first().toObject().value(CADENCE));
}

bool RenderEvent::IsNative() const
{
    return Attachment.Source.endsWith(QStringLiteral(".cpp"));
}

bool RenderEvent::IsCompletion() const
{
    const QString trigger = GetTrigger();
    return trigger == QStringLiteral("OnDemand") || trigger == QStringLiteral("AfterAccumulation") ||
           trigger == QStringLiteral("EveryRender") || trigger.startsWith(QStringLiteral("every:")) == true;
}

QStringList RenderEvent::GetVariables(RenderVariableAccess access) const
{
    QStringList variables;
    for (const RenderEventBinding& binding : Bindings)
    {
        if (binding.Access == access)
        {
            variables.append(binding.Variable);
        }
    }
    variables.sort();
    return variables;
}

bool ParseRenderVariables(const RenderGraphScriptFiles& files,
                          QVector<RenderVariable>& outVariables,
                          QVector<RenderEvent>& outEvents,
                          QString& outError)
{
    QVector<RenderScriptAttachment> attachments;
    QJsonObject document;
    if (ParseRenderScripts(files, attachments, outError) == false ||
        ReadRenderScriptDocument(files, document, outError) == false)
    {
        return false;
    }
    outVariables.clear();
    outEvents.clear();
    for (const QJsonValueConstRef value : document.value(VARIABLES).toArray())
    {
        outVariables.append(ReadVariable(value.toObject(), {}));
    }
    for (const QJsonValueConstRef value : document.value(SOURCES).toArray())
    {
        const QJsonObject source = value.toObject();
        for (const QJsonValueConstRef row : source.value(VARIABLES).toArray())
        {
            outVariables.append(ReadVariable(row.toObject(), source.value(QStringLiteral("path")).toString()));
        }
    }
    const QJsonArray rows = document.value(ATTACHMENTS).toArray();
    for (qsizetype index = 0; index < rows.size(); ++index)
    {
        const QJsonObject row = rows.at(index).toObject();
        if (attachments.at(index).HasVariableBindings == true || attachments.at(index).Ports.isEmpty() == true)
        {
            outEvents.append(
            {
                .Attachment = attachments.at(index),
                .Bindings = ReadBindings(row),
                .Watch = row.value(WATCH).toArray(),
            });
        }
    }
    return true;
}

const QStringList& GetRenderVariableScopes()
{
    static const QStringList SCOPES{QStringLiteral("Target"),
                                    QStringLiteral("View"),
                                    QStringLiteral("Frame"),
                                    QStringLiteral("Render"),
                                    QStringLiteral("Graph"),
                                    QStringLiteral("Project"),
                                    QStringLiteral("Capture")};
    return SCOPES;
}

QString GetRenderVariableScopeLabel(const QString& scope)
{
    return scope == QStringLiteral("Target") ? QStringLiteral("World")
           : scope == QStringLiteral("View") ? QStringLiteral("Camera view")
                                             : scope;
}

QString DescribeRenderVariableScope(const QString& scope)
{
    if (scope == QStringLiteral("Project"))
    {
        return QStringLiteral("One value for the project. Kept when another World opens. Cleared when the project "
                              "closes.");
    }
    if (scope == QStringLiteral("Target"))
    {
        return QStringLiteral("One value per open World. Cleared when a World opens or reopens.");
    }
    if (scope == QStringLiteral("Graph"))
    {
        return QStringLiteral("One value per graph configuration. Cleared when the configuration changes or a World "
                              "opens.");
    }
    if (scope == QStringLiteral("View"))
    {
        return QStringLiteral("One value per camera view. Cleared when the view closes.");
    }
    if (scope == QStringLiteral("Frame"))
    {
        return QStringLiteral("One value per frame, shared by every view. Starts again each frame.");
    }
    if (scope == QStringLiteral("Render"))
    {
        return QStringLiteral("One value per render of a view. Starts again each render.");
    }
    return QStringLiteral("One value per private capture. Cleared when the capture ends.");
}

const QStringList& GetRenderVariableTypes()
{
    static const QStringList TYPES{QStringLiteral("Float32"),
                                   QStringLiteral("UInt32"),
                                   QStringLiteral("Boolean"),
                                   QStringLiteral("Int32"),
                                   QStringLiteral("Float64")};
    return TYPES;
}

QString DescribeRenderVariableType(const QJsonValue& type)
{
    const QJsonObject layout = type.toObject();
    if (layout.contains(QStringLiteral("vector")) == true)
    {
        return QStringLiteral("%1 × %2")
            .arg(layout.value(QStringLiteral("vector")).toString())
            .arg(layout.value(QStringLiteral("length")).toInt());
    }
    if (layout.contains(QStringLiteral("array")) == true)
    {
        return QStringLiteral("Up to %1 of %2")
            .arg(layout.value(QStringLiteral("capacity")).toInt())
            .arg(DescribeRenderVariableType(layout.value(QStringLiteral("array"))));
    }
    if (layout.contains(QStringLiteral("record")) == true)
    {
        return QStringLiteral("Record of %1").arg(layout.value(QStringLiteral("record")).toArray().size());
    }
    return type.toString();
}

int64 GetRenderVariableBytes(const QJsonValue& type)
{
    const QJsonObject layout = type.toObject();
    if (layout.contains(QStringLiteral("vector")) == true)
    {
        return layout.value(QStringLiteral("length")).toInteger() *
               GetRenderVariableBytes(layout.value(QStringLiteral("vector")));
    }
    if (layout.contains(QStringLiteral("array")) == true)
    {
        return COUNT_BYTES + layout.value(QStringLiteral("capacity")).toInteger() *
                                 GetRenderVariableBytes(layout.value(QStringLiteral("array")));
    }
    if (layout.contains(QStringLiteral("record")) == true)
    {
        int64 bytes = 0;
        for (const QJsonValueConstRef member : layout.value(QStringLiteral("record")).toArray())
        {
            bytes += GetRenderVariableBytes(member.toObject().value(TYPE));
        }
        return bytes;
    }
    const QString name = type.toString();
    return name.endsWith(QStringLiteral("64")) == true   ? static_cast<int64>(sizeof(uint64))
           : name.endsWith(QStringLiteral("32")) == true ? static_cast<int64>(sizeof(uint32))
           : name.endsWith(QStringLiteral("16")) == true ? static_cast<int64>(sizeof(uint16))
                                                         : static_cast<int64>(sizeof(uint8));
}

const QStringList& GetRenderEventTriggers()
{
    static const QStringList TRIGGERS{INPUTS_CHANGED,
                                      QStringLiteral("BeforeRender"),
                                      QStringLiteral("HostFrame"),
                                      QStringLiteral("Activated"),
                                      QStringLiteral("RunOnce")};
    return TRIGGERS;
}

QJsonObject MakeRenderEventFieldWatch(const QString& entity, const QString& component, const QString& field)
{
    return {{ENTITY, entity}, {COMPONENT, component}, {QStringLiteral("fields"), QJsonArray{field}}};
}

QJsonObject MakeRenderEventEntityWatch(const QString& entity, const QStringList& changes)
{
    return {{ENTITY, entity}, {CHANGES, QJsonArray::fromStringList(changes)}};
}

QJsonObject MakeRenderEventCollectionWatch(const QString& collection, const QStringList& changes)
{
    return {{COLLECTION, collection}, {CHANGES, QJsonArray::fromStringList(changes)}};
}

QJsonObject MakeRenderEventSettingWatch(const QString& setting)
{
    return {{SETTING, setting}};
}

QJsonObject MakeRenderEventHostWatch(const QString& input)
{
    return {{HOST, input}};
}

QStringList GetRenderEventWatchChannels(const QString& event, const QJsonObject& watch)
{
    QStringList channels;
    if (watch.contains(SETTING) == true)
    {
        return {QStringLiteral("setting:%1.%2").arg(event, watch.value(SETTING).toString())};
    }
    if (watch.contains(HOST) == true)
    {
        return {QStringLiteral("host:") + watch.value(HOST).toString()};
    }
    const QStringList fields = ReadStrings(watch.value(QStringLiteral("fields")));
    for (const QString& field : fields)
    {
        channels.append(QStringLiteral("entity:%1:%2.%3")
                            .arg(watch.value(ENTITY).toString(), watch.value(COMPONENT).toString(), field));
    }
    const QStringList changes = ReadStrings(watch.value(CHANGES));
    const QJsonValue collection = watch.value(COLLECTION);
    QStringList components = ReadStrings(collection.toObject().value(COMPONENTS));
    components.sort();
    for (const QString& change : changes)
    {
        channels.append(
            watch.contains(ENTITY) == true
                ? QStringLiteral("entity:%1:%2").arg(watch.value(ENTITY).toString(), change)
                : QStringLiteral("collection:%1:%2")
                      .arg(collection.isString() == true ? collection.toString() : components.join(QLatin1Char('+')),
                           change));
    }
    return channels;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): one watch entry, then the World that names its entity.
QString DescribeRenderEventWatch(const QJsonObject& watch, const QJsonObject& world)
{
    QStringList texts;
    const QStringList channels = GetRenderEventWatchChannels({}, watch);
    for (const QString& channel : channels)
    {
        texts.append(DescribeRenderLogicChannel(channel, world));
    }
    return texts.join(QStringLiteral(", "));
}

bool AddRenderVariable(RenderGraphScriptFiles& inoutFiles, const RenderVariable& variable, QString& outError)
{
    Draft draft;
    if (OpenDraft(inoutFiles, draft, outError) == false)
    {
        return false;
    }
    if (FindRow(draft.Variables, variable.Id) >= 0 || FindSourceOwner(draft, variable.Id).isEmpty() == false)
    {
        outError = QStringLiteral("The project already has a variable %1. Choose another name.").arg(variable.Id);
        return false;
    }
    if (draft.Variables.size() >= MAX_VARIABLES)
    {
        outError =
            QStringLiteral("The project already has %1 variables. Remove an unused one first.").arg(MAX_VARIABLES);
        return false;
    }
    if (CheckVariable(draft, variable, outError) == false)
    {
        return false;
    }
    draft.Variables.append(WriteVariable(variable));
    return SaveDraft(inoutFiles, draft, outError);
}

bool ReplaceRenderVariable(RenderGraphScriptFiles& inoutFiles, const RenderVariable& variable, QString& outError)
{
    Draft draft;
    if (OpenDraft(inoutFiles, draft, outError) == false)
    {
        return false;
    }
    const qsizetype index = FindEditable(draft, variable.Id, outError);
    if (index < 0)
    {
        return false;
    }
    const RenderVariable previous = ReadVariable(draft.Variables.at(index).toObject(), {});
    RenderVariable next = variable;
    next.Readers = previous.Readers;
    next.Writer = previous.Writer;
    if (CheckVariable(draft, next, outError) == false)
    {
        return false;
    }
    draft.Variables.replace(index, WriteVariable(next));
    for (qsizetype row = 0; row < draft.Attachments.size(); ++row)
    {
        QJsonObject attachment = draft.Attachments.at(row).toObject();
        QJsonArray bindings = attachment.value(BINDINGS).toArray();
        for (qsizetype binding = 0; binding < bindings.size(); ++binding)
        {
            QJsonObject request = bindings.at(binding).toObject();
            if (request.value(ID).toString() == next.Id)
            {
                request.insert(TYPE, next.Type);
                request.insert(SCOPE, next.Scope);
                request.insert(UNIT, next.Unit);
                bindings.replace(binding, request);
                attachment.insert(BINDINGS, bindings);
                draft.Attachments.replace(row, attachment);
            }
        }
    }
    return SaveDraft(inoutFiles, draft, outError);
}

bool RemoveRenderVariable(RenderGraphScriptFiles& inoutFiles, const QString& id, QString& outError)
{
    Draft draft;
    if (OpenDraft(inoutFiles, draft, outError) == false)
    {
        return false;
    }
    const qsizetype index = FindEditable(draft, id, outError);
    if (index < 0)
    {
        return false;
    }
    draft.Variables.removeAt(index);
    for (qsizetype other = 0; other < draft.Variables.size(); ++other)
    {
        RenderVariable variable = ReadVariable(draft.Variables.at(other).toObject(), {});
        if (variable.CarryFrom == id)
        {
            variable.CarryFrom.clear();
            draft.Variables.replace(other, WriteVariable(variable));
        }
    }
    for (qsizetype row = 0; row < draft.Attachments.size(); ++row)
    {
        QJsonObject attachment = draft.Attachments.at(row).toObject();
        const QJsonArray bindings = attachment.value(BINDINGS).toArray();
        QJsonArray kept;
        for (const QJsonValueConstRef binding : bindings)
        {
            if (binding.toObject().value(ID).toString() != id)
            {
                kept.append(binding);
            }
        }
        if (kept.size() != bindings.size())
        {
            attachment.insert(BINDINGS, kept);
            draft.Attachments.replace(row, attachment);
        }
    }
    return SaveDraft(inoutFiles, draft, outError);
}

QString DescribeRenderVariableRemoval(const RenderGraphScriptFiles& files, const QString& id)
{
    QVector<RenderVariable> variables;
    QVector<RenderEvent> events;
    QString error;
    static_cast<void>(ParseRenderVariables(files, variables, events, error));
    QString title = id;
    QStringList carried;
    for (const RenderVariable& variable : variables)
    {
        title = variable.Id == id ? variable.Name : title;
        if (variable.CarryFrom == id)
        {
            carried.append(variable.Name);
        }
    }
    QStringList users;
    for (const RenderEvent& event : events)
    {
        for (const RenderEventBinding& binding : event.Bindings)
        {
            if (binding.Variable == id && users.contains(event.Attachment.Id) == false)
            {
                users.append(event.Attachment.Id);
            }
        }
    }
    QString text = QStringLiteral("This removes the variable %1").arg(title);
    text += users.isEmpty() == true
                ? QStringLiteral(". No event uses it.")
                : QStringLiteral(" and disconnects it from %1. A script that uses it needs an edit afterwards.")
                      .arg(users.join(QStringLiteral(", ")));
    if (carried.isEmpty() == false)
    {
        text += QStringLiteral(" %1 keeps its default instead of the carried result.")
                    .arg(carried.join(QStringLiteral(", ")));
    }
    return text + QStringLiteral(" Undo restores everything.");
}

bool SetRenderVariableAccess(RenderGraphScriptFiles& inoutFiles,
                             const QString& variable,
                             const QString& event,
                             RenderVariableAccess access,
                             bool shouldReplaceWriter,
                             QString& outError)
{
    Draft draft;
    if (OpenDraft(inoutFiles, draft, outError) == false)
    {
        return false;
    }
    const qsizetype index = FindEditable(draft, variable, outError);
    const qsizetype owner = FindRow(draft.Attachments, event);
    if (index < 0 || owner < 0)
    {
        outError = owner < 0 ? QStringLiteral("The event %1 is no longer in the project.").arg(event) : outError;
        return false;
    }
    RenderVariable row = ReadVariable(draft.Variables.at(index).toObject(), {});
    QJsonObject attachment = draft.Attachments.at(owner).toObject();
    QVector<RenderEventBinding> bindings = ReadBindings(attachment);
    const auto drop = [&bindings, &variable](RenderVariableAccess unwanted) {
        for (qsizetype position = bindings.size() - 1; position >= 0; --position)
        {
            if (bindings.at(position).Variable == variable &&
                (unwanted == RenderVariableAccess::None || bindings.at(position).Access == unwanted))
            {
                bindings.removeAt(position);
            }
        }
    };
    if (access == RenderVariableAccess::Write)
    {
        if (row.Writer.isEmpty() == false && row.Writer != event)
        {
            if (shouldReplaceWriter == false)
            {
                outError =
                    QStringLiteral("%1 already writes %2, and a variable has one writer. Replace that writer, or "
                                   "write another variable.")
                        .arg(row.Writer, row.Name);
                return false;
            }
            const qsizetype old = FindRow(draft.Attachments, row.Writer);
            if (old >= 0)
            {
                QJsonObject previous = draft.Attachments.at(old).toObject();
                QJsonArray kept;
                for (const QJsonValueConstRef binding : previous.value(BINDINGS).toArray())
                {
                    if (binding.toObject().value(ID).toString() != variable ||
                        binding.toObject().value(ACCESS).toString() != GetAccessName(RenderVariableAccess::Write))
                    {
                        kept.append(binding);
                    }
                }
                previous.insert(BINDINGS, kept);
                draft.Attachments.replace(old, previous);
            }
        }
        if (row.Field.Entity.isEmpty() == false || row.CarryFrom.isEmpty() == false)
        {
            outError = QStringLiteral("%1 follows %2, so no event can write it. Remove that link first, or write "
                                      "another variable.")
                           .arg(row.Name,
                                row.CarryFrom.isEmpty() == true ? QStringLiteral("a World field")
                                                                : QStringLiteral("a completed render"));
            return false;
        }
        drop(RenderVariableAccess::Read);
        drop(RenderVariableAccess::Write);
        row.Writer = event;
    }
    else
    {
        if (access == RenderVariableAccess::Previous && row.Default.isNull() == true)
        {
            // Feedback needs a first value.
            row.Writer.clear();
            EnsureDefault(row);
            row.Writer = ReadVariable(draft.Variables.at(index).toObject(), {}).Writer;
        }
        // Previous beside Write is feedback; every other combination replaces what was there.
        drop(access == RenderVariableAccess::Previous ? RenderVariableAccess::Read : RenderVariableAccess::None);
        drop(access == RenderVariableAccess::Previous ? RenderVariableAccess::Previous : RenderVariableAccess::None);
        if (access != RenderVariableAccess::Previous && row.Writer == event)
        {
            row.Writer.clear();
            EnsureDefault(row);
        }
    }
    if (access != RenderVariableAccess::None)
    {
        bindings.append({ .Variable = variable, .Access = access });
    }
    bool isReader = false;
    for (const RenderEventBinding& binding : bindings)
    {
        isReader = isReader == true || (binding.Variable == variable && binding.Access != RenderVariableAccess::Write);
    }
    row.Readers.removeAll(event);
    if (isReader == true)
    {
        row.Readers.append(event);
    }
    draft.Variables.replace(index, WriteVariable(row));
    // Unchanged rows keep their stored form.
    QJsonArray written;
    for (const RenderEventBinding& binding : bindings)
    {
        bool hasStored = false;
        for (const QJsonValueConstRef stored : attachment.value(BINDINGS).toArray())
        {
            const QJsonObject request = stored.toObject();
            if (hasStored == false && binding.Variable != variable &&
                request.value(ID).toString() == binding.Variable &&
                request.value(ACCESS).toString() == GetAccessName(binding.Access))
            {
                written.append(request);
                hasStored = true;
            }
        }
        if (hasStored == false)
        {
            written.append(WriteBinding(row, binding.Access));
        }
    }
    attachment.insert(BINDINGS, written);
    draft.Attachments.replace(owner, attachment);
    return SaveDraft(inoutFiles, draft, outError);
}

bool AddRenderEvent(RenderGraphSnapshot& inoutSnapshot,
                    const QString& rootGraph,
                    const RenderEvent& event,
                    const QByteArray& newSource,
                    QString& outError)
{
    RenderGraphSnapshot candidate = inoutSnapshot;
    RenderScriptAttachment attachment = event.Attachment;
    attachment.HasVariableBindings = true;
    if (AddRenderScript(candidate, rootGraph, attachment, newSource, outError) == false)
    {
        return false;
    }
    Draft draft;
    if (OpenDraft(candidate.Scripts, draft, outError) == false)
    {
        return false;
    }
    const qsizetype index = FindRow(draft.Attachments, attachment.Id);
    QJsonObject row = draft.Attachments.at(index).toObject();
    row.insert(BINDINGS, QJsonArray{});
    if (attachment.Ports.isEmpty() == true)
    {
        row.insert(CADENCE, attachment.Cadence);
        if (event.Watch.isEmpty() == false)
        {
            row.insert(WATCH, event.Watch);
        }
    }
    draft.Attachments.replace(index, row);
    if (SaveDraft(candidate.Scripts, draft, outError) == false)
    {
        return false;
    }
    for (const RenderEventBinding& binding : event.Bindings)
    {
        if (SetRenderVariableAccess(candidate.Scripts,
                                    binding.Variable,
                                    attachment.Id,
                                    binding.Access,
                                    false,
                                    outError) == false)
        {
            return false;
        }
    }
    inoutSnapshot = Move(candidate);
    return true;
}

bool ReplaceRenderEvent(RenderGraphScriptFiles& inoutFiles, const RenderEvent& event, QString& outError)
{
    Draft draft;
    if (OpenDraft(inoutFiles, draft, outError) == false)
    {
        return false;
    }
    const qsizetype index = FindRow(draft.Attachments, event.Attachment.Id);
    if (index < 0)
    {
        outError = QStringLiteral("The event %1 is no longer in the project.").arg(event.Attachment.Id);
        return false;
    }
    if (event.Watch.size() > MAX_WATCHES)
    {
        outError = QStringLiteral("An event watches at most %1 sources. Watch a whole object or collection instead.")
                       .arg(MAX_WATCHES);
        return false;
    }
    QStringList watched;
    for (const QJsonValueConstRef watch : event.Watch)
    {
        const QStringList channels = GetRenderEventWatchChannels(event.Attachment.Id, watch.toObject());
        for (const QString& channel : channels)
        {
            if (watched.contains(channel) == true)
            {
                outError = QStringLiteral("The event already watches this source.");
                return false;
            }
            watched.append(channel);
        }
    }
    if (event.Attachment.IsForAllTargets == false && event.Attachment.Targets.isEmpty() == true)
    {
        outError = QStringLiteral("Choose at least one World or scene, or every eligible target.");
        return false;
    }
    QJsonObject row = draft.Attachments.at(index).toObject();
    if (event.Attachment.Ports.isEmpty() == true)
    {
        row = WriteRenderScriptAttachment(event.Attachment, row);
        row.insert(CADENCE, event.Attachment.Cadence);
        if (event.Watch.isEmpty() == true)
        {
            row.remove(WATCH);
        }
        else
        {
            row.insert(WATCH, event.Watch);
        }
        draft.Attachments.replace(index, row);
        return SaveDraft(inoutFiles, draft, outError);
    }
    outError = QStringLiteral("The endpoints of %1 set its trigger. Edit them with Edit....").arg(event.Attachment.Id);
    return false;
}

bool RemoveRenderEvent(RenderGraphSnapshot& inoutSnapshot,
                       const QString& rootGraph,
                       const QString& id,
                       QString& outError)
{
    RenderGraphSnapshot candidate = inoutSnapshot;
    Draft draft;
    if (OpenDraft(candidate.Scripts, draft, outError) == false)
    {
        return false;
    }
    for (qsizetype index = 0; index < draft.Variables.size(); ++index)
    {
        RenderVariable variable = ReadVariable(draft.Variables.at(index).toObject(), {});
        if (variable.Readers.contains(id) == false && variable.Writer != id)
        {
            continue;
        }
        variable.Readers.removeAll(id);
        if (variable.Writer == id)
        {
            variable.Writer.clear();
            EnsureDefault(variable);
        }
        draft.Variables.replace(index, WriteVariable(variable));
    }
    if (SaveDraft(candidate.Scripts, draft, outError) == false ||
        RemoveRenderScript(candidate, rootGraph, id, outError) == false)
    {
        return false;
    }
    inoutSnapshot = Move(candidate);
    return true;
}

bool RepairRenderLogic(RenderGraphScriptFiles& inoutFiles, const QJsonObject& problem, QString& outError)
{
    const QString action = problem.value(QStringLiteral("action")).toString();
    const QString subject = problem.value(QStringLiteral("subject")).toString();
    const QString related = problem.value(QStringLiteral("related")).toString();
    QVector<RenderVariable> variables;
    QVector<RenderEvent> events;
    if (ParseRenderVariables(inoutFiles, variables, events, outError) == false)
    {
        return false;
    }
    if (action == QStringLiteral("UsePrevious"))
    {
        return SetRenderVariableAccess(inoutFiles, subject, related, RenderVariableAccess::Previous, false, outError);
    }
    const RenderVariable* subjectOrNull = nullptr;
    const RenderVariable* relatedOrNull = nullptr;
    for (const RenderVariable& variable : variables)
    {
        subjectOrNull = variable.Id == subject ? &variable : subjectOrNull;
        relatedOrNull = variable.Id == related ? &variable : relatedOrNull;
    }
    outError = QStringLiteral("The draft changed. Wait for the next check, then choose a repair again.");
    if (subjectOrNull == nullptr)
    {
        return false;
    }
    RenderVariable repaired = *subjectOrNull;
    if (action == QStringLiteral("AddDefault"))
    {
        const QString writer = repaired.Writer;
        repaired.Writer.clear();
        EnsureDefault(repaired);
        repaired.Writer = writer;
        return ReplaceRenderVariable(inoutFiles, repaired, outError);
    }
    if (action == QStringLiteral("MatchScope") && relatedOrNull != nullptr)
    {
        repaired.Scope = relatedOrNull->Scope;
        return ReplaceRenderVariable(inoutFiles, repaired, outError);
    }
    return false;
}

QString DescribeRenderLogicRepair(const RenderGraphScriptFiles& files, const QJsonObject& problem)
{
    const QString action = problem.value(QStringLiteral("action")).toString();
    Draft draft;
    QString error;
    if (OpenDraft(files, draft, error) == false)
    {
        return {};
    }
    const QString subject = GetTitleOf(draft, problem.value(QStringLiteral("subject")).toString());
    if (action == QStringLiteral("AddDefault"))
    {
        return QStringLiteral("Give %1 a Default").arg(subject);
    }
    if (action == QStringLiteral("UsePrevious"))
    {
        return QStringLiteral("Read the Previous %1").arg(subject);
    }
    if (action == QStringLiteral("MatchScope"))
    {
        const qsizetype related = FindRow(draft.Variables, problem.value(QStringLiteral("related")).toString());
        const QString scope = draft.Variables.at(qMax(related, qsizetype{0})).toObject().value(SCOPE).toString();
        return related < 0 ? QString()
                           : QStringLiteral("Keep One %1 per %2").arg(subject, GetRenderVariableScopeLabel(scope));
    }
    return {};
}
} // namespace ludus::editor
