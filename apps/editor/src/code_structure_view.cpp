#include "internal/code_structure_view.h"

#include "internal/breadcrumb_text.h"
#include "internal/code_edit_set.h"
#include "internal/code_keymap.h"
#include "internal/code_navigation.h"
#include "internal/code_text.h"
#include "internal/code_whitespace_map.h"
#include "internal/empty_search_notice.h"

#include <ludus/foundation/base/core.h>

#include <QAccessible>
#include <QAction>
#include <QCryptographicHash>
#include <QDialog>
#include <QHBoxLayout>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QSet>
#include <QSignalBlocker>
#include <QTextBlock>
#include <QTextDocument>
#include <QToolButton>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
using namespace foundation;
constexpr int32 MAXIMUM_OUTLINE_ROWS = 4096;
constexpr int32 MAXIMUM_STORED_FOLDS = 12000;
/// Between two scopes in the breadcrumb above the code.
constexpr QStringView SCOPE_SEPARATOR = u"  ›  ";

QString HashFoldHeader(const QTextBlock& block)
{
    return QString::fromLatin1(QCryptographicHash::hash(block.text().toUtf8(), QCryptographicHash::Sha256).toHex());
}
/// The first character of `line` that is not a space, or 0 on a blank line.
[[nodiscard]] int32 FindFirstToken(const QString& line)
{
    for (int32 index = 0; index < line.size(); ++index)
    {
        if (line.at(index).isSpace() == false)
        {
            return index;
        }
    }
    return 0;
}

/// The last opening bracket of a fold's first line, or its last character that is not a space.
[[nodiscard]] int32 FindFoldOpening(const QString& line)
{
    int32 last = 0;
    for (int32 index = static_cast<int32>(line.size()) - 1; index >= 0; --index)
    {
        const QChar character = line.at(index);
        if (character == QLatin1Char('{') || character == QLatin1Char('(') || character == QLatin1Char('['))
        {
            return index;
        }
        if (last == 0 && character.isSpace() == false)
        {
            last = index;
        }
    }
    return last;
}
} // namespace

CodeStructureView::CodeStructureView(CodeEditor* editor, const CodeSyntaxService& syntax)
    : QObject(editor), mEditor(editor), mSyntax(syntax), mHeader(new QWidget(editor)),
      mOutline(new QToolButton(mHeader)), mBreadcrumbs(new QToolButton(mHeader)), mSticky(new QToolButton(mHeader)),
      mFoldStatus(new QLabel(tr("Folding partial"), mHeader))
{
    QVBoxLayout* layout = new QVBoxLayout(mHeader);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    QHBoxLayout* navigation = new QHBoxLayout;
    navigation->setSpacing(0);
    navigation->addWidget(mOutline);
    navigation->addWidget(mBreadcrumbs, 1);
    navigation->addWidget(mFoldStatus);
    navigation->addStretch();
    mFoldStatus->setToolTip(tr("This document exceeds the number of ranges the editor can fold."));
    mFoldStatus->hide();
    layout->addLayout(navigation);
    layout->addWidget(mSticky, 0, Qt::AlignLeft);
    mOutline->setText(tr("Outline"));
    mOutline->setObjectName(QStringLiteral("codeSyntaxOutline"));
    mOutline->setToolTip(tr("Go to a symbol in this file"));
    // The outline is a compact button at the start of the breadcrumb row. Without scopes to show it must not
    // stretch into a full-width centred bar above the code.
    mOutline->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    // It opens a list of symbols, so it carries a disclosure arrow rather than reading as a heading.
    mOutline->setArrowType(Qt::DownArrow);
    mOutline->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    mBreadcrumbs->setObjectName(QStringLiteral("codeSyntaxBreadcrumbs"));
    mSticky->setObjectName(QStringLiteral("codeSyntaxSticky"));
    mBreadcrumbs->setAccessibleName(tr("Current syntax scopes"));
    mSticky->setAccessibleName(tr("Pinned syntax scope"));
    mHeader->hide();
    connect(mOutline, &QToolButton::clicked, this, &CodeStructureView::showOutline);
    connect(mBreadcrumbs, &QToolButton::clicked, this, &CodeStructureView::showBreadcrumbs);
    connect(mSticky, &QToolButton::clicked, this, [this]() { goToPosition(mStickyPosition); });

    connect(&syntax, &CodeSyntaxService::ResultChanged, this, &CodeStructureView::acceptResult);
    connect(editor, &CodeEditor::cursorPositionChanged, this, [this]() {
        if (mIsApplyingVisibility == false)
        {
            const QTextCursor cursor = mEditor->textCursor();
            if (cursor.block().isVisible() == false)
            {
                Reveal(cursor);
            }
            UpdateHeader();
        }
    });
    mRepair.setSingleShot(true);
    connect(&mRepair, &QTimer::timeout, this, &CodeStructureView::refreshVisibility);
    mDocumentRevision = editor->document()->revision();
    connect(editor->document(), &QTextDocument::contentsChange, this, [this](int32 position, int32 removed, int32) {
        const int32 revision = mEditor->document()->revision();
        if (mDocumentRevision != revision)
        {
            mDocumentRevision = revision;
            mSelectionHistory.clear();
            mLastExpandedSelection = {};
            if (mCollapsed.isEmpty() == false)
            {
                mCollapsed.removeIf([position, removed](const CollapsedFold& fold) {
                    return position <= fold.OpeningPosition &&
                           removed >= fold.OpeningPosition - position + fold.OpeningLength;
                });
                for (CollapsedFold& fold : mCollapsed)
                {
                    const QTextBlock opening = fold.First.block();
                    fold.OpeningPosition = opening.position();
                    fold.OpeningLength = opening.length();
                }
                mRepair.start(0);
            }
        }
    });

    const auto addAction = [this](const QString& label, QKeySequence shortcut, void (CodeStructureView::*operation)()) {
        QAction* action = new QAction(label, mEditor);
        action->setShortcut(shortcut);
        action->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        connect(action, &QAction::triggered, this, operation);
        mEditor->addAction(action);
    };
    addAction(tr("Outline"), QKeySequence(), &CodeStructureView::showOutline);
    addAction(tr("Expand Selection"),
              QKeySequence(Qt::ALT | Qt::SHIFT | Qt::Key_Right),
              &CodeStructureView::expandSelection);
    addAction(tr("Shrink Selection"),
              QKeySequence(Qt::ALT | Qt::SHIFT | Qt::Key_Left),
              &CodeStructureView::shrinkSelection);
    const CodeKeymap keymap;
    for (const CodeFoldCommandDescriptor& fold : CODE_FOLD_COMMANDS)
    {
        QAction* action = CreateEditorCommand(fold.Command, mEditor);
        action->setShortcut(QKeySequence(keymap.ResolveShortcut(action->objectName())));
        action->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        connect(action, &QAction::triggered, this, [this, operation = fold.Operation, level = fold.Level]() {
            runFoldCommand(operation, level);
        });
        mEditor->addAction(action);
    }
}

