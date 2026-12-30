#include "internal/code_editor.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/profiling/profiling.hpp>

#include "design_tokens.h"
#include "internal/automatic_shader_format.h"
#include "internal/code_diagnostic_callout.h"
#include "internal/code_edit_scope.h"
#include "internal/code_keymap.h"
#include "internal/code_language_registry.h"
#include "internal/code_literal_adjustment.h"
#include "internal/code_literal_values.h"
#include "internal/code_navigation.h"
#include "internal/code_overview_ruler.h"
#include "internal/code_snippet_session.h"
#include "internal/code_structure_view.h"
#include "internal/code_syntax_highlighter.h"
#include "internal/code_syntax_service.h"
#include "internal/editor_commands.h"

#include <QAccessible>
#include <QAction>
#include <QApplication>
#include <QBrush>
#include <QBuffer>
#include <QByteArray>
#include <QColor>
#include <QContextMenuEvent>
#include <QCursor>
#include <QEvent>
#include <QFocusEvent>
#include <QFont>
#include <QFontDatabase>
#include <QFontInfo>
#include <QFontMetrics>
#include <QFontMetricsF>
#include <QHBoxLayout>
#include <QHelpEvent>
#include <QInputDialog>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPen>
#include <QPoint>
#include <QPointF>
#include <QPolygonF>
#include <QPushButton>
#include <QRect>
#include <QRectF>
#include <QResizeEvent>
#include <QScreen>
#include <QSettings>
#include <QShortcut>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QStringList>
#include <QStringView>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextEdit>
#include <QToolTip>
#include <QVBoxLayout>
#include <QVector>

// Thanks to The Qt Company, "Code Editor Example", Qt Widgets documentation,
// CodeEditor::lineNumberAreaPaintEvent: paint only visible text-block numbers.
// Adapted to the existing Ludus palette and a reusable language-neutral view.
// https://doc.qt.io/qt-6/qtwidgets-widgets-codeeditor-example.html
// See docs/architecture/editor-gui-systems.md#source-editing-direction.
namespace ludus::editor
{
namespace
{
using namespace foundation;
constexpr int32 INDENT_WIDTH = 4;
#if defined(Q_OS_MACOS)
constexpr Qt::KeyboardModifier ASSISTANCE_MODIFIER = Qt::MetaModifier; // physical Control on macOS
#else
constexpr Qt::KeyboardModifier ASSISTANCE_MODIFIER = Qt::ControlModifier;
#endif
/// Qt maps ControlModifier to Command on macOS, matching native Command+click navigation.
constexpr Qt::KeyboardModifier DEFINITION_LINK_MODIFIER = Qt::ControlModifier;
constexpr int32 COMPLETION_VISIBLE_ROWS = 9;
constexpr int32 COMPLETION_WIDTH = 420;
constexpr int32 SIGNATURE_WIDTH = 680;
// The pointer rests this long before a hover request, as in VS Code.
constexpr int32 HOVER_DELAY_MILLISECONDS = 300;
/// The QAction property that holds a language-service command's unavailable reason.
constexpr const char* UNAVAILABLE_REASON_PROPERTY = "ludusUnavailableReason";
constexpr const char* FONT_FAMILY_PREFERENCE = "codeEditor/fontFamily";
constexpr int32 INDENT_GUIDE_ALPHA = 48;
constexpr int32 GUTTER_MARGIN = 6;
constexpr int32 CHANGE_MARKER_LANE_WIDTH = 6;
constexpr int32 CHANGE_BAR_WIDTH = 3;
constexpr int32 CHANGE_DELETED_HALF_HEIGHT = 4;
constexpr int32 FOLD_CONTROL_WIDTH = 17;
constexpr int32 FOLD_PLACEHOLDER_GAP = 4;
constexpr int32 DECIMAL_RADIX = 10;
constexpr int32 MAX_BRACKET_SCAN_CHARACTERS = 32768;
constexpr int32 CURRENT_LINE_ALPHA = 24;
constexpr int32 MATCHED_BRACKET_ALPHA = 96;
/// Secondary-selection highlight opacity for multiple cursors (CE06).
constexpr int32 SECONDARY_SELECTION_ALPHA = 96;
/// Linked-line highlight opacity (the target code view's mapped lines, M7).
constexpr int32 LINKED_LINE_ALPHA = 64;
constexpr uint32 LIGHT_ERROR = 0xC4314B;
constexpr uint32 DARK_ERROR = 0xFF7B8A;
constexpr uint32 LIGHT_WARNING = 0x9A6700;
constexpr uint32 DARK_WARNING = 0xE3B341;
/// Marker diameter as a divisor of the line height.
constexpr int32 DIAGNOSTIC_MARKER_DIVISOR = 2;
// The light bulb's height as a fraction of a text line; its globe and stem split that height.
constexpr float64 LIGHT_BULB_LINE_FRACTION = 0.75;
constexpr float64 LIGHT_BULB_GLOBE_FRACTION = 0.75;
constexpr float64 LIGHT_BULB_STEM_FRACTION = 1.0 - LIGHT_BULB_GLOBE_FRACTION;
/// An out-of-date report keeps its squiggle, drawn this much more faintly (alpha, 0-255).
constexpr int32 STALE_UNDERLINE_ALPHA = 140;
/// Message callout under the caret's line: spacing, shape and how much of the message it shows.
constexpr int32 CALLOUT_MARGIN = 6;
constexpr int32 CALLOUT_PADDING = 6;
constexpr int32 CALLOUT_ARROW_SIZE = 5;
constexpr int32 CALLOUT_CORNER_RADIUS = 4;
constexpr int32 CALLOUT_FILL_PERCENT = 16;
constexpr int32 CALLOUT_BORDER_ALPHA = 170;
constexpr int32 PERCENT = 100;

int32 GetIndentLength(const QString& text)
{
    int32 length = 0;
    while (length < text.size() && (text.at(length) == QLatin1Char(' ') || text.at(length) == QLatin1Char('\t')))
    {
        ++length;
    }
    return length;
}

/// UTF-16 length of the first scalars of text; an unpaired surrogate counts as one scalar.
int32 GetScalarOffset(const QString& text, int32 scalars)
{
    int32 offset = 0;
    for (int32 count = 0; count < scalars && offset < text.size(); ++count)
    {
        const bool isPair = text.at(offset).isHighSurrogate() == true && offset + 1 < text.size() &&
                            text.at(offset + 1).isLowSurrogate() == true;
        offset += isPair == true ? 2 : 1;
    }
    return offset;
}

QString MakeToolTipHtml(const QString& text)
{
    // Messages quote shader code such as vector<float, 3>; never let Qt guess rich text.
    return QStringLiteral("<p style=\"white-space:pre-wrap\">%1</p>").arg(text.toHtmlEscaped());
}

/// An image element that draws `image` inline at its logical size, as a PNG data URL.
QString MakeToolTipImageHtml(const QImage& image)
{
    QByteArray png;
    QBuffer buffer(&png);
    if (buffer.open(QIODevice::WriteOnly) == false || image.save(&buffer, "PNG") == false)
    {
        return {};
    }
    const QSizeF logical = image.deviceIndependentSize();
    return QStringLiteral("<p><img src=\"data:image/png;base64,%1\" width=\"%2\" height=\"%3\"></p>")
        .arg(QString::fromLatin1(png.toBase64()))
        .arg(qRound(logical.width()))
        .arg(qRound(logical.height()));
}

QFont MakeSystemTextFont()
{
    QFont textFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    textFont.setStyleHint(QFont::Monospace);
    textFont.setFixedPitch(true);
    // Some hosts provide a proportional fallback for the system's fixed-font alias.
    if (QFontInfo(textFont).fixedPitch() == false)
    {
        for (const QString& family : QFontDatabase::families())
        {
            if (QFontDatabase::isFixedPitch(family) == true)
            {
                textFont.setFamily(family);
                break;
            }
        }
    }
    return textFont;
}

bool IsFixedPitchTextFamily(const QString& family)
{
    return QFontDatabase::hasFamily(family) == true && QFontDatabase::isPrivateFamily(family) == false &&
           QFontDatabase::isFixedPitch(family) == true;
}
} // namespace

/// The plain-text layout with room for the diagnostic callout: the block that carries the
/// callout reports its height plus the callout's reserved space, so the lines below move down
/// instead of being painted over.
class CodeEditorDocumentLayout final : public QPlainTextDocumentLayout
{
public:
    using QPlainTextDocumentLayout::QPlainTextDocumentLayout;

    /// Changes the block (by number, negative for none) that reserves extra space below its text
    /// and the reserved height. Returns true when the layout changed.
    [[nodiscard]] bool SetReservedSpace(int32 blockNumber, qreal height)
    {
        if (blockNumber == mReservedBlockNumber && height == mReservedHeight)
        {
            return false;
        }
        mReservedBlockNumber = blockNumber;
        mReservedHeight = height;
        return true;
    }

    [[nodiscard]] int32 GetReservedBlockNumber() const noexcept
    {
        return mReservedBlockNumber;
    }

    [[nodiscard]] qreal GetReservedHeight() const noexcept
    {
        return mReservedHeight;
    }

    [[nodiscard]] QRectF blockBoundingRect(const QTextBlock& block) const override
    {
        QRectF rectangle = QPlainTextDocumentLayout::blockBoundingRect(block);
        if (block.isValid() == true && block.blockNumber() == mReservedBlockNumber && block.isVisible() == true &&
            rectangle.isValid() == true)
        {
            rectangle.setHeight(rectangle.height() + mReservedHeight);
        }
        return rectangle;
    }

private:
    int32 mReservedBlockNumber = -1;
    qreal mReservedHeight = 0.0;
};

class CodeEditorGutter final : public QWidget
{
public:
    explicit CodeEditorGutter(CodeEditor* editor) : QWidget(editor), mEditor(editor)
    {
        LUDUS_ASSERT(editor != nullptr);
        setObjectName(QStringLiteral("codeEditorGutter"));
        setAccessibleName(QStringLiteral("Line numbers"));
    }

private:
    void paintEvent(QPaintEvent* event) override
    {
        mEditor->paintGutter(event);
    }
    void mousePressEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::LeftButton &&
            (mEditor->toggleGutterBreakpoint(event->position().toPoint()) == true ||
             mEditor->toggleGutterFold(event->position().toPoint()) == true ||
             mEditor->openGutterChangeMarker(event->position().toPoint()) == true ||
             mEditor->openGutterLightBulb(event->position().toPoint()) == true))
        {
            event->accept();
            return;
        }
        QWidget::mousePressEvent(event);
    }
    bool event(QEvent* event) override
    {
        if (event->type() == QEvent::ToolTip)
        {
            const QHelpEvent* help = static_cast<QHelpEvent*>(event);
            if (mEditor->showGutterToolTip(*help) == false)
            {
                QToolTip::hideText();
                event->ignore();
            }
            return true;
        }
        return QWidget::event(event);
    }
    CodeEditor* mEditor;
};

namespace
{
/// Edit > Tab Moves Focus, shared by every code editor in the process (GUI thread only).
bool isCodeTabMovingFocus = false;
} // namespace

void SetCodeEditorTabMovesFocus(bool isTabMovingFocus)
{
    isCodeTabMovingFocus = isTabMovingFocus;
    for (QWidget* widget : QApplication::allWidgets())
    {
        if (CodeEditor* editor = qobject_cast<CodeEditor*>(widget); editor != nullptr)
        {
            // QPlainTextEdit moves focus on Tab before its key handler sees it when this is set.
            editor->setTabChangesFocus(isTabMovingFocus);
        }
    }
}

bool IsCodeEditorTabMovingFocus() noexcept
{
    return isCodeTabMovingFocus;
}

void SetCodeCommandUnavailableReason(QAction& inoutAction, const QString& reason)
{
    inoutAction.setProperty(UNAVAILABLE_REASON_PROPERTY, reason);
}

QString GetCodeCommandUnavailableReason(const QAction& action)
{
    return action.property(UNAVAILABLE_REASON_PROPERTY).toString();
}

