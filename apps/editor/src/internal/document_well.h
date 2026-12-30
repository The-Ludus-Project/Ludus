#pragma once

// DocumentWell: the editor's central, Visual Studio-style tabbed document area
// (private editor header, not installed).
//
// The well presents registered document views (World, render graph, scripts,
// project settings, ...) as tabs in one or more tab groups. Groups are the
// leaves of a bounded tree of horizontal and vertical splitters, or float in
// their own windows. It owns presentation only: which views are open, their
// order, the active group, the splits and floating windows. It never owns a document's draft, history or
// files. Closing a tab hides that view and keeps the view (and its draft) alive
// so it can be reopened; discarding drafts stays with each document's owner.
// An owner-closed view instead asks its owner to close it, and the owner takes
// the view back with RemoveDocument.
// See docs/development/editor-workspace.md#workspace-layout.

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/fixed_array.hpp>

#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QRect;
class QSplitter;
class QTabWidget;
QT_END_NAMESPACE

namespace ludus::editor
{
/// Most tab groups the well shows, docked and floating together; a split or float beyond it is refused.
inline constexpr foundation::int32 MAX_DOCUMENT_GROUPS = 4;
/// Most nested splitters from the well to a tab group (the well's own splitter is depth 1). A split that would nest
/// deeper, and a saved arrangement that does, is refused.
inline constexpr foundation::int32 MAX_DOCUMENT_SPLIT_DEPTH = 3;

/// frame unchanged when a usable part of it is on some screen's available area; otherwise the same size (no larger
/// than the primary screen) centred on the primary screen. Used to recover windows from a disconnected display.
[[nodiscard]] QRect FitWindowOnScreen(const QRect& frame);

/// What closing a registered view's tab does.
enum class DocumentCloseMode : foundation::uint8
{
    /// The well hides the view and keeps it registered for a later OpenDocument.
    Hide,
    /// The well emits DocumentWell::CloseRequested and leaves the view open. Its owner
    /// decides (for example after asking to discard a dirty draft) and calls
    /// DocumentWell::RemoveDocument to close it.
    OwnerCloses,
};

/// Central tabbed document area with Visual Studio-style tab groups.
///
/// All methods are UI-thread only. Registered views must be distinct, non-null
/// widgets with a non-empty, unique objectName (used as the persisted ID). The
/// well reparents registered views and keeps them alive until it is destroyed.
class DocumentWell final : public QWidget
{
    Q_OBJECT
public:
    explicit DocumentWell(QWidget* parentOrNull = nullptr);
    ~DocumentWell() override;
    DocumentWell(const DocumentWell&) = delete;
    DocumentWell& operator=(const DocumentWell&) = delete;