void CodeStructureView::acceptResult()
{
    const CodeSyntaxResult* resultOrNull = mSyntax.GetCurrentResultOrNull();
    if (resultOrNull == nullptr)
    {
        UpdateHeader();
        return;
    }
    mAvailable.clear();
    mHasNamedRegions = false;
    for (const CodeSyntaxFold& fold : resultOrNull->Folds)
    {
        mHasNamedRegions =
            mHasNamedRegions == true || (fold.Kind == CodeFoldKind::Region && fold.Label.isEmpty() == false);
        const QMap<int32, CodeSyntaxFold>::const_iterator found = mAvailable.constFind(fold.FirstLine);
        if (found == mAvailable.cend() || fold.LastLine > found->LastLine ||
            (fold.LastLine == found->LastLine && fold.Kind == CodeFoldKind::Region))
        {
            mAvailable.insert(fold.FirstLine, fold);
        }
    }
    addServerFolds();
    mCollapsed.removeIf([this](const CollapsedFold& fold) {
        const int32 line = fold.First.blockNumber();
        if (fold.Kind == CodeFoldKind::Manual)
        {
            return line >= fold.Last.blockNumber();
        }
        const QMap<int32, CodeSyntaxFold>::const_iterator found = mAvailable.constFind(line);
        return found == mAvailable.cend() || fold.Kind != found->Kind;
    });
    for (CollapsedFold& fold : mCollapsed)
    {
        if (fold.Kind != CodeFoldKind::Manual)
        {
            const CodeSyntaxFold& available = *mAvailable.constFind(fold.First.blockNumber());
            fold.Last = QTextCursor(mEditor->document()->findBlockByNumber(available.LastLine));
            fold.Label = available.Label;
        }
    }
    for (const QJsonValue& entry : mRestore)
    {
        const QJsonObject stored = entry.toObject();
        const int32 line = stored.value(QStringLiteral("line")).toInt(-1);
        const QTextBlock block = mEditor->document()->findBlockByNumber(line);
        const QMap<int32, CodeSyntaxFold>::const_iterator found = mAvailable.constFind(line);
        const int32 kind = stored.value(QStringLiteral("kind")).toInt(-1);
        if (block.isValid() == false || HashFoldHeader(block) != stored.value(QStringLiteral("header")).toString())
        {
            continue;
        }
        if (found != mAvailable.cend() && kind == static_cast<int32>(found->Kind))
        {
            addCollapsed(*found);
        }
        else if (kind == static_cast<int32>(CodeFoldKind::Manual))
        {
            const int32 last = stored.value(QStringLiteral("last")).toInt(-1);
            addCollapsed({line, last, CodeFoldKind::Manual, {}});
        }
    }
    mRestore = {};
    if (mCollapsed.isEmpty() == false || mPreviousLastHiddenLine > 0)
    {
        refreshVisibility();
    }
    mOutline->setToolTip(resultOrNull->HasPartialFolds == true
                             ? tr("Outline. This document has more fold ranges than the editor can display.")
                             : tr("Show document outline"));
    UpdateHeader();
    mEditor->updateFoldPresentation();
}

void CodeStructureView::SetServerFolds(const QList<CodeSyntaxFold>& folds)
{
    QList<ServerFold> anchored;
    anchored.reserve(qMin(folds.size(), static_cast<qsizetype>(MAX_SERVER_FOLDS)));
    for (const CodeSyntaxFold& fold : folds)
    {
        if (anchored.size() == MAX_SERVER_FOLDS)
        {
            break;
        }
        const QTextBlock first = mEditor->document()->findBlockByNumber(fold.FirstLine);
        const QTextBlock last = mEditor->document()->findBlockByNumber(fold.LastLine);
        if (first.isValid() == true && last.isValid() == true && first.blockNumber() < last.blockNumber())
        {
            anchored.append({QTextCursor(first), QTextCursor(last), fold.Kind, fold.Label});
        }
    }
    mServerFolds = Move(anchored);
    if (mSyntax.GetCurrentResultOrNull() != nullptr)
    {
        acceptResult();
    }
}

QList<CodeSyntaxFold> CodeStructureView::GetServerFolds() const
{
    QList<CodeSyntaxFold> folds;
    for (const CodeSyntaxFold& fold : mAvailable)
    {
        if (fold.IsFromServer == true)
        {
            folds.append(fold);
        }
    }
    return folds;
}

void CodeStructureView::addServerFolds()
{
    // CE26: a server adds only kinds the grammar lacks, and never replaces a syntax
    // range, so folds do not move while a server starts, restarts or stops.
    const bool hasGrammar = HasCodeSyntaxGrammar(mEditor->GetLanguage());
    for (const ServerFold& server : mServerFolds)
    {
        const bool isGrammarKind = hasGrammar == true
                                       ? server.Kind == CodeFoldKind::Syntax || server.Kind == CodeFoldKind::Comment ||
                                             server.Kind == CodeFoldKind::Region
                                       : server.Kind == CodeFoldKind::Indentation;
        const int32 first = server.First.blockNumber();
        const int32 last = server.Last.blockNumber();
        if (isGrammarKind == false && last > first && mAvailable.contains(first) == false)
        {
            mAvailable.insert(first,
                              {
                                  .FirstLine = first,
                                  .LastLine = last,
                                  .Kind = server.Kind,
                                  .Label = server.Label,
                                  .IsFromServer = true,
                              });
        }
    }
}