CodeEditor::CodeEditor(QWidget* parentOrNull)
    : QPlainTextEdit(parentOrNull), mGutter(new CodeEditorGutter(this)), mOverviewRuler(new CodeOverviewRuler(this)),
      mSyntax(new CodeSyntaxService(document())), mHighlighter(new CodeSyntaxHighlighter(document(), *mSyntax)),
      mStructure(new CodeStructureView(this, *mSyntax)),
      mFormatAction(new QAction(QStringLiteral("Format Document"), this)),
      mFormatSelectionAction(new QAction(QStringLiteral("Format Selection or Statement"), this)),
      mChooseFormatterAction(new QAction(QStringLiteral("Choose Formatter..."), this)), mMultiCursor(*this)
{
    setTabChangesFocus(isCodeTabMovingFocus);
    mLayoutOrNull = new CodeEditorDocumentLayout(document());
    mLayoutOrNull->setPaintDevice(viewport());
    document()->setDocumentLayout(mLayoutOrNull);
    mCompletionList = new QListWidget(this);
    mCompletionList->setWindowFlags(Qt::ToolTip);
    mCompletionList->setAttribute(Qt::WA_ShowWithoutActivating);
    mCompletionList->setFocusPolicy(Qt::NoFocus);
    mCompletionList->setObjectName(QStringLiteral("codeCompletionList"));
    mCompletionList->setAccessibleName(QStringLiteral("Code completion suggestions"));
    connect(mCompletionList, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        if (mIsReferenceCompletion == true)
        {
            Q_EMIT ReferenceCompletionChosen(mCompletionList->row(item));
            return;
        }
        Q_EMIT CompletionChosen(mCompletionList->row(item));
    });
    mSignature = new QLabel(this);
    mSignature->setWindowFlags(Qt::ToolTip);
    mSignature->setAttribute(Qt::WA_ShowWithoutActivating);
    mSignature->setObjectName(QStringLiteral("codeSignatureHelp"));
    mSignature->setAccessibleName(QStringLiteral("Shader signature help"));
    mSignature->setMargin(INDENT_WIDTH);
    mSignature->setTextFormat(Qt::RichText);
    mSignature->setWordWrap(true);
    mSignature->setMaximumWidth(SIGNATURE_WIDTH);
    // The highlighted suggestion's documentation (CE10), beside the list; the
    // server may fill it in later through completionItem/resolve.
    mCompletionDocumentation = new QLabel(this);
    mCompletionDocumentation->setWindowFlags(Qt::ToolTip);
    mCompletionDocumentation->setAttribute(Qt::WA_ShowWithoutActivating);
    mCompletionDocumentation->setObjectName(QStringLiteral("codeCompletionDocumentation"));
    mCompletionDocumentation->setAccessibleName(QStringLiteral("Code completion documentation"));
    mCompletionDocumentation->setMargin(INDENT_WIDTH);
    mCompletionDocumentation->setTextFormat(Qt::PlainText);
    mCompletionDocumentation->setWordWrap(true);
    mCompletionDocumentation->setMaximumWidth(SIGNATURE_WIDTH);
    connect(mCompletionList, &QListWidget::currentRowChanged, this, [this](int32 row) {
        if (row >= 0)
        {
            showCompletionDocumentation();
            const QListWidgetItem* itemOrNull = mCompletionList->item(row);
            if (itemOrNull != nullptr && mCompletionList->isVisible() == true)
            {
                AnnounceAccessible(
                    QStringLiteral("%1, %2 of %3").arg(itemOrNull->text()).arg(row + 1).arg(mCompletionList->count()));
            }
            Q_EMIT CompletionHighlighted(row);
        }
    });
    mCompletionList->hide();
    mSignature->hide();
    mCompletionDocumentation->hide();

    QAction* complete = new QAction(QStringLiteral("Complete Symbol (Ctrl+Space)"), this);
    mCompleteAction = complete;
    connect(complete, &QAction::triggered, this, [this]() {
        if (usesReferences() == true ||
            (mHasReferenceAssistance == true && isReferenceAt(textCursor().position(), true) == true))
        {
            Q_EMIT ReferenceCompletionRequested();
            return;
        }
        Q_EMIT AssistanceRequested(false);
    });
    complete->setObjectName(QStringLiteral("codeEditorComplete"));
    complete->setEnabled(false);
    addAction(complete);
    QAction* signature = new QAction(QStringLiteral("Signature Help (Ctrl+Shift+Space)"), this);
    mSignatureAction = signature;
    connect(signature, &QAction::triggered, this, [this]() { Q_EMIT AssistanceRequested(true); });
    signature->setObjectName(QStringLiteral("codeEditorSignature"));
    signature->setEnabled(false);
    addAction(signature);
    // Hover (CE10): 300 ms of rest, VS Code's default, or Show Hover at the caret.
    mHoverAction = new QAction(QStringLiteral("Show Hover"), this);
    mHoverAction->setObjectName(QStringLiteral("codeEditorHover"));
    mHoverAction->setEnabled(false);
    connect(mHoverAction, &QAction::triggered, this, [this]() { requestHover(textCursor().position()); });
    addAction(mHoverAction);
    // Rename Symbol (CE10): F2, as in VS Code; the box sits over the symbol.
    mRenameAction = new QAction(QStringLiteral("Rename Symbol"), this);
    mRenameAction->setObjectName(QStringLiteral("codeEditorRename"));
    mRenameAction->setShortcut(QKeySequence(Qt::Key_F2));
    mRenameAction->setShortcutContext(Qt::WidgetShortcut);
    mRenameAction->setEnabled(false);
    connect(mRenameAction, &QAction::triggered, this, [this]() { Q_EMIT RenameRequested(); });
    addAction(mRenameAction);
    mRenameBox = new QLineEdit(viewport());
    mRenameBox->setObjectName(QStringLiteral("codeEditorRenameBox"));
    mRenameBox->setAccessibleName(QStringLiteral("New name"));
    mRenameBox->setToolTip(QStringLiteral("Enter to rename, Shift+Enter to preview, Escape to cancel."));
    mRenameBox->installEventFilter(this);
    mRenameBox->hide();
    // Code actions (CE10): Ctrl+. (Command+. on macOS), as in VS Code, or the light bulb.
    mCodeActionsAction = new QAction(QStringLiteral("Show Code Actions"), this);
    mCodeActionsAction->setObjectName(QStringLiteral("codeEditorCodeActions"));
    mCodeActionsAction->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Period));
    mCodeActionsAction->setShortcutContext(Qt::WidgetShortcut);
    mCodeActionsAction->setEnabled(false);
    connect(mCodeActionsAction, &QAction::triggered, this, [this]() { Q_EMIT CodeActionsRequested(); });
    addAction(mCodeActionsAction);
    connect(this, &QPlainTextEdit::cursorPositionChanged, this, [this]() {
        if (mCodeActions.isEmpty() == false)
        {
            mGutter->update();
        }
    });
    // Inlay hints (CE10): a persisted toggle; Ctrl+Alt shows hidden hints while held.
    mInlayHintsAction = new QAction(QStringLiteral("Show Inlay Hints"), this);
    mInlayHintsAction->setObjectName(QStringLiteral("codeEditorInlayHints"));
    mInlayHintsAction->setCheckable(true);
    mInlayHintsAction->setChecked(true);
    mInlayHintsAction->setToolTip(QStringLiteral(
        "Show parameter names and deduced types from the language server. Hold Ctrl+Alt to show them briefly."));
    connect(mInlayHintsAction, &QAction::toggled, this, &CodeEditor::SetInlayHintsVisible);
    addAction(mInlayHintsAction);
    mHoverDelay.setSingleShot(true);
    mHoverDelay.setInterval(HOVER_DELAY_MILLISECONDS);
    connect(&mHoverDelay, &QTimer::timeout, this, [this]() {
        if (mHoverAction->isEnabled() == true && mHoverPosition >= 0)
        {
            requestHover(mHoverPosition);
        }
    });
    QSettings preferences;
    // A family that is no longer installed leaves the system font in use and stays saved for when it returns.
    if (SetFontFamily(preferences.value(FONT_FAMILY_PREFERENCE).toString()) == false)
    {
        setFont(MakeSystemTextFont());
    }
    SetFontPointSize(preferences.value(QStringLiteral("codeEditor/fontPoints"), DEFAULT_FONT_POINTS).toInt());
    SetWordWrap(preferences.value(QStringLiteral("codeEditor/wordWrap"), false).toBool());
    SetIndentGuidesVisible(preferences.value(QStringLiteral("codeEditor/indentGuides"), true).toBool());
    SetInlayHintsVisible(preferences.value(QStringLiteral("codeEditor/inlayHints"), true).toBool());
    setTabStopDistance(fontMetrics().horizontalAdvance(QLatin1Char(' ')) * INDENT_WIDTH);
    mHighlighter->SetPalette(palette());
    connect(mSyntax, &CodeSyntaxService::ResultChanged, this, [this]() {
        if (mSyntax->GetCurrentResultOrNull() != nullptr)
        {
            refreshVisibleSyntax();
            mHighlighter->ScheduleReapply();
        }
    });
    mVisibleSyntaxUpdate.setSingleShot(true);
    connect(&mVisibleSyntaxUpdate, &QTimer::timeout, this, &CodeEditor::refreshVisibleSyntax);
    mSelectionUpdate.setSingleShot(true);
    connect(&mSelectionUpdate, &QTimer::timeout, this, &CodeEditor::updateSelections);
    connect(this, &QPlainTextEdit::cursorPositionChanged, this, [this]() {
        mSelectionUpdate.start(0);
        updateOverviewViewport();
    });
    connect(document(), &QTextDocument::contentsChanged, this, [this]() { mSelectionUpdate.start(0); });
    connect(document(), &QTextDocument::contentsChange, this, &CodeEditor::markDiagnosticsOutOfDate);
    connect(this, &QPlainTextEdit::blockCountChanged, this, [this]() {
        updateGutterWidth();
        updateOverviewViewport();
        if (mHighlighter->UsesVisibleFallback() == true)
        {
            mVisibleSyntaxUpdate.start(0);
        }
    });
    connect(this, &QPlainTextEdit::undoAvailable, this, &CodeEditor::HistoryAvailabilityChanged);
    connect(this, &QPlainTextEdit::redoAvailable, this, &CodeEditor::HistoryAvailabilityChanged);
    connect(this, &QPlainTextEdit::updateRequest, this, [this](const QRect& rectangle, int32 verticalDelta) {
        if (verticalDelta != 0)
        {
            mGutter->scroll(0, verticalDelta);
            updateOverviewViewport();
            if (mHighlighter->UsesVisibleFallback() == true)
            {
                mVisibleSyntaxUpdate.start(0);
            }
            QTimer::singleShot(0, mStructure, &CodeStructureView::UpdateHeader);
        }
        else
        {
            mGutter->update(0, rectangle.y(), mGutter->width(), rectangle.height());
        }
    });
    const auto addShortcut = [this](const QString& label, const QKeySequence& shortcut, const auto& operation) {
        QAction* action = new QAction(label, this);
        action->setShortcut(shortcut);
        action->setShortcutContext(Qt::WidgetShortcut);
        connect(action, &QAction::triggered, this, operation);
        addAction(action);
    };
    addShortcut(QStringLiteral("Find"), QKeySequence::Find, [this]() { Q_EMIT FindRequested(); });
    addShortcut(QStringLiteral("Replace"), QKeySequence::Replace, [this]() { Q_EMIT ReplaceRequested(); });
    addShortcut(QStringLiteral("Go to Line"), QKeySequence(Qt::CTRL | Qt::Key_G), &CodeEditor::ShowGoToLineDialog);
    addShortcut(QStringLiteral("Toggle Line Comment"), QKeySequence(Qt::CTRL | Qt::Key_Slash), [this]() {
        ToggleLineComment();
    });
    addShortcut(QStringLiteral("Duplicate Lines"), QKeySequence(Qt::CTRL | Qt::Key_D), [this]() { DuplicateLines(); });
    addShortcut(QStringLiteral("Move Lines Up"), QKeySequence(Qt::ALT | Qt::Key_Up), [this]() { MoveLines(false); });
    addShortcut(QStringLiteral("Move Lines Down"), QKeySequence(Qt::ALT | Qt::Key_Down), [this]() { MoveLines(true); });
    addShortcut(QStringLiteral("Delete Lines"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_K), [this]() {
        DeleteLines();
    });
    addShortcut(QStringLiteral("Increase Text Size"), QKeySequence::ZoomIn, [this]() {
        SetFontPointSize(font().pointSize() + 1);
    });
    addShortcut(QStringLiteral("Decrease Text Size"), QKeySequence::ZoomOut, [this]() {
        SetFontPointSize(font().pointSize() - 1);
    });
    addShortcut(QStringLiteral("Reset Text Size"), QKeySequence(Qt::CTRL | Qt::Key_0), [this]() {
        SetFontPointSize(DEFAULT_FONT_POINTS);
    });
    addShortcut(QStringLiteral("Next Diagnostic"), QKeySequence(Qt::Key_F8), [this]() { GoToDiagnostic(); });
    addShortcut(QStringLiteral("Previous Diagnostic"), QKeySequence(Qt::SHIFT | Qt::Key_F8), [this]() {
        GoToDiagnostic(true);
    });
    QAction* breakpoint = CreateEditorCommand(EDITOR_TOGGLE_BREAKPOINT_COMMAND, this);
    breakpoint->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    connect(breakpoint, &QAction::triggered, this, &CodeEditor::ToggleBreakpointRequested);
    addAction(breakpoint);
    // Multiple cursors (CE06). Only the collision-free bindings are set here;
    // batch 6's keymap profiles assign the rest (Add Next Occurrence stays
    // unbound because Ctrl+D is Duplicate Lines). The commands are discoverable in
    // the menu and the palette regardless of their binding.
    addShortcut(QStringLiteral("Add Cursor Above"), QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_Up), [this]() {
        AddCursorAbove();
    });
    addShortcut(QStringLiteral("Add Cursor Below"), QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_Down), [this]() {
        AddCursorBelow();
    });
    addShortcut(QStringLiteral("Select All Occurrences"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_L), [this]() {
        AddAllOccurrences();
    });
    QAction* addNext = new QAction(QStringLiteral("Add Next Occurrence"), this);
    connect(addNext, &QAction::triggered, this, [this]() { AddNextOccurrence(); });
    addAction(addNext);
    QAction* pairs = new QAction(QStringLiteral("Auto-close Brackets"), this);
    pairs->setCheckable(true);
    mShouldPairBrackets = preferences.value(QStringLiteral("codeEditor/autoCloseBrackets"), true).toBool();
    pairs->setChecked(mShouldPairBrackets);
    connect(pairs, &QAction::toggled, this, [this](bool shouldPair) {
        mShouldPairBrackets = shouldPair;
        QSettings().setValue(QStringLiteral("codeEditor/autoCloseBrackets"), shouldPair);
    });
    addAction(pairs);
    const CodeKeymap keymap;
    mFormatAction->setObjectName(QString::fromLatin1(FORMAT_DOCUMENT_COMMAND_ID));
    mFormatSelectionAction->setObjectName(QString::fromLatin1(FORMAT_SELECTION_COMMAND_ID));
    mFormatSelectionAction->setToolTip(
        QStringLiteral("Format the selected code, or the statement at the caret when nothing is selected."));
    for (QAction* action : {mFormatAction, mFormatSelectionAction})
    {
        action->setShortcut(QKeySequence(keymap.ResolveShortcut(action->objectName())));
        action->setShortcutContext(Qt::WidgetShortcut);
        action->setEnabled(false);
    }
    SetFormatSelectionUnavailableReason(
        QStringLiteral("It formats LUSL and Slang shaders. Use Format Document for other languages."));
    mChooseFormatterAction->setEnabled(false);
    addAction(mFormatAction);
    addAction(mFormatSelectionAction);
    addAction(mChooseFormatterAction);
    connect(mFormatAction, &QAction::triggered, this, &CodeEditor::FormatRequested);
    connect(mFormatSelectionAction, &QAction::triggered, this, &CodeEditor::FormatSelectionRequested);
    connect(mChooseFormatterAction, &QAction::triggered, this, &CodeEditor::ChooseFormatterRequested);
    updateGutterWidth();
    mNavigation = new CodeNavigation(*this);
    mSnippet = new CodeSnippetSession(*this);
    // Color swatches and numeric scrubbing (M7, CE15); a gesture whose text changed under it
    // reports where the user acted.
    mLiteral = new CodeLiteralAdjustment(*this);
    connect(mLiteral, &CodeLiteralAdjustment::Failed, this, &CodeEditor::UnavailableCommandRequested);
    mPickColorAction = new QAction(QStringLiteral("Pick Color..."), this);
    mPickColorAction->setObjectName(QStringLiteral("codeEditorPickColor"));
    mPickColorAction->setToolTip(QStringLiteral("Open the color picker for the shader color at the caret."));
    mPickColorAction->setEnabled(false);
    connect(mPickColorAction, &QAction::triggered, this, [this]() {
        static_cast<void>(PickColor(textCursor().position()));
    });
    addAction(mPickColorAction);
    connect(this, &QPlainTextEdit::cursorPositionChanged, this, &CodeEditor::updatePickColorAction);
    viewport()->setMouseTracking(true);
}

QStringList CodeEditor::GetFixedPitchFontFamilies()
{
    QStringList families;
    for (const QString& family : QFontDatabase::families())
    {
        if (IsFixedPitchTextFamily(family) == true)
        {
            families.append(family);
        }
    }
    return families;
}

// Reference: David Jonathan Ross, "Input: Fonts for Code", Info page, https://input.djr.com/info/. Thanks for the case
// that programmers should choose the face, width and letterforms they read code in. Ludus adapts it by offering the
// author's own installed fonts. Unlike Input's proportional Sans and Serif, only fixed-pitch families are accepted:
// column selection and aligned shader comments need equal advances.
bool CodeEditor::SetFontFamily(const QString& family)
{
    if (family.isEmpty() == false && IsFixedPitchTextFamily(family) == false)
    {
        return false;
    }
    QFont textFont = MakeSystemTextFont();
    if (family.isEmpty() == false)
    {
        textFont.setFamily(family);
    }
    textFont.setPointSize(font().pointSize());
    mFontFamily = family;
    setFont(textFont);
    QSettings preferences;
    if (family.isEmpty() == true)
    {
        preferences.remove(FONT_FAMILY_PREFERENCE);
    }
    else
    {
        preferences.setValue(FONT_FAMILY_PREFERENCE, family);
    }
    Q_EMIT PresentationChanged();
    return true;
}

void CodeEditor::SetFontPointSize(int32 points)
{
    QFont textFont = font();
    textFont.setPointSize(qBound(MINIMUM_FONT_POINTS, points, MAXIMUM_FONT_POINTS));
    setFont(textFont);
    QSettings().setValue(QStringLiteral("codeEditor/fontPoints"), textFont.pointSize());
    Q_EMIT PresentationChanged();
}

void CodeEditor::SetWordWrap(bool shouldWrap)
{
    setLineWrapMode(shouldWrap == true ? QPlainTextEdit::WidgetWidth : QPlainTextEdit::NoWrap);
    QSettings().setValue(QStringLiteral("codeEditor/wordWrap"), shouldWrap);
    Q_EMIT PresentationChanged();
}

void CodeEditor::SetIndentGuidesVisible(bool isVisible)
{
    mShouldShowIndentGuides = isVisible;
    setProperty("indentGuidesVisible", isVisible);
    QSettings().setValue(QStringLiteral("codeEditor/indentGuides"), isVisible);
    viewport()->update();
    Q_EMIT PresentationChanged();
}

void CodeEditor::StartSnippet(int32 position, const CodeSnippet& snippet)
{
    static_cast<void>(mSnippet->Start(position, snippet));
    mSelectionUpdate.start(0);
}

bool CodeEditor::IsInSnippet() const noexcept
{
    return mSnippet->IsActive();
}

void CodeEditor::SetInlayHintsVisible(bool isVisible)
{
    mShouldShowInlayHints = isVisible;
    {
        const QSignalBlocker blocker(mInlayHintsAction);
        mInlayHintsAction->setChecked(isVisible);
    }
    QSettings().setValue(QStringLiteral("codeEditor/inlayHints"), isVisible);
    updateInlayHintPresentation();
    Q_EMIT PresentationChanged();
}

bool CodeEditor::AreInlayHintsShown() const noexcept
{
    return mHighlighter->AreInlayHintsShown();
}

void CodeEditor::updateInlayHintPresentation()
{
    mHighlighter->SetInlayHintsShown(mShouldShowInlayHints == true || mIsPeekingInlayHints == true);
    viewport()->update();
}

void CodeEditor::SetInlayHints(const QList<CodeInlayHint>& hints)
{
    mHighlighter->SetInlayHints(hints);
    viewport()->update();
}

const QList<CodeInlayHint>& CodeEditor::GetInlayHints() const noexcept
{
    return mHighlighter->GetInlayHints();
}

void CodeEditor::GoToDiagnostic(bool shouldGoBackward)
{
    if (mDiagnostics.isEmpty() == true)
    {
        return;
    }
    const int32 position = textCursor().selectionStart();
    int32 selected = -1;
    int32 boundary = 0;
    for (int32 index = 0; index < mDiagnostics.size(); ++index)
    {
        const int32 candidate = mDiagnostics.at(index).Range.selectionStart();
        const int32 extreme = mDiagnostics.at(boundary).Range.selectionStart();
        if ((shouldGoBackward == true && candidate > extreme) || (shouldGoBackward == false && candidate < extreme))
        {
            boundary = index;
        }
        if ((shouldGoBackward == true && candidate < position) || (shouldGoBackward == false && candidate > position))
        {
            if (selected < 0 ||
                (shouldGoBackward == true && candidate > mDiagnostics.at(selected).Range.selectionStart()) ||
                (shouldGoBackward == false && candidate < mDiagnostics.at(selected).Range.selectionStart()))
            {
                selected = index;
            }
        }
    }
    mNavigation->RememberCurrent();
    const DiagnosticMarker& target = mDiagnostics.at(selected < 0 ? boundary : selected);
    RevealTextCursor(target.Range);
    ensureCursorVisible();
    setFocus();
    const QString severityLabel =
        target.Severity == CodeDiagnosticSeverity::Error ? QStringLiteral("Error") : QStringLiteral("Warning");
    const QString staleSuffix = mAreDiagnosticsCurrent == true ? QString() : QStringLiteral(" (out of date)");
    AnnounceAccessible(QStringLiteral("%1 on line %2%3: %4")
                           .arg(severityLabel)
                           .arg(target.Range.blockNumber() + 1)
                           .arg(staleSuffix, target.Message));
}

void CodeEditor::paintEvent(QPaintEvent* event)
{
    LUDUS_PROFILE_SCOPE(CodeEditorPaint);
    // Reserve the callout's space before the text is laid out for this paint.
    updateDiagnosticCalloutSpace();
    QPlainTextEdit::paintEvent(event);
    if (mShouldShowIndentGuides == true)
    {
        paintIndentGuides(event);
    }
    if (mMultiCursor.HasSecondaryCursors() == true)
    {
        // The first visible block's start to the end of the block under the
        // viewport's bottom edge; both lines are already laid out by the paint.
        const QTextBlock last = cursorForPosition(viewport()->rect().bottomRight()).block();
        QPainter painter(viewport());
        mMultiCursor.Paint(painter, firstVisibleBlock().position(), last.position() + last.length() - 1);
    }
    paintInlayHints(event);
    paintDebugValues();
    paintColorSwatches(event);
    paintFoldPlaceholders(event);
    paintDiagnosticCallout();
    mLatencyProbe.MarkPainted();
}

void CodeEditor::paintIndentGuides(const QPaintEvent* event)
{
    QPainter painter(viewport());
    QColor color = palette().color(QPalette::Text);
    color.setAlpha(INDENT_GUIDE_ALPHA);
    painter.setPen(color);
    const int32 spaceWidth = fontMetrics().horizontalAdvance(QLatin1Char(' '));
    QTextBlock block = firstVisibleBlock();
    while (block.isValid() == true)
    {
        const QRectF rectangle = blockBoundingGeometry(block).translated(contentOffset());
        if (rectangle.top() > event->rect().bottom())
        {
            break;
        }
        if (block.isVisible() == true && rectangle.bottom() >= event->rect().top())
        {
            const QString text = block.text();
            int32 columns = 0;
            for (const QChar character : text)
            {
                if (character == QLatin1Char(' '))
                {
                    ++columns;
                }
                else if (character == QLatin1Char('\t'))
                {
                    columns += INDENT_WIDTH - columns % INDENT_WIDTH;
                }
                else
                {
                    break;
                }
            }
            const int32 left = cursorRect(QTextCursor(block)).left();
            for (int32 column = INDENT_WIDTH; column <= columns; column += INDENT_WIDTH)
            {
                const int32 x = left + (column - INDENT_WIDTH) * spaceWidth;
                painter.drawLine(QPointF(x, rectangle.top()), QPointF(x, rectangle.top() + fontMetrics().height()));
            }
        }
        const int32 last = mStructure->GetLastCollapsedLine(block.blockNumber());
        block = last > block.blockNumber() ? document()->findBlockByNumber(last + 1) : block.next();
    }
}

QRect CodeEditor::getFoldPlaceholderRect(const QTextBlock& block) const
{
    if (block.isValid() == false || mStructure->GetHiddenLineCount(block.blockNumber()) == 0)
    {
        return {};
    }
    QTextCursor cursor(block);
    cursor.movePosition(QTextCursor::EndOfBlock);
    const QRect caret = cursorRect(cursor);
    const QString label = mStructure->GetPlaceholder(block.blockNumber());
    return QRect(caret.right() + FOLD_PLACEHOLDER_GAP,
                 caret.top(),
                 fontMetrics().horizontalAdvance(label),
                 fontMetrics().height());
}

void CodeEditor::paintInlayHints(const QPaintEvent* event)
{
    const QList<CodeInlayHint>& hints = mHighlighter->GetInlayHints();
    if (mHighlighter->AreInlayHintsShown() == false || hints.isEmpty() == true)
    {
        return;
    }
    QPainter painter(viewport());
    painter.setRenderHint(QPainter::Antialiasing);
    const QFontMetricsF metrics(document()->defaultFont());
    QColor background = palette().color(QPalette::Text);
    // QColor::setAlphaF takes a float.
    constexpr float32 BACKGROUND_OPACITY = 0.08F;
    background.setAlphaF(BACKGROUND_OPACITY);
    const QColor text = palette().color(QPalette::PlaceholderText);
    constexpr float64 CORNER_LINE_FRACTION = 0.25;
    const float64 corner = metrics.height() * CORNER_LINE_FRACTION;
    const int32 first = firstVisibleBlock().position();
    qsizetype index = 0;
    while (index < hints.size() && hints.at(index).Position <= first)
    {
        ++index;
    }
    while (index < hints.size())
    {
        // Hints sharing a position fill the gap the highlighter reserved before it, left to right.
        const int32 position = hints.at(index).Position;
        const QTextBlock block = document()->findBlock(position);
        if (blockBoundingGeometry(block).translated(contentOffset()).top() > event->rect().bottom())
        {
            break;
        }
        qsizetype end = index;
        float64 width = 0;
        while (end < hints.size() && hints.at(end).Position == position)
        {
            width += MeasureCodeInlayHint(metrics, hints.at(end));
            ++end;
        }
        QTextCursor cursor(document());
        cursor.setPosition(position);
        const QRect caret = cursorRect(cursor);
        // A color swatch at the same position takes the right of the gap, beside its constructor.
        float64 left = caret.left() - qMax(width, GetCodeReservedWidth(block, position - block.position() - 1));
        if (block.isVisible() == true && position > block.position())
        {
            for (; index < end; ++index)
            {
                const float64 hintWidth = MeasureCodeInlayHint(metrics, hints.at(index));
                const QRectF area(left, caret.top() + 1, hintWidth, caret.height() - 2);
                painter.setPen(Qt::NoPen);
                painter.setBrush(background);
                painter.drawRoundedRect(area, corner, corner);
                painter.setPen(text);
                painter.drawText(area, Qt::AlignCenter, GetCodeInlayHintText(hints.at(index)));
                left += hintWidth;
            }
        }
        index = end;
    }
}