    /// Register a document view with its tab title. The view starts closed and available.
    /// The well reparents the view and keeps it alive until RemoveDocument or destruction.
    /// @param closeMode Whether a tab close hides the view (the default) or asks its owner
    /// through CloseRequested.
    /// @pre document is not already registered and has a unique, non-empty objectName.
    void AddDocument(QWidget* document, const QString& title, DocumentCloseMode closeMode = DocumentCloseMode::Hide);
    /// Unregister a view and hand it back to the caller, who then owns it. Its tab is
    /// closed, empty groups are removed, and ActiveDocumentChanged and LayoutChanged are
    /// emitted when the arrangement changed. The view is hidden and unparented, not
    /// deleted. Later SaveState output no longer names it, and RestoreState skips its ID.
    /// Safe to call from a CloseRequested handler.
    /// @return False for an unregistered view; nothing changes then.
    bool RemoveDocument(QWidget* document);
    /// Open (when closed) and activate a registered, available view, then give it focus.
    /// @return False for an unregistered or unavailable view; nothing changes then.
    bool OpenDocument(QWidget* document);
    /// Activate the next (isForward) or previous open document in group/tab order,
    /// wrapping at either end and focusing the view. Closed views remain closed.
    /// @return False when no document is open; nothing changes then.
    bool ActivateAdjacentDocument(bool isForward);
    /// Close a view's tab, the user's close command. A Hide view stays registered and
    /// alive for a later OpenDocument. An OwnerCloses view stays open, and CloseRequested
    /// is emitted for it. Nothing happens for a view that is not open.
    void CloseDocument(QWidget* document);
    /// Close every open view's tab, as CloseDocument does for each. Hide views close
    /// first and empty groups are removed; then CloseRequested is emitted for each
    /// still-open OwnerCloses view in group and tab order.
    void CloseAllDocuments();
    /// Reopen and focus the most recently closed available Hide view in the active group.
    /// @return False when the history is empty.
    bool ReopenClosedDocument();
    /// True when a previously closed view can be reopened.
    [[nodiscard]] bool HasClosedDocuments() const;
    /// Forget closed tabs when the editor changes project sessions.
    void ClearClosedDocumentHistory();
    /// Allow or forbid opening a view; making it unavailable closes its tab. Used for
    /// views that need a loaded project (or, for the start page, its absence).
    void SetDocumentAvailable(QWidget* document, bool isAvailable);
    [[nodiscard]] bool IsDocumentAvailable(const QWidget* document) const;
    [[nodiscard]] bool IsDocumentOpen(const QWidget* document) const;
    /// True when the view is the current tab of any group, including a background group.
    /// Independent of whether the containing editor window is currently shown.
    [[nodiscard]] bool IsDocumentCurrent(const QWidget* document) const;
    /// True for a registered view whose tab close is decided by its owner.
    [[nodiscard]] bool IsDocumentOwnerClosed(const QWidget* document) const;
    /// Change a view's tab title, usually its file name.
    /// An optional tooltip gives the full path when the title is shortened.
    void SetDocumentTitle(QWidget* document, const QString& title, const QString& toolTip = {});
    [[nodiscard]] QString GetDocumentTitle(const QWidget* document) const;
    /// Mark a view as holding unsaved changes: its tab shows a dot in place of the close cross, and its tooltip says
    /// so. The mark is kept while the view is closed and returns with its tab.
    void SetDocumentModified(QWidget* document, bool isModified);
    [[nodiscard]] bool IsDocumentModified(const QWidget* document) const;
    /// Current view of the active tab group, or null when no document is open.
    [[nodiscard]] QWidget* GetActiveDocumentOrNull() const;
    /// Registered views in registration order.
    [[nodiscard]] QList<QWidget*> GetDocuments() const;

    /// Number of tab groups (at least one, possibly empty).
    [[nodiscard]] foundation::int32 GetGroupCount() const;
    /// Tab group showing document, or -1 when it is closed.
    [[nodiscard]] foundation::int32 GetGroupIndex(const QWidget* document) const;
    /// Index of the group that receives newly opened documents.
    [[nodiscard]] foundation::int32 GetActiveGroupIndex() const;
    /// Orientation of the well's own splitter: Horizontal places its children side by side (VS "vertical tab group").
    [[nodiscard]] Qt::Orientation GetSplitOrientation() const;
    /// True when the active document can move into a new group with this orientation: the active group is docked
    /// and holds at least two documents, the group limit is not reached, and either the splitter holding the group
    /// already has this orientation (or holds nothing else) or a nested split stays within MAX_DOCUMENT_SPLIT_DEPTH.
    [[nodiscard]] bool CanSplit(Qt::Orientation orientation) const;
    /// Move the active document into a new group after the active one. A different orientation from the group's
    /// splitter nests the two groups in a new branch in the active group's place, so Graph and Code can stack beside
    /// World. Neighbouring groups keep their sizes.
    /// @return False when CanSplit is false; nothing changes then.
    bool SplitActiveDocument(Qt::Orientation orientation);
    /// Move the active document into the neighbouring group (offset +1 or -1) in depth-first group order, docked groups
    /// before floating ones.
    /// @return False when there is no such group or document.
    bool MoveActiveDocument(foundation::int32 offset);
    /// Show distinct available views, focusing the first and keeping the second in its group.
    /// An optional leading view gets its own group too. Preserve existing dividers unless adding
    /// groups. Nested splits and floating groups first return to one flat row. Invalid requests leave the arrangement
    /// unchanged.
    bool ShowDocumentsSideBySide(QWidget* firstDocument, QWidget* secondDocument, QWidget* leadingOrNull = nullptr);
    /// Move every open document, floating ones included, into the first group and remove the others.
    void MergeGroups();
    /// Orientation of the splitter that directly holds document's docked group, or the well's own orientation when the
    /// document is closed or floating.
    [[nodiscard]] Qt::Orientation GetGroupOrientation(const QWidget* document) const;
    /// Splitters between the well and document's docked group: 1 for a group in the well's own splitter, 0 when the
    /// document is closed or floating.
    [[nodiscard]] foundation::int32 GetGroupDepth(const QWidget* document) const;

