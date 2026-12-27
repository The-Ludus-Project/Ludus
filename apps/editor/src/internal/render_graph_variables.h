#pragma once

// Editor model of the render variables and events in ludus.render-scripts.json (RV3). An event is an attachment that
// reads or writes variables. docs/development/render-graph-authoring.md#author-variables-and-events owns the workflow.
// The project tools own validation (scripts/python/ludus_tools/render_variables.py); every edit here keeps the
// declaration, its grants and the bindings of the events coherent, and changes a copy that the document commits as one
// undo step.

#include <ludus/foundation/base/types.h>

#include "internal/render_graph_scripts.h"
#include "internal/render_logic_sources.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QStringList>
#include <QVector>

namespace ludus::editor
{
/// How an event uses a variable.
enum class RenderVariableAccess : foundation::uint8
{
    None,
    Read,     ///< The current value. Orders the event after the writer.
    Previous, ///< The value published before this run. Adds no dependency and needs a default.
    Write,    ///< The event is the variable's only writer.
};
/// "Reads", "Reads previous" or "Writes".
[[nodiscard]] QString DescribeRenderVariableAccess(RenderVariableAccess access);

/// One declaration.
struct RenderVariable final
{
    QString Id;
    QString Namespace;
    QString Name;
    /// A scalar name, or the object of a vector, array or record.
    QJsonValue Type = QStringLiteral("Float32");
    QString Scope = QStringLiteral("Target");
    QString Unit;
    /// Null means unset until its writer runs.
    QJsonValue Default = 0;
    /// Inclusive [minimum, maximum] of a scalar, or empty.
    QJsonArray Bounds;
    QStringList Readers;
    /// Empty when nothing writes the value.
    QString Writer;
    /// World field the value follows; an empty Entity means none.
    RenderLogicField Field;
    /// Written Render variable whose completed value this one receives, or empty.
    QString CarryFrom;
    bool ShouldResetOnMissing = true;
    /// Project C++ file that owns the declaration, or empty for one the Editor edits.
    QString Owner;

    /// Namespace and name as lists show them.
    [[nodiscard]] QString GetTitle() const;
    [[nodiscard]] bool operator==(const RenderVariable& other) const = default;
};

/// One variable of an event.
struct RenderEventBinding final
{
    QString Variable;
    RenderVariableAccess Access = RenderVariableAccess::Read;

    [[nodiscard]] bool operator==(const RenderEventBinding& other) const = default;
};

/// One attachment with its variables.
struct RenderEvent final
{
    RenderScriptAttachment Attachment;
    QVector<RenderEventBinding> Bindings;
    /// Watched sources in their saved form. See DescribeRenderEventWatch.
    QJsonArray Watch;

