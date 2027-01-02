#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include "internal/render_graph_job.h"
#include "internal/render_graph_provider_inventory.h"

#include <QPointer>
#include <QTimer>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;
QT_END_NAMESPACE

namespace ludus::editor
{
class EmptySearchNotice;

/// What the Algorithm Library needs from the workspace that owns the render-graph package (#3695). Every edit goes
/// through the workspace's document, so history, Save and validation stay in one owner. GUI thread only.
class RenderGraphProviderLibraryHost
{
public:
    virtual ~RenderGraphProviderLibraryHost() = default;
    /// Capture the draft for `render-graph providers` in outRequest, with the tools that build this project.
    /// draftDirectory is a new temporary directory the job owns. False with the reason and repair in outReason.
    [[nodiscard]] virtual bool
    CaptureProviderRequest(const QString& draftDirectory, RenderGraphJobRequest& outRequest, QString& outReason) = 0;
    [[nodiscard]] virtual ToolingPaths GetProviderTooling() const = 0;
    /// Identity of the draft an inventory describes; it changes with every accepted edit.
    [[nodiscard]] virtual foundation::uint64 GetProviderDraftRevision() const = 0;
    /// The pass selected on the canvas, or an empty node.
    [[nodiscard]] virtual RenderGraphNodeSelection GetProviderCaller() const = 0;
    [[nodiscard]] virtual QStringList GetProviderPackageFiles() const = 0;
    [[nodiscard]] virtual QByteArray GetProviderSource(const QString& file) const = 0;
    /// The generation that draws now, and separately why the latest candidate did not replace it.
    [[nodiscard]] virtual QString DescribeProviderPreview() const = 0;
    /// Authored options and uses that binding choice removes, for confirmation.
    [[nodiscard]] virtual QStringList ListProviderRemovals(const RenderGraphNodeSelection& caller,
                                                           const QueryProviderChoice& choice) const = 0;
    /// Apply one undoable draft edit. False with the repair in outReason, leaving the draft unchanged.
    [[nodiscard]] virtual bool
    BindProvider(const RenderGraphNodeSelection& caller, const QueryProviderChoice& choice, QString& outReason) = 0;
    [[nodiscard]] virtual bool CreateProviderDraft(const QueryProviderDraft& draft,
                                                   const RenderGraphNodeSelection& caller,
                                                   QString& outReason) = 0;
    [[nodiscard]] virtual bool SetProviderDefault(const QString& slot, const QString& provider, QString& outReason) = 0;
    [[nodiscard]] virtual bool OpenProviderSource(const QString& file, QString& outReason) = 0;
    [[nodiscard]] virtual bool ShowProviderCaller(const RenderGraphNodeSelection& caller, QString& outReason) = 0;

protected:
    RenderGraphProviderLibraryHost() = default;
    RenderGraphProviderLibraryHost(const RenderGraphProviderLibraryHost&) = default;
    RenderGraphProviderLibraryHost& operator=(const RenderGraphProviderLibraryHost&) = default;
};

/// The Algorithm Library: the query providers one pass can bind, from the project and the selected SDK. It lists
/// rejected choices with their missing requirement, binds one, copies an example into the project and changes a
/// slot default after showing the affected passes. The list is the CLI's `render-graph providers` result for the
/// captured draft; a later edit marks it stale and disables edits until it is read again.
/// Used as a tool window and inside the modal chooser of a pass. GUI thread only.
/// See docs/development/render-graph-authoring.md#use-the-algorithm-library.
class RenderGraphProviderLibraryWindow final : public QWidget
{
    Q_OBJECT
public:
    explicit RenderGraphProviderLibraryWindow(QWidget* parentOrNull = nullptr);
    ~RenderGraphProviderLibraryWindow() override;
    RenderGraphProviderLibraryWindow(const RenderGraphProviderLibraryWindow&) = delete;
    RenderGraphProviderLibraryWindow& operator=(const RenderGraphProviderLibraryWindow&) = delete;