bool CodeEditor::areColorSwatchesEnabled() const
{
    return mLanguage == CodeLanguage::Slang || mLanguage == CodeLanguage::Lusl;
}

QRect CodeEditor::getColorSwatchRect(const QTextBlock& block, int32 column) const
{
    const float64 width = MeasureCodeColorSwatch(QFontMetricsF(document()->defaultFont()));
    // The highlighter reserves the gap; a line it has not laid out yet shows no swatch.
    constexpr float64 RESERVATION_TOLERANCE = 0.5;
    if (column <= 0 || block.isVisible() == false ||
        GetCodeReservedWidth(block, column - 1) + RESERVATION_TOLERANCE < width)
    {
        return {};
    }
    QTextCursor cursor(document());
    cursor.setPosition(block.position() + column);
    const QRect caret = cursorRect(cursor);
    constexpr float64 SWATCH_GAP_FRACTION = 0.6;
    const int32 side = qRound(width * SWATCH_GAP_FRACTION);
    const int32 margin = qRound((width - side) / 2);
    return {caret.left() - qRound(width) + margin, caret.center().y() - side / 2, side, side};
}

QRect CodeEditor::GetColorSwatchRect(int32 position) const
{
    if (areColorSwatchesEnabled() == false || mHighlighter->AreColorSwatchesShown() == false)
    {
        return {};
    }
    const QTextBlock block = document()->findBlock(position);
    const int32 column = position - block.position();
    for (const CodeColorLiteral& color : FindCodeColorLiterals(block.text()))
    {
        if (color.Start <= column && column <= color.End)
        {
            return getColorSwatchRect(block, color.Start);
        }
    }
    return {};
}

QRect CodeEditor::getColorSwatchAt(const QPoint& position, int32& outPosition) const
{
    if (areColorSwatchesEnabled() == false || mHighlighter->AreColorSwatchesShown() == false)
    {
        return {};
    }
    const QTextBlock block = cursorForPosition(position).block();
    for (const CodeColorLiteral& color : FindCodeColorLiterals(block.text()))
    {
        const QRect swatch = getColorSwatchRect(block, color.Start);
        if (swatch.adjusted(-1, -1, 1, 1).contains(position) == true)
        {
            outPosition = block.position() + color.Start;
            return swatch;
        }
    }
    return {};
}

void CodeEditor::paintColorSwatches(const QPaintEvent* event)
{
    if (areColorSwatchesEnabled() == false || mHighlighter->AreColorSwatchesShown() == false)
    {
        return;
    }
    QPainter painter(viewport());
    painter.setRenderHint(QPainter::Antialiasing);
    QColor border = palette().color(QPalette::Text);
    constexpr float32 BORDER_OPACITY = 0.5F;
    border.setAlphaF(BORDER_OPACITY);
    constexpr float64 CORNER_SIDE_FRACTION = 0.2;
    for (QTextBlock block = firstVisibleBlock(); block.isValid() == true; block = block.next())
    {
        if (blockBoundingGeometry(block).translated(contentOffset()).top() > event->rect().bottom())
        {
            break;
        }
        if (block.text().contains(QLatin1Char('=')) == false)
        {
            continue;
        }
        for (const CodeColorLiteral& color : FindCodeColorLiterals(block.text()))
        {
            const QRect swatch = getColorSwatchRect(block, color.Start);
            if (swatch.isEmpty() == false)
            {
                const float64 corner = swatch.width() * CORNER_SIDE_FRACTION;
                painter.setPen(QPen(border, 1));
                painter.setBrush(GetCodeColorDisplay(color, GetCodeColorIntensity(color)));
                painter.drawRoundedRect(QRectF(swatch).adjusted(0.5, 0.5, -0.5, -0.5), corner, corner);
            }
        }
    }
}

void CodeEditor::updatePickColorAction()
{
    mPickColorAction->setEnabled(isReadOnly() == false &&
                                 GetColorSwatchRect(textCursor().position()).isEmpty() == false);
}

bool CodeEditor::PickColor(int32 position)
{
    return areColorSwatchesEnabled() == true && mLiteral->PickColor(position) == true;
}

bool CodeEditor::IsAdjustingLiteral() const noexcept
{
    return mLiteral->IsActive();
}

bool CodeEditor::beginPendingScrub(const QPoint& position)
{
    if (areColorSwatchesEnabled() == false || isReadOnly() == true || mLiteral->IsActive() == true)
    {
        return false;
    }
    const QTextCursor cursor = cursorForPosition(position);
    const QTextBlock block = cursor.block();
    CodeNumberLiteral literal;
    if (FindCodeNumberLiteral(block.text(), cursor.position() - block.position(), literal) == false)
    {
        return false;
    }
    // The press must be over the literal's text, not past the end of a line that ends with it.
    QTextCursor edge(document());
    edge.setPosition(block.position() + literal.Start);
    const int32 left = cursorRect(edge).left();
    edge.setPosition(block.position() + literal.End);
    const QRect right = cursorRect(edge);
    if (position.x() < left || position.x() > right.right() || position.y() < right.top() ||
        position.y() > right.bottom())
    {
        return false;
    }
    mIsScrubPending = true;
    mScrubPress = position;
    return true;
}

void CodeEditor::paintFoldPlaceholders(const QPaintEvent* event)
{
    QPainter painter(viewport());
    QTextBlock block = firstVisibleBlock();
    while (block.isValid() == true)
    {
        if (blockBoundingGeometry(block).translated(contentOffset()).top() > event->rect().bottom())
        {
            break;
        }
        const int32 line = block.blockNumber();
        const int32 last = mStructure->GetLastCollapsedLine(line);
        if (last > line)
        {
            const QRect rectangle = getFoldPlaceholderRect(block);
            painter.fillRect(rectangle, palette().color(QPalette::AlternateBase));
            painter.setPen(palette().color(QPalette::Text));
            painter.drawText(rectangle, Qt::AlignCenter, mStructure->GetPlaceholder(line));
        }
        block = last > line ? document()->findBlockByNumber(last + 1) : block.next();
    }
}

/// The callout's content and size for the caret's line, or an invisible callout when that line
/// has no diagnostic message to show.
struct DiagnosticCallout final
{
    QTextBlock Block;
    QTextCursor Anchor;
    QString Text;
    QString FullText;
    CodeDiagnosticSeverity Severity = CodeDiagnosticSeverity::Warning;
    int32 BoxWidth = 0;
    int32 BoxHeight = 0;
    bool IsVisible = false;
};

[[nodiscard]] DiagnosticCallout CodeEditor::getDiagnosticCallout() const
{
    DiagnosticCallout callout;
    if (mDiagnostics.isEmpty() == true || mHasEditedSinceReport == true)
    {
        return callout;
    }
    const QTextBlock block = textCursor().block();
    QStringList messages;
    for (const DiagnosticMarker& marker : mDiagnostics)
    {
        if (document()->findBlock(marker.Range.selectionStart()) != block || marker.Message.isEmpty() == true)
        {
            continue;
        }
        if (messages.contains(marker.Message) == false)
        {
            messages.append(marker.Message);
        }
        if (callout.Anchor.isNull() == true)
        {
            callout.Anchor = marker.Range;
            callout.Anchor.setPosition(marker.Range.selectionStart());
        }
        callout.Severity =
            marker.Severity == CodeDiagnosticSeverity::Error ? CodeDiagnosticSeverity::Error : callout.Severity;
    }
    const int32 textWidthLimit = viewport()->width() - 2 * (CALLOUT_MARGIN + CALLOUT_PADDING);
    if (messages.isEmpty() == true || textWidthLimit <= 0 || block.isVisible() == false)
    {
        return callout;
    }
    callout.Block = block;
    int32 anchorColumn = 1;
    const int32 anchorOffset = callout.Anchor.position() - block.position();
    const QString blockText = block.text();
    for (int32 index = 0; index < anchorOffset && index < blockText.size(); ++index)
    {
        if (blockText.at(index).isLowSurrogate() == false)
        {
            ++anchorColumn;
        }
    }
    const CodeDiagnosticCalloutText display =
        MakeCodeDiagnosticCalloutText(messages, block.blockNumber() + 1, anchorColumn, font(), textWidthLimit);
    callout.Text = display.Text;
    callout.FullText = messages.join(QChar::LineFeed);
    callout.BoxWidth = display.Size.width() + 2 * CALLOUT_PADDING;
    callout.BoxHeight = display.Size.height() + 2 * CALLOUT_PADDING;
    callout.IsVisible = true;
    return callout;
}

void CodeEditor::updateDiagnosticCalloutSpace()
{
    if (mLayoutOrNull == nullptr)
    {
        return;
    }
    const DiagnosticCallout callout = getDiagnosticCallout();
    const int32 blockNumber = callout.IsVisible == true ? callout.Block.blockNumber() : -1;
    const qreal height = callout.IsVisible == true ? callout.BoxHeight + 2 * CALLOUT_ARROW_SIZE : 0.0;
    if (mLayoutOrNull->SetReservedSpace(blockNumber, height) == true)
    {
        viewport()->update();
        mGutter->update();
    }
}

QRect CodeEditor::getDiagnosticCalloutRect(const DiagnosticCallout& callout) const
{
    const int32 viewportWidth = viewport()->width();
    const QRectF blockRect = blockBoundingGeometry(callout.Block).translated(contentOffset());
    // The block's rectangle includes the reserved space; the text ends above it.
    const qreal reserved =
        mLayoutOrNull != nullptr && mLayoutOrNull->GetReservedBlockNumber() == callout.Block.blockNumber()
            ? mLayoutOrNull->GetReservedHeight()
            : 0.0;
    const int32 errorX = cursorRect(callout.Anchor).left();
    const int32 boxLeft = qBound(CALLOUT_MARGIN,
                                 errorX - CALLOUT_PADDING,
                                 qMax(viewportWidth - callout.BoxWidth - CALLOUT_MARGIN, CALLOUT_MARGIN));
    const int32 boxTop = static_cast<int32>(blockRect.bottom() - reserved) + CALLOUT_ARROW_SIZE;
    return QRect(boxLeft, boxTop, callout.BoxWidth, callout.BoxHeight);
}

/// The message of the diagnostics on the caret's line, under that line and pointing at the error.
/// The layout reserves the callout's full height below that line, so the lines below move down
/// and the callout never covers them; it goes away when the caret moves off the line or the line
/// is edited.
void CodeEditor::paintDiagnosticCallout()
{
    const DiagnosticCallout callout = getDiagnosticCallout();
    if (callout.IsVisible == false)
    {
        return;
    }
    const QRect box = getDiagnosticCalloutRect(callout);
    const int32 errorX = cursorRect(callout.Anchor).left();
    const QColor accent = getDiagnosticColor(callout.Severity);
    QColor fill = palette().color(QPalette::Base);
    fill = QColor::fromRgb(
        (fill.red() * (PERCENT - CALLOUT_FILL_PERCENT) + accent.red() * CALLOUT_FILL_PERCENT) / PERCENT,
        (fill.green() * (PERCENT - CALLOUT_FILL_PERCENT) + accent.green() * CALLOUT_FILL_PERCENT) / PERCENT,
        (fill.blue() * (PERCENT - CALLOUT_FILL_PERCENT) + accent.blue() * CALLOUT_FILL_PERCENT) / PERCENT);
    QColor border = accent;
    border.setAlpha(CALLOUT_BORDER_ALPHA);
    QPainter painter(viewport());
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(border, 1, mAreDiagnosticsCurrent == true ? Qt::SolidLine : Qt::DashLine));
    painter.setBrush(fill);
    QPainterPath shape;
    shape.addRoundedRect(QRectF(box), CALLOUT_CORNER_RADIUS, CALLOUT_CORNER_RADIUS);
    const int32 arrowX = qBound(box.left() + CALLOUT_CORNER_RADIUS + CALLOUT_ARROW_SIZE,
                                errorX,
                                box.right() - CALLOUT_CORNER_RADIUS - CALLOUT_ARROW_SIZE);
    QPainterPath arrow;
    arrow.moveTo(arrowX - CALLOUT_ARROW_SIZE, box.top());
    arrow.lineTo(arrowX, box.top() - CALLOUT_ARROW_SIZE);
    arrow.lineTo(arrowX + CALLOUT_ARROW_SIZE, box.top());
    arrow.closeSubpath();
    painter.drawPath(shape.united(arrow));
    painter.setPen(palette().color(QPalette::Text));
    painter.setFont(font());
    painter.drawText(box.adjusted(CALLOUT_PADDING, CALLOUT_PADDING, -CALLOUT_PADDING, -CALLOUT_PADDING),
                     Qt::AlignLeft | Qt::AlignTop,
                     callout.Text);
}

void CodeEditor::SetLanguage(CodeLanguage language)
{
    mLanguage = language;
    SetAssistanceAvailability(mAssistanceAvailability);
    mSyntax->SetLanguage(language);
    mHighlighter->SetLanguage(language);
    mHighlighter->SetColorSwatchesShown(areColorSwatchesEnabled());
    refreshVisibleSyntax();
    mNavigation->RefreshActions();
    mSelectionUpdate.start(0);
}

void CodeEditor::ReplaceHostedText(const QString& text)
{
    // The widget setter reapplies its insertion format across the whole document.
    // A source projection uses the document's default format and syntax colors.
    // Thanks to The Qt Company, Qt 6.12 QWidgetTextControlPrivate::setContent:
    // https://github.com/qt/qtbase/blob/v6.12.0/src/widgets/widgets/qwidgettextcontrol.cpp#L421-L440
    document()->setPlainText(text);
    setTextCursor(QTextCursor(document()));
    if (isVisible() == true)
    {
        refreshInitialVisibleSyntax();
    }
}

void CodeEditor::SetLanguageServerStatus(const QString& text, const QString& detail)
{
    if (mLanguageServerStatus != text || mLanguageServerDetail != detail)
    {
        mLanguageServerStatus = text;
        mLanguageServerDetail = detail;
        Q_EMIT LanguageServerStatusChanged();
    }
}

void CodeEditor::SetLinkedLines(const QList<int32>& lines)
{
    if (lines == mLinkedLines)
    {
        return;
    }
    mLinkedLines = lines;
    updateSelections();
}

void CodeEditor::SetShaderContextState(const CodeShaderContextState& state)
{
    if (mShaderContextState != state)
    {
        mShaderContextState = state;
        Q_EMIT ShaderContextStateChanged();
    }
}

bool CodeEditor::RequestShaderContext(const QString& identity)
{
    if (mShaderContextState.IsAvailable == false)
    {
        return false;
    }
    Q_EMIT ShaderContextRequested(identity);
    return true;
}

void CodeEditor::SetAssistanceAvailability(const CodeAssistanceAvailability& availability)
{
    mAssistanceAvailability = availability;
    updateAssistanceActions();
}

void CodeEditor::updateAssistanceActions()
{
    const CodeAssistanceAvailability& availability = mAssistanceAvailability;
    const bool hasService = HasCodeLanguageService(mLanguage);
    if (usesReferences() == true)
    {
        // References stand in for a server: completion and hover, nothing else.
        mCompleteAction->setEnabled(isReadOnly() == false);
        mCompleteAction->setToolTip({});
        mSignatureAction->setEnabled(false);
        mHoverAction->setEnabled(true);
        mHoverAction->setToolTip({});
        mRenameAction->setEnabled(false);
        mCodeActionsAction->setEnabled(false);
        return;
    }
    mCompleteAction->setEnabled((hasService == true && availability.CompletionUnavailableReason.isEmpty() == true) ||
                                (mHasReferenceAssistance == true && isReadOnly() == false));
    mCompleteAction->setToolTip(mHasReferenceAssistance == true && isReadOnly() == false
                                    ? QString()
                                    : availability.CompletionUnavailableReason);
    mSignatureAction->setEnabled(hasService == true && availability.SignatureUnavailableReason.isEmpty() == true);
    mSignatureAction->setToolTip(availability.SignatureUnavailableReason);
    mHoverAction->setEnabled((hasService == true && availability.HoverUnavailableReason.isEmpty() == true) ||
                             mHasReferenceAssistance == true);
    mHoverAction->setToolTip(mHasReferenceAssistance == true ? QString() : availability.HoverUnavailableReason);
    mRenameAction->setEnabled(hasService == true && isReadOnly() == false &&
                              availability.RenameUnavailableReason.isEmpty() == true);
    mRenameAction->setToolTip(availability.RenameUnavailableReason);
    SetCodeCommandUnavailableReason(*mRenameAction, availability.RenameUnavailableReason);
    mCodeActionsAction->setEnabled(hasService == true && isReadOnly() == false &&
                                   availability.CodeActionsUnavailableReason.isEmpty() == true);
    mCodeActionsAction->setToolTip(availability.CodeActionsUnavailableReason);
    SetCodeCommandUnavailableReason(*mCodeActionsAction, availability.CodeActionsUnavailableReason);
}

void CodeEditor::SetCodeActions(int32 position, const QList<CodeActionEntry>& actions)
{
    mCodeActions = actions;
    mCodeActionPosition = QTextCursor(document());
    mCodeActionPosition.setPosition(qBound(0, position, document()->characterCount() - 1));
    mGutter->update();
}

bool CodeEditor::HasCodeActions() const
{
    return mCodeActions.isEmpty() == false && mCodeActionPosition.isNull() == false &&
           mCodeActionPosition.block() == textCursor().block();
}

void CodeEditor::ShowCodeActionMenu()
{
    QMenu* menu = new QMenu(this);
    menu->setObjectName(QStringLiteral("codeEditorCodeActionMenu"));
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->setToolTipsVisible(true);
    for (qsizetype index = 0; index < mCodeActions.size(); ++index)
    {
        const CodeActionEntry& entry = mCodeActions.at(index);
        QAction* action = menu->addAction(entry.Title);
        action->setEnabled(entry.DisabledReason.isEmpty() == true);
        action->setToolTip(entry.DisabledReason);
        if (entry.IsPreferred == true)
        {
            QFont font = action->font();
            font.setBold(true);
            action->setFont(font);
        }
        connect(action, &QAction::triggered, this, [this, index]() {
            Q_EMIT CodeActionChosen(static_cast<int32>(index));
        });
    }
    if (mCodeActions.isEmpty() == true)
    {
        QAction* none = menu->addAction(QStringLiteral("No code actions here"));
        none->setEnabled(false);
    }
    menu->popup(viewport()->mapToGlobal(cursorRect().bottomLeft()));
}

bool CodeEditor::openGutterLightBulb(const QPoint& position)
{
    const QTextBlock block = cursorForPosition(QPoint(0, position.y())).block();
    if (HasCodeActions() == false || block != textCursor().block() ||
        position.x() >= getGutterWidth() - FOLD_CONTROL_WIDTH)
    {
        return false;
    }
    ShowCodeActionMenu();
    return true;
}

