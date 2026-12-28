#pragma once

// The World Data window (WD6). It edits a candidate of one declaration, previews its real records, and publishes only
// on Apply. Cancel drops the candidate; the applied and drawn versions never change before that.

#include "internal/document_history.h"
#include "internal/world_data_document.h"
#include "internal/world_data_live_set.h"
#include "internal/world_data_pages.h"

#include <ludus/foundation/base/types.h>

#include <QDialog>
#include <QString>
#include <QTimer>

QT_BEGIN_NAMESPACE
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTabWidget;
class QTreeWidget;
QT_END_NAMESPACE

namespace ludus::editor
{
/// One modeless window for every declaration of the project. GUI thread only. It borrows the document, host and live
/// set, which outlive it.
class WorldDataEditor final : public QDialog, private WorldDataPageOwner
{
    Q_OBJECT
public:
    WorldDataEditor(WorldDataDocument& inoutDocument,
                    WorldDataHost& inoutHost,
                    WorldDataLiveSet& inoutLive,
                    QWidget* parentOrNull = nullptr);
    ~WorldDataEditor() override;

    /// Start a declaration for an existing input of the open graph, or for a new one when input is empty. Nothing is
    /// saved, and no graph node is created, before Apply.
    void BeginNew(const QString& input = {});
    /// Show an applied declaration. False when the ID is unknown or the author keeps the current candidate.
    [[nodiscard]] bool Open(const QString& entry);
    /// Validate, write the graph input and declaration, and publish. On failure nothing changes and the window shows
    /// the repair.
    [[nodiscard]] bool Apply();
    /// Drop every unapplied edit.
    void Cancel();
    /// Whether the candidate differs from the applied declaration.
    [[nodiscard]] bool HasUnappliedEdits() const;
    /// Ask about unapplied edits. False keeps the window as it is.
    [[nodiscard]] bool ConfirmLeave();
    [[nodiscard]] const WorldDataCandidate& GetCandidate() const override
    {
        return mCandidate;
    }
    /// ID of the shown declaration. Apply derives the ID of a new one from its name.
    [[nodiscard]] const QString& GetEntry() const noexcept
    {
        return mCandidate.Entry.Id;
    }

protected:
    /// Escape and the close button ask before they drop unapplied edits.
    void reject() override;

private:
    void CommitCandidate(const WorldDataCandidate& candidate, const char* name) override;
    void LocateEntities(const QStringList& entities) override;
    [[nodiscard]] WorldDataHost& GetHost() override
    {
        return mHost;
    }

    void buildWindow();
    [[nodiscard]] QWidget* buildRecords();
    void showCandidate(const WorldDataCandidate& candidate, const WorldDataCandidate& applied);
    [[nodiscard]] WorldDataCandidate makeApplied(const WorldDataEntry& entry) const;
    void followDocument();
    void followGraph();
    [[nodiscard]] QString findApplyProblem() const;
    void schedulePreview();
    void refreshPreview();
    void render();
    void renderEntries();
    void renderState();
    void renderRecords();
    void showProblem();
    void undo();
    void redo();
    void removeEntry();
    void save();
    void replaceFile();
    void reloadFile();
    void locateRow();
    void report(const QString& message);

    WorldDataDocument& mDocument;
    WorldDataHost& mHost;
    WorldDataLiveSet& mLive;
    WorldDataCandidate mCandidate;
    /// Candidate as last applied. A new declaration compares with its starting point.
    WorldDataCandidate mApplied;
    DocumentHistory<WorldDataCandidate> mHistory;
    WorldDataPreview mPreview;
    WorldDataLayout mLayout;
    QList<WorldDataSourceField> mSources;
    QList<WorldDataIssue> mIssues;
    QTimer mTimer;
    QString mReport;
    bool mIsNew = false;
    bool mHasEntry = false;
    bool mIsApplying = false;

    QComboBox* mEntries;
    QLineEdit* mName;
    QPushButton* mNew;
    QPushButton* mRemove;
    QTabWidget* mTabs;
    WorldDataSelectionPage* mSelectionPage;
    WorldDataExtractionPage* mExtractionPage;
    WorldDataLayoutPage* mLayoutPage;
    WorldDataMappingPage* mMappingPage;
    WorldDataSchedulingPage* mSchedulingPage;
    QLabel* mDraftState;
    QLabel* mPreviewState;
    QLabel* mRenderState;
    QTreeWidget* mRecords;
    QLabel* mCounts;
    QPushButton* mLocateRow;
    QLabel* mProblem;
    QPushButton* mShowProblem;
    QLabel* mFileState;
    QPushButton* mReload;
    QPushButton* mReplaceFile;
    QPushButton* mUndo;
    QPushButton* mRedo;
    QPushButton* mCancel;
    QPushButton* mApply;
    QPushButton* mSave;
};
} // namespace ludus::editor
