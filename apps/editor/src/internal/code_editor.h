#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include "internal/code_change_markers.h"
#include "internal/code_latency_probe.h"
#include "internal/code_multi_cursor.h"

#include <QColor>
#include <QImage>
#include <QList>
#include <QPlainTextEdit>
#include <QPoint>
#include <QRect>
#include <QString>
#include <QStringList>
#include <QTextCursor>
#include <QTextEdit>
#include <QTimer>

QT_BEGIN_NAMESPACE
class QTextBlock;
class QKeyEvent;
class QMouseEvent;
class QContextMenuEvent;
class QPaintEvent;
class QResizeEvent;
class QInputMethodEvent;
class QMimeData;
class QFocusEvent;
class QHelpEvent;
class QAction;
class QListWidget;
class QLabel;
class QLineEdit;
QT_END_NAMESPACE

namespace ludus::editor
{
class CodeEditorDocumentLayout;
class CodeEditorGutter;
class CodeOverviewRuler;
struct DiagnosticCallout;
class CodeSyntaxHighlighter;
class CodeSyntaxService;
class CodeSyntaxToken;
class CodeStructureView;
class CodeNavigation;
class CodeLiteralAdjustment;
class CodeSnippetSession;
struct CodeSnippet;

/// Stable identities for lexical, syntax and semantic language profiles.
enum class CodeLanguage : foundation::uint8
{
    PlainText,
    Slang,
    /// The Ludus Shading Language (`.lusl`, `.luslh`); docs/modules/tooling/shader-language.md.
    Lusl,
    Luau,
    C,
    Cpp,
    Json,
    CMake,
    Markdown,
    Count,
};

enum class CodeEditKind : foundation::uint8
{
    Command,
    Typing,
    Backspace,
    Delete,
    /// A step of a literal adjustment gesture (a scrub or the color picker, M7). Its steps merge
    /// into one undo step until the next EditBoundary, however long the gesture pauses.
    Adjust,
};

enum class CodeDiagnosticSeverity : foundation::uint8
{
    Error,
    Warning,
};

/// A copied compiler message to mark in the text; the producer keeps its report.
struct CodeDiagnostic final
{
    foundation::int32 Line = 0;   ///< One-based line; messages outside the text are ignored.
    foundation::int32 Column = 0; ///< One-based Unicode scalar column, or 0 when only the line is known.
    foundation::int32 Length = 0; ///< Unicode scalars from Column; 0 marks the single position.
    CodeDiagnosticSeverity Severity = CodeDiagnosticSeverity::Error;
    QString Message;
};

/// Reusable Qt text-input surface. Bound undo routes to the document owner;
/// unbound views use Qt undo. No file, compilation or language-server lifetime. GUI thread only.
/// The quoted contents of a reference value that Ctrl+click (Command+click on macOS) opens, in
/// a language with no server (code editor M7, CE14). Start and End are UTF-16 positions in the
/// view's document.
struct CodeReferenceRange final
{
    foundation::int32 Start = 0;
    foundation::int32 End = 0;
};

/// A language server's analysis message for the current text (code editor M4,
/// CE10). It is kept apart from build diagnostics, which stay the authority for
/// build errors. Start and End are UTF-16 positions in the view's document.
struct CodeAnalysisDiagnostic final
{
    foundation::int32 Start = 0;
    foundation::int32 End = 0;
    CodeDiagnosticSeverity Severity = CodeDiagnosticSeverity::Error;
    QString Message;
};

/// What an inlay hint names (LSP 3.17 `InlayHintKind`).
enum class CodeInlayHintKind : foundation::uint8
{
    Other,
    /// A deduced type, such as `: float` after a `let` name.
    Type,
    /// The parameter an argument binds, such as `value:` before it.
    Parameter,
};

/// A language server's inline hint (code editor M4, CE10). The view draws its
/// label just before Position in space it reserves; the label is never part of
/// the document, the clipboard or the history.
struct CodeInlayHint final
{
    /// UTF-16 position in the view's document. A hint at a line start is not shown.
    foundation::int32 Position = 0;
    QString Label;
    CodeInlayHintKind Kind = CodeInlayHintKind::Other;
    /// A space before or after the label, as the server asks.
    bool HasPaddingLeft = false;
    bool HasPaddingRight = false;
    [[nodiscard]] bool operator==(const CodeInlayHint& other) const = default;
};

/// One entry of the code actions list (code editor M4, CE10).
struct CodeActionEntry final
{
    QString Title;
    /// Why the entry cannot be applied, shown in its tooltip; empty when it can.
    QString DisabledReason;
    /// The server marks the fix it recommends; preferred entries are listed first.
    bool IsPreferred = false;
};

/// What the current language server serves for completion and signature help,
/// from its advertised capabilities (code editor M4, CE09).
struct CodeAssistanceAvailability final
{
    /// Characters that request completion when typed.
    QString CompletionTriggers = QStringLiteral(".");
    /// Characters that request signature help when typed.
    QString SignatureTriggers = QStringLiteral("(,");
    /// Why completion is disabled, or empty when it is available.
    QString CompletionUnavailableReason;
    /// Why signature help is disabled, or empty when it is available.
    QString SignatureUnavailableReason;
    /// Why hover is disabled, or empty when it is available.
    QString HoverUnavailableReason;
    /// Why Rename Symbol is disabled, or empty when it is available.
    QString RenameUnavailableReason;
    /// Why Show Code Actions is disabled, or empty when it is available.
    QString CodeActionsUnavailableReason;
};

/// One program context in which a shared shader source can be compiled and analyzed (code
/// editor M7, CE14): one entry of the status bar's shader context picker.
struct CodeShaderContext final
{
    QString Identity; ///< The provider's context ID, passed back when it is chosen.
    QString Label;    ///< Short text for the status bar and its menu.
    QString Detail;   ///< Tooltip: manifest, authored program IDs and the linked compiler unit.

