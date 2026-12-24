#pragma once

#include "internal/code_document_controller.h"
#include "internal/code_editor.h"

#include <ludus/foundation/base/types.h>

#include <QJsonObject>
#include <QString>
#include <QTimer>
#include <QWidget>

namespace ludus::editor
{
class CodeFileDocument;
class CodeConflictBanner;
class CodeChangeMarkerService;

/// One open view of a file: a CodeEditor bound to a shared file host, with its
/// own scroll, cursors, wrap and preview state (CE01, CE02). Two tabs over the
/// same host mirror each other's text while keeping their own view state.
/// The tab does not own the host; the registry does. GUI thread only.
class CodeDocumentTab final : public QWidget
{
    Q_OBJECT
public:
    /// @param hostOrNull The shared file host to bind, or null for an empty tab.
    /// @param absolutePath The file's path, used as the tab identity and title.
    /// @param shouldStageOpening Allow a line-dense file to paint before its projection is complete.
    CodeDocumentTab(CodeFileDocument* hostOrNull,
                    const QString& absolutePath,
                    QWidget* parentOrNull = nullptr,
                    bool shouldStageOpening = false);
    /// Destroys the controller before its editor: the controller's destructor
    /// restores the editor's history mode, and Qt deletes children in creation order.
    ~CodeDocumentTab() override;

    /// Whether the editor is showing source while its editable projection is being prepared.
    [[nodiscard]] bool IsOpening() const noexcept;
    /// Finish preparing now for an input or navigation operation that requires the full document.
    void FinishStagedOpen();
    /// Stop the deferred work before releasing the borrowed file host.
    void CancelStagedOpen();

    [[nodiscard]] CodeEditor& GetEditor() const noexcept
    {
        return *mEditor;
    }
    [[nodiscard]] CodeDocumentController& GetController() const noexcept
    {
        return *mController;
    }
    [[nodiscard]] CodeFileDocument* GetHostOrNull() const noexcept
    {
        return mHostOrNull;
    }
    [[nodiscard]] const QString& GetPath() const noexcept
    {
        return mPath;
    }

    /// Preview tabs open on a single click and are replaced by the next preview;
    /// editing, saving or a double-click makes the tab permanent (CE01).
    [[nodiscard]] bool IsPreview() const noexcept
    {
        return mIsPreview;
    }
    void SetPreview(bool isPreview);
    /// Promote a preview tab to permanent; a no-op when already permanent.
    void MakePermanent();
    /// Identify a tab whose content is owned by the current editor session.
    void SetSessionKey(const QString& key);
    [[nodiscard]] const QString& GetSessionKey() const noexcept;
    /// Bind a borrowed package source, or detach it before the package is replaced.
    void BindSessionHost(CodeDocumentHost* hostOrNull);
    /// Populate an immutable captured source with its provenance.
    void SetReadOnlySource(const QString& text, const QString& explanation);
    void AddSessionControls(QWidget& inoutControls, QWidget& inoutStatus);
    void ShowEditorControls();

    /// Re-synchronize the projection from the host after another view edited it.
    /// The controller's guard prevents the mirrored delta from being re-sent.
    void MirrorFromHost();
    /// Re-read the host after it was replaced from disk (reload, discard): the
    /// text, the read-only state and the explanation bar follow the host.
    void RefreshFromHost();

    /// Refresh the editor's undo/redo availability from the host.
    void RefreshHistoryAvailability();

    /// Whether the bound host's buffer differs from disk, for the dirty dot.
    [[nodiscard]] bool IsDirty() const;
    /// Whether the bound host is read-only, for the lock badge and the banner.
    [[nodiscard]] bool IsReadOnly() const;

    /// The conflict/explanation banner shown above this view.
    [[nodiscard]] CodeConflictBanner& GetBanner() const noexcept
    {
        return *mBanner;
    }
    /// Git change-marker service for this tab (CE18).
    [[nodiscard]] CodeChangeMarkerService& GetChangeMarkers() const noexcept
    {
        return *mChangeMarkers;
    }

    /// Serialize this tab's per-project view state: path, preview flag, and the
    /// caret/scroll so a project restore reopens it where the user left off.
    [[nodiscard]] QJsonObject SaveViewState() const;
    /// Restore caret and scroll from SaveViewState output; unknown fields ignored.
    void RestoreViewState(const QJsonObject& state);

Q_SIGNALS:
    /// The user made an edit that must mirror to sibling tabs and update dirty.
    void Edited();
    void WorkspaceHistoryRequested(bool shouldRedo);
    /// A first edit, save or explicit action promoted this tab to permanent.
    void BecamePermanent();
    /// A bound-edit failure message to surface without losing the draft (CE20).
    void Failed(const QString& message);
    void SessionClosed();
    void OpeningFinished();

private:
    void bindHost(const CodeDocumentIdentity* projectedIdentityOrNull = nullptr);
    [[nodiscard]] bool beginStagedOpen();
    void appendOpeningText(QTextCursor& inoutCursor, foundation::isize lastUnit);
    void advanceStagedOpen();
    bool eventFilter(QObject* watched, QEvent* event) override;

    CodeEditor* mEditor;
    CodeDocumentController* mController;
    CodeConflictBanner* mBanner;
    CodeChangeMarkerService* mChangeMarkers;
    CodeFileDocument* mHostOrNull;
    CodeDocumentHost* mSessionHostOrNull = nullptr;
    QString mPath;
    QString mSessionKey;
    QString mOpeningText;
    CodeDocumentIdentity mOpeningIdentity;
    foundation::isize mProjectedUnits = 0;
    QTimer mOpeningTimer;
    bool mIsPreview = false;
};
} // namespace ludus::editor