void CodeEditor::ShowRenameBox(int32 start, int32 end, const QString& name)
{
    QTextCursor symbol(document());
    symbol.setPosition(start);
    symbol.setPosition(end, QTextCursor::KeepAnchor);
    RevealTextCursor(symbol);
    setTextCursor(symbol);
    QTextCursor first(document());
    first.setPosition(start);
    const QRect anchor = cursorRect(first);
    constexpr int32 RENAME_MINIMUM_WIDTH = 160;
    constexpr int32 RENAME_TEXT_ROOM = 48;
    mRenameBox->setText(name);
    mRenameBox->selectAll();
    mRenameBox->resize(qMax(RENAME_MINIMUM_WIDTH, fontMetrics().horizontalAdvance(name) + RENAME_TEXT_ROOM),
                       mRenameBox->sizeHint().height());
    mRenameBox->move(qBound(0, anchor.left(), qMax(0, viewport()->width() - mRenameBox->width())),
                     qMax(0, anchor.top() - (mRenameBox->height() - anchor.height()) / 2));
    mRenameBox->show();
    mRenameBox->setFocus(Qt::OtherFocusReason);
}

void CodeEditor::HideRenameBox()
{
    if (mRenameBox->isVisible() == true)
    {
        mIsClosingRename = true;
        const bool hasFocus = mRenameBox->hasFocus();
        mRenameBox->hide();
        if (hasFocus == true)
        {
            setFocus(Qt::OtherFocusReason);
        }
        mIsClosingRename = false;
    }
}

bool CodeEditor::IsRenaming() const noexcept
{
    return mRenameBox->isVisible();
}

bool CodeEditor::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == mRenameBox && mRenameBox->isVisible() == true)
    {
        if (event->type() == QEvent::KeyPress)
        {
            const QKeyEvent* key = static_cast<const QKeyEvent*>(event);
            if (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter)
            {
                const QString name = mRenameBox->text();
                HideRenameBox();
                Q_EMIT RenameAccepted(name, key->modifiers().testFlag(Qt::ShiftModifier));
                return true;
            }
            if (key->key() == Qt::Key_Escape)
            {
                HideRenameBox();
                Q_EMIT RenameCancelled();
                return true;
            }
        }
    }
    if (watched == mRenameBox && event->type() == QEvent::FocusOut && mIsClosingRename == false &&
        mRenameBox->isVisible() == true)
    {
        // Clicking elsewhere leaves the name unchanged, as in VS Code.
        mRenameBox->hide();
        Q_EMIT RenameCancelled();
    }
    return QPlainTextEdit::eventFilter(watched, event);
}

void CodeEditor::SetLargeFileMode(bool isLarge)
{
    mSyntax->SetLargeFileMode(isLarge);
    mHighlighter->SetLargeFileMode(isLarge);
}

void CodeEditor::RevealTextCursor(const QTextCursor& cursor)
{
    if (cursor.document() == document())
    {
        mStructure->Reveal(cursor);
    }
    QPlainTextEdit::setTextCursor(cursor);
}

CodeStructureView& CodeEditor::GetStructure() const noexcept
{
    return *mStructure;
}

void CodeEditor::refreshInitialVisibleSyntax()
{
    if (mLanguage != CodeLanguage::PlainText && mHighlighter->UsesVisibleFallback() == true)
    {
        mVisibleSyntaxUpdate.stop();
        refreshVisibleSyntax();
    }
}

void CodeEditor::refreshVisibleSyntax()
{
    const QTextBlock last = cursorForPosition(viewport()->rect().bottomLeft()).block();
    mHighlighter->ApplyVisibleBlocks(firstVisibleBlock(), last.blockNumber());
}

void CodeEditor::updateFoldPresentation()
{
    mGutter->update();
    viewport()->update();
}

void CodeEditor::SetBreakpointMarkers(const QList<CodeBreakpointMarker>& markers, bool isEnabled)
{
    const bool hasWidthChange = mIsBreakpointLaneEnabled != isEnabled;
    mBreakpointMarkers = markers;
    mIsBreakpointLaneEnabled = isEnabled;
    QList<int32> lines;
    lines.reserve(markers.size());
    for (const CodeBreakpointMarker& marker : markers)
    {
        if (marker.Line > 0)
        {
            lines.append(marker.Line - 1);
        }
    }
    mOverviewRuler->SetBreakpointLines(lines);
    if (hasWidthChange == true)
    {
        updateGutterWidth();
    }
    mGutter->update();
}

void CodeEditor::SetChangeMarkers(const QList<CodeChangeHunk>& hunks)
{
    mChangeHunks = hunks;
    mOverviewRuler->SetChangeHunks(hunks);
    mGutter->update();
}

void CodeEditor::SetFindMatchLines(const QList<int32>& lines)
{
    mOverviewRuler->SetFindMatchLines(lines);
}

void CodeEditor::AnnounceAccessible(const QString& message)
{
    if (message.isEmpty() == true)
    {
        return;
    }
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    QAccessibleAnnouncementEvent announcement(this, message);
    QAccessible::updateAccessibility(&announcement);
#else
    setAccessibleDescription(message);
#endif
}

int32 CodeEditor::findChangeHunkAtLine(int32 line, int32 lastLine) const
{
    for (int32 index = 0; index < mChangeHunks.size(); ++index)
    {
        const CodeChangeHunk& hunk = mChangeHunks.at(index);
        const int32 hunkStart = hunk.Line;
        const int32 hunkEnd =
            hunk.Kind == CodeChangeKind::Deleted ? hunk.Line : hunk.Line + qMax(1, hunk.LineCount) - 1;
        if (hunkEnd >= line && hunkStart <= lastLine)
        {
            return index;
        }
    }
    return -1;
}

bool CodeEditor::openGutterChangeMarker(const QPoint& position)
{
    const int32 foldStart = getGutterWidth() - FOLD_CONTROL_WIDTH;
    const int32 changeStart = foldStart - CHANGE_MARKER_LANE_WIDTH;
    if (position.x() < changeStart || position.x() >= foldStart || mChangeHunks.isEmpty() == true)
    {
        return false;
    }
    const QTextBlock block = cursorForPosition(QPoint(0, position.y())).block();
    return block.isValid() == true && PeekChangeAtLine(block.blockNumber());
}

bool CodeEditor::PeekChangeAtLine(int32 zeroBasedLine)
{
    const int32 lastFoldLine = mStructure->GetLastCollapsedLine(zeroBasedLine);
    const int32 hunkIndex = findChangeHunkAtLine(zeroBasedLine, lastFoldLine);
    if (hunkIndex < 0)
    {
        return false;
    }
    if (mChangePopupOrNull != nullptr)
    {
        mChangePopupOrNull->close();
        mChangePopupOrNull->deleteLater();
        mChangePopupOrNull = nullptr;
    }
    const CodeChangeHunk& hunk = mChangeHunks.at(hunkIndex);
    QWidget* popup = new QWidget(this, Qt::Popup | Qt::FramelessWindowHint);
    popup->setObjectName(QStringLiteral("codeChangePeekPopup"));
    popup->setAccessibleName(QStringLiteral("Git change details"));
    QVBoxLayout* layout = new QVBoxLayout(popup);
    layout->setContentsMargins(GUTTER_MARGIN, GUTTER_MARGIN, GUTTER_MARGIN, GUTTER_MARGIN);

    QString summary;
    if (hunk.Kind == CodeChangeKind::Added)
    {
        summary = QStringLiteral("Added — %1 line(s) not in HEAD").arg(hunk.LineCount);
    }
    else if (hunk.Kind == CodeChangeKind::Deleted)
    {
        summary = QStringLiteral("Deleted — %1 line(s) removed from HEAD").arg(hunk.OriginalLineCount);
    }
    else
    {
        summary = QStringLiteral("Modified — %1 line(s) in HEAD replaced by %2 line(s)")
                      .arg(hunk.OriginalLineCount)
                      .arg(hunk.LineCount);
    }
    QLabel* heading = new QLabel(summary, popup);
    heading->setObjectName(QStringLiteral("codeChangePeekHeading"));
    layout->addWidget(heading);

    if (hunk.OriginalBytes.isEmpty() == false)
    {
        QPlainTextEdit* original = new QPlainTextEdit(popup);
        original->setObjectName(QStringLiteral("codeChangePeekOriginal"));
        original->setAccessibleName(QStringLiteral("Original lines from HEAD"));
        original->setReadOnly(true);
        original->setFont(font());
        original->setPlainText(QString::fromUtf8(hunk.OriginalBytes));
        constexpr int32 PEEK_MIN_WIDTH = 360;
        constexpr int32 PEEK_MAX_HEIGHT = 180;
        original->setMinimumWidth(PEEK_MIN_WIDTH);
        original->setMaximumHeight(PEEK_MAX_HEIGHT);
        layout->addWidget(original);
    }

    QHBoxLayout* buttons = new QHBoxLayout;
    buttons->addStretch();
    QPushButton* revert = new QPushButton(QStringLiteral("Revert Change"), popup);
    revert->setObjectName(QStringLiteral("codeEditorRevertChange"));
    revert->setEnabled(isReadOnly() == false);
    connect(revert, &QPushButton::clicked, this, [this, popup, hunkIndex]() {
        popup->close();
        setFocus();
        Q_EMIT RevertChangeRequested(hunkIndex);
    });
    QPushButton* closeButton = new QPushButton(QStringLiteral("Close"), popup);
    closeButton->setObjectName(QStringLiteral("codeEditorChangeClose"));
    connect(closeButton, &QPushButton::clicked, this, [this, popup]() {
        popup->close();
        setFocus();
    });
    buttons->addWidget(revert);
    buttons->addWidget(closeButton);
    layout->addLayout(buttons);

    QShortcut* escape = new QShortcut(QKeySequence(Qt::Key_Escape), popup);
    escape->setContext(Qt::WidgetWithChildrenShortcut);
    connect(escape, &QShortcut::activated, closeButton, &QPushButton::click);

    const QTextBlock block = document()->findBlockByNumber(hunk.Line);
    const QRect anchor = block.isValid() == true ? cursorRect(QTextCursor(block)) : viewport()->rect();
    const QPoint globalPos = viewport()->mapToGlobal(QPoint(anchor.left(), anchor.bottom() + 2));
    popup->adjustSize();
    popup->move(globalPos);
    mChangePopupOrNull = popup;
    popup->show();
    if (revert->isEnabled() == true)
    {
        revert->setFocus();
    }
    else
    {
        closeButton->setFocus();
    }
    AnnounceAccessible(summary);
    return true;
}

void CodeEditor::updateOverviewDiagnostics()
{
    QList<CodeOverviewDiagnostic> entries;
    entries.reserve(mDiagnostics.size() + mAnalysis.size());
    for (const DiagnosticMarker& marker : mDiagnostics)
    {
        entries.append(CodeOverviewDiagnostic
        {
            .Line = marker.Range.blockNumber(),
            .IsError = marker.Severity == CodeDiagnosticSeverity::Error,
            .IsCurrent = mAreDiagnosticsCurrent,
            .IsAnalysis = false,
        });
    }
    for (const DiagnosticMarker& marker : mAnalysis)
    {
        entries.append(CodeOverviewDiagnostic
        {
            .Line = marker.Range.blockNumber(),
            .IsError = marker.Severity == CodeDiagnosticSeverity::Error,
            .IsCurrent = true,
            .IsAnalysis = true,
        });
    }
    mOverviewRuler->SetDiagnostics(entries);
}

void CodeEditor::updateOverviewViewport()
{
    const QTextBlock first = firstVisibleBlock();
    const QTextBlock last = cursorForPosition(viewport()->rect().bottomLeft()).block();
    const CodeOverviewViewportState state =
    {
        .CaretLine = textCursor().blockNumber(),
        .FirstVisibleLine = first.isValid() == true ? first.blockNumber() : 0,
        .LastVisibleLine = last.isValid() == true ? last.blockNumber() : 0,
        .TotalLines = blockCount(),
    };
    mOverviewRuler->SetViewportState(state);
}

void CodeEditor::SetDebugLocation(int32 line, const QString& values)
{
    if (mDebugLine != line || mDebugValues != values)
    {
        mDebugLine = line;
        mDebugValues = values;
        updateSelections();
        viewport()->update();
    }
}

void CodeEditor::paintDebugValues()
{
    if (mDebugLine <= 0 || mDebugValues.isEmpty() == true)
    {
        return;
    }
    const QTextBlock block = document()->findBlockByNumber(mDebugLine - 1);
    if (block.isValid() == false || block.isVisible() == false)
    {
        return;
    }
    QTextCursor cursor(block);
    cursor.movePosition(QTextCursor::EndOfBlock);
    QRect area = cursorRect(cursor);
    area.setLeft(qMax(0, area.left() + GUTTER_MARGIN * 2));
    area.setRight(viewport()->width() - GUTTER_MARGIN);
    if (area.width() <= 0 || viewport()->rect().intersects(area) == false)
    {
        return;
    }
    QPainter painter(viewport());
    painter.fillRect(area, palette().color(QPalette::AlternateBase));
    painter.setPen(palette().color(QPalette::Text));
    painter.drawText(area, Qt::AlignVCenter, fontMetrics().elidedText(mDebugValues, Qt::ElideRight, area.width()));
}

bool CodeEditor::toggleGutterBreakpoint(const QPoint& position)
{
    if (mIsBreakpointLaneEnabled == false || position.x() >= fontMetrics().height())
    {
        return false;
    }
    const QTextBlock block = cursorForPosition(QPoint(0, position.y())).block();
    if (block.isValid() == true)
    {
        const QRect row = cursorRect(QTextCursor(block));
        if (position.y() < row.top() || position.y() > row.bottom())
        {
            return false;
        }
        Q_EMIT BreakpointLineRequested(block.blockNumber() + 1);
        return true;
    }
    return false;
}

bool CodeEditor::toggleGutterFold(const QPoint& position)
{
    const int32 start = getGutterWidth() - FOLD_CONTROL_WIDTH;
    if (position.x() < start)
    {
        return false;
    }
    const QTextBlock block = cursorForPosition(QPoint(0, position.y())).block();
    if (block.isVisible() == false || mStructure->HasFold(block.blockNumber()) == false)
    {
        return false;
    }
    mStructure->ToggleFold(block.blockNumber());
    return true;
}

CodeLatencyProbe& CodeEditor::GetLatencyProbe() const noexcept
{
    return mLatencyProbe;
}

CodeMultiCursor& CodeEditor::GetMultiCursor() const noexcept
{
    return mMultiCursor;
}

void CodeEditor::NotifyMultiCursorChanged()
{
    updateSelections();
    viewport()->update();
    Q_EMIT CursorCountChanged(mMultiCursor.GetCursorCount());
}

void CodeEditor::SetDocumentHistory(bool shouldUseDocumentHistory)
{
    mShouldUseDocumentHistory = shouldUseDocumentHistory;
    document()->setUndoRedoEnabled(shouldUseDocumentHistory == false);
    Q_EMIT HistoryAvailabilityChanged();
}

void CodeEditor::SetHistoryAvailability(bool canUndo, bool canRedo)
{
    if (mCanUndo != canUndo || mCanRedo != canRedo)
    {
        mCanUndo = canUndo;
        mCanRedo = canRedo;
        Q_EMIT HistoryAvailabilityChanged();
    }
}

bool CodeEditor::CanUndo() const
{
    return mShouldUseDocumentHistory == true ? mCanUndo : document()->isUndoAvailable();
}

bool CodeEditor::CanRedo() const
{
    return mShouldUseDocumentHistory == true ? mCanRedo : document()->isRedoAvailable();
}

void CodeEditor::Undo()
{
    if (isReadOnly() == true)
    {
        return;
    }
    if (mShouldUseDocumentHistory == true)
    {
        Q_EMIT UndoRequested();
    }
    else
    {
        undo();
    }
}

void CodeEditor::Redo()
{
    if (isReadOnly() == true)
    {
        return;
    }
    if (mShouldUseDocumentHistory == true)
    {
        Q_EMIT RedoRequested();
    }
    else
    {
        redo();
    }
}

void CodeEditor::SetCanFormat(bool canFormat)
{
    mFormatAction->setEnabled(canFormat);
#if !defined(Q_OS_WASM)
    mChooseFormatterAction->setEnabled(true);
#endif
}

void CodeEditor::SetFormatSelectionUnavailableReason(const QString& reason)
{
    mFormatSelectionAction->setEnabled(reason.isEmpty() == true);
    SetCodeCommandUnavailableReason(*mFormatSelectionAction, reason);
}

void CodeEditor::SetProposedRange(const QTextCursor& range)
{
    if (mProposedRange != range || mProposedRange.isNull() != range.isNull())
    {
        mProposedRange = range;
        updateSelections();
    }
}

void CodeEditor::BeginEditOperation(CodeEditKind kind)
{
    Q_EMIT EditStarted(kind);
}

void CodeEditor::EndEditOperation()
{
    Q_EMIT EditFinished();
}

// A menu opened at the pointer acts on the text there. Qt leaves the caret alone on a right click, so Go to
// Definition, Rename Symbol or Toggle Breakpoint would act on a place the author is not looking at.
// Thanks to Nick Moore, "PopClip User Guide: Basics" (https://www.popclip.app/guide/basics), whose actions
// always apply to the text the pointer just chose. Ludus keeps the menu on right click instead of showing a bar
// on every selection.
void CodeEditor::placeCaretForMenu(const QContextMenuEvent& event)
{
    if (event.reason() != QContextMenuEvent::Mouse)
    {
        return;
    }
    const QTextCursor pointed = cursorForPosition(event.pos());
    const QTextCursor current = textCursor();
    if (current.hasSelection() == true && pointed.position() >= current.selectionStart() &&
        pointed.position() <= current.selectionEnd())
    {
        return;
    }
    RevealTextCursor(pointed);
}

void CodeEditor::contextMenuEvent(QContextMenuEvent* event)
{
    placeCaretForMenu(*event);
    updatePickColorAction();
    if (mShouldUseDocumentHistory == false)
    {
        QMenu* menu = createStandardContextMenu();
        menu->setToolTipsVisible(true);
        menu->addSeparator();
        menu->addActions(actions());
        menu->exec(event->globalPos());
        delete menu;
        return;
    }
    QMenu menu(this);
    menu.setToolTipsVisible(true);
    const auto addCommand =
        [&menu, this](const QString& label, QKeySequence::StandardKey key, bool isEnabled, const auto& operation) {
            QAction* action = menu.addAction(label);
            action->setShortcut(key);
            action->setEnabled(isEnabled);
            connect(action, &QAction::triggered, this, operation);
        };
    addCommand(QStringLiteral("Undo"), QKeySequence::Undo, CanUndo(), [this]() { Undo(); });
    addCommand(QStringLiteral("Redo"), QKeySequence::Redo, CanRedo(), [this]() { Redo(); });
    menu.addSeparator();
    const bool hasSelection = textCursor().hasSelection();
    addCommand(QStringLiteral("Cut"), QKeySequence::Cut, hasSelection == true && isReadOnly() == false, [this]() {
        const CodeEditScope operation(*this);
        cut();
    });
    addCommand(QStringLiteral("Copy"), QKeySequence::Copy, hasSelection, [this]() { copy(); });
    addCommand(QStringLiteral("Paste"), QKeySequence::Paste, canPaste() == true && isReadOnly() == false, [this]() {
        const CodeEditScope operation(*this);
        paste();
    });
    addCommand(QStringLiteral("Select All"), QKeySequence::SelectAll, true, [this]() { selectAll(); });
    menu.addSeparator();
    menu.addActions(actions());
    PopulateShaderFormattingMenu(menu, mLanguage);
    menu.exec(event->globalPos());
}

void CodeEditor::inputMethodEvent(QInputMethodEvent* event)
{
    const CodeEditScope operation(*this);
    mIsComposing = event->preeditString().isEmpty() == false;
    if (mIsComposing == true)
    {
        Q_EMIT ShaderCompositionStarted();
    }
    QPlainTextEdit::inputMethodEvent(event);
}