void CodeStructureView::addCollapsed(const CodeSyntaxFold& fold)
{
    const QTextBlock first = mEditor->document()->findBlockByNumber(fold.FirstLine);
    const QTextBlock last = mEditor->document()->findBlockByNumber(fold.LastLine);
    if (first.isValid() == false || last.isValid() == false || first.blockNumber() >= last.blockNumber())
    {
        return;
    }
    QTextCursor opening(first);
    opening.setKeepPositionOnInsert(true);
    mCollapsed.append({opening, QTextCursor(last), first.position(), first.length(), fold.Kind, fold.Label});
}

void CodeStructureView::refreshVisibility()
{
    if (mIsApplyingVisibility == true)
    {
        return;
    }
    mIsApplyingVisibility = true;
    mHiddenThrough.clear();
    mPlaceholderLabels.clear();
    mCollapsed.removeIf([](const CollapsedFold& fold) {
        return fold.First.block().isValid() == false || fold.First.blockNumber() >= fold.Last.blockNumber();
    });
    int32 lastHiddenLine = 0;
    for (const CollapsedFold& fold : mCollapsed)
    {
        const int32 first = fold.First.blockNumber();
        const int32 last = fold.Last.blockNumber();
        if (first < last)
        {
            mHiddenThrough.insert(first, qMax(last, mHiddenThrough.value(first, first)));
            if (fold.Label.isEmpty() == false)
            {
                mPlaceholderLabels.insert(first, fold.Label);
            }
            lastHiddenLine = qMax(lastHiddenLine, last);
        }
    }
    int32 coveredThrough = -1;
    int32 firstChanged = -1;
    int32 lastChanged = 0;
    const int32 scanThrough = qMax(lastHiddenLine, mPreviousLastHiddenLine);
    const int32 firstHiddenLine = mHiddenThrough.isEmpty() == true ? scanThrough : mHiddenThrough.firstKey();
    const int32 scanFrom =
        mPreviousLastHiddenLine == 0 ? firstHiddenLine : qMin(firstHiddenLine, mPreviousFirstHiddenLine);
    mPreviousFirstHiddenLine = firstHiddenLine;
    mPreviousLastHiddenLine = lastHiddenLine;
    QMap<int32, int32>::const_iterator next = mHiddenThrough.cbegin();
    QTextDocument* document = mEditor->document();
    int32 line = scanFrom;
    for (QTextBlock block = document->findBlockByNumber(scanFrom); block.isValid() == true && line <= scanThrough;
         block = block.next(), ++line)
    {
        const bool isVisible = line > coveredThrough;
        if (block.isVisible() != isVisible)
        {
            block.setVisible(isVisible);
            block.setLineCount(isVisible == true ? 1 : 0);
            if (firstChanged < 0)
            {
                firstChanged = block.position();
            }
            lastChanged = block.position() + block.length();
        }
        if (next != mHiddenThrough.cend() && next.key() == line)
        {
            coveredThrough = qMax(coveredThrough, next.value());
            ++next;
        }
    }
    if (firstChanged >= 0)
    {
        {
            // Visibility needs a new layout. Suppress QTextDocument's synthetic
            // contentsChange so the highlighter does not reprocess hidden text.
            const QSignalBlocker blockDocumentSignals(document);
            document->markContentsDirty(firstChanged, lastChanged - firstChanged);
        }
        const QTextCursor cursor = mEditor->textCursor();
        if (cursor.block().isVisible() == false)
        {
            QTextBlock visible = cursor.block().previous();
            while (visible.isValid() == true && visible.isVisible() == false)
            {
                visible = visible.previous();
            }
            if (visible.isValid() == true)
            {
                mEditor->QPlainTextEdit::setTextCursor(QTextCursor(visible));
            }
        }
        mEditor->viewport()->update();
    }
    mIsApplyingVisibility = false;
    mEditor->updateFoldPresentation();
}

int32 CodeStructureView::findFoldAtLine(int32 line, bool shouldFindParent) const
{
    if (mSyntax.GetCurrentResultOrNull() == nullptr)
    {
        return -1;
    }
    QMap<int32, CodeSyntaxFold>::const_iterator candidate = mAvailable.upperBound(line);
    const int32 extent =
        shouldFindParent == true && mAvailable.contains(line) == true ? mAvailable.value(line).LastLine : line;
    while (candidate != mAvailable.cbegin())
    {
        --candidate;
        if (candidate->LastLine >= extent && (shouldFindParent == false || candidate.key() < line))
        {
            return candidate.key();
        }
    }
    return -1;
}