    /// Allow or forbid floating windows for the whole well (a browser host has none). Forbidding docks floating
    /// groups back into the well.
    void SetFloatingAvailable(bool isAvailable);
    [[nodiscard]] bool IsFloatingAvailable() const;
    /// Allow or forbid floating one view, for example a live viewport whose native surface stays in the main window.
    void SetDocumentFloatable(QWidget* document, bool canFloat);
    /// True when the active document can move into a new floating window: floating is available, the view may
    /// float, it is docked, and the group limit is not reached.
    [[nodiscard]] bool CanFloatActiveDocument() const;
    /// Move the active document into a new floating window over this well's window and focus it.
    /// @return False when CanFloatActiveDocument is false; nothing changes then.
    bool FloatActiveDocument();
    /// Move the active floating document back into the most recently active docked group and focus it. Closing a
    /// floating window docks every document it holds the same way; neither closes a document.
    /// @return False when the active document is not floating; nothing changes then.
    bool DockActiveDocument();
    /// Dock every floating document into the most recently active docked group, as closing their windows does.
    void DockFloatingDocuments();
    /// True when document is open in a floating window.
    [[nodiscard]] bool IsDocumentFloating(const QWidget* document) const;
    /// Floating window that shows document, or null when it is docked or closed.
    [[nodiscard]] QWidget* GetFloatingWindowOrNull(const QWidget* document) const;
    /// Move every floating window that no longer overlaps an available screen area onto the primary screen, as after
    /// a display is disconnected. Sizes shrink to fit that screen.
    /// @return Number of windows moved.
    foundation::int32 RecoverOffscreenWindows();

    /// Temporarily give the active docked group the whole well: other groups hide without closing. Unfocusing shows
    /// them again with the previous splits, scroll positions and keyboard focus. Any rearrangement ends the focus
    /// first, so a saved state never records the enlarged pane.
    /// @return False when there is nothing to enlarge (one docked group, or the active group floats) or the state is
    /// already as requested.
    bool SetPaneFocused(bool isFocused);
    [[nodiscard]] bool IsPaneFocused() const;