void CodeEditor::insertFromMimeData(const QMimeData* sourceOrNull)
{
    if (isReadOnly() == false && sourceOrNull != nullptr && sourceOrNull->hasText() == true &&
        (mMultiCursor.HasSecondaryCursors() == true || mLanguage == CodeLanguage::Slang))
    {
        const QString text = sourceOrNull->text();
        if (mMultiCursor.HasSecondaryCursors() == true && mMultiCursor.HandlePaste(text) == true)
        {
            return;
        }
        if (mLanguage == CodeLanguage::Slang && text.contains(QChar::LineSeparator) == true)
        {
            const QTextCursor cursor = textCursor();
            CodeRegionEdit region =
            {
                .Start = cursor.selectionStart(),
                .End = cursor.selectionEnd(),
                .Inserted = text,
            };
            RepairSlangPaste(document()->toRawText(), {&region, 1});
            if (region.Inserted != text)
            {
                QMimeData repaired;
                repaired.setText(region.Inserted);
                const CodeEditScope operation(*this);
                QPlainTextEdit::insertFromMimeData(&repaired);
                return;
            }
        }
    }
    const CodeEditScope operation(*this);
    QPlainTextEdit::insertFromMimeData(sourceOrNull);
}

void CodeEditor::focusOutEvent(QFocusEvent* event)
{
    if (mNavigation->IsChoosing() == false)
    {
        Q_EMIT AssistanceDismissed();
    }
    HideAssistance();
    updateDefinitionLink({}, Qt::NoModifier);
    mIsScrubPending = false;
    if (mLiteral->IsScrubbing() == true)
    {
        mLiteral->EndScrub();
    }
    if (mIsPeekingInlayHints == true)
    {
        mIsPeekingInlayHints = false;
        updateInlayHintPresentation();
    }
    QPlainTextEdit::focusOutEvent(event);
    Q_EMIT EditBoundary();
}

void CodeEditor::SetDiagnostics(const QList<CodeDiagnostic>& diagnostics, bool isCurrent)
{
    mDiagnostics.clear();
    for (const CodeDiagnostic& diagnostic : diagnostics)
    {
        const QTextBlock block = document()->findBlockByNumber(diagnostic.Line - 1);
        if (diagnostic.Line < 1 || block.isValid() == false)
        {
            continue;
        }
        const QString text = block.text();
        DiagnosticMarker marker =
        {
            .Range = QTextCursor(document()),
            .Severity = diagnostic.Severity,
            .Message = diagnostic.Message,
            .Source = {},
            .IsLineOnly = diagnostic.Column < 1,
        };
        int32 start = GetIndentLength(text);
        int32 end = static_cast<int32>(text.size());
        if (marker.IsLineOnly == false)
        {
            start = GetScalarOffset(text, diagnostic.Column - 1);
            end = start + GetScalarOffset(text.sliced(start), qMax(diagnostic.Length, 0));
        }
        marker.Range.setPosition(block.position() + start);
        marker.Range.setPosition(block.position() + end, QTextCursor::KeepAnchor);
        mDiagnostics.append(marker);
    }
    mAreDiagnosticsCurrent = isCurrent;
    mHasEditedSinceReport = false;
    updateOverviewDiagnostics();
    Q_EMIT DiagnosticsChanged();
    // Snapshot for telling highlighter reformatting apart from same-length edits.
    mDiagnosticText = mDiagnostics.isEmpty() == false ? document()->toRawText() : QString();
    mGutter->update();
    mSelectionUpdate.start(0);
}

void CodeEditor::SetAnalysisDiagnostics(const QList<CodeAnalysisDiagnostic>& diagnostics, const QString& source)
{
    if (source.isEmpty() == true && diagnostics.isEmpty() == true)
    {
        mAnalysisBySource.clear();
        mAnalysis.clear();
        mAnalysisSource.clear();
        updateOverviewDiagnostics();
        mGutter->update();
        mSelectionUpdate.start(0);
        Q_EMIT AnalysisDiagnosticsChanged();
        return;
    }
    QList<DiagnosticMarker> markers;
    const int32 limit = document()->characterCount() - 1;
    for (const CodeAnalysisDiagnostic& diagnostic : diagnostics)
    {
        if (diagnostic.Start < 0 || diagnostic.End < diagnostic.Start || diagnostic.End > limit)
        {
            continue;
        }
        DiagnosticMarker marker
        {
            .Range = QTextCursor(document()),
            .Severity = diagnostic.Severity,
            .Message = diagnostic.Message,
            .Source = source,
        };
        marker.Range.setPosition(diagnostic.Start);
        marker.Range.setPosition(diagnostic.End, QTextCursor::KeepAnchor);
        markers.append(marker);
    }
    qsizetype existingIndex = -1;
    for (qsizetype index = 0; index < mAnalysisBySource.size(); ++index)
    {
        if (mAnalysisBySource.at(index).Source == source)
        {
            existingIndex = index;
            break;
        }
    }
    if (markers.isEmpty() == true)
    {
        if (existingIndex >= 0)
        {
            mAnalysisBySource.removeAt(existingIndex);
        }
    }
    else if (existingIndex >= 0)
    {
        mAnalysisBySource[existingIndex].Markers = markers;
    }
    else
    {
        mAnalysisBySource.append({ .Source = source, .Markers = markers });
    }
    mAnalysis.clear();
    for (const AnalysisSourceGroup& group : mAnalysisBySource)
    {
        mAnalysis.append(group.Markers);
    }
    if (source.isEmpty() == false && (markers.isEmpty() == false || mAnalysisBySource.isEmpty() == true))
    {
        mAnalysisSource = source;
    }
    else if (mAnalysisBySource.isEmpty() == false)
    {
        mAnalysisSource = mAnalysisBySource.last().Source;
    }
    updateOverviewDiagnostics();
    mGutter->update();
    mSelectionUpdate.start(0);
    Q_EMIT AnalysisDiagnosticsChanged();
}

CodeAnalysisDiagnostic CodeEditor::GetAnalysisDiagnostic(int32 index) const
{
    if (index < 0 || index >= mAnalysis.size())
    {
        return {};
    }
    const DiagnosticMarker& marker = mAnalysis.at(index);
    return
    {
        .Start = marker.Range.selectionStart(),
        .End = marker.Range.selectionEnd(),
        .Severity = marker.Severity,
        .Message = marker.Message,
    };
}

const QString& CodeEditor::GetAnalysisSource() const noexcept
{
    return mAnalysisSource;
}

bool CodeEditor::RevealAnalysisDiagnostic(int32 index)
{
    if (index < 0 || index >= mAnalysis.size())
    {
        return false;
    }
    RevealTextCursor(mAnalysis.at(index).Range);
    return true;
}

QTextCursor CodeEditor::GetAnalysisDiagnosticRange(int32 index) const
{
    return index >= 0 && index < mAnalysis.size() ? mAnalysis.at(index).Range : QTextCursor();
}

void CodeEditor::ShowHover(int32 position, const QString& text, const QImage& preview)
{
    if (position < 0 || position >= document()->characterCount())
    {
        return;
    }
    const QString diagnostics = DescribeDiagnosticsAt(position);
    mHoverText = text.isEmpty() == true || diagnostics.isEmpty() == true ? text + diagnostics
                                                                         : text + QStringLiteral("\n\n") + diagnostics;
    if (mHoverText.isEmpty() == true)
    {
        HideHover();
        return;
    }
    mHoverPreview = preview;
    QTextCursor cursor(document());
    cursor.setPosition(position);
    const QString image = preview.isNull() == true ? QString() : MakeToolTipImageHtml(preview);
    QToolTip::showText(viewport()->mapToGlobal(cursorRect(cursor).bottomLeft()),
                       image + MakeToolTipHtml(mHoverText),
                       viewport());
}

void CodeEditor::HideHover()
{
    mHoverDelay.stop();
    if (mHoverText.isEmpty() == false)
    {
        mHoverText.clear();
        mHoverPreview = QImage();
        QToolTip::hideText();
    }
}

const QString& CodeEditor::GetHoverText() const noexcept
{
    return mHoverText;
}

void CodeEditor::SetSemanticTokens(const QList<CodeSyntaxToken>& tokens)
{
    mHighlighter->SetSemanticTokens(tokens);
}

const QList<CodeSyntaxToken>& CodeEditor::GetSemanticTokens() const noexcept
{
    return mHighlighter->GetSemanticTokens();
}

QTextCursor CodeEditor::GetDiagnosticRange(int32 index) const
{
    return index >= 0 && index < mDiagnostics.size() ? mDiagnostics.at(index).Range : QTextCursor();
}

QString CodeEditor::DescribeDiagnosticsAt(int32 position) const
{
    return describeDiagnostics(position, -1);
}

QString CodeEditor::DescribeLineDiagnostics(int32 blockNumber) const
{
    return describeDiagnostics(-1, blockNumber);
}

QString CodeEditor::describeDiagnostics(int32 position, int32 blockNumber) const
{
    QStringList lines;
    const int32 positionBlock = position >= 0 ? document()->findBlock(position).blockNumber() : -1;
    for (const DiagnosticMarker& marker : mDiagnostics)
    {
        const int32 start = marker.Range.selectionStart();
        const int32 end = marker.Range.selectionEnd();
        const int32 markerBlock = document()->findBlock(start).blockNumber();
        // A point marker is underlined on its neighbouring character, so hover covers both.
        const bool isCovered = marker.IsLineOnly == true ? markerBlock == positionBlock
                                                         : position >= qMax(start - (start == end ? 1 : 0), 0) &&
                                                               position <= end + (start == end ? 1 : 0);
        if ((position >= 0 && isCovered == true) || (blockNumber >= 0 && markerBlock == blockNumber))
        {
            lines.append((marker.Severity == CodeDiagnosticSeverity::Error ? QStringLiteral("Error: ")
                                                                           : QStringLiteral("Warning: ")) +
                         marker.Message);
        }
    }
    if (lines.isEmpty() == false && mAreDiagnosticsCurrent == false)
    {
        lines.prepend(QStringLiteral("Out of date: reported for an earlier version of this text. Build again."));
    }
    // Analysis follows the build report, labelled with its server so the two
    // sources are never confused (CE10).
    for (const DiagnosticMarker& marker : mAnalysis)
    {
        const int32 start = marker.Range.selectionStart();
        const int32 end = marker.Range.selectionEnd();
        const bool isCovered =
            position >= qMax(start - (start == end ? 1 : 0), 0) && position <= end + (start == end ? 1 : 0);
        if ((position >= 0 && isCovered == true) ||
            (blockNumber >= 0 && document()->findBlock(start).blockNumber() == blockNumber))
        {
            lines.append(QStringLiteral("Analysis (%1) %2: %3")
                             .arg(marker.Source.isEmpty() == true ? mAnalysisSource : marker.Source,
                                  marker.Severity == CodeDiagnosticSeverity::Error ? QStringLiteral("error")
                                                                                   : QStringLiteral("warning"),
                                  marker.Message));
        }
    }
    return lines.join(QLatin1Char('\n'));
}

void CodeEditor::markDiagnosticsOutOfDate(int32 position, int32 removed, int32 added)
{
    if (mDiagnostics.isEmpty() == true)
    {
        return;
    }
    // Replacing the whole text (a different file) leaves no position to anchor to.
    // Same-length reports include the highlighter's reformatting of a one-line text.
    const int32 previousCount = document()->characterCount() - added + removed;
    if (position == 0 && removed != added && removed + 1 >= previousCount)
    {
        SetDiagnostics({}, true);
        return;
    }
    if (mHasEditedSinceReport == true)
    {
        return;
    }
    // The highlighter reports same-length format changes; only changed characters are edits.
    bool isChanged = removed != added;
    for (int32 i = position; isChanged == false && i < position + added && i < mDiagnosticText.size(); ++i)
    {
        isChanged = document()->characterAt(i) != mDiagnosticText.at(i);
    }
    if (isChanged == true)
    {
        // A report that was already out of date stays so; either way the callout makes way for typing.
        const bool wasCurrent = mAreDiagnosticsCurrent;
        mHasEditedSinceReport = true;
        mAreDiagnosticsCurrent = false;
        if (wasCurrent == true)
        {
            updateOverviewDiagnostics();
            Q_EMIT DiagnosticsChanged();
        }
        mDiagnosticText.clear();
        mGutter->update();
        mSelectionUpdate.start(0);
    }
}

QColor CodeEditor::getDiagnosticColor(CodeDiagnosticSeverity severity) const
{
    const bool isLight = IsLightCodePalette(palette());
    if (severity == CodeDiagnosticSeverity::Error)
    {
        return QColor::fromRgb(isLight == true ? LIGHT_ERROR : DARK_ERROR);
    }
    return QColor::fromRgb(isLight == true ? LIGHT_WARNING : DARK_WARNING);
}

void CodeEditor::appendDiagnosticSelections(QList<QTextEdit::ExtraSelection>& inoutSelections) const
{
    // Analysis first, dotted, so authoritative build squiggles draw over it; within
    // each, errors are appended last so they draw over warnings on shared characters.
    for (const DiagnosticMarker& marker : mAnalysis)
    {
        QTextEdit::ExtraSelection selection;
        selection.cursor = marker.Range;
        if (selection.cursor.hasSelection() == false && selection.cursor.atBlockEnd() == false)
        {
            selection.cursor.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
        }
        if (selection.cursor.hasSelection() == true)
        {
            selection.format.setUnderlineStyle(QTextCharFormat::DotLine);
            selection.format.setUnderlineColor(getDiagnosticColor(marker.Severity));
            inoutSelections.append(selection);
        }
    }
    for (const CodeDiagnosticSeverity severity : {CodeDiagnosticSeverity::Warning, CodeDiagnosticSeverity::Error})
    {
        for (const DiagnosticMarker& marker : mDiagnostics)
        {
            if (marker.Severity != severity)
            {
                continue;
            }
            QTextEdit::ExtraSelection selection;
            selection.cursor = marker.Range;
            if (selection.cursor.hasSelection() == false)
            {
                // Underline the character after a point, or before it at the end of a line.
                if (selection.cursor.atBlockEnd() == true && selection.cursor.atBlockStart() == false)
                {
                    selection.cursor.movePosition(QTextCursor::PreviousCharacter, QTextCursor::KeepAnchor);
                }
                else if (selection.cursor.atBlockEnd() == false)
                {
                    selection.cursor.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
                }
            }
            if (selection.cursor.hasSelection() == false)
            {
                continue;
            }
            // An out-of-date report keeps its squiggle, fainter, so the error stays findable.
            QColor underline = getDiagnosticColor(severity);
            if (mAreDiagnosticsCurrent == false)
            {
                underline.setAlpha(STALE_UNDERLINE_ALPHA);
            }
            selection.format.setUnderlineStyle(QTextCharFormat::WaveUnderline);
            selection.format.setUnderlineColor(underline);
            inoutSelections.append(selection);
        }
    }
}

bool CodeEditor::showGutterToolTip(const QHelpEvent& help)
{
    const QPoint position = help.pos();
    if (mIsBreakpointLaneEnabled == true && position.x() < fontMetrics().height())
    {
        const int32 line = cursorForPosition(QPoint(0, position.y())).blockNumber() + 1;
        for (const CodeBreakpointMarker& marker : mBreakpointMarkers)
        {
            if (marker.Line == line)
            {
                QToolTip::showText(help.globalPos(), MakeToolTipHtml(marker.Description), mGutter);
                return true;
            }
        }
        return false;
    }
    QTextBlock block = firstVisibleBlock();
    int32 top = static_cast<int32>(blockBoundingGeometry(block).translated(contentOffset()).top());
    while (block.isValid() == true && top <= position.y())
    {
        const int32 height = static_cast<int32>(blockBoundingRect(block).height());
        if (block.isVisible() == true && position.y() < top + height)
        {
            const int32 foldStart = getGutterWidth() - FOLD_CONTROL_WIDTH;
            const int32 changeStart = foldStart - CHANGE_MARKER_LANE_WIDTH;
            QString text;
            if (position.x() >= foldStart)
            {
                text = mStructure->DescribeFold(block.blockNumber());
            }
            else if (position.x() >= changeStart && mChangeHunks.isEmpty() == false)
            {
                const int32 lastFold = mStructure->GetLastCollapsedLine(block.blockNumber());
                const int32 hunkIndex = findChangeHunkAtLine(block.blockNumber(), lastFold);
                if (hunkIndex >= 0)
                {
                    const CodeChangeHunk& hunk = mChangeHunks.at(hunkIndex);
                    text =
                        QStringLiteral("%1 change (click to inspect or revert)").arg(DescribeCodeChangeKind(hunk.Kind));
                }
            }
            else
            {
                text = DescribeLineDiagnostics(block.blockNumber());
                if (block == textCursor().block() && HasCodeActions() == true)
                {
                    const QString actions = QStringLiteral("Show code actions (Ctrl+.)");
                    text = text.isEmpty() == true ? actions : text + QStringLiteral("\n\n") + actions;
                }
            }
            if (text.isEmpty() == true)
            {
                return false;
            }
            QToolTip::showText(help.globalPos(), MakeToolTipHtml(text), mGutter);
            return true;
        }
        block = block.next();
        top += height;
    }
    return false;
}

bool CodeEditor::viewportEvent(QEvent* event)
{
    if (event->type() == QEvent::Leave)
    {
        updateDefinitionLink({}, Qt::NoModifier);
        mHoverPosition = -1;
        HideHover();
    }
    if (event->type() == QEvent::ToolTip)
    {
        const QHelpEvent* help = static_cast<QHelpEvent*>(event);
        const DiagnosticCallout callout = getDiagnosticCallout();
        if (callout.IsVisible == true)
        {
            const QRect box = getDiagnosticCalloutRect(callout);
            if (box.contains(help->pos()) == true)
            {
                // The callout is bounded; hovering it shows the complete, original message.
                QToolTip::showText(help->globalPos(), MakeToolTipHtml(callout.FullText), viewport(), box);
                return true;
            }
        }
        const QTextCursor cursor = cursorForPosition(help->pos());
        if (mHoverText.isEmpty() == false)
        {
            // A server hover is already shown for this rest; keep it.
            return true;
        }
        const QString text = getFoldPlaceholderRect(cursor.block()).contains(help->pos()) == true
                                 ? mStructure->DescribeFold(cursor.blockNumber())
                                 : DescribeDiagnosticsAt(cursor.position());
        if (text.isEmpty() == true)
        {
            QToolTip::hideText();
            event->ignore();
        }
        else
        {
            QToolTip::showText(help->globalPos(), MakeToolTipHtml(text), viewport());
        }
        return true;
    }
    return QPlainTextEdit::viewportEvent(event);
}

int32 CodeEditor::getGutterWidth() const
{
    int32 digits = 1;
    int32 lines = blockCount();
    while (lines >= DECIMAL_RADIX)
    {
        lines /= DECIMAL_RADIX;
        ++digits;
    }
    // Diagnostic marker space is reserved permanently, so reports never shift the text.
    const int32 marker = fontMetrics().height() / DIAGNOSTIC_MARKER_DIVISOR + GUTTER_MARGIN;
    const int32 breakpointLane = mIsBreakpointLaneEnabled == true ? fontMetrics().height() : 0;
    return breakpointLane + GUTTER_MARGIN * 2 + marker + fontMetrics().horizontalAdvance(QLatin1Char('9')) * digits +
           CHANGE_MARKER_LANE_WIDTH + FOLD_CONTROL_WIDTH;
}

void CodeEditor::updateGutterWidth()
{
    const int32 width = getGutterWidth();
    const int32 header = mStructure->GetHeaderHeight();
    setViewportMargins(width, header, CodeOverviewRuler::RULER_WIDTH, 0);
    const QRect rectangle = contentsRect();
    mGutter->setGeometry(rectangle.left(), rectangle.top() + header, width, qMax(0, rectangle.height() - header));
    mOverviewRuler->setGeometry(rectangle.right() - CodeOverviewRuler::RULER_WIDTH + 1,
                                rectangle.top() + header,
                                CodeOverviewRuler::RULER_WIDTH,
                                qMax(0, rectangle.height() - header));
    mStructure->LayoutHeader(rectangle, width);
}