    [[nodiscard]] bool operator==(const CodeShaderContext& other) const = default;
};

/// The shader contexts a provider offers for the edited source (code editor M7, CE14).
struct CodeShaderContextState final
{
    /// Whether a shader context provider serves this editor. The status bar's picker is shown
    /// only then.
    bool IsAvailable = false;
    /// The contexts from the provider's last accepted preparation; empty before the first one.
    QList<CodeShaderContext> Contexts;
    /// The Identity of the context the language server analyzes, or empty.
    QString Selected;
    /// Why the list is empty or out of date, with its repair, or empty.
    QString Message;

    [[nodiscard]] bool operator==(const CodeShaderContextState& other) const = default;
};

struct CodeBreakpointMarker
{
    foundation::int32 Line = 0;
    bool IsVerified = false;
    QString Description;
};

class CodeEditor final : public QPlainTextEdit
{
    Q_OBJECT
public:
    /// Initial and reset text size in typographic points.
    static constexpr foundation::int32 DEFAULT_FONT_POINTS = 13;
    /// Lower bound for persisted and interactive text sizes, in points.
    static constexpr foundation::int32 MINIMUM_FONT_POINTS = 8;
    /// Upper bound for persisted and interactive text sizes, in points.
    static constexpr foundation::int32 MAXIMUM_FONT_POINTS = 32;
    explicit CodeEditor(QWidget* parentOrNull = nullptr);
    /// Select coloring/comment syntax without changing text or undo history.
    void SetLanguage(CodeLanguage language);
    void SetLargeFileMode(bool isLarge);
    /// Load a new host projection into the existing document and reset the caret to the start.
    void ReplaceHostedText(const QString& text);
    /// Reveal collapsed ranges containing either endpoint before programmatic navigation.
    void RevealTextCursor(const QTextCursor& cursor);
    [[nodiscard]] CodeStructureView& GetStructure() const noexcept;
    /// Clamp and persist text size in points without changing text or history. GUI thread only.
    void SetFontPointSize(foundation::int32 points);
    /// Show source in an installed fixed-pitch family and persist the choice; an empty family selects the system
    /// monospace font. The text size, text and history are unchanged. Returns false, changing nothing, for a family
    /// that GetFixedPitchFontFamilies does not list. GUI thread only.
    bool SetFontFamily(const QString& family);
    /// The chosen family in use, or empty for the system monospace font, including while a saved family is missing.
    [[nodiscard]] LUDUS_INLINE const QString& GetFontFamily() const noexcept
    {
        return mFontFamily;
    }
    /// Installed families SetFontFamily accepts, in the font database's order, without the platform's private ones.
    [[nodiscard]] static QStringList GetFixedPitchFontFamilies();
    /// Persist visual wrapping without inserting newlines or changing history. GUI thread only.
    void SetWordWrap(bool shouldWrap);
    /// Persist visible indentation guides; text and history are unchanged. GUI thread only.
    void SetIndentGuidesVisible(bool isVisible);
    /// Visit the next/previous anchored diagnostic in source order, wrapping at either end.
    void GoToDiagnostic(bool shouldGoBackward = false);
    /// Current lexical/comment profile; independent of formatter availability.
    [[nodiscard]] LUDUS_INLINE CodeLanguage GetLanguage() const noexcept
    {
        return mLanguage;
    }
    /// Present the attached server's lifecycle state. Empty text means no active server.
    void SetLanguageServerStatus(const QString& text, const QString& detail = {});
    [[nodiscard]] LUDUS_INLINE const QString& GetLanguageServerStatus() const noexcept
    {
        return mLanguageServerStatus;
    }
    [[nodiscard]] LUDUS_INLINE const QString& GetLanguageServerDetail() const noexcept
    {
        return mLanguageServerDetail;
    }
    /// Present the shader contexts the provider offers for this source; the status bar's picker
    /// mirrors them. Emits ShaderContextStateChanged when the state differs.
    void SetShaderContextState(const CodeShaderContextState& state);
    [[nodiscard]] LUDUS_INLINE const CodeShaderContextState& GetShaderContextState() const noexcept
    {
        return mShaderContextState;
    }
    /// Ask the provider to analyze this source in context `identity`, as the status bar's picker
    /// does. An empty identity asks it to prepare the contexts so they can be listed. Emits
    /// ShaderContextRequested only while a provider is available; returns whether it did.
    bool RequestShaderContext(const QString& identity);
    /// Update the transient breakpoint gutter without editing the buffer.
    void SetBreakpointMarkers(const QList<CodeBreakpointMarker>& markers, bool isEnabled);
    [[nodiscard]] LUDUS_INLINE const QList<CodeBreakpointMarker>& GetBreakpointMarkers() const noexcept
    {
        return mBreakpointMarkers;
    }
    /// Update the Git change markers shown in the gutter and overview ruler (CE18).
    /// Passing an empty list clears them. Text and history are unchanged.
    void SetChangeMarkers(const QList<CodeChangeHunk>& hunks);
    [[nodiscard]] LUDUS_INLINE const QList<CodeChangeHunk>& GetChangeMarkers() const noexcept
    {
        return mChangeHunks;
    }
    /// Update the 0-based find-match lines displayed in the overview ruler (CE07).
    void SetFindMatchLines(const QList<foundation::int32>& lines);
    /// Open the change-marker peek popup for the hunk overlapping a 0-based line.
    /// Returns false when no hunk covers that line.
    bool PeekChangeAtLine(foundation::int32 zeroBasedLine);
    /// Announce a status message to assistive technology where supported (CE19).
    void AnnounceAccessible(const QString& message);
    /// The overview ruler mounted along the right edge of the editor.
    [[nodiscard]] LUDUS_INLINE CodeOverviewRuler& GetOverviewRuler() const noexcept
    {
        return *mOverviewRuler;
    }
    /// Mark the one-based current statement and its copied values. Zero clears the decoration.
    void SetDebugLocation(foundation::int32 line, const QString& values);
    /// Return the one-based paused statement line, or zero when no decoration is shown.
    [[nodiscard]] LUDUS_INLINE foundation::int32 GetDebugLine() const noexcept
    {
        return mDebugLine;
    }
    /// Mark 0-based lines `lines` with a full-width background, as the target code view does for
    /// the generated lines of the source caret's line (code editor M7). Lines past the end are
    /// ignored; an empty list clears the marks. Text and history are unchanged. GUI thread only.
    void SetLinkedLines(const QList<foundation::int32>& lines);
    [[nodiscard]] LUDUS_INLINE const QList<foundation::int32>& GetLinkedLines() const noexcept
    {
        return mLinkedLines;
    }
    /// Open the color picker for the shader color constructor at document `position`, as a
    /// click on its swatch or Pick Color does (code editor M7, CE15). False for other languages,
    /// a read-only view, a running adjustment or a position outside a color constructor.
    bool PickColor(foundation::int32 position);
    /// The swatch of the shader color constructor that contains document `position`, in
    /// viewport coordinates, or an empty rectangle when that line shows none.
    [[nodiscard]] QRect GetColorSwatchRect(foundation::int32 position) const;
    /// Whether a scrub or a color picker is changing a literal of this view. Edits made while it
    /// runs belong to one undo step; a draft consumer may follow them instead of waiting for a pause.
    [[nodiscard]] bool IsAdjustingLiteral() const noexcept;
    /// The view's literal adjustment gestures.
    [[nodiscard]] LUDUS_INLINE CodeLiteralAdjustment& GetLiteralAdjustment() const noexcept
    {
        return *mLiteral;
    }
    /// Apply a single native undo group; commands preserve read-only buffers.
    void IndentSelection(bool shouldOutdent = false);
    /// Multiple-cursor commands (CE06). AddCursorAbove/Below place a collapsed
    /// cursor at the same column on the adjacent line; AddNextOccurrence selects
    /// the word under the caret, then the next match on repeat; AddAllOccurrences
    /// selects every match at once; ClearSecondaryCursors collapses to one. They
    /// delegate to the view's multi-cursor overlay and are no-ops in a read-only
    /// buffer. The keymap profiles bind them; menus and the palette call them.
    void AddCursorAbove();
    void AddCursorBelow();
    void AddNextOccurrence();
    void AddAllOccurrences();
    void ClearSecondaryCursors();
    void ToggleLineComment();
    void DuplicateLines();
    void MoveLines(bool shouldMoveDown);
    void DeleteLines();
    /// Prompt for a one-based line in this view, including read-only generated code.
    void ShowGoToLineDialog();
    /// Clamp a one-based line, and an optional one-based Unicode scalar column, to
    /// the document and reveal that position. Column 0 selects the line start.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): line then column is the universal order.
    void GoToLine(foundation::int32 line, foundation::int32 column = 0, bool shouldRemember = true);
    /// View-only source history and semantic navigation presentation; owned by this editor.
    [[nodiscard]] LUDUS_INLINE CodeNavigation& GetNavigation() const noexcept
    {
        return *mNavigation;
    }
    /// Replace the marked diagnostics: gutter markers, underlines, hover text, and the message
    /// callout under the caret's line until that text is edited.
    /// Markers are anchored in the current text and move with later edits; the
    /// first edit marks them out of date until the producer replaces them.
    /// isCurrent false says the report already describes an earlier text version.
    void SetDiagnostics(const QList<CodeDiagnostic>& diagnostics, bool isCurrent);
    /// Replace the language server's analysis markers. `source` names the server
    /// ("slangd") in their descriptions. Ranges outside the document are ignored.
    void SetAnalysisDiagnostics(const QList<CodeAnalysisDiagnostic>& diagnostics, const QString& source);
    [[nodiscard]] LUDUS_INLINE foundation::int32 GetAnalysisDiagnosticCount() const noexcept
    {
        return static_cast<foundation::int32>(mAnalysis.size());
    }
    [[nodiscard]] QTextCursor GetAnalysisDiagnosticRange(foundation::int32 index) const;
    /// The analysis marker at `index` at its current, edit-moved position, or a
    /// default value when out of range.
    [[nodiscard]] CodeAnalysisDiagnostic GetAnalysisDiagnostic(foundation::int32 index) const;
    /// The server named by SetAnalysisDiagnostics ("slangd").
    [[nodiscard]] const QString& GetAnalysisSource() const noexcept;
    /// Select the analysis marker at `index`, expanding folds around it. False when out of range.
    bool RevealAnalysisDiagnostic(foundation::int32 index);
    /// Show a server hover for `position` (plain text, escaped here) with that
    /// position's build and analysis diagnostics. Empty text shows diagnostics only.
    /// A non-null `preview`, such as a material thumbnail, is drawn above the text at
    /// its device pixel ratio.
    void ShowHover(foundation::int32 position, const QString& text, const QImage& preview = {});
    void HideHover();
    /// The text of the hover currently shown, or empty; for tests.
    [[nodiscard]] const QString& GetHoverText() const noexcept;
    /// The preview image of the hover currently shown, or a null image; for tests.
    [[nodiscard]] LUDUS_INLINE const QImage& GetHoverPreview() const noexcept
    {
        return mHoverPreview;
    }
    /// Replace the language server's semantic tokens (code editor M4, CE10): ordered,
    /// disjoint UTF-16 ranges of this view's document, colored by their syntax role
    /// over the syntax tokens. Edits move them until the next replacement; an empty
    /// list leaves only syntax coloring.
    void SetSemanticTokens(const QList<CodeSyntaxToken>& tokens);
    /// The current semantic tokens at their edit-moved positions.
    [[nodiscard]] const QList<CodeSyntaxToken>& GetSemanticTokens() const noexcept;
    /// Replace the language server's inlay hints, ordered by position. Edits move
    /// later hints and drop the ones at the edit until the next replacement.
    void SetInlayHints(const QList<CodeInlayHint>& hints);
    /// The current inlay hints at their edit-moved positions, shown or not.
    [[nodiscard]] const QList<CodeInlayHint>& GetInlayHints() const noexcept;
    /// Persist whether inlay hints are drawn (default true); the text, its
    /// layout positions and history are unchanged. Holding Ctrl+Alt (Command+Option
    /// on macOS) shows hidden hints until either key is released. GUI thread only.
    void SetInlayHintsVisible(bool isVisible);
    /// Whether inlay hints are drawn now, including while Ctrl+Alt is held.
    [[nodiscard]] bool AreInlayHintsShown() const noexcept;
    /// Visit the tab stops of `snippet`, whose Text was just inserted at UTF-16
    /// `position` (code editor M4, CE10). Tab and Shift+Tab move between stops,
    /// stops with the same index are edited together, and `$0`, Escape or moving
    /// out of the snippet ends it. No text changes here.
    void StartSnippet(foundation::int32 position, const CodeSnippet& snippet);
    /// Whether a snippet's tab stops are being visited.
    [[nodiscard]] bool IsInSnippet() const noexcept;
    /// Show the inline rename box over the symbol at UTF-16 [start, end) with
    /// `name` selected, and give it focus (code editor M4, CE10). Enter emits
    /// RenameAccepted (Shift+Enter asks for a preview); Escape or leaving the box
    /// emits RenameCancelled. The text never changes here.
    void ShowRenameBox(foundation::int32 start, foundation::int32 end, const QString& name);
    void HideRenameBox();
    [[nodiscard]] bool IsRenaming() const noexcept;
    /// Replace the code actions found at UTF-16 `position` (code editor M4, CE10).
    /// While the caret is on that line and `actions` is not empty, the gutter
    /// shows a light bulb that opens them. Edits move the position.
    void SetCodeActions(foundation::int32 position, const QList<CodeActionEntry>& actions);
    /// Whether the light bulb is shown on the caret's line.
    [[nodiscard]] bool HasCodeActions() const;
    /// Open the code actions list at the caret. Choosing an enabled entry emits
    /// CodeActionChosen with its index in the list SetCodeActions gave.
    void ShowCodeActionMenu();
    [[nodiscard]] LUDUS_INLINE foundation::int32 GetDiagnosticCount() const noexcept
    {
        return static_cast<foundation::int32>(mDiagnostics.size());
    }
    /// Current anchored range of a marked diagnostic, or a null cursor when out of range.
    [[nodiscard]] QTextCursor GetDiagnosticRange(foundation::int32 index) const;
    [[nodiscard]] LUDUS_INLINE bool AreDiagnosticsCurrent() const noexcept
    {
        return mAreDiagnosticsCurrent;
    }
    /// Hover text for messages covering a document position, or empty when none do.
    [[nodiscard]] QString DescribeDiagnosticsAt(foundation::int32 position) const;
    /// Hover text for every message starting on a zero-based line, or empty.
    [[nodiscard]] QString DescribeLineDiagnostics(foundation::int32 blockNumber) const;
    /// Bound views route every undo path to their document owner; unbound views
    /// retain Qt undo. Changing mode clears the unused Qt undo stack.
    void SetDocumentHistory(bool shouldUseDocumentHistory);
    void SetHistoryAvailability(bool canUndo, bool canRedo);
    [[nodiscard]] bool CanUndo() const;
    [[nodiscard]] bool CanRedo() const;
    void Undo();
    void Redo();
    void SetCanFormat(bool canFormat);
    /// Enable Format Selection or Statement, or disable it with the reason its shortcut reports.
    /// An empty reason enables it. Editors start disabled, because only shaders format ranges.
    void SetFormatSelectionUnavailableReason(const QString& reason);
    /// Highlight the code a proposed command would act on; an empty cursor clears it.
    void SetProposedRange(const QTextCursor& range);
    [[nodiscard]] LUDUS_INLINE const QTextCursor& GetProposedRange() const noexcept
    {
        return mProposedRange;
    }
    /// Apply the language server's completion and signature capabilities: the
    /// characters that trigger each request while typing, and why a command is
    /// disabled (empty when available). The defaults allow both so the first
    /// request can start a server lazily.
    void SetAssistanceAvailability(const CodeAssistanceAvailability& availability);
    /// Present copied assistance results at the caret. No text mutation; choosing
    /// an item emits its row to the version-checking editing controller.
    void ShowCompletions(const QStringList& labels, const QStringList& details);
    /// Turn on reference assistance (code editor M7, CE14). For a language with no server,
    /// Complete Symbol, Show Hover and Ctrl+click emit the Reference signals. For a language
    /// with a server (such as Luau), positions inside a contract-typed reference literal emit
    /// the Reference signals while all other positions stay with the language server.
    void SetReferenceAssistance(bool isEnabled);
    [[nodiscard]] LUDUS_INLINE bool HasReferenceAssistance() const noexcept
    {
        return mHasReferenceAssistance;
    }
    /// Replace the ranges Ctrl+click opens, found in the current text. They apply until the
    /// next edit; a later edit turns the links off until the next replacement.
    void SetReferenceRanges(const QList<CodeReferenceRange>& ranges);
    /// Present reference suggestions at the caret, as ShowCompletions does; choosing one emits
    /// ReferenceCompletionChosen instead of CompletionChosen.
    void ShowReferenceCompletions(const QStringList& labels, const QStringList& details);
    void ShowSignature(const QString& html);
    void HideAssistance();
    /// Replace a shown suggestion's label and documentation, as a resolved item
    /// arrives (code editor M4, CE10). Out-of-range rows are ignored.
    void UpdateCompletion(foundation::int32 row, const QString& label, const QString& documentation);
    /// The documentation shown beside the suggestions, or empty when hidden.
    [[nodiscard]] QString GetCompletionDocumentation() const;
    /// Nestable input/command boundaries, including edits spanning many ranges.
    void BeginEditOperation(CodeEditKind kind = CodeEditKind::Command);
    void EndEditOperation();
    /// The keypress-to-paint latency probe for this view. Idle until Start();
    /// used by the native latency run and interactive qualification.
    [[nodiscard]] CodeLatencyProbe& GetLatencyProbe() const noexcept;
    /// The secondary-cursor overlay for this view (CE06). Owned by the editor;
    /// the controller drives it when restoring a multi-cursor selection set.
    [[nodiscard]] CodeMultiCursor& GetMultiCursor() const noexcept;
    /// Repaint the secondary carets and selections and announce the new cursor
    /// count (CE06). The multi-cursor overlay calls this after it changes the set.
    void NotifyMultiCursorChanged();

Q_SIGNALS:
    /// A font, wrapping or guide preference changed on the GUI thread.
    void PresentationChanged();
    /// Diagnostic markers were replaced or their freshness changed.
    void DiagnosticsChanged();
    void FindRequested();
    void ReplaceRequested();
    void UndoRequested();
    void RedoRequested();
    void HistoryAvailabilityChanged();
    void EditStarted(CodeEditKind kind);
    void EditFinished();
    void EditBoundary();
    void FormatRequested();
    /// A real keystroke completed a potential shader unit. The shader parser verifies the target.
    void ShaderTerminatorTyped(QChar typed);
    void ShaderCompositionStarted();
    /// Format Selection or Statement ran on the current cursors.
    void FormatSelectionRequested();
    void ChooseFormatterRequested();
    void AssistanceRequested(bool isSignature);
    void AssistanceDismissed();
    void CompletionChosen(foundation::int32 row);
    /// Complete Symbol ran with reference assistance on (SetReferenceAssistance).
    void ReferenceCompletionRequested();
    /// A suggestion shown by ShowReferenceCompletions was chosen.
    void ReferenceCompletionChosen(foundation::int32 row);
    /// The pointer rested on `position`, or Show Hover ran at it, with reference assistance on.
    void ReferenceHoverRequested(foundation::int32 position);
    /// Ctrl+click (Command+click on macOS) landed on a reference range at `position`.
    void ReferenceActivated(foundation::int32 position);
    /// Query whether `position` lies inside a reference literal (refreshing stale ranges first)
    /// when reference assistance shares an editor with a language server.
    void ReferencePositionQueried(foundation::int32 position, bool& outIsReference);
    /// The highlighted suggestion changed to `row`, including the first one shown.
    void CompletionHighlighted(foundation::int32 row);
    /// Rename Symbol (F2) ran at the caret.
    void RenameRequested();
    /// The rename box was confirmed with `name`; `shouldPreview` is true for Shift+Enter.
    void RenameAccepted(const QString& name, bool shouldPreview);
    /// The rename box was dismissed without renaming.
    void RenameCancelled();
    /// Show Code Actions (Ctrl+.) ran at the caret.
    void CodeActionsRequested();
    /// An entry of the code actions list was chosen.
    void CodeActionChosen(foundation::int32 index);
    void SignatureOverloadRequested(foundation::int32 direction);
    /// Analysis markers were replaced.
    void AnalysisDiagnosticsChanged();
    /// The server lifecycle text or its detail changed.
    void LanguageServerStatusChanged();
    /// The shader context state changed.
    void ShaderContextStateChanged();
    /// A picker asked for shader context `identity`; empty asks the provider to prepare its list.
    void ShaderContextRequested(const QString& identity);
    /// The shortcut of a language-service command the server does not support
    /// was pressed. `message` names the command and the reason, for the status
    /// line where the user acted; the source and selection are unchanged.
    void UnavailableCommandRequested(const QString& message);
    /// The pointer rested on `position` for the hover delay, or Show Hover ran at the caret.
    void HoverRequested(foundation::int32 position);
    /// The number of cursors changed (1 plus the secondary cursors, CE06). The
    /// status bar shows the count; emitted only when the count actually changes.
    void CursorCountChanged(foundation::int32 count);
    /// A code-editor keymap command fired while this view had focus (CE16/CE26):
    /// toggle a breakpoint on the caret line, or fold/unfold. The gutter and fold
    /// model that act on these land in later milestones (M8, M3); the commands
    /// and their bindings are registered now so the keymap profiles cover them.
    void ToggleBreakpointRequested();
    void BreakpointLineRequested(foundation::int32 line);
    /// The user activated Revert Change in the change-marker peek popup (CE18).
    void RevertChangeRequested(foundation::int32 hunkIndex);

private:
    QListWidget* mCompletionList;
    QLabel* mSignature;
    QLabel* mCompletionDocumentation;
    QLineEdit* mRenameBox;
    QAction* mRenameAction;
    /// The rename box is being closed on purpose; its focus loss is not a cancel.
    bool mIsClosingRename = false;
    QAction* mCodeActionsAction;
    QList<CodeActionEntry> mCodeActions;
    /// Where the code actions were found, anchored so edits move it.
    QTextCursor mCodeActionPosition;
    [[nodiscard]] bool openGutterLightBulb(const QPoint& position);
    void showCompletionDocumentation();
    bool eventFilter(QObject* watched, QEvent* event) override;
    friend class CodeEditorGutter;
    friend class CodeStructureView;
    void showEvent(QShowEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void paintIndentGuides(const QPaintEvent* event);
    void paintFoldPlaceholders(const QPaintEvent* event);
    void paintInlayHints(const QPaintEvent* event);
    void paintColorSwatches(const QPaintEvent* event);
    [[nodiscard]] bool areColorSwatchesEnabled() const;
    /// Reference assistance stands in for a language server (SetReferenceAssistance).
    [[nodiscard]] bool usesReferences() const;
    /// Whether `position` should be handled as a reference (either in pure reference mode or
    /// when inside a reference literal in a language with a server).
    [[nodiscard]] bool isReferenceAt(foundation::int32 position, bool shouldAllowEmpty);
    /// The current reference range containing document position `position`, or a null cursor.
    [[nodiscard]] QTextCursor getReferenceRangeAt(foundation::int32 position) const;
    void requestHover(foundation::int32 position);
    void updateAssistanceActions();
    [[nodiscard]] QRect getColorSwatchRect(const QTextBlock& block, foundation::int32 column) const;
    [[nodiscard]] QRect getColorSwatchAt(const QPoint& position, foundation::int32& outPosition) const;
    [[nodiscard]] bool beginPendingScrub(const QPoint& position);
    void updatePickColorAction();
    void updateInlayHintPresentation();
    [[nodiscard]] QRect getFoldPlaceholderRect(const QTextBlock& block) const;
    void paintDiagnosticCallout();
    [[nodiscard]] QRect getDiagnosticCalloutRect(const DiagnosticCallout& callout) const;
    /// Measure the callout the caret's line shows, if any.
    [[nodiscard]] DiagnosticCallout getDiagnosticCallout() const;
    /// Keep the space reserved below the caret's line in step with its callout.
    void updateDiagnosticCalloutSpace();
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void handleKeyPress(QKeyEvent* event);
    /// Report a pressed shortcut that belongs to an unavailable language-service
    /// command. Qt ignores a disabled action's shortcut, so without this the key
    /// would do nothing at all. Returns true when the key was reported.
    [[nodiscard]] bool reportUnavailableShortcut(const QKeyEvent& event);
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    /// Slang name under a viewport point outside comments and strings, or a null cursor.
    [[nodiscard]] QTextCursor getDefinitionLinkAt(const QPoint& position) const;
    /// Underline the name under the pointer while the definition modifier is held.
    void updateDefinitionLink(const QPoint& position, Qt::KeyboardModifiers modifiers);
    void changeEvent(QEvent* event) override;
    /// Move the caret to a menu opened by the mouse, unless the pointer is inside the selection.
    void placeCaretForMenu(const QContextMenuEvent& event);
    void contextMenuEvent(QContextMenuEvent* event) override;
    void inputMethodEvent(QInputMethodEvent* event) override;
    void insertFromMimeData(const QMimeData* sourceOrNull) override;
    void focusOutEvent(QFocusEvent* event) override;
    bool viewportEvent(QEvent* event) override;
    /// The structural-editing pairs for the current language, from the registry
    /// (CE17). HasStructuralEditing is false for plain text, so these are empty
    /// and no auto-closing, surrounding or smart indentation happens.
    [[nodiscard]] bool languageHasStructuralEditing() const;
    /// The close character auto-closing pairs with `open`, or a null QChar when
    /// `open` opens no auto-closing pair for the current language.
    [[nodiscard]] QChar autoClosingCloseFor(QChar open) const;
    /// The close character the surrounding pair wraps a selection in for `open`,
    /// or a null QChar when `open` surrounds nothing.
    [[nodiscard]] QChar surroundingCloseFor(QChar open) const;
    /// Whether `character` closes any auto-closing pair of the current language,
    /// so typing it next steps over the existing close (and Backspace between a
    /// pair removes both).
    [[nodiscard]] bool isCloseOfAutoClosingPair(QChar character) const;
    /// Whether `character` is the open of any bracket pair of the current
    /// language, for smart indentation after a trailing open bracket.
    [[nodiscard]] bool isOpenBracket(QChar character) const;
    [[nodiscard]] QChar bracketCloseFor(QChar open) const;
    [[nodiscard]] foundation::int32 getGutterWidth() const;
    void updateGutterWidth();
    void paintGutter(QPaintEvent* event);
    void refreshInitialVisibleSyntax();
    void refreshVisibleSyntax();
    void updateFoldPresentation();
    [[nodiscard]] bool toggleGutterBreakpoint(const QPoint& position);
    [[nodiscard]] bool openGutterChangeMarker(const QPoint& position);
    [[nodiscard]] foundation::int32 findChangeHunkAtLine(foundation::int32 line, foundation::int32 lastLine) const;
    void updateOverviewDiagnostics();
    void updateOverviewViewport();
    void paintDebugValues();
    [[nodiscard]] bool toggleGutterFold(const QPoint& position);
    [[nodiscard]] bool showGutterToolTip(const QHelpEvent& help);
    void updateSelections();
    void appendDiagnosticSelections(QList<QTextEdit::ExtraSelection>& inoutSelections) const;
    [[nodiscard]] QColor getDiagnosticColor(CodeDiagnosticSeverity severity) const;
    [[nodiscard]] QString describeDiagnostics(foundation::int32 position, foundation::int32 blockNumber) const;
    void markDiagnosticsOutOfDate(foundation::int32 position, foundation::int32 removed, foundation::int32 added);
    [[nodiscard]] QTextCursor getSelectedLines() const;

    /// Diagnostic anchored by a document cursor; Qt moves the range with edits.
    struct DiagnosticMarker final
    {
        QTextCursor Range;
        CodeDiagnosticSeverity Severity = CodeDiagnosticSeverity::Error;
        QString Message;
        QString Source;
        bool IsLineOnly = false;
    };
    struct AnalysisSourceGroup final
    {
        QString Source;
        QList<DiagnosticMarker> Markers;
    };
    CodeEditorGutter* mGutter;
    CodeOverviewRuler* mOverviewRuler;
    CodeSyntaxService* mSyntax;
    CodeSyntaxHighlighter* mHighlighter;
    CodeStructureView* mStructure;
    CodeLanguage mLanguage = CodeLanguage::PlainText;
    QString mLanguageServerStatus;
    QString mLanguageServerDetail;
    CodeShaderContextState mShaderContextState;
    QList<CodeBreakpointMarker> mBreakpointMarkers;
    QList<CodeChangeHunk> mChangeHunks;
    QWidget* mChangePopupOrNull = nullptr;
    bool mIsBreakpointLaneEnabled = false;
    foundation::int32 mDebugLine = 0;
    QString mDebugValues;
    QList<foundation::int32> mLinkedLines;
    CodeLiteralAdjustment* mLiteral;
    QAction* mPickColorAction;
    /// Alt was pressed on a number literal: a horizontal drag scrubs it; anything else is the
    /// column selection that Alt+click and Alt+drag make elsewhere.
    bool mIsScrubPending = false;
    QPoint mScrubPress;
    QTimer mSelectionUpdate;
    QTimer mVisibleSyntaxUpdate;
    CodeEditorDocumentLayout* mLayoutOrNull = nullptr;
    QList<DiagnosticMarker> mDiagnostics;
    QList<AnalysisSourceGroup> mAnalysisBySource;
    QList<DiagnosticMarker> mAnalysis;
    QString mAnalysisSource;
    QTimer mHoverDelay;
    QString mFontFamily;
    foundation::int32 mHoverPosition = -1;
    QString mHoverText;
    QImage mHoverPreview;
    QAction* mHoverAction;
    QString mDiagnosticText;
    bool mAreDiagnosticsCurrent = true;
    /// The text changed after the markers were set; they still point at where the problem was.
    bool mHasEditedSinceReport = false;
    bool mShouldShowIndentGuides = true;
    bool mShouldShowInlayHints = true;
    /// Ctrl+Alt is held, showing hidden inlay hints.
    bool mIsPeekingInlayHints = false;
    QAction* mInlayHintsAction;
    bool mShouldPairBrackets = true;
    bool mShouldUseDocumentHistory = false;
    bool mCanUndo = false;
    bool mCanRedo = false;
    bool mIsComposing = false;
    QAction* mFormatAction;
    QAction* mFormatSelectionAction;
    QTextCursor mProposedRange;
    QAction* mCompleteAction;
    QAction* mSignatureAction;
    CodeAssistanceAvailability mAssistanceAvailability;
    QAction* mChooseFormatterAction;
    CodeNavigation* mNavigation;
    CodeSnippetSession* mSnippet;
    /// Name underlined for Ctrl+click (Command+click on macOS) Go to Definition.
    QTextCursor mDefinitionLink;
    /// A definition click owns the press until release, so dragging never selects.
    bool mIsDefinitionClick = false;
    bool mHasReferenceAssistance = false;
    /// The shown suggestions came from ShowReferenceCompletions.
    bool mIsReferenceCompletion = false;
    QList<CodeReferenceRange> mReferenceRanges;
    /// The document revision mReferenceRanges were found in.
    foundation::int32 mReferenceRevision = -1;
    /// Keypress-to-paint latency probe; idle unless explicitly started.
    mutable CodeLatencyProbe mLatencyProbe;
    /// Secondary-cursor overlay (CE06). A plain value member bound to this view;
    /// it holds no Qt-child lifetime and is destroyed with the editor.
    mutable CodeMultiCursor mMultiCursor;
};

/// Make Tab and Shift+Tab move keyboard focus out of every code editor (true) or indent (false, the default), now and
/// for editors created later. Edit > Tab Moves Focus drives it so a keyboard user is never trapped. GUI thread only.
void SetCodeEditorTabMovesFocus(bool isTabMovingFocus);

/// Whether Tab moves focus out of code editors instead of indenting. GUI thread only.
[[nodiscard]] bool IsCodeEditorTabMovingFocus() noexcept;

/// Record why the language-service command `inoutAction` is unavailable, or
/// clear it with an empty reason. The owner still disables the action; a code
/// editor reports the reason when the action's shortcut is pressed. GUI thread only.
void SetCodeCommandUnavailableReason(QAction& inoutAction, const QString& reason);

/// The reason recorded by SetCodeCommandUnavailableReason, or empty when the
/// command is available or not a language-service command. GUI thread only.
[[nodiscard]] QString GetCodeCommandUnavailableReason(const QAction& action);
} // namespace ludus::editor