void CodeStructureView::runFoldCommand(CodeFoldCommand operation, int32 level)
{
    const int32 line = mEditor->textCursor().blockNumber();
    const int32 opening = HasFold(line) == true ? line : findFoldAtLine(line, false);
    switch (operation)
    {
        case CodeFoldCommand::Toggle:
            if (opening >= 0)
            {
                ToggleFold(opening);
            }
            return;
        case CodeFoldCommand::Fold:
        case CodeFoldCommand::FoldRecursively:
            if (opening >= 0 && mAvailable.contains(opening) == true)
            {
                const int32 last = operation == CodeFoldCommand::Fold ? opening : mAvailable.value(opening).LastLine;
                foldMatching(operation, level, opening, last);
            }
            return;
        case CodeFoldCommand::Unfold:
        case CodeFoldCommand::UnfoldRecursively:
            unfoldMatching(operation,
                           opening,
                           operation == CodeFoldCommand::Unfold
                               ? opening
                               : qMax(GetLastCollapsedLine(opening), mAvailable.value(opening).LastLine));
            return;
        case CodeFoldCommand::FoldAll:
            FoldAll();
            return;
        case CodeFoldCommand::UnfoldAll:
            UnfoldAll();
            return;
        case CodeFoldCommand::ToggleAll:
            if (mCollapsed.isEmpty() == true)
            {
                FoldAll();
            }
            else
            {
                UnfoldAll();
            }
            return;
        case CodeFoldCommand::FoldLevel:
        case CodeFoldCommand::FoldComments:
        case CodeFoldCommand::FoldRegions:
            foldMatching(operation, level, 0, mEditor->blockCount() - 1);
            return;
        case CodeFoldCommand::FoldSelection:
            foldSelection();
            return;
        case CodeFoldCommand::RemoveManual:
            unfoldMatching(operation, opening, opening);
            return;
        case CodeFoldCommand::GoToParent: {
            const int32 parent = findFoldAtLine(line, true);
            if (parent >= 0)
            {
                mEditor->GoToLine(parent + 1);
            }
            return;
        }
        case CodeFoldCommand::GoToNext:
        case CodeFoldCommand::GoToPrevious:
            break;
    }
    if (mSyntax.GetCurrentResultOrNull() != nullptr)
    {
        QMap<int32, CodeSyntaxFold>::const_iterator destination =
            operation == CodeFoldCommand::GoToNext ? mAvailable.upperBound(line) : mAvailable.lowerBound(line);
        if (operation == CodeFoldCommand::GoToPrevious)
        {
            if (destination == mAvailable.cbegin())
            {
                return;
            }
            --destination;
        }
        if (destination != mAvailable.cend())
        {
            mEditor->GoToLine(destination.key() + 1);
        }
    }
}

void CodeStructureView::foldMatching(CodeFoldCommand operation, int32 level, int32 first, int32 last)
{
    if (mSyntax.GetCurrentResultOrNull() == nullptr)
    {
        return;
    }
    QSet<int32> collapsed;
    collapsed.reserve(mCollapsed.size() + mAvailable.size());
    for (const CollapsedFold& fold : mCollapsed)
    {
        collapsed.insert(fold.First.blockNumber());
    }
    QList<int32> ancestors;
    int32 count = 0;
    for (const CodeSyntaxFold& fold : mAvailable)
    {
        while (ancestors.isEmpty() == false && fold.LastLine > ancestors.constLast())
        {
            ancestors.removeLast();
        }
        const bool isLevel = operation != CodeFoldCommand::FoldLevel || ancestors.size() + 1 == level;
        ancestors.append(fold.LastLine);
        const bool isKind = (operation != CodeFoldCommand::FoldComments || fold.Kind == CodeFoldKind::Comment) &&
                            (operation != CodeFoldCommand::FoldRegions || fold.Kind == CodeFoldKind::Region);
        if (fold.FirstLine >= first && fold.FirstLine <= last && isLevel == true && isKind == true &&
            collapsed.contains(fold.FirstLine) == false)
        {
            addCollapsed(fold);
            ++count;
        }
    }
    if (count > 0)
    {
        refreshVisibility();
        announce(tr("Collapsed %1 ranges.").arg(count));
    }
}

void CodeStructureView::unfoldMatching(CodeFoldCommand operation, int32 first, int32 last)
{
    const qsizetype count = mCollapsed.removeIf([operation, first, last](const CollapsedFold& fold) {
        const int32 line = fold.First.blockNumber();
        return line >= first && line <= last &&
               (operation != CodeFoldCommand::RemoveManual || fold.Kind == CodeFoldKind::Manual);
    });
    if (count > 0)
    {
        refreshVisibility();
        announce(tr("Expanded %1 ranges.").arg(count));
    }
}

void CodeStructureView::ToggleFold(int32 line)
{
    if (mCollapsed.removeIf([line](const CollapsedFold& fold) { return fold.First.blockNumber() == line; }) > 0)
    {
        announce(tr("Expanded line %1.").arg(line + 1));
    }
    else
    {
        const QMap<int32, CodeSyntaxFold>::const_iterator fold = mAvailable.constFind(line);
        if (mSyntax.GetCurrentResultOrNull() == nullptr || fold == mAvailable.cend())
        {
            return;
        }
        addCollapsed(*fold);
        announce(tr("Collapsed %1 lines at line %2.").arg(fold->LastLine - line).arg(line + 1));
    }
    refreshVisibility();
    mEditor->viewport()->update();
}

void CodeStructureView::FoldAll()
{
    if (mSyntax.GetCurrentResultOrNull() == nullptr)
    {
        return;
    }
    mCollapsed.removeIf([](const CollapsedFold& fold) { return fold.Kind != CodeFoldKind::Manual; });
    mCollapsed.reserve(mCollapsed.size() + mAvailable.size());
    for (const CodeSyntaxFold& fold : mAvailable)
    {
        addCollapsed(fold);
    }
    refreshVisibility();
    announce(tr("Collapsed %1 ranges.").arg(mCollapsed.size()));
}

void CodeStructureView::UnfoldAll()
{
    mCollapsed.clear();
    mRestore = {};
    refreshVisibility();
    announce(tr("Expanded all lines."));
}

void CodeStructureView::Reveal(const QTextCursor& cursor)
{
    if (mIsApplyingVisibility == true || mCollapsed.isEmpty() == true)
    {
        return;
    }
    const int32 anchorLine = mEditor->document()->findBlock(cursor.anchor()).blockNumber();
    const int32 positionLine = cursor.blockNumber();
    const qsizetype removed = mCollapsed.removeIf([anchorLine, positionLine](const CollapsedFold& fold) {
        const int32 first = fold.First.blockNumber();
        const int32 last = fold.Last.blockNumber();
        return (anchorLine > first && anchorLine <= last) || (positionLine > first && positionLine <= last);
    });
    if (removed > 0)
    {
        refreshVisibility();
    }
}

