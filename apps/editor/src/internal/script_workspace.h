#pragma once

#include <ludus/foundation/base/types.h>

#include "internal/debug_inspection.h"

#include "internal/controller.h"
#include "internal/error_list.h"
#include "internal/luau_debug_adapter.h"
#include "internal/script_code_document.h"

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>
#include <QTextCursor>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QComboBox;
class QDialog;
class QToolButton;
class QLabel;
class QPushButton;
class QSpinBox;
class QSplitter;
class QTabBar;
class QTableWidget;
QT_END_NAMESPACE
namespace ludus::editor
{
class CodeEditor;
class CodeReferenceAssistance;
class LuauReferenceHost;
class LuauScriptReferences;
class ScriptLanguageService;
class CodeDocumentController;
class PlayCapturePanel;
class StateView;
// Project-owned source/sequence drafts. Process and play ownership stay in the
// controller. Loading only reads bounded files; cooking/activation are explicit.
class ScriptWorkspace final : public QWidget
{
    Q_OBJECT
public:
    explicit ScriptWorkspace(EditorController* controller, QWidget* parent = nullptr);
    /// Destroys the source controller before its editor (see RendererWorkspace).
    ~ScriptWorkspace() override;
    void SetProject(const QString& root, const QString& source, const QString& preset);
    void Refresh();
    [[nodiscard]] QList<ErrorListEntry> GetCookEntries() const;
    [[nodiscard]] bool ActivateCookDiagnostic(foundation::int32 index);
    [[nodiscard]] bool OpenAsset(const QString& asset, int line = 0, int column = 0);
    /// Attach catalog, World entity, preview and Used By services for contract-typed Luau references.
    void SetReferenceHost(LuauReferenceHost* hostOrNull);
    /// The reference assistance attached to the script editor, or null when no reference host is set.
    [[nodiscard]] CodeReferenceAssistance* GetReferenceAssistanceOrNull() const noexcept
    {
        return mReferenceAssistanceOrNull;
    }
    /// Show Used By for the asset or World entity reference at the script caret.
    [[nodiscard]] bool ShowUsedByAtCaret(QString& outMessage);
    /// Current draft text of the loaded script (including unsaved edits), or empty when none is open.
    [[nodiscard]] QString GetCurrentText() const;
    /// Absolute source path of the loaded draft; empty when no program is selected.
    [[nodiscard]] QString GetPath() const;
    [[nodiscard]] bool ConfirmDiscard();
    [[nodiscard]] bool Dirty() const noexcept
    {
        return Dirty_;
    }
    [[nodiscard]] bool Save();
    [[nodiscard]] bool CanSave() const noexcept;
    [[nodiscard]] bool CanUndo() const;
    [[nodiscard]] bool CanRedo() const;
    void Undo();
    void Redo();
    void Send(const QString& action);

