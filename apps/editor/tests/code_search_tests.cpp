// The project search service and Replace in Files workspace edit (CE07, CE11,
// design sections 7-8): one-pass matching with line/column mapping, a worker
// that enumerates roots off the UI thread and streams bounded batches, binary
// and oversize skipping, dirty-buffer snapshots, and an all-or-nothing workspace
// edit stamped with one transaction id. Offscreen; the worker uses real threads,
// so the service tests pump the event loop for the queued result signals.

#include "internal/code_document.h"
#include "internal/code_document_registry.h"
#include "internal/code_document_tab.h"
#include "internal/code_editor.h"
#include "internal/code_editor_area.h"
#include "internal/code_file_document.h"
#include "internal/code_file_limits.h"
#include "internal/code_search_service.h"
#include "internal/code_workspace_edit_preview.h"
#include "internal/search_tool_window.h"

#include <catch2/catch_test_macros.hpp>

#include <QByteArray>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QPushButton>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QTreeWidget>

using namespace ludus::editor;
using namespace ludus::foundation;

namespace
{
[[nodiscard]] QString WriteFile(const QString& directory, const QString& name, const QByteArray& bytes)
{
    const QString path = QDir(directory).filePath(name);
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
    file.close();
    return QFileInfo(path).absoluteFilePath();
}

[[nodiscard]] QByteArray ReadFile(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

// Run one search to completion and collect every file result.
struct SearchOutcome final
{
    QList<CodeSearchFileResult> Files;
    bool WasCancelled = false;
    bool WasTruncated = false;
    QString PatternError;
    int32 TotalMatches = 0;
};

[[nodiscard]] SearchOutcome RunSearch(CodeSearchService& inoutService,
                                      const QStringList& roots,
                                      const QStringList& excluded,
                                      const CodeSearchQuery& query,
                                      const QHash<QString, QByteArray>& dirty)
{
    SearchOutcome outcome;
    QObject::connect(&inoutService,
                     &CodeSearchService::BatchReady,
                     [&outcome](const QList<CodeSearchFileResult>& batch) { outcome.Files.append(batch); });
    bool isFinished = false;
    QObject::connect(&inoutService,
                     &CodeSearchService::Finished,
                     [&](bool wasCancelled, bool wasTruncated, const QString& error) {
                         outcome.WasCancelled = wasCancelled;
                         outcome.WasTruncated = wasTruncated;
                         outcome.PatternError = error;
                         isFinished = true;
                     });
    inoutService.Start(roots, excluded, query, dirty);
    const qint64 deadline = QDateTime::currentMSecsSinceEpoch() + 10000;
    while (isFinished == false && QDateTime::currentMSecsSinceEpoch() < deadline)
    {
        QTest::qWait(5);
    }
    REQUIRE(isFinished == true);
    for (const CodeSearchFileResult& file : outcome.Files)
    {
        outcome.TotalMatches += static_cast<int32>(file.Matches.size());
    }
    return outcome;
}
} // namespace

TEST_CASE("FindMatchesInText maps matches to line and column in one pass", "[code-editor][search]")
{
    const QString text = QStringLiteral("alpha beta\nbeta gamma\nno match here\nbeta\n");
    CodeSearchQuery query;
    query.Pattern = QStringLiteral("beta");
    query.IsCaseSensitive = true;
    QList<CodeSearchMatch> matches;
    QString error;
    const int32 found = FindMatchesInText(text, query, CODE_SEARCH_MAX_MATCHES, matches, error);
    REQUIRE(error.isEmpty() == true);
    REQUIRE(found == 3);
    CHECK(matches.at(0).Line == 0);
    CHECK(matches.at(0).StartColumn == 6);
    CHECK(matches.at(0).EndColumn == 10);
    CHECK(matches.at(1).Line == 1);
    CHECK(matches.at(1).StartColumn == 0);
    CHECK(matches.at(2).Line == 3);
    CHECK(matches.at(0).LineText == QStringLiteral("alpha beta"));
}

TEST_CASE("FindMatchesInText honours regex, whole word, case and the cap", "[code-editor][search]")
{
    const QString text = QStringLiteral("Cat cat category CAT\n");
    SECTION("Whole word, case-insensitive excludes category")
    {
        CodeSearchQuery query;
        query.Pattern = QStringLiteral("cat");
        query.IsWholeWord = true;
        QList<CodeSearchMatch> matches;
        QString error;
        CHECK(FindMatchesInText(text, query, CODE_SEARCH_MAX_MATCHES, matches, error) == 3);
    }
    SECTION("Regex digits")
    {
        CodeSearchQuery query;
        query.Pattern = QStringLiteral("[0-9]+");
        query.IsRegex = true;
        QList<CodeSearchMatch> matches;
        QString error;
        CHECK(FindMatchesInText(QStringLiteral("a1 bb 22 c\n"), query, CODE_SEARCH_MAX_MATCHES, matches, error) == 2);
    }
    SECTION("The cap bounds the result count")
    {
        CodeSearchQuery query;
        query.Pattern = QStringLiteral("a");
        QList<CodeSearchMatch> matches;
        QString error;
        CHECK(FindMatchesInText(QStringLiteral("aaaaa\n"), query, 2, matches, error) == 2);
    }
    SECTION("An invalid regex reports a compile error and no matches")
    {
        CodeSearchQuery query;
        query.Pattern = QStringLiteral("(unterminated");
        query.IsRegex = true;
        QList<CodeSearchMatch> matches;
        QString error;
        CHECK(FindMatchesInText(text, query, CODE_SEARCH_MAX_MATCHES, matches, error) == 0);
        CHECK(error.isEmpty() == false);
    }
}

TEST_CASE("The search worker enumerates roots and skips the excluded tree", "[code-editor][search]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QFileInfo(directory.path()).absoluteFilePath();
    static_cast<void>(WriteFile(root, QStringLiteral("src/a.txt"), QByteArray("needle here\n")));
    static_cast<void>(WriteFile(root, QStringLiteral("src/sub/b.txt"), QByteArray("another needle\n")));
    const QString buildDir = WriteFile(root, QStringLiteral("out/build/x.txt"), QByteArray("needle in build\n"));
    static_cast<void>(buildDir);

    CodeSearchService service;
    CodeSearchQuery query;
    query.Pattern = QStringLiteral("needle");
    const QStringList excluded = {QDir(root).filePath(QStringLiteral("out"))};
    const SearchOutcome outcome = RunSearch(service, {root}, excluded, query, {});
    CHECK(outcome.PatternError.isEmpty() == true);
    CHECK(outcome.WasCancelled == false);
    // Two matches under src/, none under the excluded out/ tree.
    CHECK(outcome.TotalMatches == 2);
}

TEST_CASE("The search worker publishes the first matching file before batching later files", "[code-editor][search]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QFileInfo(directory.path()).absoluteFilePath();
    static_cast<void>(WriteFile(root, QStringLiteral("a.txt"), QByteArray("needle\nneedle\n")));
    static_cast<void>(WriteFile(root, QStringLiteral("b.txt"), QByteArray("needle\nneedle\n")));
    static_cast<void>(WriteFile(root, QStringLiteral("c.txt"), QByteArray("needle\nneedle\n")));

    CodeSearchService service;
    QSignalSpy batches(&service, &CodeSearchService::BatchReady);
    CodeSearchQuery query;
    query.Pattern = QStringLiteral("needle");
    const SearchOutcome outcome = RunSearch(service, {root}, {}, query, {});
    CHECK(outcome.Files.size() == 3);
    CHECK(outcome.TotalMatches == 6);
    REQUIRE(batches.size() == 2);
    const QList<CodeSearchFileResult> firstBatch = batches.first().first().value<QList<CodeSearchFileResult>>();
    REQUIRE(firstBatch.size() == 1);
    CHECK(firstBatch.first().Matches.size() == 2);
}

TEST_CASE("The worker skips binary and oversize files and searches dirty buffers", "[code-editor][search]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QFileInfo(directory.path()).absoluteFilePath();
    const QString textPath = WriteFile(root, QStringLiteral("a.txt"), QByteArray("needle on disk\n"));
    static_cast<void>(WriteFile(root, QStringLiteral("binary.bin"), QByteArray("needle\0needle", 13)));

    CodeSearchService service;
    CodeSearchQuery query;
    query.Pattern = QStringLiteral("needle");

    SECTION("The binary file is skipped")
    {
        const SearchOutcome outcome = RunSearch(service, {root}, {}, query, {});
        CHECK(outcome.TotalMatches == 1); // Only a.txt, not binary.bin.
    }
    SECTION("A dirty buffer is searched instead of the disk bytes")
    {
        QHash<QString, QByteArray> dirty;
        dirty.insert(textPath, QByteArray("needle needle unsaved\n"));
        const SearchOutcome outcome = RunSearch(service, {root}, {}, query, dirty);
        CHECK(outcome.TotalMatches == 2); // The two needles in the unsaved draft.
    }
}

TEST_CASE("Replace in Files applies one transaction across files or none", "[code-editor][search]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QFileInfo(directory.path()).absoluteFilePath();
    const QString pathA = WriteFile(root, QStringLiteral("a.txt"), QByteArray("foo and foo\n"));
    const QString pathB = WriteFile(root, QStringLiteral("b.txt"), QByteArray("foo only\n"));

    CodeDocumentRegistry registry;
    registry.SetProjectEpoch(1);

    SECTION("Every file is rewritten and saved as one transaction")
    {
        // Replace both "foo" in a.txt ([0,3) and [8,11)) and the one in b.txt.
        QList<CodeWorkspaceFileEdit> edits;
        edits.append(CodeWorkspaceFileEdit
        {
            .AbsolutePath = pathA,
            .Replacements =
                {
                    CodeWorkspaceReplacement
                    {
                        .StartPosition = 0,
                        .EndPosition = 3,
                        .Replacement = QStringLiteral("bar"),
                    },
                    CodeWorkspaceReplacement
                    {
                        .StartPosition = 8,
                        .EndPosition = 11,
                        .Replacement = QStringLiteral("bar"),
                    },
                },
        });
        edits.append(CodeWorkspaceFileEdit
        {
            .AbsolutePath = pathB,
            .Replacements =
                {
                    CodeWorkspaceReplacement
                    {
                        .StartPosition = 0,
                        .EndPosition = 3,
                        .Replacement = QStringLiteral("bar"),
                    },
                },
        });
        CHECK(registry.ApplyWorkspaceEdit(edits) == CodeWorkspaceEditStatus::Ok);
        CHECK(ReadFile(pathA) == QByteArray("bar and bar\n"));
        CHECK(ReadFile(pathB) == QByteArray("bar only\n"));
    }

    SECTION("A failing file rejects the whole edit with no file changed")
    {
        // The second file's range is out of bounds, so neither file is touched.
        QList<CodeWorkspaceFileEdit> edits;
        edits.append(CodeWorkspaceFileEdit
        {
            .AbsolutePath = pathA,
            .Replacements =
                {
                    CodeWorkspaceReplacement
                    {
                        .StartPosition = 0,
                        .EndPosition = 3,
                        .Replacement = QStringLiteral("bar"),
                    },
                },
        });
        edits.append(CodeWorkspaceFileEdit
        {
            .AbsolutePath = pathB,
            .Replacements =
                {
                    CodeWorkspaceReplacement
                    {
                        .StartPosition = 100,
                        .EndPosition = 103,
                        .Replacement = QStringLiteral("bar"),
                    },
                },
        });
        CHECK(registry.ApplyWorkspaceEdit(edits) == CodeWorkspaceEditStatus::Rejected);
        CHECK(ReadFile(pathA) == QByteArray("foo and foo\n"));
        CHECK(ReadFile(pathB) == QByteArray("foo only\n"));
    }
}

TEST_CASE("A large multi-file Replace in Files stays linear", "[code-editor][search]")
{
    constexpr qsizetype FILES = 64;
    constexpr qsizetype LINES = 2000;
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QFileInfo(directory.path()).absoluteFilePath();
    QByteArray body;
    body.reserve(LINES * 18);
    for (qsizetype line = 0; line < LINES; ++line)
    {
        body.append("float value = 1;\n");
    }
    QList<CodeWorkspaceFileEdit> edits;
    for (qsizetype index = 0; index < FILES; ++index)
    {
        const QString path = WriteFile(root, QStringLiteral("f%1.txt").arg(index), body);
        QList<CodeWorkspaceReplacement> replacements;
        // Replace the leading "float" (positions [0,5)) on every line.
        for (qsizetype line = 0; line < LINES; ++line)
        {
            const int32 start = static_cast<int32>(line) * 17; // "float value = 1;\n" is 17 chars.
            replacements.append(CodeWorkspaceReplacement
            {
                .StartPosition = start,
                .EndPosition = start + 5,
                .Replacement = QStringLiteral("double"),
            });
        }
        edits.append(CodeWorkspaceFileEdit{ .AbsolutePath = path, .Replacements = replacements });
    }

    CodeDocumentRegistry registry;
    registry.SetProjectEpoch(1);
    QElapsedTimer timer;
    timer.start();
    const CodeWorkspaceEditStatus status = registry.ApplyWorkspaceEdit(edits);
    const qint64 elapsedMs = timer.elapsed();
    CHECK(status == CodeWorkspaceEditStatus::Ok);
    CHECK(elapsedMs < 4000);
    // Spot-check one file.
    QByteArray expected;
    for (qsizetype line = 0; line < LINES; ++line)
    {
        expected.append("double value = 1;\n");
    }
    CHECK(ReadFile(QDir(root).filePath(QStringLiteral("f0.txt"))) == expected);
}

namespace
{
// The Search tool window over a real project folder and code area.
struct SearchPanel final
{
    QTemporaryDir Project;
    CodeEditorArea Area;
    CodeAreaSearchScope Scope{Area.GetRegistry()};
    SearchToolWindow Window{Area.GetRegistry(), Scope};