void CodeStructureView::RevealSecondaryCursors(const QList<CodeSecondaryCursor>& cursors)
{
    if (mIsApplyingVisibility == true || mCollapsed.isEmpty() == true || cursors.isEmpty() == true)
    {
        return;
    }
    // The cursor set may contain thousands of matches. Query ordered
    // destination lines once per collapsed range, then update layout once.
    QMap<int32, bool> destinations;
    for (const CodeSecondaryCursor& cursor : cursors)
    {
        destinations.insert(mEditor->document()->findBlock(cursor.Anchor).blockNumber(), true);
        destinations.insert(mEditor->document()->findBlock(cursor.Caret).blockNumber(), true);
    }
    const qsizetype removed = mCollapsed.removeIf([&destinations](const CollapsedFold& fold) {
        const QMap<int32, bool>::const_iterator inside = destinations.upperBound(fold.First.blockNumber());
        return inside != destinations.cend() && inside.key() <= fold.Last.blockNumber();
    });
    if (removed > 0)
    {
        refreshVisibility();
    }
}

bool CodeStructureView::HasFold(int32 line) const
{
    return (mSyntax.GetCurrentResultOrNull() != nullptr && mAvailable.contains(line) == true) ||
           mHiddenThrough.contains(line) == true;
}

int32 CodeStructureView::GetLastCollapsedLine(int32 line) const
{
    int32 last = mHiddenThrough.value(line, line);
    QMap<int32, int32>::const_iterator fold = mHiddenThrough.upperBound(line);
    while (fold != mHiddenThrough.cend() && fold.key() <= last)
    {
        last = qMax(last, fold.value());
        ++fold;
    }
    return last;
}

int32 CodeStructureView::GetHiddenLineCount(int32 line) const
{
    return GetLastCollapsedLine(line) - line;
}

QString CodeStructureView::DescribeFold(int32 line) const
{
    const int32 count = GetHiddenLineCount(line);
    if (count > 0)
    {
        return tr("Expand %1 hidden lines").arg(count);
    }
    return HasFold(line) == true ? tr("Collapse range") : QString();
}

QString CodeStructureView::GetPlaceholder(int32 line) const
{
    const QString label = mPlaceholderLabels.value(line);
    return label.isEmpty() == true ? QStringLiteral(" … ") : QStringLiteral(" … %1 ").arg(label);
}

void CodeStructureView::DuplicateFold(int32 sourceLine, int32 destinationLine)
{
    CodeSyntaxFold copy;
    for (const CollapsedFold& fold : mCollapsed)
    {
        if (fold.First.blockNumber() == sourceLine)
        {
            const int32 lineCount = fold.Last.blockNumber() - sourceLine;
            copy = {destinationLine, destinationLine + lineCount, fold.Kind, fold.Label};
            break;
        }
    }
    if (copy.LastLine > copy.FirstLine)
    {
        addCollapsed(copy);
        refreshVisibility();
    }
}

void CodeStructureView::foldSelection()
{
    const QTextCursor cursor = mEditor->textCursor();
    const int32 first = mEditor->document()->findBlock(cursor.selectionStart()).blockNumber();
    const QTextBlock end = mEditor->document()->findBlock(cursor.selectionEnd());
    const int32 last = end.blockNumber() - (cursor.selectionEnd() == end.position() ? 1 : 0);
    addCollapsed({first, last, CodeFoldKind::Manual, {}});
    refreshVisibility();
}

bool CodeStructureView::MoveAcrossFold(QKeyEvent* event)
{
    if (mHiddenThrough.isEmpty() == true || event->modifiers() != Qt::NoModifier ||
        mEditor->textCursor().hasSelection() == true)
    {
        return false;
    }
    QTextCursor cursor = mEditor->textCursor();
    const QTextBlock block = cursor.block();
    const int32 key = event->key();
    if ((key == Qt::Key_Right && cursor.atBlockEnd() == true) || key == Qt::Key_Down)
    {
        const int32 last = GetLastCollapsedLine(block.blockNumber());
        if (last > block.blockNumber())
        {
            const QTextBlock destination = mEditor->document()->findBlockByNumber(last + 1);
            if (destination.isValid() == true)
            {
                mEditor->RevealTextCursor(QTextCursor(destination));
            }
            return true;
        }
    }
    if ((key == Qt::Key_Left && cursor.atBlockStart() == true) || key == Qt::Key_Up)
    {
        QTextBlock previous = block.previous();
        if (previous.isValid() == true && previous.isVisible() == false)
        {
            while (previous.isValid() == true && previous.isVisible() == false)
            {
                previous = previous.previous();
            }
            if (previous.isValid() == true)
            {
                cursor = QTextCursor(previous);
                if (key == Qt::Key_Left)
                {
                    cursor.movePosition(QTextCursor::EndOfBlock);
                }
                mEditor->RevealTextCursor(cursor);
            }
            return true;
        }
    }
    return false;
}

QList<int32> CodeStructureView::findScopes(int32 position) const
{
    QList<int32> scopes;
    const CodeSyntaxResult* resultOrNull = mSyntax.GetCurrentResultOrNull();
    if (resultOrNull != nullptr)
    {
        int32 index = resultOrNull->FindContainingNode({position, position});
        while (index >= 0)
        {
            const CodeSyntaxNode& node = resultOrNull->Nodes.at(index);
            if (node.LabelIndex >= 0)
            {
                scopes.prepend(index);
            }
            index = node.Parent;
        }
    }
    return scopes;
}

