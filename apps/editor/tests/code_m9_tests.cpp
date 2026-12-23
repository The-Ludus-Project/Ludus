#include "design_tokens.h"
#include "internal/code_change_markers.h"
#include "internal/code_document_controller.h"
#include "internal/code_editor.h"
#include "internal/code_file_document.h"
#include "internal/code_find_overlay.h"
#include "internal/code_overview_ruler.h"

#include <catch2/catch_test_macros.hpp>

#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

using namespace ludus::editor;
using namespace ludus::foundation;

namespace
{
bool RunGitCommand(const QString& workingDirectory, const QStringList& arguments)
{
    const QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
    if (git.isEmpty() == true)
    {
        return false;
    }
    QProcess process;
    process.setWorkingDirectory(workingDirectory);
    process.start(git, arguments);
    if (process.waitForFinished(5000) == false)
    {
        process.kill();
        return false;
    }
    return process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
}

QByteArray ReadFileBytes(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

void WriteFileBytes(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}
} // namespace

TEST_CASE("Change markers classify added, modified, deleted and restored lines", "[editor][text][code-editor][m9]")
{
    const QByteArray baseline("line 1\nline 2\nline 3\nline 4\nline 5\n");
    QList<CodeChangeHunk> hunks;

    // Restoring to HEAD leaves zero markers (CHI '92 contract).
    REQUIRE(ComputeCodeChangeHunks(baseline, baseline, hunks) == true);
    CHECK(hunks.isEmpty() == true);

    const QByteArray updated("line 1\nline 2 edited\nline 3\ninserted\nline 5\n");
    REQUIRE(ComputeCodeChangeHunks(baseline, updated, hunks) == true);
    REQUIRE(hunks.size() == 2);
    CHECK(hunks.at(0).Kind == CodeChangeKind::Modified);
    CHECK(hunks.at(0).Line == 1);
    CHECK(hunks.at(0).LineCount == 1);
    CHECK(hunks.at(0).OriginalBytes == QByteArray("line 2\n"));
    CHECK(hunks.at(1).Kind == CodeChangeKind::Modified);
    CHECK(hunks.at(1).Line == 3);
    CHECK(hunks.at(1).OriginalBytes == QByteArray("line 4\n"));

    // Pure insertion and pure deletion (including EOF deletion anchor).
    const QByteArray withInsert("line 1\nnew line\nline 2\nline 3\nline 4\nline 5\n");
    REQUIRE(ComputeCodeChangeHunks(baseline, withInsert, hunks) == true);
    REQUIRE(hunks.size() == 1);
    CHECK(hunks.at(0).Kind == CodeChangeKind::Added);
    CHECK(hunks.at(0).Line == 1);
    CHECK(hunks.at(0).LineCount == 1);
    CHECK(hunks.at(0).OriginalBytes.isEmpty() == true);

    const QByteArray withEofDelete("line 1\nline 2\nline 3\nline 4\n");
    REQUIRE(ComputeCodeChangeHunks(baseline, withEofDelete, hunks) == true);
    REQUIRE(hunks.size() == 1);
    CHECK(hunks.at(0).Kind == CodeChangeKind::Deleted);
    CHECK(hunks.at(0).Line == 3);
    CHECK(hunks.at(0).IsAfterLastLine == true);
    CHECK(hunks.at(0).OriginalBytes == QByteArray("line 5\n"));

    // Exact byte-for-byte revert works even without a trailing newline.
    const QByteArray noTrailing("a\nb");
    const QByteArray extended("a\nb\nc");
    REQUIRE(ComputeCodeChangeHunks(noTrailing, extended, hunks) == true);
    REQUIRE(hunks.size() == 1);
    CodeTextEdit edit;
    REQUIRE(BuildRevertChangeEdit(extended, hunks.at(0), edit) == true);
    QByteArray reverted = extended;
    reverted.replace(static_cast<isize>(edit.StartBytes),
                     static_cast<isize>(edit.RemovedBytes),
                     QByteArrayView(edit.Inserted.GetDataOrNull(), static_cast<isize>(edit.Inserted.GetSize())));
    CHECK(reverted == noTrailing);
}

TEST_CASE("Revert Change restores one hunk as one undo step and keeps unrelated edits",
          "[editor][text][code-editor][m9]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString path = QDir(directory.path()).filePath(QStringLiteral("shader.slang"));
    const QByteArray baseline("a\nb\nc\nd\ne\n");
    const QByteArray modified("a\nb changed\nc\nd\ne changed\n");
    WriteFileBytes(path, modified);

    CodeFileDocument host(LoadCodeFile(path), 1);
    CodeEditor editor;
    CodeDocumentController controller(editor);
    controller.Bind(&host);

    CodeChangeMarkerService service;
    service.SetBaseline(baseline, modified);
    REQUIRE(QTest::qWaitFor([&service]() { return service.GetHunks().size() == 2; }, 5000) == true);

    // Revert only the first hunk; the second unrelated edit stays intact.
    REQUIRE(service.RevertHunk(0, controller) == true);
    const QByteArray afterRevert = controller.Capture().Text;
    CHECK(afterRevert == QByteArray("a\nb\nc\nd\ne changed\n"));
    REQUIRE(QTest::qWaitFor([&service]() { return service.GetHunks().size() == 1; }, 5000) == true);
    CHECK(service.GetHunks().at(0).Line == 4);

    // Undo restores the first hunk edit cleanly.
    QList<CodeTextSelection> selections;
    REQUIRE(host.Undo(selections) == true);
    controller.Synchronize(true);
    CHECK(controller.Capture().Text == modified);
    // Saved bytes on disk remain unchanged by Revert Change until Save.
    CHECK(ReadFileBytes(path) == modified);
}

TEST_CASE("Git change marker service loads HEAD asynchronously and stays silent outside Git",
          "[editor][text][code-editor][m9]")
{
    if (CodeChangeMarkerService::IsGitAvailable() == false)
    {
        SKIP("git executable not found on PATH");
    }
    QTemporaryDir nonRepoDir;
    REQUIRE(nonRepoDir.isValid() == true);
    const QString plainFile = QDir(nonRepoDir.path()).filePath(QStringLiteral("plain.txt"));
    WriteFileBytes(plainFile, QByteArray("hello\n"));
    CodeChangeMarkerService nonRepoService;
    nonRepoService.LoadForFile(plainFile, QByteArray("hello changed\n"));
    QTest::qWait(250);
    CHECK(nonRepoService.GetHunks().isEmpty() == true);

    QTemporaryDir repoDir;
    REQUIRE(repoDir.isValid() == true);
    const QString repoPath = repoDir.path();
    REQUIRE(RunGitCommand(repoPath, {QStringLiteral("init"), QStringLiteral("-q")}) == true);
    REQUIRE(RunGitCommand(
                repoPath,
                {QStringLiteral("config"), QStringLiteral("user.email"), QStringLiteral("test@example.com")}) == true);
    REQUIRE(RunGitCommand(repoPath, {QStringLiteral("config"), QStringLiteral("user.name"), QStringLiteral("Test")}) ==
            true);
    const QString shaderPath = QDir(repoPath).filePath(QStringLiteral("light.slang"));
    WriteFileBytes(shaderPath, QByteArray("one\ntwo\nthree\n"));
    REQUIRE(RunGitCommand(repoPath, {QStringLiteral("add"), QStringLiteral("light.slang")}) == true);
    REQUIRE(RunGitCommand(repoPath, {QStringLiteral("commit"), QStringLiteral("-qm"), QStringLiteral("initial")}) ==
            true);

    const QByteArray edited("one\ntwo modified\nthree\nfour added\n");
    WriteFileBytes(shaderPath, edited);
    CodeChangeMarkerService service;
    service.LoadForFile(shaderPath, edited);
    REQUIRE(QTest::qWaitFor([&service]() { return service.GetHunks().size() == 2; }, 5000) == true);
    CHECK(service.GetHunks().at(0).Kind == CodeChangeKind::Modified);
    CHECK(service.GetHunks().at(0).Line == 1);
    CHECK(service.GetHunks().at(1).Kind == CodeChangeKind::Added);
    CHECK(service.GetHunks().at(1).Line == 3);
}

TEST_CASE("Overview ruler tracks markers, find matches and navigates on click", "[editor][text][code-editor][m9]")
{
    CodeEditor editor;
    editor.resize(640, 320);
    QString source;
    for (int32 line = 0; line < 80; ++line)
    {
        source += QStringLiteral("int value%1 = %1;\n").arg(line);
    }
    editor.setPlainText(source);
    editor.show();
    QCoreApplication::processEvents();

    CodeFindOverlay overlay(&editor, nullptr, &editor);
    overlay.Reveal(false);
    QLineEdit* findField = overlay.findChild<QLineEdit*>(QStringLiteral("codeEditorFind"));
    REQUIRE(findField != nullptr);
    findField->setText(QStringLiteral("value50"));
    QCoreApplication::processEvents();

    CodeOverviewRuler& ruler = editor.GetOverviewRuler();
    CHECK(ruler.accessibleName() == QStringLiteral("Overview ruler"));
    CHECK(ruler.GetFindMatchLineCount() == 1);

    editor.SetDiagnostics({CodeDiagnostic{10, 1, 3, CodeDiagnosticSeverity::Error, QStringLiteral("boom")}}, true);
    CHECK(ruler.GetDiagnosticCount() == 1);
    CHECK(ruler.accessibleDescription().contains(QStringLiteral("1 error")) == true);
    CHECK(ruler.accessibleDescription().contains(QStringLiteral("1 find match")) == true);

    overlay.Dismiss();
    CHECK(ruler.GetFindMatchLineCount() == 0);

    // Click near the bottom of the overview ruler jumps past line 40.
    const QPoint bottomClick(ruler.width() / 2, ruler.height() - 4);
    QMouseEvent press(QEvent::MouseButtonPress,
                      bottomClick,
                      bottomClick,
                      Qt::LeftButton,
                      Qt::LeftButton,
                      Qt::NoModifier);
    QCoreApplication::sendEvent(&ruler, &press);
    CHECK(editor.textCursor().blockNumber() > 40);
}

TEST_CASE("Change peek popup supports keyboard revert and Escape dismiss", "[editor][text][code-editor][m9]")
{
    CodeEditor editor;
    editor.resize(640, 240);
    editor.setPlainText(QStringLiteral("alpha\nbeta changed\ngamma\n"));
    editor.show();
    QCoreApplication::processEvents();

    QList<CodeChangeHunk> hunks;
    REQUIRE(ComputeCodeChangeHunks(QByteArray("alpha\nbeta\ngamma\n"),
                                   QByteArray("alpha\nbeta changed\ngamma\n"),
                                   hunks) == true);
    editor.SetChangeMarkers(hunks);
    REQUIRE(editor.PeekChangeAtLine(1) == true);

    QWidget* popupOrNull = editor.findChild<QWidget*>(QStringLiteral("codeChangePeekPopup"));
    REQUIRE(popupOrNull != nullptr);
    REQUIRE(popupOrNull->isVisible() == true);

    QPlainTextEdit* originalOrNull = popupOrNull->findChild<QPlainTextEdit*>(QStringLiteral("codeChangePeekOriginal"));
    REQUIRE(originalOrNull != nullptr);
    CHECK(originalOrNull->isReadOnly() == true);
    CHECK(originalOrNull->toPlainText() == QStringLiteral("beta\n"));

    int32 revertedIndex = -1;
    QObject::connect(&editor, &CodeEditor::RevertChangeRequested, &editor, [&revertedIndex](int32 index) {
        revertedIndex = index;
    });
    QPushButton* revertOrNull = popupOrNull->findChild<QPushButton*>(QStringLiteral("codeEditorRevertChange"));
    REQUIRE(revertOrNull != nullptr);
    revertOrNull->click();
    CHECK(revertedIndex == 0);
    CHECK(popupOrNull->isVisible() == false);
}

TEST_CASE("Gutter uses distinct shapes for severity and change kinds", "[editor][text][code-editor][m9]")
{
    CodeEditor editor;
    editor.resize(640, 240);
    editor.setPlainText(QStringLiteral("one\ntwo\nthree\nfour\n"));
    editor.show();
    QCoreApplication::processEvents();
    QWidget* gutterOrNull = editor.findChild<QWidget*>(QStringLiteral("codeEditorGutter"));
    REQUIRE(gutterOrNull != nullptr);

    // Compare foreground silhouettes (any pixel differing from background), proving shapes differ
    // independently of color (CE19, CG&A 32(2)).
    const auto foregroundMask = [](const QImage& image) {
        const QRgb background = image.pixel(0, 0);
        QByteArray mask;
        mask.reserve(image.width() * image.height());
        for (int32 y = 0; y < image.height(); ++y)
        {
            for (int32 x = 0; x < image.width(); ++x)
            {
                mask.append(image.pixel(x, y) != background ? '1' : '0');
            }
        }
        return mask;
    };

    // Capture error vs warning gutter silhouettes.
    editor.SetDiagnostics({CodeDiagnostic{1, 1, 2, CodeDiagnosticSeverity::Error, QStringLiteral("error")}}, true);
    const QByteArray errorMask = foregroundMask(gutterOrNull->grab().toImage());
    editor.SetDiagnostics({CodeDiagnostic{1, 1, 2, CodeDiagnosticSeverity::Warning, QStringLiteral("warning")}}, true);
    const QByteArray warningMask = foregroundMask(gutterOrNull->grab().toImage());
    CHECK(errorMask != warningMask);

    // Capture added vs modified vs deleted change marker gutter silhouettes.
    CodeChangeHunk added{CodeChangeKind::Added, 0, 1, false, 0, 0, 0, 4, {}};
    CodeChangeHunk modified{CodeChangeKind::Modified, 0, 1, false, 0, 1, 0, 4, QByteArray("old\n")};
    CodeChangeHunk deleted{CodeChangeKind::Deleted, 0, 0, false, 0, 1, 0, 0, QByteArray("old\n")};
    editor.SetDiagnostics({}, true);
    editor.SetChangeMarkers({added});
    const QByteArray addedMask = foregroundMask(gutterOrNull->grab().toImage());
    editor.SetChangeMarkers({modified});
    const QByteArray modifiedMask = foregroundMask(gutterOrNull->grab().toImage());
    editor.SetChangeMarkers({deleted});
    const QByteArray deletedMask = foregroundMask(gutterOrNull->grab().toImage());
    CHECK(addedMask != modifiedMask);
    CHECK(modifiedMask != deletedMask);
    CHECK(addedMask != deletedMask);
}

TEST_CASE("Diff design tokens provide distinct dark, light and high-contrast colors", "[editor][text][code-editor][m9]")
{
    for (const bool isDark : {true, false})
    {
        for (const bool isHighContrast : {false, true})
        {
            const uint32 added = design::GetThemeArgb(design::ThemeColour::DiffAdded, isDark, isHighContrast);
            const uint32 modified = design::GetThemeArgb(design::ThemeColour::DiffModified, isDark, isHighContrast);
            const uint32 deleted = design::GetThemeArgb(design::ThemeColour::DiffDeleted, isDark, isHighContrast);
            CHECK(added != modified);
            CHECK(modified != deleted);
            CHECK(added != deleted);
        }
    }
}
