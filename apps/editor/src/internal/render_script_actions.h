#pragma once

// Every render-script edit of the Rendering workspace (RS5). The canvas menu, the Scripts tab and node Details call the
// same operations, so each is one undoable document step with one confirmation and the same repair text.

#include <ludus/foundation/base/types.h>

#include "internal/render_graph_document.h"
#include "internal/render_script_controller.h"

#include <QDialog>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>

QT_BEGIN_NAMESPACE
class QComboBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QMenu;
class QPushButton;
class QSpinBox;
QT_END_NAMESPACE

namespace ludus::editor
{
class GraphBindingsDocument;

/// GUI thread only.
class RenderScriptActions final : public QObject
{
    Q_OBJECT
public:
    /// Both owners must outlive this object.
    RenderScriptActions(RenderGraphDocument& inoutDocument,
                        RenderScriptController& inoutController,
                        QObject* parentOrNull = nullptr);

    /// Borrow the project's declared graphs, or null for a project without bindings.
    void SetGraphBindings(const GraphBindingsDocument* bindingsOrNull);
    /// Why no script can be added to the shown graph now, with the repair; empty when one can.
    [[nodiscard]] QString DescribeAddProblem() const;
    /// True when binding the graph to a World or scene repairs DescribeAddProblem.
    [[nodiscard]] bool ShouldOfferBinding() const;

    /// Open Add Render Script over inoutSurface, starting at an endpoint when producer names one.
    void Add(QWidget& inoutSurface, const QString& producer = {}, const QString& port = {});
    /// Change a script's trigger, targets, source or builds.
    void Edit(QWidget& inoutSurface, const QString& id);
    /// Point a script's endpoint at another producer. An empty port takes the one its problem names, or the first.
    void Rebind(QWidget& inoutSurface, const QString& id, const QString& port = {});
    /// Confirm, then remove the script and the endpoints only it used.
    void Remove(QWidget& inoutSurface, const QString& id);
    /// The repair a script's problem offers.
    void Repair(QWidget& inoutSurface, const QString& id);
    /// Run or cancel. A refusal is reported through Failed.
    void Run(const QString& id);
    void Cancel(const QString& id);
    /// Show the callback at a one-based line; zero keeps the caret.
    void GoToCode(const QString& id, foundation::int32 line = 0, foundation::int32 column = 0);
    /// Commit candidate as one undo step named name. False with outError when the document rejects it.
    [[nodiscard]] bool
    Commit(const RenderGraphSnapshot& candidate, const char* name, const QString& id, QString& outError);
    /// Add one submenu per script of rows and, when it can bind the producer, Add Render Script….
    void AddMenu(QMenu& inoutMenu, QWidget& inoutSurface, const QString& producer);

    [[nodiscard]] RenderGraphDocument& GetDocument() noexcept
    {
        return mDocument;
    }
    [[nodiscard]] RenderScriptController& GetController() noexcept
    {
        return mController;
    }

Q_SIGNALS:
    /// The document changed by one step about script id; the workspace refreshes and schedules checks.
    void Edited(const QString& id);
    /// An operation was refused; the text includes its repair.
    void Failed(const QString& message);
    /// Show source of script id in the Scripts tab.
    void CodeRequested(const QString& id, const QString& source, foundation::int32 line, foundation::int32 column);
    /// Edit an event without graph endpoints, whose trigger the script form does not hold.
    void EventEditRequested(QWidget* surface, const QString& id);
    /// The author chose to declare the graph for Worlds and scenes.
    void BindingRequested();

private:
    [[nodiscard]] const RenderScriptRow* findRowOrNull(const QString& id);

    RenderGraphDocument& mDocument;
    RenderScriptController& mController;
    const GraphBindingsDocument* mBindingsOrNull = nullptr;
    QVector<RenderScriptRow> mRows;
};

/// Add, edit and rebind form. It stays open, with the reason, until its edit is accepted.
class RenderScriptDialog final : public QDialog
{
    Q_OBJECT
public:
    enum class Purpose : foundation::uint8
    {
        Add,
        Edit,
        Rebind,
    };
    /// inoutActions must outlive the dialog. attachment is the edited row; ignored for Add.
    RenderScriptDialog(RenderScriptActions& inoutActions,
                       Purpose purpose,
                       const RenderScriptAttachment& attachment,
                       const QString& producer,
                       const QString& port,
                       QWidget* parentOrNull);

    void accept() override;

private:
    void refreshEndpoints();
    void refreshChoices();
    void refreshSummary();
    void showError(const QString& message);
    [[nodiscard]] const RenderScriptCandidate* selectedCandidateOrNull() const;
    [[nodiscard]] QString getImplementation() const;
    [[nodiscard]] QString getProposedId() const;
    [[nodiscard]] bool commitAdd(QString& outError);
    [[nodiscard]] bool commitEdit(QString& outError);
    [[nodiscard]] bool commitRebind(QString& outError);
    [[nodiscard]] bool readTargets(RenderScriptAttachment& inoutAttachment, QString& outError) const;

    RenderScriptActions& mActions;
    Purpose mPurpose;
    RenderScriptAttachment mAttachment;
    QVector<RenderScriptCandidate> mCandidates;
    QString mWantedProducer;
    QString mWantedPort;
    QString mRebindPort;
    QFormLayout* mForm;
    QLabel* mStatus;
    QComboBox* mEndpoint;
    QComboBox* mImplementation;
    QLineEdit* mName;
    QComboBox* mTrigger;
    QSpinBox* mInterval;
    QComboBox* mTargets;
    QComboBox* mBuilds;
    QComboBox* mFieldType;
    QSpinBox* mCount;
    QLabel* mSummary;
    QLabel* mSetup;
    QPushButton* mCopyStub;
    QLabel* mError;
    QPushButton* mAccept;
    bool mIsNameEdited = false;
};
} // namespace ludus::editor