void CodeStructureView::UpdateHeader()
{
    const int32 previousHeight = GetHeaderHeight();
    const CodeSyntaxResult* resultOrNull = mSyntax.GetCurrentResultOrNull();
    mHeader->setEnabled(resultOrNull != nullptr);
    if (resultOrNull == nullptr)
    {
        return;
    }
    const bool hasOutline = resultOrNull->Outline.isEmpty() == false || mHasNamedRegions == true;
    mOutline->setVisible(hasOutline);
    mFoldStatus->setVisible(resultOrNull->HasPartialFolds);
    if (hasOutline == true)
    {
        QStringList labels;
        const QList<int32> caretScopes = findScopes(mEditor->textCursor().position());
        for (int32 index : caretScopes)
        {
            labels.append(resultOrNull->GetLabel(resultOrNull->Nodes.at(index)));
        }
        const QString breadcrumb = labels.join(SCOPE_SEPARATOR);
        if (mBreadcrumbs->toolTip() != breadcrumb)
        {
            mBreadcrumbs->setToolTip(breadcrumb);
        }
        fitBreadcrumbs();
        mBreadcrumbs->setVisible(labels.isEmpty() == false);
        mStickyPosition = -1;
        const QTextBlock first = mEditor->firstVisibleBlock();
        const QList<int32> scopes = findScopes(first.position());
        for (int32 index : scopes)
        {
            const CodeSyntaxNode& node = resultOrNull->Nodes.at(index);
            if (node.Range.Start < first.position())
            {
                mStickyPosition = node.Range.Start;
                mSticky->setText(resultOrNull->GetLabel(node));
                mSticky->setToolTip(tr("Go to %1").arg(resultOrNull->GetLabel(node)));
            }
        }
        // Show a scope only once. A single scope keeps the pinned button's direct jump; a path of
        // several scopes keeps the breadcrumb menu, which also jumps to every scope it lists.
        const bool isDuplicate = mStickyPosition >= 0 && caretScopes.isEmpty() == false &&
                                 resultOrNull->Nodes.at(caretScopes.last()).Range.Start == mStickyPosition;
        const bool isInlineSticky = isDuplicate == true && caretScopes.size() == 1;
        QLayout* outer = mHeader->layout();
        QBoxLayout* navigation = static_cast<QBoxLayout*>(outer->itemAt(0)->layout());
        const bool wasInlineSticky = navigation->indexOf(mSticky) >= 0;
        if (isInlineSticky != wasInlineSticky)
        {
            // A pinned scope that is also the caret's scope takes the breadcrumb's place beside Outline.
            if (isInlineSticky == true)
            {
                outer->removeWidget(mSticky);
                navigation->insertWidget(navigation->indexOf(mFoldStatus), mSticky, 1, Qt::AlignLeft);
            }
            else
            {
                navigation->removeWidget(mSticky);
                static_cast<QBoxLayout*>(outer)->addWidget(mSticky, 0, Qt::AlignLeft);
            }
        }
        if (isInlineSticky == true)
        {
            mBreadcrumbs->hide();
            mSticky->show();
        }
        else
        {
            mSticky->setVisible(mStickyPosition >= 0 && isDuplicate == false);
        }
    }
    else
    {
        mBreadcrumbs->hide();
        mSticky->hide();
    }
    mHeader->setVisible(hasOutline == true || resultOrNull->HasPartialFolds == true);
    if (previousHeight != GetHeaderHeight())
    {
        mEditor->updateGutterWidth();
    }
}

int32 CodeStructureView::GetHeaderHeight() const
{
    return mHeader->isHidden() == true ? 0 : mHeader->sizeHint().height();
}

void CodeStructureView::LayoutHeader(const QRect& rectangle, int32 gutterWidth)
{
    mHeader->setGeometry(rectangle.left() + gutterWidth,
                         rectangle.top(),
                         qMax(0, rectangle.width() - gutterWidth),
                         GetHeaderHeight());
    fitBreadcrumbs();
}

void CodeStructureView::fitBreadcrumbs()
{
    const QString path = mBreadcrumbs->toolTip();
    if (path.isEmpty() == true)
    {
        return;
    }
    if (mBreadcrumbs->text().isEmpty() == true)
    {
        mBreadcrumbs->setText(path);
    }
    const QFontMetrics metrics = mBreadcrumbs->fontMetrics();
    const int32 padding = mBreadcrumbs->sizeHint().width() - metrics.horizontalAdvance(mBreadcrumbs->text());
    const int32 outlineWidth = mOutline->isHidden() == true ? 0 : mOutline->sizeHint().width();
    const int32 statusWidth = mFoldStatus->isHidden() == true ? 0 : mFoldStatus->sizeHint().width();
    const int32 available = qMax(0, mHeader->width() - outlineWidth - statusWidth - padding);
    // The outer scopes give way first, so the scope that holds the caret stays readable. Thanks to Ceara Crawshaw and
    // Benoît Meunier, "Breadcrumbs UX Navigation – The Ultimate Design Guide", Pencil & Paper (August 23, 2023),
    // "Shortening values requires careful consideration": shorten where the meaning survives, not always at one end.
    // https://www.pencilandpaper.io/articles/breadcrumbs-ux
    const QString shown = ElideBreadcrumb(metrics, path, SCOPE_SEPARATOR.toString(), QString(), available);
    if (mBreadcrumbs->text() != shown)
    {
        mBreadcrumbs->setText(shown);
    }
}

void CodeStructureView::goToPosition(int32 position)
{
    if (position < 0 || position >= mEditor->document()->characterCount())
    {
        return;
    }
    QTextCursor cursor(mEditor->document());
    cursor.setPosition(position);
    mEditor->GetNavigation().RememberCurrent();
    mEditor->RevealTextCursor(cursor);
    mEditor->centerCursor();
    mEditor->setFocus();
}

void CodeStructureView::showBreadcrumbs()
{
    const CodeSyntaxResult* resultOrNull = mSyntax.GetCurrentResultOrNull();
    if (resultOrNull == nullptr)
    {
        return;
    }
    const uint64 revision = resultOrNull->Revision;
    QMenu* menu = new QMenu(mBreadcrumbs);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    for (int32 index : findScopes(mEditor->textCursor().position()))
    {
        const CodeSyntaxNode& node = resultOrNull->Nodes.at(index);
        const int32 position = node.Range.Start;
        menu->addAction(resultOrNull->GetLabel(node), this, [this, position, revision]() {
            const CodeSyntaxResult* currentOrNull = mSyntax.GetCurrentResultOrNull();
            if (currentOrNull != nullptr && currentOrNull->Revision == revision)
            {
                goToPosition(position);
            }
        });
    }
    menu->popup(mBreadcrumbs->mapToGlobal(mBreadcrumbs->rect().bottomLeft()));
}