    [[nodiscard]] QString GetTrigger() const;
    [[nodiscard]] bool IsNative() const;
    /// Whether it runs after a completed render.
    [[nodiscard]] bool IsCompletion() const;
    /// Variables of one access in the order a script numbers them, which is by ID.
    [[nodiscard]] QStringList GetVariables(RenderVariableAccess access) const;
    [[nodiscard]] bool operator==(const RenderEvent& other) const = default;
};

/// Read every declaration, including those of C++ owners, and every event. An absent sidecar has none.
[[nodiscard]] bool ParseRenderVariables(const RenderGraphScriptFiles& files,
                                        QVector<RenderVariable>& outVariables,
                                        QVector<RenderEvent>& outEvents,
                                        QString& outError);

/// Scopes in widening order of reuse, with the names the project tools use.
[[nodiscard]] const QStringList& GetRenderVariableScopes();
/// Label for people: "World", "Camera view", "Frame" and so on.
[[nodiscard]] QString GetRenderVariableScopeLabel(const QString& scope);
/// Instances and reset event in plain language: "One value per camera view. Cleared when the view closes."
[[nodiscard]] QString DescribeRenderVariableScope(const QString& scope);
/// Scalar types an event script can use; the first is the default.
[[nodiscard]] const QStringList& GetRenderVariableTypes();
/// "Float32", "Float32 × 3", "Up to 8 UInt32" or "Record of 4".
[[nodiscard]] QString DescribeRenderVariableType(const QJsonValue& type);
/// Bytes of one value.
[[nodiscard]] foundation::int64 GetRenderVariableBytes(const QJsonValue& type);

/// Triggers of an event without endpoints.
[[nodiscard]] const QStringList& GetRenderEventTriggers();
/// Watch entries for one World field, one entity change, one collection change, or a host input.
[[nodiscard]] QJsonObject
MakeRenderEventFieldWatch(const QString& entity, const QString& component, const QString& field);
[[nodiscard]] QJsonObject MakeRenderEventEntityWatch(const QString& entity, const QStringList& changes);
[[nodiscard]] QJsonObject MakeRenderEventCollectionWatch(const QString& collection, const QStringList& changes);
[[nodiscard]] QJsonObject MakeRenderEventSettingWatch(const QString& setting);
[[nodiscard]] QJsonObject MakeRenderEventHostWatch(const QString& input);
/// Channel keys of one watch entry of event, as the project tools derive them.
[[nodiscard]] QStringList GetRenderEventWatchChannels(const QString& event, const QJsonObject& watch);
/// Readable watch entry, such as "Sun · light.intensity".
[[nodiscard]] QString DescribeRenderEventWatch(const QJsonObject& watch, const QJsonObject& world);

/// Declare a variable. Its ID must be free. Version 1 sidecars become version 2 here and by no other edit.
[[nodiscard]] bool
AddRenderVariable(RenderGraphScriptFiles& inoutFiles, const RenderVariable& variable, QString& outError);
/// Change a declaration. The ID, readers and writer stay; a changed type, scope or unit follows into every binding.
[[nodiscard]] bool
ReplaceRenderVariable(RenderGraphScriptFiles& inoutFiles, const RenderVariable& variable, QString& outError);
/// Remove a declaration with its bindings and carries. Scripts that used it need an edit; see DescribeRemoval.
[[nodiscard]] bool RemoveRenderVariable(RenderGraphScriptFiles& inoutFiles, const QString& id, QString& outError);
/// What removing the variable changes, for its confirmation.
[[nodiscard]] QString DescribeRenderVariableRemoval(const RenderGraphScriptFiles& files, const QString& id);
/// Grant and bind, change or remove one event's access. Previous may accompany Write; every other pair replaces.
/// @param shouldReplaceWriter Take the variable from its present writer instead of refusing.
[[nodiscard]] bool SetRenderVariableAccess(RenderGraphScriptFiles& inoutFiles,
                                           const QString& variable,
                                           const QString& event,
                                           RenderVariableAccess access,
                                           bool shouldReplaceWriter,
                                           QString& outError);

/// Add an event with its variables and, when it has ports, its graph endpoints; stage newSource unless it is null.
[[nodiscard]] bool AddRenderEvent(RenderGraphSnapshot& inoutSnapshot,
                                  const QString& rootGraph,
                                  const RenderEvent& event,
                                  const QByteArray& newSource,
                                  QString& outError);
/// Change the trigger, watched sources, targets, source or builds of an event without endpoints.
/// ReplaceRenderScript edits one with endpoints.
[[nodiscard]] bool ReplaceRenderEvent(RenderGraphScriptFiles& inoutFiles, const RenderEvent& event, QString& outError);
/// Remove an event, its grants and the endpoints only it used. A variable it wrote gets a default if it has none.
[[nodiscard]] bool
RemoveRenderEvent(RenderGraphSnapshot& inoutSnapshot, const QString& rootGraph, const QString& id, QString& outError);

/// Apply a repair that describe-scripts' logic problem offers: AddDefault, UsePrevious or MatchScope.
/// @param problem The problem object with action, subject and related.
/// @return False for another action, or when the draft changed meanwhile.
[[nodiscard]] bool RepairRenderLogic(RenderGraphScriptFiles& inoutFiles, const QJsonObject& problem, QString& outError);
/// Button text of a logic repair, such as "Read the previous Gain". Empty when the problem offers none here.
[[nodiscard]] QString DescribeRenderLogicRepair(const RenderGraphScriptFiles& files, const QJsonObject& problem);
} // namespace ludus::editor
