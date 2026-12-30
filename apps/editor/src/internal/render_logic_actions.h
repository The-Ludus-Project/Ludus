#pragma once

// Every variable and event edit of the Rendering workspace (RV3). The Variables view, the canvas menus, node Details
// and World fields call the same operations, so each is one undoable document step with the same confirmation and
// repair.

#include <ludus/foundation/base/types.h>

#include "internal/render_graph_variables.h"
#include "internal/render_logic_catalog.h"
#include "internal/render_script_actions.h"

#include <QByteArray>
#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>

QT_BEGIN_NAMESPACE
class QMenu;
class QWidget;
QT_END_NAMESPACE

namespace ludus::editor
{
/// Choices an Add Event form starts with.
struct RenderEventPreset final
{
    /// Catalog operation; empty starts at the first.
    QString Operation;
    /// Variables it reads, in operand order.
    QStringList Reads;
    /// Graph input it supplies, or result it reads.
    QString Producer;
    QString Port;
    /// Variable it writes; empty offers a new one.
    QString Output;
};

/// GUI thread only.
class RenderLogicActions final : public QObject
{
    Q_OBJECT
public:
    /// inoutScripts must outlive this object.
    explicit RenderLogicActions(RenderScriptActions& inoutScripts, QObject* parentOrNull = nullptr);

    /// Declarations and events of the draft. False with the reason when the sidecar cannot be read.
    [[nodiscard]] bool
    ReadDraft(QVector<RenderVariable>& outVariables, QVector<RenderEvent>& outEvents, QString& outError) const;

    /// Open New Variable over inoutSurface. A preset with a World field keeps following it.
    void AddVariable(QWidget& inoutSurface, const RenderVariable& preset = {});
    /// Change a variable. shouldRename selects its name, as F2 does.
    void EditVariable(QWidget& inoutSurface, const QString& id, bool shouldRename = false);
    /// Confirm, then remove the variable with its connections.
    void RemoveVariable(QWidget& inoutSurface, const QString& id);

    /// Open New Event.
    void AddEvent(QWidget& inoutSurface, const RenderEventPreset& preset = {});
    /// Change when an event runs, what it watches, its targets and builds.
    void EditEvent(QWidget& inoutSurface, const QString& id);
    /// Confirm, then remove the event with the endpoints only it used.
    void RemoveEvent(QWidget& inoutSurface, const QString& id);

    /// Connect, change or remove one event's use of a variable. A second writer asks before it replaces the first.
    void Connect(QWidget& inoutSurface, const QString& variable, const QString& event, RenderVariableAccess access);
    /// Connect for reading, choosing the previous value when the writer runs later.
    void ConnectForReading(QWidget& inoutSurface, const QString& variable, const QString& event);
    /// Apply the repair of a draft problem: one undoable edit, the source, or the form that settles it.
    void Repair(QWidget& inoutSurface, const QJsonObject& problem);
    /// Button text of that repair; empty when the message alone says what to do.
    [[nodiscard]] QString DescribeRepair(const QJsonObject& problem) const;

    /// Freeze the live values and open Save as Baseline with variable id selected, or none when it is empty.
    /// @return Project-relative path of the saved baseline, or empty.
    QString SaveBaseline(QWidget& inoutSurface, const QString& id);
    /// Freeze the live values and compare them with a saved baseline. Nothing is written.
    void CompareBaseline(QWidget& inoutSurface, const QString& id);

    /// Add the variable commands of one canvas node, or of the whole graph when producer is empty.
    void AddMenu(QMenu& inoutMenu, QWidget& inoutSurface, const QString& producer);
    /// Add one submenu per event (for a variable) or variable (for an event) with the possible accesses.
    void AddConnectionMenu(QMenu& inoutMenu, QWidget& inoutSurface, const QString& id, bool isEvent);

    /// Commit candidate as one undo step named name.
    [[nodiscard]] bool
    Commit(const RenderGraphSnapshot& candidate, const char* name, const QString& id, QString& outError);
    /// Renumber callbacks after connections changed, also by Undo and Redo. Call for every document change.
    void FollowConnections();

    [[nodiscard]] RenderScriptActions& GetScripts() noexcept
    {
        return mScripts;
    }
    [[nodiscard]] RenderScriptController& GetController() noexcept
    {
        return mScripts.GetController();
    }
    [[nodiscard]] const RenderScriptController& GetController() const noexcept
    {
        return mScripts.GetController();
    }

Q_SIGNALS:
    /// An operation was refused; the text includes its repair.
    void Failed(const QString& message);
    /// Show a variable or event in the Variables view.
    void SelectionRequested(const QString& id, bool isEvent);

private:
    /// Variables that a callback numbers, in its order.
    struct Numbering final
    {
        QString Source;
        QStringList Inputs;
        QStringList Outputs;

        [[nodiscard]] bool operator==(const Numbering& other) const = default;
    };
    /// Text of a callback for one numbering, so Undo restores it exactly.
    struct Text final
    {
        Numbering Order;
        QByteArray Bytes;
    };

    [[nodiscard]] static Numbering getNumbering(const RenderEvent& event);
    [[nodiscard]] QByteArray getSource(const QString& path) const;
    [[nodiscard]] bool findVariable(const QString& id, RenderVariable& outVariable);
    [[nodiscard]] bool findEvent(const QString& id, RenderEvent& outEvent);
    /// Apply edit to the draft's sidecar and commit it.
    template <typename Edit>
    void editFiles(const char* name, const QString& id, const Edit& edit);

    RenderScriptActions& mScripts;
    QString mProject;
    QMap<QString, Numbering> mNumbering;
    /// The text each event had before its last renumbering, and after it.
    QMap<QString, Text> mBefore;
    QMap<QString, Text> mAfter;
};
} // namespace ludus::editor