void CodeStructureView::showOutline()
{
    const CodeSyntaxResult* resultOrNull = mSyntax.GetCurrentResultOrNull();
    if (resultOrNull == nullptr || (resultOrNull->Outline.isEmpty() == true && mHasNamedRegions == false))
    {
        return;
    }
    const uint64 revision = resultOrNull->Revision;
    QDialog* dialog = new QDialog(mEditor);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(tr("Document Outline"));
    QVBoxLayout* layout = new QVBoxLayout(dialog);
    QLineEdit* filter = new QLineEdit(dialog);
    filter->setPlaceholderText(tr("Filter symbols"));
    filter->setAccessibleName(tr("Filter symbols"));
    QListWidget* symbols = new QListWidget(dialog);
    symbols->setAccessibleName(tr("Document symbols"));
    EmptySearchNotice* noMatches = new EmptySearchNotice(tr("symbols"), tr("symbol"), dialog);
    noMatches->setObjectName(QStringLiteral("codeOutlineNoMatches"));
    layout->addWidget(filter);
    layout->addWidget(noMatches);
    layout->addWidget(symbols);
    const qsizetype count = qMin(resultOrNull->Outline.size(), static_cast<qsizetype>(MAXIMUM_OUTLINE_ROWS));
    for (qsizetype row = 0; row < count; ++row)
    {
        const CodeSyntaxNode& node = resultOrNull->Nodes.at(resultOrNull->Outline.at(row));
        QListWidgetItem* item = new QListWidgetItem(resultOrNull->GetLabel(node), symbols);
        item->setData(Qt::UserRole, node.Range.Start);
    }
    for (const CodeSyntaxFold& fold : resultOrNull->Folds)
    {
        if (fold.Kind == CodeFoldKind::Region && fold.Label.isEmpty() == false)
        {
            QListWidgetItem* item = new QListWidgetItem(fold.Label, symbols);
            item->setData(Qt::UserRole, mEditor->document()->findBlockByNumber(fold.FirstLine).position());
        }
    }
    connect(filter, &QLineEdit::textChanged, dialog, [symbols, noMatches](const QString& text) {
        const QString search = text.trimmed();
        QListWidgetItem* firstOrNull = nullptr;
        for (int32 row = 0; row < symbols->count(); ++row)
        {
            QListWidgetItem* item = symbols->item(row);
            const bool isMatch = item->text().contains(search, Qt::CaseInsensitive);
            item->setHidden(isMatch == false);
            if (isMatch == true && firstOrNull == nullptr)
            {
                firstOrNull = item;
            }
        }
        symbols->setCurrentItem(firstOrNull);
        noMatches->SetResult(search, firstOrNull != nullptr);
    });
    connect(filter, &QLineEdit::returnPressed, dialog, [dialog, symbols]() {
        // An unmatched search has nowhere to go: keep the dialog open so the search can be corrected.
        if (symbols->currentItem() != nullptr)
        {
            dialog->accept();
        }
    });
    connect(symbols, &QListWidget::itemActivated, dialog, &QDialog::accept);
    symbols->setCurrentRow(0);
    filter->setFocus();
    connect(dialog, &QDialog::accepted, this, [this, symbols, revision]() {
        const CodeSyntaxResult* currentOrNull = mSyntax.GetCurrentResultOrNull();
        const QListWidgetItem* choiceOrNull = symbols->currentItem();
        if (currentOrNull != nullptr && currentOrNull->Revision == revision && choiceOrNull != nullptr)
        {
            goToPosition(choiceOrNull->data(Qt::UserRole).toInt());
        }
    });
    dialog->open();
}

void CodeStructureView::expandSelection()
{
    const CodeSyntaxResult* resultOrNull = mSyntax.GetCurrentResultOrNull();
    if (resultOrNull == nullptr)
    {
        return;
    }
    const QTextCursor current = mEditor->textCursor();
    if (current != mLastExpandedSelection)
    {
        mSelectionHistory.clear();
    }
    const CodeSyntaxRange selection{current.selectionStart(), current.selectionEnd()};
    int32 index = resultOrNull->FindContainingNode(selection);
    while (index >= 0 && resultOrNull->Nodes.at(index).Range == selection)
    {
        index = resultOrNull->Nodes.at(index).Parent;
    }
    if (index >= 0)
    {
        const CodeSyntaxRange range = resultOrNull->Nodes.at(index).Range;
        QTextCursor expanded = current;
        expanded.setPosition(range.Start);
        expanded.setPosition(range.End, QTextCursor::KeepAnchor);
        mSelectionHistory.append(current);
        mLastExpandedSelection = expanded;
        mEditor->RevealTextCursor(expanded);
    }
}

void CodeStructureView::shrinkSelection()
{
    if (mSelectionHistory.isEmpty() == false && mEditor->textCursor() == mLastExpandedSelection)
    {
        mLastExpandedSelection = mSelectionHistory.takeLast();
        mEditor->RevealTextCursor(mLastExpandedSelection);
    }
}

void CodeStructureView::announce(const QString& message)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    QAccessibleAnnouncementEvent announcement(mEditor, message);
    QAccessible::updateAccessibility(&announcement);
#else
    mEditor->setAccessibleDescription(message);
#endif
}

QJsonArray CodeStructureView::SaveFolds() const
{
    QJsonArray records;
    for (const CollapsedFold& fold : mCollapsed)
    {
        const QTextBlock first = fold.First.block();
        records.append(QJsonObject{
            {QStringLiteral("line"), first.blockNumber()},
            {QStringLiteral("last"), fold.Last.blockNumber()},
            {QStringLiteral("kind"), static_cast<int32>(fold.Kind)},
            {QStringLiteral("header"), HashFoldHeader(first)},
        });
    }
    return records;
}

