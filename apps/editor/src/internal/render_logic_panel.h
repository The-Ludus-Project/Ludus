#pragma once

#include <ludus/foundation/base/types.h>

#include "internal/render_logic_actions.h"

#include <QJsonObject>
#include <QString>
#include <QTreeWidget>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QLabel;
class QMimeData;
class QPlainTextEdit;
class QPushButton;
class QSplitter;
class QTabBar;
QT_END_NAMESPACE

namespace ludus::editor
{
class ActionStrip;

/// Drag payload of a render variable, holding its ID.
[[nodiscard]] QString GetRenderVariableMimeType();
/// Variable that data carries, or empty.
[[nodiscard]] QString ReadRenderVariableDrag(const QMimeData& data);

/// List of variables or events. A variable dropped on an event is read by it; an event dropped on a variable writes it.
class RenderLogicTree final : public QTreeWidget
{
    Q_OBJECT
public:
    RenderLogicTree(bool isEvents, QWidget* parentOrNull = nullptr);

    [[nodiscard]] QString GetSelected() const;
    void Select(const QString& id);

Q_SIGNALS:
    /// A row of the other list was dropped on row id.
    void Dropped(const QString& id, const QString& dragged);
    void RenameRequested(const QString& id);
    void RemoveRequested(const QString& id);

protected:
    [[nodiscard]] QStringList mimeTypes() const override;
    [[nodiscard]] QMimeData* mimeData(const QList<QTreeWidgetItem*>& items) const override;
    [[nodiscard]] Qt::DropActions supportedDropActions() const override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dropEvent(QDropEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

private:
    [[nodiscard]] bool canDrop(const QMimeData& dragged, QPoint position) const;

    bool mIsEvents;
};

/// @brief The Rendering workspace's Variables view (RV3): declarations, events and what they did for the shown render.
///
/// It edits the same graph document as the canvas and follows the live preview. A narrow view shows one list or the
/// details at a time and keeps the selection. GUI thread only.
class RenderLogicPanel final : public QWidget
{
    Q_OBJECT
public:
    /// inoutActions must outlive the panel.
    explicit RenderLogicPanel(RenderLogicActions& inoutActions, QWidget* parentOrNull = nullptr);

    /// Select a variable or event and show its details.
    void Show(const QString& id, bool isEvent);
    [[nodiscard]] const QString& GetSelected() const noexcept
    {
        return mSelected;
    }
    [[nodiscard]] bool IsEventSelected() const noexcept
    {
        return mIsEvent;
    }
    /// Show a refused operation here, where the author acted.
    void ShowProblem(const QString& message);

protected:
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;

private:
    void scheduleRefresh();
    void refresh();
    void refreshLists();
    void refreshDetails();
    void refreshStatus();
    void refreshLayout();
    void select(const QString& id, bool isEvent);
    void showMenu(RenderLogicTree& inoutTree, const QPoint& position);
    void addCommands(QMenu& inoutMenu);
    [[nodiscard]] QString describeVariable(const RenderVariable& variable) const;
    [[nodiscard]] QString describeEvent(const RenderEvent& event) const;

    RenderLogicActions& mActions;
    QVector<RenderVariable> mVariables;
    QVector<RenderEvent> mEvents;
    QString mSelected;
    bool mIsEvent = false;
    QString mProblem;
    /// Baseline saved last, shown until another row is selected.
    QString mSaved;
    /// Repair the status line offers.
    QJsonObject mDraftProblem;
    /// Repair the details offer.
    QJsonObject mRowProblem;
    QLabel* mStatus;
    QPushButton* mStatusRepair;
    QLabel* mReplay;
    QPushButton* mReturnToLive;
    QTabBar* mPages;
    QSplitter* mSplit;
    QSplitter* mLists;
    QWidget* mVariablePage;
    QWidget* mEventPage;
    QWidget* mDetailPage;
    RenderLogicTree* mVariableTree;
    RenderLogicTree* mEventTree;
    QLabel* mVariablesEmpty;
    QLabel* mEventsEmpty;
    QPushButton* mAddVariable;
    QPushButton* mAddEvent;
    QLabel* mTitle;
    QLabel* mRowProblemText;
    QPushButton* mRowRepair;
    ActionStrip* mCommands;
    QPushButton* mEdit;
    QPushButton* mConnect;
    QPushButton* mRun;
    QPushButton* mReplayLast;
    QPushButton* mBypass;
    QPushButton* mCode;
    QPushButton* mSaveBaseline;
    QPushButton* mCompareBaseline;
    QPushButton* mRemove;
    QLabel* mFacts;
    QPlainTextEdit* mLog;
    bool mIsNarrow = false;
    bool mIsRefreshing = false;
    bool mHasPendingRefresh = false;
};
} // namespace ludus::editor
