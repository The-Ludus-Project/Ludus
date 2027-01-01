#include "internal/search_tool_window.h"

#include <ludus/foundation/base/core.h>

#include "internal/code_document_registry.h"
#include "internal/code_file_document.h"
#include "internal/code_file_limits.h"
#include "internal/code_text.h"
#include "internal/code_workspace_edit_preview.h"

#include <QCheckBox>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QPushButton>
#include <QStringList>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>
#include <QVariant>

// The Search tool window (CE07, design section 8). Replace in Files turns the
// shown results into one workspace-edit transaction through the registry, after
// checking that each file still holds them and previewing every change.
// Reference, with thanks: Fanny Vassilatos and Ceara Crawshaw, "Search UX Best
// Practices" (Pencil & Paper, 2023), https://www.pencilandpaper.io/articles/search-ux,
// "Search, then what?", asks what people do after they find something. Ludus adapts that to acting on results safely:
// say what will change, refuse results that are out of date and keep the outcome visible. Searching runs on the
// CodeSearchService worker; the window only presents and routes.
namespace ludus::editor
{
CodeAreaSearchScope::CodeAreaSearchScope(CodeDocumentRegistry& inoutRegistry) noexcept : mRegistry(inoutRegistry) {}

void CodeAreaSearchScope::SetProjectRoot(const QString& projectRoot)
{
    mProjectRoot = projectRoot.isEmpty() == true ? QString() : QFileInfo(projectRoot).canonicalFilePath();
}

QStringList CodeAreaSearchScope::GetSearchRoots() const
{
    return mProjectRoot.isEmpty() == true ? QStringList{} : QStringList{mProjectRoot};
}

QStringList CodeAreaSearchScope::GetExcludedPrefixes() const
{
    if (mProjectRoot.isEmpty() == true)
    {
        return {};
    }
    // Skip the whole build-output tree and version control, as the Project
    // Explorer does; both the preset build dir and the render-graph output live
    // under out/.
    return {QDir(mProjectRoot).filePath(QStringLiteral("out")), QDir(mProjectRoot).filePath(QStringLiteral(".git"))};
}

QHash<QString, QByteArray> CodeAreaSearchScope::GetDirtyBuffers() const
{
    return mRegistry.GetDirtyDrafts();
}

namespace
{
using namespace foundation;

// Roles on a tree item carrying a match, so activation and Replace in Files can
// recover the file, the editor line and the match columns without re-searching.
constexpr int32 ROLE_PATH = Qt::UserRole + 1;
constexpr int32 ROLE_LINE = Qt::UserRole + 2;
constexpr int32 ROLE_START_COLUMN = Qt::UserRole + 3;
constexpr int32 ROLE_START_OFFSET = Qt::UserRole + 4;
constexpr int32 ROLE_END_OFFSET = Qt::UserRole + 5;
} // namespace

SearchToolWindow::SearchToolWindow(CodeDocumentRegistry& inoutRegistry,
                                   const CodeSearchScopeProvider& scopeProvider,
                                   QWidget* parentOrNull)
    : QWidget(parentOrNull), mRegistry(inoutRegistry), mScopeProvider(scopeProvider), mQuery(new QLineEdit(this)),
      mReplacement(new QLineEdit(this)), mIsCaseSensitive(new QCheckBox(QStringLiteral("Match case"), this)),
      mIsWholeWord(new QCheckBox(QStringLiteral("Whole word"), this)),
      mIsRegex(new QCheckBox(QStringLiteral("Regex"), this)),
      mReplaceButton(new QPushButton(QStringLiteral("Replace in Files"), this)), mResults(new QTreeWidget(this)),
      mStatus(new QLabel(this))
{
    setObjectName(QStringLiteral("searchToolWindow"));
    QVBoxLayout* layout = new QVBoxLayout(this);

    mQuery->setObjectName(QStringLiteral("searchQuery"));
    mQuery->setPlaceholderText(QStringLiteral("Find in project files"));
    mQuery->setClearButtonEnabled(true);
    QPushButton* search = new QPushButton(QStringLiteral("Search"), this);
    search->setObjectName(QStringLiteral("searchRun"));
    QHBoxLayout* queryRow = new QHBoxLayout;
    queryRow->addWidget(mQuery, 1);
    queryRow->addWidget(search);
    layout->addLayout(queryRow);

    mReplacement->setObjectName(QStringLiteral("searchReplacement"));
    mReplacement->setPlaceholderText(QStringLiteral("Replace with"));
    mReplaceButton->setObjectName(QStringLiteral("searchReplaceInFiles"));
    mReplaceButton->setEnabled(false);
    QHBoxLayout* replaceRow = new QHBoxLayout;
    replaceRow->addWidget(mReplacement, 1);
    replaceRow->addWidget(mReplaceButton);
    layout->addLayout(replaceRow);

    mIsRegex->setObjectName(QStringLiteral("searchRegex"));
    mIsWholeWord->setObjectName(QStringLiteral("searchWholeWord"));
    mIsCaseSensitive->setObjectName(QStringLiteral("searchMatchCase"));
    QHBoxLayout* optionRow = new QHBoxLayout;
    optionRow->addWidget(mIsCaseSensitive);
    optionRow->addWidget(mIsWholeWord);
    optionRow->addWidget(mIsRegex);
    optionRow->addStretch(1);
    layout->addLayout(optionRow);

    mResults->setObjectName(QStringLiteral("searchResults"));
    mResults->setColumnCount(1);
    mResults->setHeaderHidden(true);
    mResults->setUniformRowHeights(true);
    layout->addWidget(mResults, 1);

    mStatus->setObjectName(QStringLiteral("searchStatus"));
    // A file name or the search text can be long and can look like markup.
    mStatus->setTextFormat(Qt::PlainText);
    mStatus->setWordWrap(true);
    layout->addWidget(mStatus);

    connect(search, &QPushButton::clicked, this, &SearchToolWindow::startSearch);
    connect(mQuery, &QLineEdit::returnPressed, this, &SearchToolWindow::startSearch);
    connect(mReplaceButton, &QPushButton::clicked, this, &SearchToolWindow::replaceInFiles);
    connect(mResults, &QTreeWidget::itemActivated, this, &SearchToolWindow::onItemActivated);
    connect(&mService, &CodeSearchService::BatchReady, this, &SearchToolWindow::onBatchReady);
    connect(&mService, &CodeSearchService::Finished, this, &SearchToolWindow::onFinished);
}

void SearchToolWindow::FocusQuery()
{
    mQuery->setFocus();
    mQuery->selectAll();
}

CodeSearchQuery SearchToolWindow::currentQuery() const
{
    return CodeSearchQuery
    {
        .Pattern = mQuery->text(),
        .IsRegex = mIsRegex->isChecked(),
        .IsWholeWord = mIsWholeWord->isChecked(),
        .IsCaseSensitive = mIsCaseSensitive->isChecked(),
    };
}

void SearchToolWindow::startSearch()
{
    if (mQuery->text().isEmpty() == true)
    {
        return;
    }
    mReplaceOutcome.clear();
    runSearch(currentQuery());
}

void SearchToolWindow::runSearch(const CodeSearchQuery& query)
{
    // Results still arriving are not a complete set to replace.
    mReplaceButton->setEnabled(false);
    mResults->clear();
    mFileCount = 0;
    mMatchCount = 0;
    mWasTruncated = false;
    mStatus->setText(QStringLiteral("Searching..."));
    mShownQuery = query;
    mService.Start(mScopeProvider.GetSearchRoots(),
                   mScopeProvider.GetExcludedPrefixes(),
                   mShownQuery,
                   mScopeProvider.GetDirtyBuffers());
}

void SearchToolWindow::addFileResult(const CodeSearchFileResult& file)
{
    QTreeWidgetItem* fileItem = new QTreeWidgetItem(mResults);
    // The project folder is the same on every row, so only the tip repeats it.
    fileItem->setText(0, QStringLiteral("%1 (%2)").arg(getDisplayPath(file.AbsolutePath)).arg(file.Matches.size()));
    fileItem->setToolTip(0, QDir::toNativeSeparators(file.AbsolutePath));
    fileItem->setData(0, ROLE_PATH, file.AbsolutePath);
    fileItem->setExpanded(true);
    for (const CodeSearchMatch& match : file.Matches)
    {
        QTreeWidgetItem* matchItem = new QTreeWidgetItem(fileItem);
        // One-based line, like the gutter and Go to Line, prefixing the line text.
        matchItem->setText(0, QStringLiteral("%1: %2").arg(match.Line + 1).arg(match.LineText));
        matchItem->setData(0, ROLE_PATH, file.AbsolutePath);
        matchItem->setData(0, ROLE_LINE, match.Line);
        matchItem->setData(0, ROLE_START_COLUMN, match.StartColumn);
        matchItem->setData(0, ROLE_START_OFFSET, match.StartOffset);
        matchItem->setData(0, ROLE_END_OFFSET, match.EndOffset);
    }
    ++mFileCount;
    mMatchCount += static_cast<int32>(file.Matches.size());
}

void SearchToolWindow::onBatchReady(const QList<CodeSearchFileResult>& batch)
{
    for (const CodeSearchFileResult& file : batch)
    {
        addFileResult(file);
    }
    updateStatus();
}

void SearchToolWindow::onFinished(bool wasCancelled, bool wasTruncated, const QString& patternErrorOrEmpty)
{
    if (patternErrorOrEmpty.isEmpty() == false)
    {
        mStatus->setText(QStringLiteral("Invalid pattern: %1").arg(patternErrorOrEmpty));
        return;
    }
    mWasTruncated = wasTruncated;
    if (wasCancelled == true)
    {
        mStatus->setText(QStringLiteral("Search cancelled"));
        return;
    }
    mReplaceButton->setEnabled(mMatchCount > 0);
    updateStatus();
}

void SearchToolWindow::updateStatus()
{
    if (mScopeProvider.GetSearchRoots().isEmpty() == true)
    {
        mStatus->setText(QStringLiteral("Open a project to search its files."));
        return;
    }
    if (mMatchCount == 0)
    {
        const QString outcome = mReplaceOutcome.isEmpty() == true ? QString() : mReplaceOutcome + QLatin1Char(' ');
        mStatus->setText(outcome + QStringLiteral("No results for “%1” in this project.").arg(mShownQuery.Pattern));
        return;
    }
    QString text = QStringLiteral("%1 matches in %2 files").arg(mMatchCount).arg(mFileCount);
    if (mReplaceOutcome.isEmpty() == false)
    {
        text = mReplaceOutcome + QStringLiteral(" The search now finds ") + text;
    }
    if (mWasTruncated == true)
    {
        text += QStringLiteral(" (showing the first %1)").arg(CODE_SEARCH_MAX_MATCHES);
    }
    mStatus->setText(text);
}

void SearchToolWindow::onItemActivated(QTreeWidgetItem* item, int32 column)
{
    static_cast<void>(column);
    if (item == nullptr)
    {
        return;
    }
    const QVariant lineData = item->data(0, ROLE_LINE);
    if (lineData.isValid() == false)
    {
        return; // A file header, not a match.
    }
    const QString path = item->data(0, ROLE_PATH).toString();
    const int32 line = lineData.toInt();
    const int32 startColumn = item->data(0, ROLE_START_COLUMN).toInt();
    Q_EMIT OpenRequested(path, line + 1, startColumn + 1);
}

QString SearchToolWindow::getDisplayPath(const QString& absolutePath) const
{
    for (const QString& root : mScopeProvider.GetSearchRoots())
    {
        if (absolutePath.startsWith(root + QLatin1Char('/')) == true)
        {
            return QDir(root).relativeFilePath(absolutePath);
        }
    }
    return absolutePath;
}

bool SearchToolWindow::prepareFile(const QTreeWidgetItem& fileItem, Replacement& inoutReplacement, QString& outProblem)
{
    const QString path = fileItem.data(0, ROLE_PATH).toString();
    const QString name = getDisplayPath(path);
    const bool wasOpen = mRegistry.FindHostOrNull(path) != nullptr;
    CodeFileLoadStatus status = CodeFileLoadStatus::Failed;
    QString explanation;
    CodeFileDocument* hostOrNull = mRegistry.AcquireHost(path, status, explanation);
    if (hostOrNull == nullptr)
    {
        outProblem = QStringLiteral("%1 could not be opened: %2 Search again.").arg(name, explanation);
        return false;
    }
    const bool isReadOnly = hostOrNull->IsReadOnly();
    const bool isDirty = hostOrNull->IsDirty();
    const bool hasExternalChange = hostOrNull->HasExternalChange();
    const CodeDocumentSnapshot snapshot = hostOrNull->GetSnapshot();
    QString text;
    const bool isDecoded = DecodeCodeText(
        QByteArray::fromRawData(snapshot.Text.GetDataOrNull(), static_cast<qsizetype>(snapshot.Text.GetSize())),
        text);
    mRegistry.ReleaseHost(hostOrNull);
    if (isReadOnly == true)
    {
        outProblem = QStringLiteral("%1 is read-only. Make it writable or narrow the search.").arg(name);
        return false;
    }
    if (hasExternalChange == true)
    {
        outProblem = QStringLiteral("%1 changed on disk. Reload its tab, then search again.").arg(name);
        return false;
    }
    // The same query over the current text must find exactly the matches on show.
    const int32 shownCount = fileItem.childCount();
    QList<CodeSearchMatch> matches;
    QString ignored;
    bool isCurrent =
        isDecoded == true && FindMatchesInText(text, mShownQuery, shownCount, matches, ignored) == shownCount;
    CodeWorkspaceFileEdit edit{path, {}, text};
    CodeWorkspaceFileChange change{name, text, {}};
    const QString replacement = mReplacement->text();
    for (int32 index = 0; isCurrent == true && index < shownCount; ++index)
    {
        const CodeSearchMatch& match = matches.at(index);
        const QTreeWidgetItem& matchItem = *fileItem.child(index);
        isCurrent = matchItem.data(0, ROLE_START_OFFSET).toInt() == match.StartOffset &&
                    matchItem.data(0, ROLE_END_OFFSET).toInt() == match.EndOffset;
        edit.Replacements.append({match.StartOffset, match.EndOffset, replacement});
        change.Edits.append({match.StartOffset, match.EndOffset, replacement});
    }
    if (isCurrent == false)
    {
        outProblem = QStringLiteral("%1 changed after the search. Search again.").arg(name);
        return false;
    }
    inoutReplacement.Edits.append(edit);
    inoutReplacement.Changes.append(change);
    inoutReplacement.UnopenedFileCount += wasOpen == true ? 0 : 1;
    inoutReplacement.UnsavedFileCount += isDirty == true ? 1 : 0;
    return true;
}

bool SearchToolWindow::prepareReplacement(Replacement& outReplacement, QString& outProblem)
{
    const int32 fileCount = mResults->topLevelItemCount();
    if (fileCount > CODE_MAX_WORKSPACE_EDIT_FILES)
    {
        outProblem = QStringLiteral("The matches are in %1 files and one replacement can change %2. Narrow the search.")
                         .arg(fileCount)
                         .arg(CODE_MAX_WORKSPACE_EDIT_FILES);
        return false;
    }
    for (int32 index = 0; index < fileCount; ++index)
    {
        if (prepareFile(*mResults->topLevelItem(index), outReplacement, outProblem) == false)
        {
            return false;
        }
    }
    return true;
}

void SearchToolWindow::replaceInFiles()
{
    if (mMatchCount == 0 || mResults->topLevelItemCount() == 0)
    {
        return;
    }
    Replacement replacement;
    QString problem;
    if (prepareReplacement(replacement, problem) == false)
    {
        mStatus->setText(QStringLiteral("Nothing was replaced. %1").arg(problem));
        return;
    }
    QStringList warnings;
    if (replacement.UnopenedFileCount > 0)
    {
        warnings.append(QStringLiteral("Files without an open tab: %1. Their changes cannot be undone here.")
                            .arg(replacement.UnopenedFileCount));
    }
    if (replacement.UnsavedFileCount > 0)
    {
        warnings.append(QStringLiteral("Files with unsaved edits: %1. Those edits are saved too.")
                            .arg(replacement.UnsavedFileCount));
    }
    if (mWasTruncated == true)
    {
        warnings.append(QStringLiteral("The search stopped at %1 matches, so later ones stay as they are.")
                            .arg(CODE_SEARCH_MAX_MATCHES));
    }
    CodeWorkspaceEditPreview* preview = new CodeWorkspaceEditPreview(
        mReplacement->text().isEmpty() == true
            ? QStringLiteral("Delete '%1'").arg(mShownQuery.Pattern)
            : QStringLiteral("Replace '%1' with '%2'").arg(mShownQuery.Pattern, mReplacement->text()),
        QString(),
        replacement.Changes,
        this,
        warnings.join(QLatin1Char('\n')));
    preview->DescribeEffect(QStringLiteral("The files are saved at once."), QStringLiteral("Replace and Save"));
    preview->setAttribute(Qt::WA_DeleteOnClose);
    connect(preview, &QDialog::accepted, this, [this, edits = replacement.Edits]() { applyReplacement(edits); });
    connect(preview, &QDialog::rejected, this, [this]() {
        mStatus->setText(QStringLiteral("Replace cancelled; nothing was changed."));
    });
    preview->open();
}

void SearchToolWindow::applyReplacement(const QList<CodeWorkspaceFileEdit>& edits)
{
    qsizetype matchCount = 0;
    for (const CodeWorkspaceFileEdit& edit : edits)
    {
        matchCount += edit.Replacements.size();
    }
    const CodeWorkspaceEditStatus status = mRegistry.ApplyWorkspaceEdit(edits);
    if (status == CodeWorkspaceEditStatus::Rejected)
    {
        mStatus->setText(QStringLiteral("Nothing was replaced. A file changed while the preview was open, or the "
                                        "result is too large. Search again."));
        return;
    }
    mReplaceOutcome = status == CodeWorkspaceEditStatus::AppliedButSaveFailed
                          ? QStringLiteral("Replaced %1 matches; some files could not be saved.").arg(matchCount)
                          : QStringLiteral("Replaced %1 matches in %2 files.").arg(matchCount).arg(edits.size());
    // Search again so the results reflect the rewritten files.
    runSearch(CodeSearchQuery(mShownQuery));
}
} // namespace ludus::editor