void CodeEditor::showEvent(QShowEvent* event)
{
    QPlainTextEdit::showEvent(event);
    // A newly opened tab was still hidden when its text was bound. Refresh
    // against the visible viewport before Qt sends its first paint.
    refreshInitialVisibleSyntax();
}

void CodeEditor::resizeEvent(QResizeEvent* event)
{
    QPlainTextEdit::resizeEvent(event);
    updateGutterWidth();
    updateDiagnosticCalloutSpace();
    updateOverviewViewport();
    mVisibleSyntaxUpdate.start(0);
}

void CodeEditor::changeEvent(QEvent* event)
{
    QPlainTextEdit::changeEvent(event);
    if (event->type() == QEvent::PaletteChange)
    {
        mHighlighter->SetPalette(palette());
        mSelectionUpdate.start(0);
    }
    else if (event->type() == QEvent::FontChange)
    {
        setTabStopDistance(fontMetrics().horizontalAdvance(QLatin1Char(' ')) * INDENT_WIDTH);
        updateGutterWidth();
        if (mHighlighter->GetInlayHints().isEmpty() == false)
        {
            // The reserved gaps are measured in the text font.
            mHighlighter->ScheduleReapply();
        }
    }
}

void CodeEditor::paintGutter(QPaintEvent* event)
{
    QPainter painter(mGutter);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.fillRect(event->rect(), palette().color(QPalette::AlternateBase));
    const int32 lane = mIsBreakpointLaneEnabled == true ? fontMetrics().height() : 0;
    const int32 diameter = fontMetrics().height() / DIAGNOSTIC_MARKER_DIVISOR;
    QTextBlock block = firstVisibleBlock();
    int32 top = static_cast<int32>(blockBoundingGeometry(block).translated(contentOffset()).top());
    while (block.isValid() == true && top <= event->rect().bottom())
    {
        const int32 height = static_cast<int32>(blockBoundingRect(block).height());
        if (block.isVisible() == true && top + height >= event->rect().top())
        {
            for (const CodeBreakpointMarker& marker : mBreakpointMarkers)
            {
                if (marker.Line == block.blockNumber() + 1 && lane > 0)
                {
                    const QColor color(Qt::red);
                    painter.setPen(color);
                    painter.setBrush(marker.IsVerified == true ? QBrush(color) : QBrush(Qt::NoBrush));
                    painter.drawEllipse(QRectF((lane - diameter) / 2.0,
                                               top + (fontMetrics().height() - diameter) / 2.0,
                                               diameter,
                                               diameter));
                }
            }
            const int32 lastFoldLine = mStructure->GetLastCollapsedLine(block.blockNumber());
            bool hasMarker = false;
            CodeDiagnosticSeverity severity = CodeDiagnosticSeverity::Warning;
            for (const DiagnosticMarker& marker : mDiagnostics)
            {
                const int32 markerLine = document()->findBlock(marker.Range.selectionStart()).blockNumber();
                if (markerLine >= block.blockNumber() && markerLine <= lastFoldLine)
                {
                    hasMarker = true;
                    if (marker.Severity == CodeDiagnosticSeverity::Error)
                    {
                        severity = CodeDiagnosticSeverity::Error;
                    }
                }
            }
            if (hasMarker == true)
            {
                // Distinct shapes per severity (CE19): Error = circle, Warning = upward triangle.
                // Out-of-date reports draw hollow, matching their dotted underline.
                const QColor color = getDiagnosticColor(severity);
                painter.setPen(mAreDiagnosticsCurrent == true ? QPen(Qt::NoPen) : QPen(color));
                painter.setBrush(mAreDiagnosticsCurrent == true ? QBrush(color) : QBrush(Qt::NoBrush));
                const float64 markerTop = top + (fontMetrics().height() - diameter) / 2.0;
                if (severity == CodeDiagnosticSeverity::Error)
                {
                    painter.drawEllipse(QRectF(lane + GUTTER_MARGIN, markerTop, diameter, diameter));
                }
                else
                {
                    QPolygonF warning;
                    warning << QPointF(lane + GUTTER_MARGIN + diameter * 0.5, markerTop)
                            << QPointF(lane + GUTTER_MARGIN + diameter, markerTop + diameter)
                            << QPointF(lane + GUTTER_MARGIN, markerTop + diameter);
                    painter.drawPolygon(warning);
                }
            }
            if (block == textCursor().block() && HasCodeActions() == true)
            {
                // The light bulb's stem tells it apart from a diagnostic dot, which it rings when both apply.
                const float64 bulb = fontMetrics().height() * LIGHT_BULB_LINE_FRACTION;
                const QRectF globe(lane + GUTTER_MARGIN - 1,
                                   top + (fontMetrics().height() - bulb) / 2.0,
                                   bulb,
                                   bulb * LIGHT_BULB_GLOBE_FRACTION);
                painter.setPen(QPen(palette().color(QPalette::Text), 1));
                painter.setBrush(palette().color(QPalette::Highlight));
                painter.drawEllipse(globe);
                painter.drawLine(QPointF(globe.center().x(), globe.bottom()),
                                 QPointF(globe.center().x(), globe.bottom() + bulb * LIGHT_BULB_STEM_FRACTION));
            }
            painter.setPen(palette().color(QPalette::Text));
            painter.drawText(0,
                             top,
                             mGutter->width() - GUTTER_MARGIN - CHANGE_MARKER_LANE_WIDTH - FOLD_CONTROL_WIDTH,
                             fontMetrics().height(),
                             Qt::AlignRight,
                             QString::number(block.blockNumber() + 1));
            // Git change marker lane (CE18, CE19): Added = solid bar, Modified = outlined bar,
            // Deleted = right-pointing triangle anchored at the adjacent surviving line.
            if (mChangeHunks.isEmpty() == false)
            {
                const int32 hunkIndex = findChangeHunkAtLine(block.blockNumber(), lastFoldLine);
                if (hunkIndex >= 0)
                {
                    const CodeChangeHunk& hunk = mChangeHunks.at(hunkIndex);
                    const int32 changeX = mGutter->width() - FOLD_CONTROL_WIDTH - CHANGE_MARKER_LANE_WIDTH + 1;
                    if (hunk.Kind == CodeChangeKind::Deleted)
                    {
                        const int32 anchorY = hunk.IsAfterLastLine == true ? top + height : top;
                        QPolygonF triangle;
                        triangle << QPointF(changeX, anchorY - CHANGE_DELETED_HALF_HEIGHT)
                                 << QPointF(changeX + CHANGE_BAR_WIDTH + 1, anchorY)
                                 << QPointF(changeX, anchorY + CHANGE_DELETED_HALF_HEIGHT);
                        painter.setPen(Qt::NoPen);
                        painter.setBrush(ResolveCodeThemeColour(palette(), design::ThemeColour::DiffDeleted));
                        painter.drawPolygon(triangle);
                    }
                    else if (hunk.Kind == CodeChangeKind::Added)
                    {
                        painter.fillRect(QRect(changeX, top, CHANGE_BAR_WIDTH, height),
                                         ResolveCodeThemeColour(palette(), design::ThemeColour::DiffAdded));
                    }
                    else
                    {
                        painter.setBrush(Qt::NoBrush);
                        painter.setPen(QPen(ResolveCodeThemeColour(palette(), design::ThemeColour::DiffModified), 1));
                        painter.drawRect(QRect(changeX, top, CHANGE_BAR_WIDTH - 1, qMax(1, height - 1)));
                    }
                }
            }
            if (mStructure->HasFold(block.blockNumber()) == true)
            {
                const bool isCollapsed = lastFoldLine > block.blockNumber();
                painter.drawText(mGutter->width() - FOLD_CONTROL_WIDTH,
                                 top,
                                 FOLD_CONTROL_WIDTH,
                                 fontMetrics().height(),
                                 Qt::AlignCenter,
                                 isCollapsed == true ? QStringLiteral("▸") : QStringLiteral("▾"));
            }
        }
        const int32 last = mStructure->GetLastCollapsedLine(block.blockNumber());
        block = last > block.blockNumber() ? document()->findBlockByNumber(last + 1) : block.next();
        top += height;
    }
}

void CodeEditor::updateSelections()
{
    QList<QTextEdit::ExtraSelection> selections;
    QTextEdit::ExtraSelection currentLine;
    currentLine.cursor = textCursor();
    currentLine.cursor.clearSelection();
    QColor lineColor = palette().color(QPalette::Highlight);
    lineColor.setAlpha(CURRENT_LINE_ALPHA);
    currentLine.format.setBackground(lineColor);
    currentLine.format.setProperty(QTextFormat::FullWidthSelection, true);
    selections.append(currentLine);
    const QTextBlock debugBlock = document()->findBlockByNumber(mDebugLine - 1);
    if (mDebugLine > 0 && debugBlock.isValid() == true)
    {
        QTextEdit::ExtraSelection statement;
        statement.cursor = QTextCursor(debugBlock);
        statement.format.setProperty(QTextFormat::FullWidthSelection, true);
        QColor color = palette().color(QPalette::Highlight);
        constexpr int DEBUG_STATEMENT_ALPHA = 92;
        color.setAlpha(DEBUG_STATEMENT_ALPHA);
        statement.format.setBackground(color);
        selections.append(statement);
    }

    QColor linkedColor = palette().color(QPalette::Highlight);
    linkedColor.setAlpha(LINKED_LINE_ALPHA);
    for (const int32 line : mLinkedLines)
    {
        const QTextBlock block = document()->findBlockByNumber(line);
        if (block.isValid() == false)
        {
            continue;
        }
        QTextEdit::ExtraSelection linked;
        linked.cursor = QTextCursor(block);
        linked.format.setBackground(linkedColor);
        linked.format.setProperty(QTextFormat::FullWidthSelection, true);
        selections.append(linked);
    }
    // Secondary selections (CE06) are drawn as Qt highlights like the primary's;
    // their carets are painted by the overlay since extra selections draw none.
    if (mMultiCursor.HasSecondaryCursors() == true)
    {
        QColor secondaryColor = palette().color(QPalette::Highlight);
        secondaryColor.setAlpha(SECONDARY_SELECTION_ALPHA);
        for (const CodeSecondaryCursor& secondary : mMultiCursor.GetSecondaryCursors())
        {
            if (secondary.Anchor == secondary.Caret)
            {
                continue;
            }
            QTextEdit::ExtraSelection selection;
            selection.cursor = QTextCursor(document());
            selection.cursor.setPosition(secondary.Start());
            selection.cursor.setPosition(secondary.End(), QTextCursor::KeepAnchor);
            selection.format.setBackground(secondaryColor);
            selections.append(selection);
        }
    }
    // Snippet placeholders (CE10) keep a faint background until the session ends.
    if (mSnippet->IsActive() == true)
    {
        QColor placeholderColor = palette().color(QPalette::Highlight);
        placeholderColor.setAlpha(CURRENT_LINE_ALPHA);
        for (const QTextCursor& range : mSnippet->GetRanges())
        {
            QTextEdit::ExtraSelection placeholder;
            placeholder.cursor = range;
            placeholder.format.setBackground(placeholderColor);
            selections.append(placeholder);
        }
    }
    // The code Expand to Statement or Select Enclosing Declaration would take.
    if (mProposedRange.hasSelection() == true)
    {
        QTextEdit::ExtraSelection proposed;
        proposed.cursor = mProposedRange;
        QColor proposedColor = palette().color(QPalette::Highlight);
        proposedColor.setAlpha(SECONDARY_SELECTION_ALPHA);
        proposed.format.setBackground(proposedColor);
        selections.append(proposed);
    }
    appendDiagnosticSelections(selections);
    if (mDefinitionLink.hasSelection() == true)
    {
        QTextEdit::ExtraSelection link;
        link.cursor = mDefinitionLink;
        link.format.setForeground(palette().color(QPalette::Link));
        link.format.setFontUnderline(true);
        selections.append(link);
    }

    const QTextCursor cursor = textCursor();
    const int32 caret = cursor.position();
    const QTextBlock currentBlock = cursor.block();
    const CodeBlockData* currentDataOrNull = static_cast<CodeBlockData*>(currentBlock.userData());
    if (cursor.hasSelection() == true || mLanguage == CodeLanguage::PlainText || currentDataOrNull == nullptr)
    {
        setExtraSelections(selections);
        return;
    }
    int32 bracketPosition = -1;
    QChar bracket;
    // Prefer the character before the caret, matching ordinary code-editor behavior.
    for (const int32 candidate : {caret - 1, caret})
    {
        for (const CodeBracket& entry : currentDataOrNull->Brackets)
        {
            if (currentBlock.position() + entry.Position == candidate)
            {
                bracketPosition = candidate;
                bracket = entry.Character;
                break;
            }
        }
        if (bracketPosition >= 0)
        {
            break;
        }
    }
    if (bracketPosition < 0)
    {
        setExtraSelections(selections);
        return;
    }
    const QStringView pairs(u"()[]{}");
    const int32 pairIndex = static_cast<int32>(pairs.indexOf(bracket));
    const bool isForward = pairIndex % 2 == 0;
    QVector<QChar> nesting;
    nesting.append(bracket);
    bool hasMismatch = false;
    int32 match = -1;
    QTextBlock block = currentBlock;
    while (block.isValid() == true)
    {
        const int32 distance = block.position() - currentBlock.position();
        if (distance > MAX_BRACKET_SCAN_CHARACTERS || distance < -MAX_BRACKET_SCAN_CHARACTERS)
        {
            break;
        }
        const CodeBlockData* dataOrNull = static_cast<CodeBlockData*>(block.userData());
        if (dataOrNull != nullptr)
        {
            const int32 count = static_cast<int32>(dataOrNull->Brackets.size());
            for (int32 index = 0; index < count; ++index)
            {
                const CodeBracket& entry = dataOrNull->Brackets.at(isForward == true ? index : count - 1 - index);
                const int32 position = block.position() + entry.Position;
                if ((isForward == true && position <= bracketPosition) ||
                    (isForward == false && position >= bracketPosition))
                {
                    continue;
                }
                if (position - bracketPosition > MAX_BRACKET_SCAN_CHARACTERS ||
                    bracketPosition - position > MAX_BRACKET_SCAN_CHARACTERS)
                {
                    break;
                }
                const int32 entryIndex = static_cast<int32>(pairs.indexOf(entry.Character));
                const bool isOpening = entryIndex % 2 == 0;
                if (isOpening == isForward)
                {
                    nesting.append(entry.Character);
                }
                else
                {
                    const int32 openingIndex = static_cast<int32>(pairs.indexOf(nesting.last()));
                    const QChar expected = pairs.at(isForward == true ? openingIndex + 1 : openingIndex - 1);
                    if (entry.Character != expected)
                    {
                        hasMismatch = true;
                        break;
                    }
                    nesting.removeLast();
                    if (nesting.isEmpty() == true)
                    {
                        match = position;
                        break;
                    }
                }
            }
        }
        if (match >= 0 || hasMismatch == true)
        {
            break;
        }
        block = isForward == true ? block.next() : block.previous();
    }
    if (match >= 0)
    {
        for (const int32 position : {bracketPosition, match})
        {
            QTextEdit::ExtraSelection selection;
            selection.cursor = QTextCursor(document());
            selection.cursor.setPosition(position);
            selection.cursor.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
            QColor color = palette().color(QPalette::Highlight);
            color.setAlpha(MATCHED_BRACKET_ALPHA);
            selection.format.setBackground(color);
            selections.append(selection);
        }
    }
    setExtraSelections(selections);
}

bool CodeEditor::languageHasStructuralEditing() const
{
    return CodeLanguageRegistry::Get().Describe(mLanguage).HasStructuralEditing == true;
}

QChar CodeEditor::autoClosingCloseFor(QChar open) const
{
    const CodeLanguageDescriptor& descriptor = CodeLanguageRegistry::Get().Describe(mLanguage);
    for (usize index = 0; index < descriptor.AutoClosingPairs.GetSize(); index = index + 1)
    {
        const CodeLanguagePair& pair = descriptor.AutoClosingPairs[index];
        if (QLatin1Char(pair.Open) == open)
        {
            return QLatin1Char(pair.Close);
        }
    }
    return {};
}

QChar CodeEditor::surroundingCloseFor(QChar open) const
{
    const CodeLanguageDescriptor& descriptor = CodeLanguageRegistry::Get().Describe(mLanguage);
    for (usize index = 0; index < descriptor.SurroundingPairs.GetSize(); index = index + 1)
    {
        const CodeLanguagePair& pair = descriptor.SurroundingPairs[index];
        if (QLatin1Char(pair.Open) == open)
        {
            return QLatin1Char(pair.Close);
        }
    }
    return {};
}

bool CodeEditor::isCloseOfAutoClosingPair(QChar character) const
{
    const CodeLanguageDescriptor& descriptor = CodeLanguageRegistry::Get().Describe(mLanguage);
    for (usize index = 0; index < descriptor.AutoClosingPairs.GetSize(); index = index + 1)
    {
        const CodeLanguagePair& pair = descriptor.AutoClosingPairs[index];
        if (QLatin1Char(pair.Close) == character)
        {
            return true;
        }
    }
    return false;
}

bool CodeEditor::isOpenBracket(QChar character) const
{
    const CodeLanguageDescriptor& descriptor = CodeLanguageRegistry::Get().Describe(mLanguage);
    for (usize index = 0; index < descriptor.BracketPairs.GetSize(); index = index + 1)
    {
        const CodeLanguagePair& pair = descriptor.BracketPairs[index];
        if (QLatin1Char(pair.Open) == character)
        {
            return true;
        }
    }
    return false;
}

QChar CodeEditor::bracketCloseFor(QChar open) const
{
    const CodeLanguageDescriptor& descriptor = CodeLanguageRegistry::Get().Describe(mLanguage);
    for (usize index = 0; index < descriptor.BracketPairs.GetSize(); index = index + 1)
    {
        const CodeLanguagePair& pair = descriptor.BracketPairs[index];
        if (QLatin1Char(pair.Open) == open)
        {
            return QLatin1Char(pair.Close);
        }
    }
    return {};
}

QTextCursor CodeEditor::getSelectedLines() const
{
    const QTextCursor current = textCursor();
    const QTextBlock first = document()->findBlock(current.selectionStart());
    QTextBlock last = document()->findBlock(current.selectionEnd());
    if (current.hasSelection() == true && last.position() == current.selectionEnd())
    {
        last = last.previous();
    }
    const int32 lastLine = mStructure->GetLastCollapsedLine(last.blockNumber());
    if (lastLine > last.blockNumber())
    {
        last = document()->findBlockByNumber(lastLine);
    }
    QTextCursor result(first);
    result.setPosition(last.position() + last.length() - 1, QTextCursor::KeepAnchor);
    return result;
}

void CodeEditor::IndentSelection(bool shouldOutdent)
{
    if (isReadOnly() == true)
    {
        return;
    }
    const CodeEditScope operation(*this);
    QTextCursor current = textCursor();
    current.beginEditBlock();
    if (current.hasSelection() == false && shouldOutdent == false)
    {
        current.insertText(QString(INDENT_WIDTH - current.positionInBlock() % INDENT_WIDTH, QLatin1Char(' ')));
    }
    else
    {
        const QTextCursor lines = getSelectedLines();
        const int32 start = lines.selectionStart();
        QTextBlock block = document()->findBlock(lines.selectionEnd());
        while (block.isValid() == true && block.position() >= start)
        {
            QTextCursor edit(block);
            if (shouldOutdent == true)
            {
                const QString text = block.text();
                int32 removed = 0;
                while (removed < INDENT_WIDTH && removed < text.size() && text.at(removed) == QLatin1Char(' '))
                {
                    ++removed;
                }
                if (removed == 0 && text.startsWith(QLatin1Char('\t')) == true)
                {
                    removed = 1;
                }
                edit.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor, removed);
                edit.removeSelectedText();
            }
            else
            {
                edit.insertText(QString(INDENT_WIDTH, QLatin1Char(' ')));
            }
            block = block.previous();
        }
    }
    current.endEditBlock();
    RevealTextCursor(current);
}