    /// Offer the main window's existing New Script action in the empty state.
    void EnableScriptCreation();

Q_SIGNALS:
    void DocumentChanged();
    /// The empty state's New Script action was chosen.
    void NewScriptRequested();
    void CookDiagnosticsChanged();

private:
    void CommitPending();
    void OpenSelected();
    void RenderGraph();
    /// Shows the "No script selected" state in place of the editor while no script is chosen.
    void renderEmptyState();
    /// Give expanded debugger or replay controls a usable share below the editor.
    void arrangeTools(bool isExpanded);
    /// Show one lower tab, or collapse the lower pane to its tab bar.
    void showTools(foundation::int32 tab, bool isExpanded);
    /// Greys the controls that need a script, with a tooltip saying why, while none is chosen.
    void applyScriptAvailability();
    void refreshCookDiagnostics();
    void ChangeNode(foundation::int32 row, foundation::int32 column);
    void Commit(const QByteArray& bytes);
    void History(bool redo);
    void Breakpoint(bool enabled = true);
    [[nodiscard]] bool MapsMatch() const;
    void refreshDebugInspection();
    void showDebugFrame(bool shouldReveal);
    [[nodiscard]] QJsonObject getCookedProgram(const QJsonValue& asset) const;
    void toggleSourceBreakpoint(foundation::int32 line);
    void runToCursor();
    void stepOverNode();
    void showGeneratedSource();
    void refreshGeneratedSource();
    [[nodiscard]] bool advanceNodeStep(const QString& run, bool hasCookedSource);
    void sendDebugExecution(const QString& command);
    [[nodiscard]] QJsonObject requestDebugSnapshot(const QString& command, const QJsonObject& arguments);
    void queueBreakpoint(const QString& path, foundation::int32 requestedLine, bool isTemporaryRemoval);
    void retireTemporaryBreakpoint(const QString& stop);
    [[nodiscard]] QJsonObject Cursor(const QString& action) const;
    /// Line a Play capture bookmark stops at: the selected node's compiled line, or the source cursor's line.
    [[nodiscard]] foundation::int64 getBookmarkLine() const;
    EditorController* Controller_;
    QString Root_;
    QString Source_;
    QString Preset_;
    QString Path_;
    QByteArray Disk_;
    QByteArray Baseline_;
    bool Graph_ = false;
    bool Dirty_ = false;
    bool Rendering_ = false;
    foundation::int32 Selected_ = -1;
    struct ScriptBreakpoint
    {
        QTextCursor Anchor;
        foundation::int32 Line = 0;
        foundation::int32 ResolvedLine = 0;
        bool IsInstalled = false;
        bool IsPending = true;
        bool ShouldRemove = false;
        bool IsTemporary = false;
        QString BindingMessage = {};
    };
    QHash<QString, QList<ScriptBreakpoint>> mBreakpoints;
    QString mPendingBreakpointPath;
    foundation::int32 mPendingBreakpointLine = 0;
    foundation::int32 mPendingBreakpointFirstLine = 0;
    bool mWasPendingBreakpointRemoval = false;
    struct NodeStep
    {
        QString Run;
        QString Invocation;
        QString Stop;
        QString Source;
        QString Node;
        foundation::int32 Remaining = 0;
    };
    NodeStep mNodeStep;
    QString mNodeStepMessage;
    LuauDebugAdapter mDebugAdapter;
    int mDebugSequence = 0;
    QString mDebugRun;
    QString mDisplayedStop;
    QString mTemporaryBreakpointPath;
    QString mTemporaryBreakpointStop;
    QString mTemporaryBreakpointAsset;
    foundation::int32 mTemporaryBreakpointFirstLine = 0;
    QStringList mFrameAssets;
    QList<DebugFrameLocation> mFrames;
    QList<int> mFrameIds;
    QList<foundation::int32> mCompiledLines;
    QJsonObject Program_;
    QJsonObject Sidecar_;
    QJsonObject Evidence_;
    QList<QJsonObject> CookDiagnostics_;
    QList<QByteArray> Undo_;
    QList<QByteArray> Redo_;
    /// Tabs choosing between the debugger and the replay controls.
    QTabBar* mToolsTabs;
    /// Collapses or expands the lower pane.
    QToolButton* mToolsToggle;
    /// The scrolling body of the lower pane.
    QWidget* mToolsScroll;
    bool mAreToolsExpanded = false;
    bool mCanCreateScript = false;
    QWidget* mDebugger;
    QWidget* mReplay;
    bool mWasPlaying = false;
    bool mWasScriptPaused = false;
    QList<QPushButton*> DebugControls_;
    /// The action row buttons that need a script: Save, Reload, Undo, Redo, Cook, Build / Reload, Binding example.
    QList<QPushButton*> mScriptControls;
    QComboBox* Assets_;
    // Script source is edited in the shared CodeEditor through a draft-backed
    // script host (S5 moved onto the code editor seam). Graph assets still use
    // the Nodes table and the Undo_/Redo_ stacks below.
    ScriptCodeDocument SourceDocument_;
    CodeEditor* Text_;
    QWidget* mEmptyPage;
    StateView* mEmptyState;
    /// The asset action row, hidden while no script is chosen.
    QWidget* mAssetActions;
    /// Editor above, debugger and replay panels below.
    QSplitter* mSplitter;
    /// Tabs and scrolling pane holding the debugger and replay panels, hidden while no script is chosen.
    QWidget* mToolsPane;
    CodeDocumentController* SourceController_;
    ScriptLanguageService* Assistance_;
    LuauReferenceHost* mReferenceHostOrNull = nullptr;
    LuauScriptReferences* mLuauReferencesOrNull = nullptr;
    CodeReferenceAssistance* mReferenceAssistanceOrNull = nullptr;
    QAction* mUsedByActionOrNull = nullptr;
    QToolButton* LanguageTools_;
    QTableWidget* Nodes_;
    DebugInspection* mDebugInspection;
    QLabel* Status_;
    QPushButton* Cook_;
    QPushButton* Reload_;
    QPushButton* Break_;
    QPushButton* ClearBreak_;
    QPushButton* mRunToCursor;
    QPushButton* mStepOverNode;
    QPushButton* mShowGeneratedSource;
    QDialog* mGeneratedDialogOrNull = nullptr;
    CodeEditor* mGeneratedSourceOrNull = nullptr;
    QLabel* mGeneratedStatusOrNull = nullptr;
    QString mCookDirectory;
    QString mPreviewPath;
    QSpinBox* Amount_;
    PlayCapturePanel* mPlayCapture;
};
} // namespace ludus::editor