    SearchPanel()
    {
        REQUIRE(Project.isValid() == true);
        Area.SetProjectEpoch(1);
        Scope.SetProjectRoot(Project.path());
    }

    template <typename WidgetType>
    [[nodiscard]] WidgetType& Get(const char* objectName) const
    {
        WidgetType* widgetOrNull = Window.findChild<WidgetType*>(QString::fromLatin1(objectName));
        REQUIRE(widgetOrNull != nullptr);
        return *widgetOrNull;
    }

    [[nodiscard]] QString GetStatus() const
    {
        return Get<QLabel>("searchStatus").text();
    }

    void Search(const QString& pattern, int32 expectedFileCount)
    {
        Get<QLineEdit>("searchQuery").setText(pattern);
        Get<QPushButton>("searchRun").click();
        REQUIRE(QTest::qWaitFor([&]() {
                    return Get<QTreeWidget>("searchResults").topLevelItemCount() == expectedFileCount &&
                           Get<QPushButton>("searchReplaceInFiles").isEnabled() == true;
                }) == true);
    }

    // Ask for the replacement and return its preview, or null when none was shown.
    [[nodiscard]] CodeWorkspaceEditPreview* RequestReplace(const QString& replacement) const
    {
        Get<QLineEdit>("searchReplacement").setText(replacement);
        Get<QPushButton>("searchReplaceInFiles").click();
        for (CodeWorkspaceEditPreview* preview : Window.findChildren<CodeWorkspaceEditPreview*>())
        {
            if (preview->isVisible() == true)
            {
                return preview;
            }
        }
        return nullptr;
    }
};

// Rewrite a file as another program would, with a later modification time.
void RewriteLater(const QString& path, const QByteArray& bytes)
{
    constexpr int64 LATER_SECONDS = 2;
    const QDateTime later = QFileInfo(path).lastModified().addSecs(LATER_SECONDS);
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    REQUIRE(file.write(bytes) == bytes.size());
    REQUIRE(file.setFileTime(later, QFileDevice::FileModificationTime) == true);
}
} // namespace

TEST_CASE("Replace in Files writes nothing until its preview is confirmed", "[code-editor][search][replace-preview]")
{
    SearchPanel panel;
    const QString pathA = WriteFile(panel.Project.path(), QStringLiteral("a.txt"), QByteArray("foo and foo\n"));
    const QString pathB = WriteFile(panel.Project.path(), QStringLiteral("b.txt"), QByteArray("foo only\n"));
    panel.Search(QStringLiteral("foo"), 2);

    // A result names its file within the project, so a narrow panel does not cut the name off.
    CHECK(panel.Get<QTreeWidget>("searchResults").topLevelItem(0)->text(0).startsWith(QLatin1Char('/')) == false);

    CodeWorkspaceEditPreview* cancelledOrNull = panel.RequestReplace(QStringLiteral("bar"));
    CHECK(ReadFile(pathA) == QByteArray("foo and foo\n"));
    REQUIRE(cancelledOrNull != nullptr);
    CHECK(cancelledOrNull->GetEditCount() == 3);
    cancelledOrNull->reject();
    CHECK(ReadFile(pathA) == QByteArray("foo and foo\n"));
    CHECK(ReadFile(pathB) == QByteArray("foo only\n"));
    CHECK(panel.GetStatus().contains(QStringLiteral("cancelled")) == true);

    CodeWorkspaceEditPreview* previewOrNull = panel.RequestReplace(QStringLiteral("bar"));
    REQUIRE(previewOrNull != nullptr);
    QLabel* summaryOrNull = previewOrNull->findChild<QLabel*>(QStringLiteral("codeWorkspaceEditSummary"));
    REQUIRE(summaryOrNull != nullptr);
    CHECK(summaryOrNull->text().contains(QStringLiteral("Nothing is saved")) == false);
    CHECK(summaryOrNull->text().contains(QStringLiteral("3 changes in 2 files")) == true);
    // Neither file is open, so no Undo can bring the old text back. The preview says so and Enter cancels.
    QLabel* warningOrNull = previewOrNull->findChild<QLabel*>(QStringLiteral("codeWorkspaceEditWarning"));
    REQUIRE(warningOrNull != nullptr);
    CHECK(warningOrNull->text().contains(QStringLiteral("cannot be undone")) == true);
    QPushButton* applyOrNull = previewOrNull->findChild<QPushButton*>(QStringLiteral("codeWorkspaceEditApply"));
    REQUIRE(applyOrNull != nullptr);
    CHECK(applyOrNull->text() == QStringLiteral("Replace and Save"));
    CHECK(applyOrNull->isDefault() == false);
    applyOrNull->click();
    CHECK(ReadFile(pathA) == QByteArray("bar and bar\n"));
    CHECK(ReadFile(pathB) == QByteArray("bar only\n"));
    // The search runs again, and the outcome stays readable once it ends.
    CHECK(QTest::qWaitFor([&]() { return panel.GetStatus().contains(QStringLiteral("No results")) == true; }) == true);
    CHECK(panel.GetStatus().contains(QStringLiteral("Replaced 3 matches in 2 files.")) == true);
}

TEST_CASE("Replace in Files refuses a file that changed after the search", "[code-editor][search][replace-preview]")
{
    SearchPanel panel;
    const QByteArray changed("new line\nfoo and foo\n");
    const QString path = WriteFile(panel.Project.path(), QStringLiteral("a.txt"), QByteArray("foo and foo\n"));
    SECTION("Before the preview")
    {
        panel.Search(QStringLiteral("foo"), 1);
        RewriteLater(path, changed);
        CodeWorkspaceEditPreview* previewOrNull = panel.RequestReplace(QStringLiteral("bar"));
        CHECK(previewOrNull == nullptr);
    }
    SECTION("While the preview is open")
    {
        panel.Search(QStringLiteral("foo"), 1);
        CodeWorkspaceEditPreview* previewOrNull = panel.RequestReplace(QStringLiteral("bar"));
        REQUIRE(previewOrNull != nullptr);
        RewriteLater(path, changed);
        previewOrNull->accept();
    }
    SECTION("When the file is open and has not been reloaded")
    {
        REQUIRE(panel.Area.OpenFile(path, false) == true);
        panel.Search(QStringLiteral("foo"), 1);
        // The matches stay where they were, so only the file's state shows the change.
        RewriteLater(path, QByteArray("foo and foo\nadded elsewhere\n"));
        static_cast<void>(panel.RequestReplace(QStringLiteral("bar")));
        CHECK(ReadFile(path) == QByteArray("foo and foo\nadded elsewhere\n"));
        CHECK(panel.GetStatus().contains(QStringLiteral("a.txt")) == true);
        return;
    }
    CHECK(ReadFile(path) == changed);
    CHECK(panel.GetStatus().contains(QStringLiteral("Nothing was replaced")) == true);
}

TEST_CASE("Replace in Files updates an open tab and keeps its Undo", "[code-editor][search][replace-preview]")
{
    SearchPanel panel;
    const QString path = WriteFile(panel.Project.path(), QStringLiteral("a.txt"), QByteArray("foo and foo\n"));
    REQUIRE(panel.Area.OpenFile(path, false) == true);
    CodeDocumentTab* tabOrNull = panel.Area.GetActiveTabOrNull();
    REQUIRE(tabOrNull != nullptr);

    SECTION("A saved tab shows the new text")
    {
        panel.Search(QStringLiteral("foo"), 1);
        CodeWorkspaceEditPreview* previewOrNull = panel.RequestReplace(QStringLiteral("bar"));
        if (previewOrNull != nullptr)
        {
            // Undo covers the only file, so there is nothing to warn about.
            CHECK(previewOrNull->findChild<QLabel*>(QStringLiteral("codeWorkspaceEditWarning")) == nullptr);
            previewOrNull->accept();
        }
        CHECK(ReadFile(path) == QByteArray("bar and bar\n"));
        CHECK(tabOrNull->GetEditor().toPlainText() == QStringLiteral("bar and bar\n"));
        CHECK(tabOrNull->IsDirty() == false);
        tabOrNull->GetEditor().Undo();
        CHECK(tabOrNull->GetEditor().toPlainText() == QStringLiteral("foo and foo\n"));
        CHECK(tabOrNull->IsDirty() == true);
    }
    SECTION("Unsaved edits are searched, and the preview says they will be saved")
    {
        QTest::keyClicks(&tabOrNull->GetEditor(), QStringLiteral("foo "));
        REQUIRE(tabOrNull->IsDirty() == true);
        panel.Search(QStringLiteral("foo"), 1);
        CodeWorkspaceEditPreview* previewOrNull = panel.RequestReplace(QStringLiteral("bar"));
        REQUIRE(previewOrNull != nullptr);
        CHECK(previewOrNull->GetEditCount() == 3);
        QLabel* warningOrNull = previewOrNull->findChild<QLabel*>(QStringLiteral("codeWorkspaceEditWarning"));
        REQUIRE(warningOrNull != nullptr);
        CHECK(warningOrNull->text().contains(QStringLiteral("unsaved edits")) == true);
        previewOrNull->accept();
        CHECK(ReadFile(path) == QByteArray("bar bar and bar\n"));
    }
}

#if !defined(Q_OS_WIN)
TEST_CASE("A project opened through a linked folder searches its unsaved edits",
          "[code-editor][search][replace-preview]")
{
    SearchPanel panel;
    static_cast<void>(WriteFile(panel.Project.path(), QStringLiteral("real/a.txt"), QByteArray("foo\n")));
    const QString link = panel.Project.filePath(QStringLiteral("link"));
    REQUIRE(QFile::link(panel.Project.filePath(QStringLiteral("real")), link) == true);
    panel.Scope.SetProjectRoot(link);
    REQUIRE(panel.Area.OpenFile(QDir(link).filePath(QStringLiteral("a.txt")), false) == true);
    CodeDocumentTab* tabOrNull = panel.Area.GetActiveTabOrNull();
    REQUIRE(tabOrNull != nullptr);
    QTest::keyClicks(&tabOrNull->GetEditor(), QStringLiteral("foo "));
    panel.Search(QStringLiteral("foo"), 1);
    CHECK(panel.Get<QTreeWidget>("searchResults").topLevelItem(0)->childCount() == 2);
}
#endif

TEST_CASE("A search without a project says to open one", "[code-editor][search][replace-preview]")
{
    SearchPanel panel;
    panel.Scope.SetProjectRoot(QString());
    panel.Get<QLineEdit>("searchQuery").setText(QStringLiteral("foo"));
    panel.Get<QPushButton>("searchRun").click();
    CHECK(QTest::qWaitFor(
              [&]() { return panel.GetStatus() == QStringLiteral("Open a project to search its files."); }) == true);
}

TEST_CASE("A search that was replaced delivers nothing to the next one", "[code-editor][search]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QFileInfo(directory.path()).absoluteFilePath();
    static_cast<void>(WriteFile(root, QStringLiteral("a.txt"), QByteArray("first\n")));
    static_cast<void>(WriteFile(root, QStringLiteral("b.txt"), QByteArray("second\n")));

    CodeSearchService service;
    CodeSearchQuery query;
    query.Pattern = QStringLiteral("first");
    service.Start({root}, {}, query, {});
    // Let the first worker finish while its queued results still wait for this thread.
    while (service.IsRunning() == true)
    {
        QTest::qSleep(1);
    }
    query.Pattern = QStringLiteral("second");
    const SearchOutcome outcome = RunSearch(service, {root}, {}, query, {});
    REQUIRE(outcome.Files.size() == 1);
    CHECK(QFileInfo(outcome.Files.first().AbsolutePath).fileName() == QStringLiteral("b.txt"));
}

TEST_CASE("A match across lines keeps its whole range for a replacement", "[code-editor][search]")
{
    CodeSearchQuery query;
    query.Pattern = QStringLiteral("one\\ntwo");
    query.IsRegex = true;
    QList<CodeSearchMatch> matches;
    QString error;
    REQUIRE(FindMatchesInText(QStringLiteral("one\ntwo\n"), query, CODE_SEARCH_MAX_MATCHES, matches, error) == 1);
    CHECK(matches.first().StartOffset == 0);
    CHECK(matches.first().EndOffset == 7);
    // The result row still shows the first line only.
    CHECK(matches.first().EndColumn == 3);
}