void CodeEditor::AddCursorAbove()
{
    if (isReadOnly() == true)
    {
        return;
    }
    mMultiCursor.AddCursorInDirection(true);
}

void CodeEditor::AddCursorBelow()
{
    if (isReadOnly() == true)
    {
        return;
    }
    mMultiCursor.AddCursorInDirection(false);
}

void CodeEditor::AddNextOccurrence()
{
    if (isReadOnly() == true)
    {
        return;
    }
    mMultiCursor.AddNextOccurrence();
}

void CodeEditor::AddAllOccurrences()
{
    if (isReadOnly() == true)
    {
        return;
    }
    mMultiCursor.AddAllOccurrences();
}

void CodeEditor::ClearSecondaryCursors()
{
    static_cast<void>(mMultiCursor.Collapse());
}

void CodeEditor::ToggleLineComment()
{
    const BorrowedView<const char> marker = CodeLanguageRegistry::Get().Describe(mLanguage).LineComment;
    const QLatin1StringView comment(marker.GetDataOrNull(), static_cast<qsizetype>(marker.GetSize()));
    if (isReadOnly() == true || comment.isEmpty() == true)
    {
        return;
    }
    const CodeEditScope operation(*this);
    const QTextCursor lines = getSelectedLines();
    const int32 start = lines.selectionStart();
    const int32 end = lines.selectionEnd();
    bool shouldRemove = true;
    for (QTextBlock block = document()->findBlock(start); block.isValid() == true && block.position() <= end;
         block = block.next())
    {
        const QString text = block.text();
        const int32 indentation = GetIndentLength(text);
        if (indentation < text.size() && QStringView(text).sliced(indentation).startsWith(comment) == false)
        {
            shouldRemove = false;
            break;
        }
    }
    QTextCursor current = textCursor();
    current.beginEditBlock();
    QTextBlock block = document()->findBlock(end);
    while (block.isValid() == true && block.position() >= start)
    {
        const QString text = block.text();
        const int32 indentation = GetIndentLength(text);
        if (indentation < text.size())
        {
            QTextCursor edit(block);
            edit.setPosition(block.position() + indentation);
            if (shouldRemove == true)
            {
                int32 count = static_cast<int32>(comment.size());
                if (text.size() > indentation + count && text.at(indentation + count) == QLatin1Char(' '))
                {
                    ++count;
                }
                edit.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor, count);
                edit.removeSelectedText();
            }
            else
            {
                edit.insertText(comment.toString() + QLatin1Char(' '));
            }
        }
        block = block.previous();
    }
    current.endEditBlock();
    RevealTextCursor(current);
}

void CodeEditor::DuplicateLines()
{
    if (isReadOnly() == true)
    {
        return;
    }
    const CodeEditScope operation(*this);
    QTextCursor lines = getSelectedLines();
    const int32 firstLine = document()->findBlock(lines.selectionStart()).blockNumber();
    const int32 copyLine = document()->findBlock(lines.selectionEnd()).blockNumber() + 1;
    QString text = lines.selectedText();
    text.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
    lines.setPosition(lines.selectionEnd());
    lines.beginEditBlock();
    lines.insertText(QLatin1Char('\n') + text);
    lines.endEditBlock();
    RevealTextCursor(lines);
    mStructure->DuplicateFold(firstLine, copyLine);
}

void CodeEditor::MoveLines(bool shouldMoveDown)
{
    if (isReadOnly() == true)
    {
        return;
    }
    const CodeEditScope operation(*this);
    QTextCursor lines = getSelectedLines();
    const int32 start = lines.selectionStart();
    const int32 end = lines.selectionEnd();
    const QTextBlock selectedFirst = document()->findBlock(start);
    const QTextBlock selectedLast = document()->findBlock(end);
    QTextBlock adjacent = shouldMoveDown == true ? selectedLast.next() : selectedFirst.previous();
    while (shouldMoveDown == false && adjacent.isValid() == true && adjacent.isVisible() == false)
    {
        adjacent = adjacent.previous();
    }
    if (adjacent.isValid() == false)
    {
        return;
    }
    const QTextBlock adjacentLast =
        document()->findBlockByNumber(mStructure->GetLastCollapsedLine(adjacent.blockNumber()));
    QTextCursor adjacentLines(adjacent);
    adjacentLines.setPosition(adjacentLast.position() + adjacentLast.length() - 1, QTextCursor::KeepAnchor);
    QString adjacentText = adjacentLines.selectedText();
    adjacentText.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
    QString selected = lines.selectedText();
    selected.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
    const int32 newStart =
        shouldMoveDown == true ? start + static_cast<int32>(adjacentText.size()) + 1 : adjacent.position();
    const int32 rangeStart = shouldMoveDown == true ? start : adjacent.position();
    const int32 rangeEnd = shouldMoveDown == true ? adjacentLines.selectionEnd() : end;
    const QJsonArray movedFolds = shouldMoveDown == true ? mStructure->CaptureMovedFolds(selectedFirst.blockNumber(),
                                                                                         adjacent.blockNumber(),
                                                                                         adjacentLast.blockNumber())
                                                         : mStructure->CaptureMovedFolds(adjacent.blockNumber(),
                                                                                         selectedFirst.blockNumber(),
                                                                                         selectedLast.blockNumber());
    lines.setPosition(rangeStart);
    lines.setPosition(rangeEnd, QTextCursor::KeepAnchor);
    lines.beginEditBlock();
    lines.insertText(shouldMoveDown == true ? adjacentText + QLatin1Char('\n') + selected
                                            : selected + QLatin1Char('\n') + adjacentText);
    lines.endEditBlock();
    lines.setPosition(newStart);
    lines.setPosition(newStart + static_cast<int32>(selected.size()), QTextCursor::KeepAnchor);
    RevealTextCursor(lines);
    if (movedFolds.isEmpty() == false)
    {
        mStructure->RestoreFolds(movedFolds);
    }
}

void CodeEditor::DeleteLines()
{
    if (isReadOnly() == true)
    {
        return;
    }
    const CodeEditScope operation(*this);
    QTextCursor lines = getSelectedLines();
    const QTextBlock last = document()->findBlock(lines.selectionEnd());
    if (last.next().isValid() == true)
    {
        lines.setPosition(last.next().position(), QTextCursor::KeepAnchor);
    }
    else if (lines.selectionStart() > 0)
    {
        const int32 end = lines.selectionEnd();
        lines.setPosition(lines.selectionStart() - 1);
        lines.setPosition(end, QTextCursor::KeepAnchor);
    }
    lines.beginEditBlock();
    lines.removeSelectedText();
    lines.endEditBlock();
    RevealTextCursor(lines);
}

void CodeEditor::ShowGoToLineDialog()
{
    bool isAccepted = false;
    const int32 line = QInputDialog::getInt(this,
                                            QStringLiteral("Go to Line"),
                                            QStringLiteral("Line"),
                                            textCursor().blockNumber() + 1,
                                            1,
                                            blockCount(),
                                            1,
                                            &isAccepted);
    if (isAccepted == true)
    {
        GoToLine(line);
    }
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): line then column is the universal order.
void CodeEditor::GoToLine(int32 line, int32 column, bool shouldRemember)
{
    const int32 clamped = qBound(1, line, blockCount());
    const QTextBlock block = document()->findBlockByNumber(clamped - 1);
    QTextCursor cursor(block);
    if (column > 1)
    {
        cursor.setPosition(block.position() + GetScalarOffset(block.text(), column - 1));
    }
    if (shouldRemember == true && cursor != textCursor())
    {
        mNavigation->RememberCurrent();
    }
    RevealTextCursor(cursor);
    ensureCursorVisible();
    setFocus();
}

QTextCursor CodeEditor::getDefinitionLinkAt(const QPoint& position) const
{
    if (mHasReferenceAssistance == true)
    {
        const QTextCursor referenceLink = getReferenceRangeAt(cursorForPosition(position).position());
        if (referenceLink.hasSelection() == true)
        {
            return referenceLink;
        }
    }
    if (usesReferences() == true)
    {
        return {};
    }
    if (isReadOnly() == true || HasCodeLanguageService(mLanguage) == false)
    {
        return {};
    }
    const QTextCursor hit = cursorForPosition(position);
    const QTextBlock block = hit.block();
    const QString text = block.text();
    const auto isNameCharacter = [](QChar character) {
        return character.isLetterOrNumber() == true || character == QLatin1Char('_');
    };
    int32 start = hit.positionInBlock();
    int32 end = start;
    while (start > 0 && isNameCharacter(text.at(start - 1)) == true)
    {
        --start;
    }
    while (end < text.size() && isNameCharacter(text.at(end)) == true)
    {
        ++end;
    }
    if (start == end || text.at(start).isDigit() == true ||
        IsSlangKeyword(QStringView(text).sliced(start, end - start)) == true)
    {
        return {};
    }
    const CodeBlockData* dataOrNull = static_cast<CodeBlockData*>(block.userData());
    if (dataOrNull != nullptr)
    {
        for (const CodeExcludedRange& range : dataOrNull->ExcludedRanges)
        {
            if (start < range.End && end > range.Start)
            {
                return {};
            }
        }
    }
    QTextCursor boundary(document());
    boundary.setPosition(block.position() + end);
    const QRect last = cursorRect(boundary);
    QTextCursor name(document());
    name.setPosition(block.position() + start);
    const QRect first = cursorRect(name);
    name.setPosition(block.position() + end, QTextCursor::KeepAnchor);
    // The hit test snaps to the nearest boundary, so require the pointer over the name itself.
    // A name wrapped across visual lines is accepted as a whole.
    if (first.top() == last.top() && (position.x() < first.left() || position.x() > last.left() ||
                                      position.y() < first.top() || position.y() > first.bottom()))
    {
        return {};
    }
    return name;
}

void CodeEditor::updateDefinitionLink(const QPoint& position, Qt::KeyboardModifiers modifiers)
{
    QTextCursor link;
    if (modifiers == DEFINITION_LINK_MODIFIER && mIsDefinitionClick == false)
    {
        link = getDefinitionLinkAt(position);
    }
    if (link.hasSelection() == mDefinitionLink.hasSelection() &&
        (link.hasSelection() == false ||
         (link.anchor() == mDefinitionLink.anchor() && link.position() == mDefinitionLink.position())))
    {
        return;
    }
    mDefinitionLink = link;
    viewport()->setCursor(link.hasSelection() == true ? Qt::PointingHandCursor : Qt::IBeamCursor);
    updateSelections();
}

void CodeEditor::mousePressEvent(QMouseEvent* event)
{
    const QPoint position = event->position().toPoint();
    mIsDefinitionClick = false;
    mIsScrubPending = false;
    int32 colorPosition = 0;
    if (event->button() == Qt::LeftButton && event->modifiers() == Qt::NoModifier &&
        getColorSwatchAt(position, colorPosition).isEmpty() == false && PickColor(colorPosition) == true)
    {
        event->accept();
        return;
    }
    // Alt on a shader number literal: a horizontal drag scrubs it (M7, CE15), anything else
    // becomes the column selection below.
    if (event->button() == Qt::LeftButton && event->modifiers() == Qt::AltModifier &&
        beginPendingScrub(position) == true)
    {
        event->accept();
        return;
    }
    const QTextBlock block = cursorForPosition(position).block();
    if (event->button() == Qt::LeftButton && getFoldPlaceholderRect(block).contains(position) == true)
    {
        mStructure->ToggleFold(block.blockNumber());
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton && event->modifiers() == DEFINITION_LINK_MODIFIER &&
        getDefinitionLinkAt(position).hasSelection() == true)
    {
        // Place the caret on the clicked name, then use the same compiler request as F12.
        RevealTextCursor(cursorForPosition(position));
        mIsDefinitionClick = true;
        updateDefinitionLink(position, Qt::NoModifier);
        if (usesReferences() == true ||
            (mHasReferenceAssistance == true && getReferenceRangeAt(textCursor().position()).hasSelection() == true))
        {
            Q_EMIT ReferenceActivated(textCursor().position());
            event->accept();
            return;
        }
        static_cast<void>(mNavigation->RequestDefinition());
        event->accept();
        return;
    }
    // Alt+click begins a column (box) selection (CE06). The anchor is the clicked
    // position; dragging extends the box, one cursor per spanned line.
    if (event->button() == Qt::LeftButton && event->modifiers() == Qt::AltModifier)
    {
        static_cast<void>(mMultiCursor.Collapse());
        RevealTextCursor(cursorForPosition(position));
        mMultiCursor.ColumnSelectTo(position);
        event->accept();
        return;
    }
    // A plain click collapses any secondary cursors, like an ordinary editor: the
    // click places the single caret and the multi-cursor set is abandoned.
    static_cast<void>(mMultiCursor.Collapse());
    QPlainTextEdit::mousePressEvent(event);
}

void CodeEditor::mouseMoveEvent(QMouseEvent* event)
{
    // A popup may take the release; a buttonless move ends the definition click.
    if (mIsDefinitionClick == true && event->buttons().testFlag(Qt::LeftButton) == false)
    {
        mIsDefinitionClick = false;
    }
    if (mIsDefinitionClick == true)
    {
        event->accept();
        return;
    }
    const QPoint point = event->position().toPoint();
    if (mIsScrubPending == true && event->buttons().testFlag(Qt::LeftButton) == true)
    {
        const QPoint delta = point - mScrubPress;
        if (delta.manhattanLength() < QApplication::startDragDistance())
        {
            event->accept();
            return;
        }
        mIsScrubPending = false;
        if (qAbs(delta.x()) >= qAbs(delta.y()) &&
            mLiteral->BeginScrub(cursorForPosition(mScrubPress).position(), mScrubPress.x()) == true)
        {
            viewport()->setCursor(Qt::SizeHorCursor);
            mLiteral->MoveScrub(point.x(), event->modifiers());
            event->accept();
            return;
        }
        // A vertical drag is the column selection that Alt+drag makes elsewhere.
        static_cast<void>(mMultiCursor.Collapse());
        RevealTextCursor(cursorForPosition(mScrubPress));
        mMultiCursor.ColumnSelectTo(point);
        event->accept();
        return;
    }
    mIsScrubPending = false;
    if (mLiteral->IsScrubbing() == true)
    {
        if (event->buttons().testFlag(Qt::LeftButton) == true)
        {
            mLiteral->MoveScrub(point.x(), event->modifiers());
            event->accept();
            return;
        }
        mLiteral->EndScrub();
    }
    if (event->buttons().testFlag(Qt::LeftButton) == true && event->modifiers() == Qt::AltModifier)
    {
        mMultiCursor.ColumnSelectTo(event->position().toPoint());
        event->accept();
        return;
    }
    updateDefinitionLink(event->position().toPoint(), event->modifiers());
    int32 colorPosition = 0;
    if (event->buttons() == Qt::NoButton && getColorSwatchAt(point, colorPosition).isEmpty() == false &&
        isReadOnly() == false)
    {
        viewport()->setCursor(Qt::PointingHandCursor);
    }
    if (event->buttons() == Qt::NoButton)
    {
        const int32 position = cursorForPosition(event->position().toPoint()).position();
        if (position != mHoverPosition)
        {
            HideHover();
            mHoverPosition = position;
            mHoverDelay.start();
        }
    }
    QPlainTextEdit::mouseMoveEvent(event);
}

void CodeEditor::mouseReleaseEvent(QMouseEvent* event)
{
    if (mIsDefinitionClick == true && event->button() == Qt::LeftButton)
    {
        mIsDefinitionClick = false;
        event->accept();
        return;
    }
    if (mIsScrubPending == true && event->button() == Qt::LeftButton)
    {
        // An Alt+click without a drag places the column selection anchor, as elsewhere.
        mIsScrubPending = false;
        static_cast<void>(mMultiCursor.Collapse());
        RevealTextCursor(cursorForPosition(mScrubPress));
        mMultiCursor.ColumnSelectTo(mScrubPress);
        event->accept();
        return;
    }
    if (mLiteral->IsScrubbing() == true && event->button() == Qt::LeftButton)
    {
        mLiteral->EndScrub();
        viewport()->setCursor(Qt::IBeamCursor);
        event->accept();
        return;
    }
    QPlainTextEdit::mouseReleaseEvent(event);
}

void CodeEditor::keyReleaseEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Control)
    {
        updateDefinitionLink(viewport()->mapFromGlobal(QCursor::pos()), event->modifiers());
    }
    if (mIsPeekingInlayHints == true && (event->key() == Qt::Key_Control || event->key() == Qt::Key_Alt))
    {
        mIsPeekingInlayHints = false;
        updateInlayHintPresentation();
    }
    QPlainTextEdit::keyReleaseEvent(event);
}

void CodeEditor::keyPressEvent(QKeyEvent* event)
{
    mLatencyProbe.MarkKeyArrived();
    if (event->key() == Qt::Key_Control)
    {
        updateDefinitionLink(viewport()->mapFromGlobal(QCursor::pos()), event->modifiers());
    }
    constexpr Qt::KeyboardModifiers PEEK_MODIFIERS = Qt::ControlModifier | Qt::AltModifier;
    if ((event->key() == Qt::Key_Control || event->key() == Qt::Key_Alt) &&
        (event->modifiers() & PEEK_MODIFIERS) == PEEK_MODIFIERS && mIsPeekingInlayHints == false &&
        mShouldShowInlayHints == false)
    {
        mIsPeekingInlayHints = true;
        updateInlayHintPresentation();
    }
    LUDUS_PROFILE_SCOPE(CodeEditorKeyPress);
    const int32 revision = document()->revision();
    const bool canTrigger = (mLanguage == CodeLanguage::Lusl || mLanguage == CodeLanguage::Slang) &&
                            mIsComposing == false && mCompletionList->isVisible() == false && isReadOnly() == false &&
                            mMultiCursor.HasSecondaryCursors() == false && event->text().size() == 1 &&
                            (event->modifiers() == Qt::NoModifier || event->modifiers() == Qt::ShiftModifier) &&
                            (event->text().at(0) == QLatin1Char(';') || event->text().at(0) == QLatin1Char('}'));
    const int32 previousPosition = canTrigger == true ? textCursor().position() : 0;
    handleKeyPress(event);
    const bool didChange = document()->revision() != revision;
    if (didChange == true)
    {
        // Measure keypress-to-paint only for edits that will repaint the view.
        mLatencyProbe.MarkKeyHandled();
    }
    if (canTrigger == true && (didChange == true || textCursor().position() == previousPosition + 1) &&
        document()->characterAt(textCursor().position() - 1) == event->text().at(0))
    {
        Q_EMIT ShaderTerminatorTyped(event->text().at(0));
    }
    if (didChange == true && HasCodeLanguageService(mLanguage) == true && event->text().size() == 1 &&
        (event->modifiers() & (Qt::ControlModifier | Qt::MetaModifier)) == Qt::NoModifier)
    {
        // Trigger characters come from the server's capabilities (CE09); a request
        // the server does not serve is never triggered by typing.
        const QChar typed = event->text().at(0);
        if (mAssistanceAvailability.SignatureUnavailableReason.isEmpty() == true &&
            mAssistanceAvailability.SignatureTriggers.contains(typed) == true)
        {
            Q_EMIT AssistanceRequested(true);
        }
        else if (mAssistanceAvailability.CompletionUnavailableReason.isEmpty() == true &&
                 mAssistanceAvailability.CompletionTriggers.contains(typed) == true)
        {
            Q_EMIT AssistanceRequested(false);
        }
    }
}