    /// Attach the host. inoutHostLifetime is the QObject whose destruction ends inoutHost.
    void Attach(RenderGraphProviderLibraryHost& inoutHost, QObject& inoutHostLifetime);
    /// Choose for caller. A caller the inventory does not list yet applies when a read lists it.
    void SetCaller(const RenderGraphNodeSelection& caller);
    /// Read the draft's providers again. An active read restarts after it stops. The rows stay until the new
    /// result; a failed read keeps them, marked stale, with the reason.
    void Refresh();
    /// The document changed: mark the rows stale and, while visible, read again after typing pauses.
    void MarkDraftChanged();
    /// Report the preview's new state without reading providers.
    void RefreshPreviewState();
    /// Select the row of implementation id in slot (any slot when empty). False when it is absent or hidden.
    bool SelectProvider(const QString& id, const QString& slot = {});
    /// Read the providers and select one that package source file declares; the status says when none does. Emits
    /// RevealRequested so the host raises the window. False when no host is attached.
    bool RevealSource(const QString& file);
    /// Bind the caller to the current row. Confirms first when several passes share the node or the binding removes
    /// public options; Cancel changes nothing. False with the reason in the window.
    bool BindCurrent();
    /// Ask for the names of a project-owned copy of the current row, then create it.
    bool PromptProjectDraft();
    /// Confirm the affected passes, then make the current row its slot's default. Cancel changes nothing.
    bool PromptSlotDefault();
    /// Open a project provider's source, confirming first when several passes share it; show SDK source read-only.
    bool OpenCurrentSource();
    bool ShowCaller();
    bool CopyCurrentId();
    /// True when the rows describe the current draft and no read is running.
    [[nodiscard]] bool IsCurrent() const;
    [[nodiscard]] LUDUS_INLINE const QJsonObject& GetInventory() const noexcept
    {
        return mInventory;
    }
    [[nodiscard]] QString GetStatus() const;

Q_SIGNALS:
    /// A provider read ended; IsCurrent and GetStatus describe the outcome.
    void InventoryChanged();
    /// An edit was applied to the draft.
    void EditApplied();
    /// RevealSource ran; the host raises the window.
    void RevealRequested();
    /// Source or canvas was opened, so a modal chooser should close.
    void NavigationStarted();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void showEvent(QShowEvent* event) override;

private:
    void acceptInventory(const RenderGraphJobResult& result);
    void populateCallers();
    void populateRows();
    void applyFilter();
    void revealPendingSource();
    void updateCurrent();
    void report(const QString& message);
    bool reportEdit(bool isApplied, const QString& reason, const QString& success);
    /// Ask about shared uses and removed options over inoutParent; true when there are none or the author accepts.
    /// outShouldRemove is what the choice must carry.
    [[nodiscard]] bool confirmBinding(QWidget& inoutParent,
                                      const QueryProviderCaller& caller,
                                      const QueryProviderChoice& choice,
                                      bool& outShouldRemove);
    [[nodiscard]] bool canEdit(QString& outReason) const;
    [[nodiscard]] const QueryProviderRow* currentRowOrNull() const;
    [[nodiscard]] const QueryProviderCaller* currentCallerOrNull() const;
    [[nodiscard]] RenderGraphProviderLibraryHost* hostOrNull() const;

    QComboBox* mCallerChoice;
    QLineEdit* mFilter;
    QLabel* mSummary;
    EmptySearchNotice* mNoMatches;
    QTreeWidget* mTree;
    QPlainTextEdit* mDetails;
    QPushButton* mBind;
    QPushButton* mCreateDraft;
    QPushButton* mSetDefault;
    QPushButton* mOpenSource;
    QPushButton* mShowCaller;
    QPushButton* mCopyId;
    QLabel* mPreview;
    QLabel* mStatus;
    RenderGraphJob mJob;
    QTimer mRefreshTimer;
    RenderGraphProviderLibraryHost* mHostOrNull = nullptr;
    QPointer<QObject> mHostLifetime;
    RenderGraphNodeSelection mWantedCaller;
    QList<QueryProviderCaller> mCallers;
    QList<QueryProviderRow> mRows;
    QString mPendingSource; ///< File RevealSource waits to select after a read.
    QJsonObject mInventory;
    foundation::uint64 mInventoryRevision = 0;
    foundation::uint64 mNextRequest = 0;
    bool mHasInventory = false;
    bool mShouldRestart = false;
};
} // namespace ludus::editor