QJsonArray CodeStructureView::CaptureMovedFolds(int32 first, int32 split, int32 last) const
{
    QJsonArray moved;
    for (const QJsonValue& entry : SaveFolds())
    {
        QJsonObject record = entry.toObject();
        const int32 start = record.value(QStringLiteral("line")).toInt();
        const int32 end = record.value(QStringLiteral("last")).toInt();
        if (start < first || end > last || (start < split && end >= split))
        {
            continue;
        }
        const int32 delta = start < split ? last - split + 1 : first - split;
        record.insert(QStringLiteral("line"), start + delta);
        record.insert(QStringLiteral("last"), end + delta);
        moved.append(record);
    }
    return moved;
}

QList<CodeFoldEditRange> CodeStructureView::MapFolds(const QByteArray& before, const CodeEditSet& edits) const
{
    if (mCollapsed.isEmpty() == true || edits.Edits.IsValid() == false)
    {
        return {};
    }
    QMap<int32, usize> endpoints;
    for (const CollapsedFold& fold : mCollapsed)
    {
        endpoints.insert(fold.First.block().position(), 0);
        endpoints.insert(fold.Last.block().position(), 0);
    }
    CodePositionOffset cursor;
    usize editIndex = 0;
    isize delta = 0;
    for (QMap<int32, usize>::iterator point = endpoints.begin(); point != endpoints.end(); ++point)
    {
        usize offset = 0;
        if (AdvanceCodeByteOffset(before, point.key(), cursor, offset) == false)
        {
            return {};
        }
        while (editIndex < edits.Edits.GetSize())
        {
            const CodeTextEdit& edit = edits.Edits[editIndex];
            if (edit.StartBytes + edit.RemovedBytes > offset)
            {
                offset = qMin(offset, edit.StartBytes);
                break;
            }
            delta += static_cast<isize>(edit.Inserted.GetSize()) - static_cast<isize>(edit.RemovedBytes);
            ++editIndex;
        }
        point.value() = static_cast<usize>(static_cast<isize>(offset) + delta);
    }
    QList<CodeFoldEditRange> mapped;
    mapped.reserve(mCollapsed.size());
    for (const CollapsedFold& fold : mCollapsed)
    {
        const usize opening = endpoints.value(fold.First.block().position());
        const usize closing = endpoints.value(fold.Last.block().position());
        if (opening < closing)
        {
            mapped.append({opening, closing, fold.Kind, fold.Label});
        }
    }
    return mapped;
}

void CodeStructureView::RestoreMappedFolds(const QList<CodeFoldEditRange>& folds, const QByteArray& after)
{
    if (folds.isEmpty() == true)
    {
        return;
    }
    QMap<usize, int32> endpoints;
    for (const CodeFoldEditRange& fold : folds)
    {
        endpoints.insert(fold.OpeningByte, -1);
        endpoints.insert(fold.ClosingByte, -1);
    }
    CodePositionOffset cursor;
    for (QMap<usize, int32>::iterator point = endpoints.begin(); point != endpoints.end(); ++point)
    {
        int32 position = 0;
        if (AdvanceCodeCursorPosition(after, point.key(), cursor, position) == true)
        {
            point.value() = mEditor->document()->findBlock(position).blockNumber();
        }
    }
    mCollapsed.clear();
    for (const CodeFoldEditRange& fold : folds)
    {
        addCollapsed({endpoints.value(fold.OpeningByte), endpoints.value(fold.ClosingByte), fold.Kind, fold.Label});
    }
    refreshVisibility();
}

QList<CodeFoldPosition> CodeStructureView::MapFolds(const CodeWhitespaceMap& map) const
{
    QList<CodeFoldPosition> mapped;
    mapped.reserve(mCollapsed.size());
    for (const CollapsedFold& fold : mCollapsed)
    {
        const QTextBlock first = fold.First.block();
        const QTextBlock last = fold.Last.block();
        const int32 opening = first.position() + FindFoldOpening(first.text());
        const int32 closing = last.position() + FindFirstToken(last.text());
        // A position inside a token, or just before one, never moves off its line.
        const int32 mappedOpening = map.MapSelection({ .Anchor = opening, .Caret = opening + 1 }).Anchor;
        const int32 mappedClosing = map.MapSelection({ .Anchor = closing, .Caret = closing + 1 }).Anchor;
        mapped.append(
        {
            .Opening = mappedOpening,
            .Closing = mappedClosing,
            .Kind = fold.Kind,
            .Label = fold.Label,
        });
    }
    return mapped;
}

void CodeStructureView::RestoreFoldPositions(const QList<CodeFoldPosition>& folds)
{
    if (folds.isEmpty() == true)
    {
        return;
    }
    const QTextDocument* document = mEditor->document();
    mCollapsed.clear();
    for (const CodeFoldPosition& fold : folds)
    {
        addCollapsed({document->findBlock(fold.Opening).blockNumber(),
                      document->findBlock(fold.Closing).blockNumber(),
                      fold.Kind,
                      fold.Label});
    }
    // Lines moved since the last refresh, so its extent no longer covers every line it hid.
    mPreviousFirstHiddenLine = 0;
    mPreviousLastHiddenLine = document->blockCount();
    refreshVisibility();
}

QTextCursor CodeStructureView::GetFirstVisibleLine() const
{
    return QTextCursor(mEditor->firstVisibleBlock());
}

void CodeStructureView::RestoreFolds(const QJsonArray& records)
{
    mRestore = {};
    const qsizetype count = qMin(records.size(), static_cast<qsizetype>(MAXIMUM_STORED_FOLDS));
    for (qsizetype index = 0; index < count; ++index)
    {
        mRestore.append(records.at(index));
    }
    if (mSyntax.GetCurrentResultOrNull() != nullptr)
    {
        acceptResult();
    }
}
} // namespace ludus::editor