bool CodeEditor::reportUnavailableShortcut(const QKeyEvent& event)
{
    if (event.modifiers() == Qt::NoModifier && event.text().isEmpty() == false)
    {
        // Typing never matches a command shortcut; skip the scan on the hot path.
        return false;
    }
    const QKeySequence pressed(event.keyCombination());
    for (const QAction* action : actions())
    {
        const QString reason = GetCodeCommandUnavailableReason(*action);
        if (action->isEnabled() == true || reason.isEmpty() == true)
        {
            continue;
        }
        for (const QKeySequence& shortcut : action->shortcuts())
        {
            if (shortcut.matches(pressed) == QKeySequence::ExactMatch)
            {
                Q_EMIT UnavailableCommandRequested(QStringLiteral("%1 is unavailable. %2").arg(action->text(), reason));
                return true;
            }
        }
    }
    return false;
}

void CodeEditor::handleKeyPress(QKeyEvent* event)
{
    if (reportUnavailableShortcut(*event) == true)
    {
        event->accept();
        return;
    }
    if (mStructure->MoveAcrossFold(event) == true)
    {
        event->accept();
        return;
    }
    const bool hasPopup = mCompletionList->isVisible() == true || mSignature->isVisible() == true;
    if (event->key() == Qt::Key_Escape)
    {
        Q_EMIT AssistanceDismissed();
    }
    if (event->key() == Qt::Key_Escape && hasPopup == true)
    {
        HideAssistance();
        event->accept();
        return;
    }
    // Snippet tab stops (CE10) take Tab, Shift+Tab and Escape before the cursor
    // set does, since their mirrors are secondary cursors.
    if (hasPopup == false && mSnippet->IsActive() == true)
    {
        if (event->key() == Qt::Key_Tab && event->modifiers() == Qt::NoModifier)
        {
            static_cast<void>(mSnippet->Next());
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Backtab)
        {
            static_cast<void>(mSnippet->Previous());
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Escape)
        {
            mSnippet->End();
            static_cast<void>(mMultiCursor.Collapse());
            mSelectionUpdate.start(0);
            event->accept();
            return;
        }
    }
    // Multiple cursors (CE06). The add-cursor commands are QActions bound above,
    // so they reach this view before keyPressEvent; here only the set's own
    // behavior is handled. Escape collapses to the primary, and every edit,
    // deletion, Return, Tab, paste and movement is distributed across the whole
    // set while a secondary cursor exists.
    if (event->key() == Qt::Key_Escape && mMultiCursor.HasSecondaryCursors() == true)
    {
        static_cast<void>(mMultiCursor.Collapse());
        event->accept();
        return;
    }
    if (hasPopup == false && mMultiCursor.HasSecondaryCursors() == true && mMultiCursor.HandleKeyPress(event) == true)
    {
        event->accept();
        return;
    }
    if (isReadOnly() == false && event->key() == Qt::Key_Space && event->modifiers() == ASSISTANCE_MODIFIER &&
        (usesReferences() == true ||
         (mHasReferenceAssistance == true && isReferenceAt(textCursor().position(), true) == true)))
    {
        Q_EMIT ReferenceCompletionRequested();
        event->accept();
        return;
    }
    if (HasCodeLanguageService(mLanguage) == true && isReadOnly() == false && event->key() == Qt::Key_Space &&
        (event->modifiers() == ASSISTANCE_MODIFIER || event->modifiers() == (ASSISTANCE_MODIFIER | Qt::ShiftModifier)))
    {
        Q_EMIT AssistanceRequested(event->modifiers().testFlag(Qt::ShiftModifier));
        event->accept();
        return;
    }
    if (mSignature->isVisible() == true && event->modifiers() == Qt::AltModifier &&
        (event->key() == Qt::Key_PageUp || event->key() == Qt::Key_PageDown))
    {
        Q_EMIT SignatureOverloadRequested(event->key() == Qt::Key_PageUp ? -1 : 1);
        event->accept();
        return;
    }
    if (mCompletionList->isVisible() == true)
    {
        if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter || event->key() == Qt::Key_Tab)
        {
            if (mIsReferenceCompletion == true)
            {
                Q_EMIT ReferenceCompletionChosen(mCompletionList->currentRow());
            }
            else
            {
                Q_EMIT CompletionChosen(mCompletionList->currentRow());
            }
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Up || event->key() == Qt::Key_Down)
        {
            const int32 direction = event->key() == Qt::Key_Up ? -1 : 1;
            mCompletionList->setCurrentRow((mCompletionList->currentRow() + direction + mCompletionList->count()) %
                                           mCompletionList->count());
            event->accept();
            return;
        }
        mCompletionList->hide();
    }

    if (event->matches(QKeySequence::Undo) == true)
    {
        Undo();
        return;
    }
    if (event->matches(QKeySequence::Redo) == true)
    {
        Redo();
        return;
    }
    // Surrounding pairs (CE17): typing an opening bracket or quote with a
    // selection wraps the selection in the pair from the language registry and
    // keeps it selected, instead of replacing it. Driven by the registry, so a
    // new language opts in through its record rather than a code change here.
    if (isReadOnly() == false && mShouldPairBrackets == true && languageHasStructuralEditing() == true &&
        (event->modifiers() == Qt::NoModifier || event->modifiers() == Qt::ShiftModifier) &&
        textCursor().hasSelection() == true && event->text().size() == 1)
    {
        const QChar close = surroundingCloseFor(event->text().at(0));
        if (close.isNull() == false)
        {
            QTextCursor cursor = textCursor();
            const int32 start = cursor.selectionStart();
            const int32 end = cursor.selectionEnd();
            const CodeEditScope operation(*this);
            cursor.beginEditBlock();
            const QString wrapped = event->text() + cursor.selectedText() + close;
            cursor.insertText(wrapped);
            cursor.endEditBlock();
            // Reselect the original text, now between the inserted pair.
            cursor.setPosition(start + 1);
            cursor.setPosition(end + 1, QTextCursor::KeepAnchor);
            RevealTextCursor(cursor);
            return;
        }
    }
    if (isReadOnly() == false && mShouldPairBrackets == true && languageHasStructuralEditing() == true &&
        (event->modifiers() == Qt::NoModifier || event->modifiers() == Qt::ShiftModifier) &&
        textCursor().hasSelection() == false &&
        ((event->text().size() == 1 && autoClosingCloseFor(event->text().at(0)).isNull() == false) ||
         (event->text().size() == 1 && isCloseOfAutoClosingPair(event->text().at(0)) == true) ||
         event->key() == Qt::Key_Backspace))
    {
        QTextCursor cursor = textCursor();
        const int32 position = cursor.positionInBlock();
        // Refresh only this block so a just-typed comment/string is respected before Qt's queued pass.
        mHighlighter->ApplyBlock(cursor.block());
        const CodeBlockData* dataOrNull = static_cast<CodeBlockData*>(cursor.block().userData());
        bool canPair = dataOrNull != nullptr;
        if (dataOrNull != nullptr)
        {
            for (const CodeExcludedRange& range : dataOrNull->ExcludedRanges)
            {
                if (position > range.Start &&
                    (position < range.End || (position == range.End && range.IsOpenEnded == true)))
                {
                    canPair = false;
                }
            }
        }
        const QString typed = event->text();
        const QChar typedChar = typed.size() == 1 ? typed.at(0) : QChar();
        const QChar openClose = typedChar.isNull() == true ? QChar() : autoClosingCloseFor(typedChar);
        const QChar next = document()->characterAt(cursor.position());
        // A quote's close equals its open, and the caret before a closing quote is
        // inside the string it ends, which the excluded ranges reject. Let such a
        // symmetric close step over regardless; brackets still need canPair.
        const bool isSymmetricClose = typedChar.isNull() == false && openClose == typedChar;
        if ((canPair == true || isSymmetricClose == true) && typedChar.isNull() == false)
        {
            // Step over a just-closed pair: typing the close character when it is
            // already next moves past it rather than inserting a duplicate. This
            // also handles a quote whose open equals its close when one is next.
            if (isCloseOfAutoClosingPair(typedChar) == true && next == typedChar)
            {
                cursor.movePosition(QTextCursor::NextCharacter);
                RevealTextCursor(cursor);
                Q_EMIT EditBoundary();
                return;
            }
            // Auto-close: typing an opening bracket or quote inserts its close and
            // leaves the caret between them, when the next character would not run
            // the pair into following text.
            if (canPair == true && openClose.isNull() == false &&
                (next.isSpace() == true || next.isNull() == true || isCloseOfAutoClosingPair(next) == true))
            {
                const CodeEditScope operation(*this);
                cursor.beginEditBlock();
                cursor.insertText(typed + openClose);
                cursor.movePosition(QTextCursor::PreviousCharacter);
                cursor.endEditBlock();
                RevealTextCursor(cursor);
                return;
            }
        }
        // Backspace between a freshly typed pair deletes both characters.
        const QChar previous = document()->characterAt(cursor.position() - 1);
        if (canPair == true && event->key() == Qt::Key_Backspace && previous.isNull() == false &&
            autoClosingCloseFor(previous) == next && next.isNull() == false)
        {
            const CodeEditScope operation(*this);
            cursor.beginEditBlock();
            cursor.deletePreviousChar();
            cursor.deleteChar();
            cursor.endEditBlock();
            RevealTextCursor(cursor);
            return;
        }
    }
    CodeEditKind kind = CodeEditKind::Command;
    if (event->modifiers() == Qt::NoModifier || event->modifiers() == Qt::ShiftModifier)
    {
        if (event->key() == Qt::Key_Backspace)
        {
            kind = CodeEditKind::Backspace;
        }
        else if (event->key() == Qt::Key_Delete)
        {
            kind = CodeEditKind::Delete;
        }
        else if (event->text().isEmpty() == false && event->text().at(0).isPrint() == true)
        {
            kind = CodeEditKind::Typing;
        }
    }
    const CodeEditScope operation(*this, kind);
    if (isReadOnly() == false && event->modifiers() == Qt::NoModifier && event->key() == Qt::Key_Tab)
    {
        IndentSelection();
        return;
    }
    if (isReadOnly() == false && event->key() == Qt::Key_Backtab &&
        (event->modifiers() == Qt::ShiftModifier || event->modifiers() == Qt::NoModifier))
    {
        IndentSelection(true);
        return;
    }
    // Qt's soft break inserts U+2028 inside a text block. Source editing needs a regular newline.
    if (isReadOnly() == false &&
        (event->matches(QKeySequence::InsertLineSeparator) == true ||
         (event->modifiers() == Qt::NoModifier && (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter))))
    {
        QTextCursor cursor = textCursor();
        cursor.beginEditBlock();
        cursor.removeSelectedText();
        const QString prefix = cursor.block().text().left(cursor.positionInBlock());
        const QString baseIndentation = prefix.left(GetIndentLength(prefix));
        QString indentation = baseIndentation;
        bool shouldExpandPair = false;
        // Smart indentation (CE17): a line ending in an opening bracket from the
        // language registry indents the next line, and when the matching close is
        // right after the caret the close drops onto its own dedented line.
        const QString trimmedPrefix = prefix.trimmed();
        const QChar trailingOpen = trimmedPrefix.isEmpty() == false ? trimmedPrefix.back() : QChar();
        if (languageHasStructuralEditing() == true && trailingOpen.isNull() == false &&
            isOpenBracket(trailingOpen) == true)
        {
            indentation += QString(INDENT_WIDTH, QLatin1Char(' '));
            if (mShouldPairBrackets == true &&
                document()->characterAt(cursor.position()) == bracketCloseFor(trailingOpen))
            {
                mHighlighter->ApplyBlock(cursor.block());
                const CodeBlockData* dataOrNull = static_cast<CodeBlockData*>(cursor.block().userData());
                if (dataOrNull != nullptr)
                {
                    const isize opening = prefix.lastIndexOf(trailingOpen);
                    for (const CodeBracket& bracket : dataOrNull->Brackets)
                    {
                        shouldExpandPair = shouldExpandPair == true || bracket.Position == opening;
                    }
                }
            }
        }
        if ((mLanguage == CodeLanguage::Lusl || mLanguage == CodeLanguage::Slang) && mIsComposing == false)
        {
            mHighlighter->ApplyBlock(cursor.block());
            const CodeBlockData* dataOrNull = static_cast<CodeBlockData*>(cursor.block().userData());
            if (trimmedPrefix.startsWith(QStringLiteral("///")) == true ||
                trimmedPrefix.startsWith(QStringLiteral("//!")) == true)
            {
                constexpr int32 DOCUMENTATION_PREFIX_LENGTH = 3;
                indentation = baseIndentation + trimmedPrefix.left(DOCUMENTATION_PREFIX_LENGTH) + QLatin1Char(' ');
            }
            else if (dataOrNull != nullptr)
            {
                for (const CodeExcludedRange& range : dataOrNull->ExcludedRanges)
                {
                    if (range.Start < prefix.size() &&
                        (range.End > prefix.size() || (range.End == prefix.size() && range.IsOpenEnded == true)))
                    {
                        indentation = baseIndentation;
                        shouldExpandPair = false;
                    }
                }
                // Align a hanging call with its first argument. Subsequent lines inherit this prefix.
                int32 depth = 0;
                for (isize index = dataOrNull->Brackets.size(); index > 0; --index)
                {
                    const CodeBracket& bracket = dataOrNull->Brackets.at(index - 1);
                    if (bracket.Position >= prefix.size())
                    {
                        continue;
                    }
                    if (bracket.Character == QLatin1Char(')'))
                    {
                        ++depth;
                    }
                    else if (bracket.Character == QLatin1Char('('))
                    {
                        if (depth == 0)
                        {
                            if (bracket.Position + 1 < prefix.size() &&
                                trimmedPrefix.endsWith(QLatin1Char(',')) == true)
                            {
                                indentation = baseIndentation +
                                              QString(bracket.Position + 1 - baseIndentation.size(), QLatin1Char(' '));
                            }
                            break;
                        }
                        --depth;
                    }
                }
            }
        }
        cursor.insertText(QLatin1Char('\n') + indentation);
        if (shouldExpandPair == true)
        {
            const int32 contentPosition = cursor.position();
            cursor.insertText(QLatin1Char('\n') + baseIndentation);
            cursor.setPosition(contentPosition);
        }
        cursor.endEditBlock();
        RevealTextCursor(cursor);
        return;
    }
    QPlainTextEdit::keyPressEvent(event);
}
void CodeEditor::HideAssistance()
{
    mCompletionList->hide();
    mSignature->hide();
    mCompletionDocumentation->hide();
}

void CodeEditor::UpdateCompletion(int32 row, const QString& label, const QString& documentation)
{
    QListWidgetItem* itemOrNull = mCompletionList->item(row);
    if (itemOrNull == nullptr)
    {
        return;
    }
    itemOrNull->setText(label);
    itemOrNull->setData(Qt::UserRole, documentation);
    itemOrNull->setToolTip(documentation.isEmpty() == true
                               ? QString()
                               : QStringLiteral("<pre>%1</pre>").arg(documentation.toHtmlEscaped()));
    if (row == mCompletionList->currentRow())
    {
        showCompletionDocumentation();
    }
}

QString CodeEditor::GetCompletionDocumentation() const
{
    return mCompletionDocumentation->isVisible() == true ? mCompletionDocumentation->text() : QString();
}

void CodeEditor::showCompletionDocumentation()
{
    const QListWidgetItem* itemOrNull = mCompletionList->currentItem();
    const QString text = itemOrNull == nullptr ? QString() : itemOrNull->data(Qt::UserRole).toString();
    if (text.isEmpty() == true || mCompletionList->isVisible() == false)
    {
        mCompletionDocumentation->hide();
        return;
    }
    mCompletionDocumentation->setText(text);
    mCompletionDocumentation->adjustSize();
    // Beside the list, on the side with room.
    const QRect list = mCompletionList->geometry();
    const QRect available = screen()->availableGeometry();
    int32 left = list.right() + 1;
    if (left + mCompletionDocumentation->width() > available.right())
    {
        left = qMax(available.left(), list.left() - mCompletionDocumentation->width());
    }
    mCompletionDocumentation->move(left, qMin(list.top(), available.bottom() - mCompletionDocumentation->height()));
    mCompletionDocumentation->show();
}

void CodeEditor::SetReferenceAssistance(bool isEnabled)
{
    mHasReferenceAssistance = isEnabled;
    if (isEnabled == false)
    {
        mReferenceRanges.clear();
        mReferenceRevision = -1;
    }
    updateAssistanceActions();
}

void CodeEditor::SetReferenceRanges(const QList<CodeReferenceRange>& ranges)
{
    mReferenceRanges = ranges;
    mReferenceRevision = document()->revision();
}

void CodeEditor::ShowReferenceCompletions(const QStringList& labels, const QStringList& details)
{
    ShowCompletions(labels, details);
    mIsReferenceCompletion = true;
}

bool CodeEditor::usesReferences() const
{
    return mHasReferenceAssistance == true && HasCodeLanguageService(mLanguage) == false;
}

bool CodeEditor::isReferenceAt(int32 position, bool shouldAllowEmpty)
{
    if (mHasReferenceAssistance == false)
    {
        return false;
    }
    bool isReference = false;
    Q_EMIT ReferencePositionQueried(position, isReference);
    if (isReference == false)
    {
        return false;
    }
    if (shouldAllowEmpty == true)
    {
        return true;
    }
    return getReferenceRangeAt(position).hasSelection() == true;
}

QTextCursor CodeEditor::getReferenceRangeAt(int32 position) const
{
    if (mReferenceRevision != document()->revision())
    {
        return {};
    }
    for (const CodeReferenceRange& range : mReferenceRanges)
    {
        if (range.Start <= position && position <= range.End && range.Start < range.End)
        {
            QTextCursor cursor(document());
            cursor.setPosition(range.Start);
            cursor.setPosition(range.End, QTextCursor::KeepAnchor);
            return cursor;
        }
    }
    return {};
}

void CodeEditor::requestHover(int32 position)
{
    if (usesReferences() == true || (mHasReferenceAssistance == true && isReferenceAt(position, false) == true))
    {
        Q_EMIT ReferenceHoverRequested(position);
        return;
    }
    Q_EMIT HoverRequested(position);
}

void CodeEditor::ShowCompletions(const QStringList& labels, const QStringList& details)
{
    HideAssistance();
    mIsReferenceCompletion = false;
    mCompletionList->clear();
    for (int32 index = 0; index < labels.size(); ++index)
    {
        QListWidgetItem* item = new QListWidgetItem(labels.at(index), mCompletionList);
        item->setData(Qt::UserRole, details.value(index));
        item->setToolTip(QStringLiteral("<pre>%1</pre>").arg(details.value(index).toHtmlEscaped()));
    }
    if (labels.isEmpty() == true || hasFocus() == false)
    {
        return;
    }
    mCompletionList->setCurrentRow(0);
    mCompletionList->resize(COMPLETION_WIDTH,
                            qMin(COMPLETION_VISIBLE_ROWS, static_cast<int32>(labels.size())) *
                                    mCompletionList->sizeHintForRow(0) +
                                INDENT_WIDTH);
    const QPoint location = viewport()->mapToGlobal(cursorRect().bottomLeft());
    const QRect available = screen()->availableGeometry();
    mCompletionList->move(qBound(available.left(), location.x(), available.right() - mCompletionList->width()),
                          qMin(location.y(), available.bottom() - mCompletionList->height()));
    mCompletionList->show();
    showCompletionDocumentation();
}

void CodeEditor::ShowSignature(const QString& html)
{
    mSignature->hide();
    if (html.isEmpty() == true || hasFocus() == false)
    {
        return;
    }
    mSignature->setText(html);
    mSignature->adjustSize();
    const QPoint location = viewport()->mapToGlobal(cursorRect().bottomLeft());
    const QRect available = screen()->availableGeometry();
    mSignature->move(qBound(available.left(), location.x(), available.right() - mSignature->width()),
                     qMin(location.y(), available.bottom() - mSignature->height()));
    mSignature->show();
}

} // namespace ludus::editor