    /// Serialize open documents, groups, the split tree with its ratios, floating windows and the active group
    /// (version 2). Contains only registered objectNames and numbers; no paths or document content. While a pane is
    /// focused, the arrangement it returns to is saved.
    [[nodiscard]] QJsonObject SaveState() const;
    /// Restore a SaveState object, or a version 1 flat split, which becomes one branch. Every value is validated
    /// before anything moves: version, group count, split depth, unique view IDs (version 2), finite positive ratios,
    /// each group placed exactly once and bounded window geometry. Malformed input returns false and leaves the
    /// current arrangement unchanged. Unknown (including removed) or unavailable IDs are skipped, and groups left empty
    /// are pruned. A floating window that would be off every screen opens on the primary screen; without floating
    /// support its group docks instead. Restoring only rearranges tabs: views absent from the state are hidden, no
    /// CloseRequested is emitted, and a group that already shows a restored view keeps hosting it.
    /// @param outSkippedOrNull When given, receives one reason per skipped view or floating window.
    bool RestoreState(const QJsonObject& state, QStringList* outSkippedOrNull = nullptr);

Q_SIGNALS:
    /// The active document changed (null when the well became empty).
    void ActiveDocumentChanged(QWidget* documentOrNull);
    /// Documents were opened, closed, moved or regrouped.
    void LayoutChanged();
    /// The list of views eligible for reopening changed.
    void ClosedDocumentHistoryChanged();
    /// A floating document window was created; the shell may add its shortcuts to it.
    void FloatingWindowCreated(QWidget* window);
    /// The user asked to close an open OwnerCloses view (tab close button, tab menu,
    /// CloseDocument or CloseAllDocuments). The view stays open until its owner calls
    /// RemoveDocument; ignoring the request keeps it open.
    void CloseRequested(QWidget* document);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    static constexpr foundation::usize MAX_CLOSED_DOCUMENTS = 32;
    struct Entry final
    {
        QWidget* Document;
        QString Title;
        QString ToolTip{};
        bool IsAvailable;
        DocumentCloseMode CloseMode;
        bool IsModified = false;
        bool CanFloat = true;
    };
    /// One validated, resolved arrangement: groups and a split tree that names each docked group once.
    struct Arrangement;
    struct PaneFocus;
    [[nodiscard]] QTabWidget* createGroup();
    [[nodiscard]] QSplitter* createBranch(Qt::Orientation orientation);
    [[nodiscard]] QTabWidget* activeGroup() const;
    [[nodiscard]] QTabWidget* lastDockedGroup() const;
    [[nodiscard]] const Entry* findEntryOrNull(const QWidget* document) const;
    [[nodiscard]] Entry* findEntryOrNull(const QWidget* document);
    [[nodiscard]] QTabWidget* groupOfOrNull(const QWidget* document) const;
    [[nodiscard]] QWidget* floatingWindowOfOrNull(const QTabWidget* group) const;
    [[nodiscard]] QSplitter* parentSplitterOrNull(const QWidget* widget) const;
    [[nodiscard]] foundation::int32 getSplitterDepth(const QSplitter* splitter) const;
    void insertInto(QTabWidget* group, QWidget* document, foundation::int32 index);
    /// Show entry's title, unsaved mark and tooltip on its tab, if it has one.
    void renderTab(const Entry& entry);
    void detach(QWidget* document);
    void hideDocument(QWidget* document);
    void rememberClosedDocument(QWidget* document);
    void forgetClosedDocument(QWidget* document);
    void requestClose(const QList<QWidget*>& documents);
    /// Remove empty groups and floating windows, collapse single-child branches and refresh the group order.
    void removeEmptyGroups();
    void collapseBranches();
    /// Rebuild mGroups: docked groups depth first, then floating groups.
    void refreshGroupOrder();
    void collectGroups(const QSplitter* splitter, QList<QTabWidget*>& inoutGroups) const;
    /// Move every docked group into the well's own splitter in order, dropping nested branches.
    void flattenSplits();
    [[nodiscard]] QWidget* createFloatingWindow(QTabWidget* group, const QRect& geometry);
    void dockFloatingGroup(QTabWidget* group);
    [[nodiscard]] QRect getDefaultFloatingGeometry(const QWidget* document) const;
    void setActiveGroup(QTabWidget* group);
    void publishActiveDocument();
    void showTabMenu(QTabWidget* group, foundation::int32 index, const QPoint& position);
    [[nodiscard]] QJsonObject saveSplit(const QSplitter* splitter) const;
    [[nodiscard]] bool parseState(const QJsonObject& state, Arrangement& outArrangement, QStringList& outSkipped) const;
    void applyArrangement(const Arrangement& arrangement);
    void endPaneFocus();

    QSplitter* mSplitter;
    QList<QTabWidget*> mGroups;
    QList<QWidget*> mFloatingWindows;
    QList<Entry> mEntries;
    foundation::FixedArray<QWidget*, MAX_CLOSED_DOCUMENTS> mClosedDocuments;
    QTabWidget* mActiveGroupOrNull = nullptr;
    /// Docked group that was active last, where a docked-back document returns.
    QTabWidget* mLastDockedGroupOrNull = nullptr;
    QWidget* mPublishedDocumentOrNull = nullptr;
    PaneFocus* mPaneFocusOrNull = nullptr;
    bool mIsFloatingAvailable = true;
    // Closed views are parented here, hidden, so they stay alive and keep their state.
    QWidget* mParking;
};
} // namespace ludus::editor
