// The find/replace overlay (CE07, design section 4): regex, whole word, in
// selection, a live match count and preserve-case replace, with Replace All
// publishing one CodeEditSet built in a single pass. Offscreen; the overlay is
// driven through its widgets by object name, as the find panel's tests were.

#include "internal/code_document.h"
#include "internal/code_document_controller.h"
#include "internal/code_editor.h"
#include "internal/code_editor_panel.h"
#include "internal/code_file_document.h"
#include "internal/code_find_overlay.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <QAbstractButton>
#include <QApplication>
#include <QByteArray>
#include <QCheckBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <string>

using namespace ludus::editor;
using namespace ludus::foundation;

namespace
{
[[nodiscard]] QString WriteFile(const QTemporaryDir& directory, const QByteArray& bytes)
{
    const QString path = QDir(directory.path()).filePath(QStringLiteral("find.txt"));
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
    file.close();
    return path;
}

[[nodiscard]] CodeFileDocument OpenHost(const QTemporaryDir& directory, const QByteArray& bytes)
{
    return CodeFileDocument(LoadCodeFile(WriteFile(directory, bytes)), 1);
}

[[nodiscard]] QByteArray DraftOf(const CodeFileDocument& host)
{
    const CodeDocumentSnapshot snapshot = host.GetSnapshot();
    return QByteArray(snapshot.Text.GetDataOrNull(), static_cast<qsizetype>(snapshot.Text.GetSize()));
}

constexpr qint64 LINEAR_WORK_CEILING_MS = 2000;

[[nodiscard]] QByteArray RepeatLine(const QByteArray& line, qsizetype count)
{
    QByteArray text;
    text.reserve(line.size() * count);
    for (qsizetype index = 0; index < count; ++index)
    {
        text.append(line);
    }
    return text;
}

// A panel bound to a real file host, with handles to the overlay's widgets found
// by object name. The controller is deleted first (its destructor disconnects
// from the editor), then the panel.
struct BoundOverlay final
{
    explicit BoundOverlay(CodeFileDocument& inoutHost)
        : Editor(new CodeEditor()), Controller(new CodeDocumentController(*Editor)),
          Panel(new CodeEditorPanel(Editor, Controller))
    {
        Controller->Bind(&inoutHost);
        FindOrNull = Panel->findChild<QLineEdit*>(QStringLiteral("codeEditorFind"));
        ReplacementOrNull = Panel->findChild<QLineEdit*>(QStringLiteral("codeEditorReplacement"));
        ReplaceAllOrNull = Panel->findChild<QAbstractButton*>(QStringLiteral("codeEditorReplaceAll"));
        FindNextOrNull = Panel->findChild<QAbstractButton*>(QStringLiteral("codeEditorFindNext"));
        FindPreviousOrNull = Panel->findChild<QAbstractButton*>(QStringLiteral("codeEditorFindPrevious"));
        StatusOrNull = Panel->findChild<QLabel*>(QStringLiteral("codeEditorFindStatus"));
        RegexOrNull = Panel->findChild<QCheckBox*>(QStringLiteral("codeEditorRegex"));
        WholeWordOrNull = Panel->findChild<QCheckBox*>(QStringLiteral("codeEditorWholeWord"));
        InSelectionOrNull = Panel->findChild<QCheckBox*>(QStringLiteral("codeEditorInSelection"));
        PreserveCaseOrNull = Panel->findChild<QCheckBox*>(QStringLiteral("codeEditorPreserveCase"));
        // "Match case" has no object name in the original panel; find it by text.
        for (QCheckBox* candidate : Panel->findChildren<QCheckBox*>())
        {
            if (candidate->text() == QStringLiteral("Match case"))
            {
                MatchCaseOrNull = candidate;
            }
        }
        REQUIRE(FindOrNull != nullptr);
        REQUIRE(ReplacementOrNull != nullptr);
        REQUIRE(ReplaceAllOrNull != nullptr);
        REQUIRE(FindNextOrNull != nullptr);
        REQUIRE(FindPreviousOrNull != nullptr);
        REQUIRE(StatusOrNull != nullptr);
        REQUIRE(RegexOrNull != nullptr);
        REQUIRE(WholeWordOrNull != nullptr);
        REQUIRE(InSelectionOrNull != nullptr);
        REQUIRE(PreserveCaseOrNull != nullptr);
        REQUIRE(MatchCaseOrNull != nullptr);
    }
    ~BoundOverlay()
    {
        delete Controller;
        delete Panel;
    }
    BoundOverlay(const BoundOverlay&) = delete;
    BoundOverlay& operator=(const BoundOverlay&) = delete;

    CodeEditor* Editor;
    CodeDocumentController* Controller;
    CodeEditorPanel* Panel;
    QLineEdit* FindOrNull = nullptr;
    QLineEdit* ReplacementOrNull = nullptr;
    QAbstractButton* ReplaceAllOrNull = nullptr;
    QAbstractButton* FindNextOrNull = nullptr;
    QAbstractButton* FindPreviousOrNull = nullptr;
    QLabel* StatusOrNull = nullptr;
    QCheckBox* RegexOrNull = nullptr;
    QCheckBox* WholeWordOrNull = nullptr;
    QCheckBox* InSelectionOrNull = nullptr;
    QCheckBox* PreserveCaseOrNull = nullptr;
    QCheckBox* MatchCaseOrNull = nullptr;
};
} // namespace

TEST_CASE("The overlay replaces the bottom panel with its find widgets", "[code-editor][find-overlay]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    CodeFileDocument host = OpenHost(directory, QByteArray("alpha beta alpha\n"));
    BoundOverlay bound(host);
    // The overlay carries the same find/replace/status object names as the old
    // panel, so tests and status strings are unchanged, plus the new options.
    CHECK(bound.Panel->findChild<QWidget*>(QStringLiteral("codeFindOverlay")) != nullptr);
}

TEST_CASE("A regex replace all rewrites every match through one edit set", "[code-editor][find-overlay]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    CodeFileDocument host = OpenHost(directory, QByteArray("a1 b22 c333\n"));
    BoundOverlay bound(host);
    bound.RegexOrNull->setChecked(true);
    bound.FindOrNull->setText(QStringLiteral("([a-z])([0-9]+)"));
    bound.ReplacementOrNull->setText(QStringLiteral("$2$1"));
    bound.ReplaceAllOrNull->click();
    CHECK(DraftOf(host) == QByteArray("1a 22b 333c\n"));
    CHECK(bound.StatusOrNull->text() == QStringLiteral("3 replacements"));
    // One undo step restores the whole file.
    QList<CodeTextSelection> undone;
    REQUIRE(host.Undo(undone) == true);
    CHECK(DraftOf(host) == QByteArray("a1 b22 c333\n"));
}

TEST_CASE("Whole word matches only complete words", "[code-editor][find-overlay]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    CodeFileDocument host = OpenHost(directory, QByteArray("in inside bin in\n"));
    BoundOverlay bound(host);
    bound.WholeWordOrNull->setChecked(true);
    bound.MatchCaseOrNull->setChecked(true);
    bound.FindOrNull->setText(QStringLiteral("in"));
    bound.ReplacementOrNull->setText(QStringLiteral("ON"));
    bound.ReplaceAllOrNull->click();
    // Only the standalone "in" words change, not "inside" or "bin".
    CHECK(DraftOf(host) == QByteArray("ON inside bin ON\n"));
}

TEST_CASE("In selection limits replace all to the frozen range", "[code-editor][find-overlay]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    CodeFileDocument host = OpenHost(directory, QByteArray("x x\nx x\nx x\n"));
    BoundOverlay bound(host);
    // Select the first two lines (positions 0..7: "x x\nx x\n" ends before line 3).
    QTextCursor selection(bound.Editor->document());
    selection.setPosition(0);
    selection.setPosition(8, QTextCursor::KeepAnchor);
    bound.Editor->setTextCursor(selection);
    bound.InSelectionOrNull->setChecked(true);
    bound.MatchCaseOrNull->setChecked(true);
    bound.FindOrNull->setText(QStringLiteral("x"));
    bound.ReplacementOrNull->setText(QStringLiteral("y"));
    bound.ReplaceAllOrNull->click();
    // The third line is outside the selection and is untouched.
    CHECK(DraftOf(host) == QByteArray("y y\ny y\nx x\n"));
}

TEST_CASE("Preserve case matches the case of each replaced occurrence", "[code-editor][find-overlay]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    CodeFileDocument host = OpenHost(directory, QByteArray("foo Foo FOO\n"));
    BoundOverlay bound(host);
    bound.PreserveCaseOrNull->setChecked(true);
    bound.FindOrNull->setText(QStringLiteral("foo")); // Case-insensitive by default.
    bound.ReplacementOrNull->setText(QStringLiteral("bar"));
    bound.ReplaceAllOrNull->click();
    CHECK(DraftOf(host) == QByteArray("bar Bar BAR\n"));
}

TEST_CASE("The match count reports the total and the current match", "[code-editor][find-overlay]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    CodeFileDocument host = OpenHost(directory, QByteArray("a a a\n"));
    BoundOverlay bound(host);
    bound.MatchCaseOrNull->setChecked(true);
    bound.FindOrNull->setText(QStringLiteral("a"));
    // Before navigating, the total is shown.
    CHECK(bound.StatusOrNull->text() == QStringLiteral("3 matches"));
    bound.FindNextOrNull->click();
    CHECK(bound.StatusOrNull->text() == QStringLiteral("1 of 3"));
    bound.FindNextOrNull->click();
    CHECK(bound.StatusOrNull->text() == QStringLiteral("2 of 3"));
    bound.FindPreviousOrNull->click();
    CHECK(bound.StatusOrNull->text() == QStringLiteral("1 of 3"));
}

TEST_CASE("An invalid regular expression is reported and nothing changes", "[code-editor][find-overlay]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    CodeFileDocument host = OpenHost(directory, QByteArray("abc\n"));
    BoundOverlay bound(host);
    bound.RegexOrNull->setChecked(true);
    bound.FindOrNull->setText(QStringLiteral("(unterminated"));
    bound.ReplacementOrNull->setText(QStringLiteral("x"));
    bound.ReplaceAllOrNull->click();
    CHECK(DraftOf(host) == QByteArray("abc\n"));
    CHECK(bound.StatusOrNull->text().startsWith(QStringLiteral("Invalid pattern")) == true);
}

TEST_CASE("Search results stay whole and move no control of the overlay", "[code-editor][find-overlay]")
{
    constexpr qsizetype LINES = 1234;
    constexpr QSize WIDE_PANEL(1100, 500);
    constexpr QSize NARROW_PANEL(420, 500);
    const bool isNarrow = GENERATE(false, true);
    const bool shouldReplace = GENERATE(false, true);
    CAPTURE(isNarrow, shouldReplace);
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    CodeFileDocument host = OpenHost(directory, RepeatLine(QByteArray("needle\n"), LINES));
    BoundOverlay bound(host);
    // Fixed, because the toolbar's growing line and column label would widen a narrow panel.
    bound.Panel->setFixedSize(isNarrow == true ? NARROW_PANEL : WIDE_PANEL);
    bound.Panel->show();
    QApplication::processEvents();
    if (shouldReplace == true)
    {
        Q_EMIT bound.Editor->ReplaceRequested();
    }
    else
    {
        Q_EMIT bound.Editor->FindRequested();
    }
    QApplication::processEvents();
    const QList<QWidget*> controls = {bound.FindOrNull,
                                      bound.FindPreviousOrNull,
                                      bound.FindNextOrNull,
                                      bound.MatchCaseOrNull,
                                      bound.WholeWordOrNull,
                                      bound.RegexOrNull,
                                      bound.InSelectionOrNull,
                                      bound.ReplacementOrNull,
                                      bound.PreserveCaseOrNull,
                                      bound.ReplaceAllOrNull};
    const auto getPlaces = [&bound, &controls]() {
        QStringList places;
        for (const QWidget* control : controls)
        {
            const QPoint place = control->mapTo(bound.Panel, QPoint(0, 0));
            places.append(control->isVisible() == false ? QStringLiteral("hidden")
                                                        : QStringLiteral("%1,%2 %3x%4")
                                                              .arg(place.x())
                                                              .arg(place.y())
                                                              .arg(control->width())
                                                              .arg(control->height()));
        }
        return places.join(QStringLiteral(" | ")).toStdString();
    };
    const std::string opened = getPlaces();
    const QSize openedHint = bound.FindOrNull->sizeHint();
    CHECK(bound.StatusOrNull->isVisible() == false);
    if (isNarrow == false)
    {
        for (const QCheckBox* option :
             {bound.MatchCaseOrNull, bound.WholeWordOrNull, bound.RegexOrNull, bound.InSelectionOrNull})
        {
            INFO(option->text().toStdString());
            CHECK(option->width() >= option->sizeHint().width());
        }
    }
    // The first letter shows the find field's clear button, which takes room from the buttons only in an editor too
    // narrow for the row.
    bound.FindOrNull->setText(QStringLiteral("absent"));
    QApplication::processEvents();
    const std::string typed = getPlaces();
    // Whichever row is the widest in this platform's style, the field asks for no more room than before.
    CHECK(bound.FindOrNull->sizeHint() == openedHint);
    CHECK((isNarrow == true || typed == opened) == true);
    const auto checkResult = [&bound, &typed, &getPlaces](const QString& expected) {
        QApplication::processEvents();
        const QLabel& status = *bound.StatusOrNull;
        INFO(status.text().toStdString());
        CHECK(status.text().startsWith(expected) == true);
        CHECK(status.isVisible() == true);
        // Wrapped at its width, the text needs no more room than the label has inside the overlay.
        CHECK(status.height() >= status.heightForWidth(status.width()));
        CHECK(status.parentWidget()->rect().contains(status.geometry()) == true);
        CHECK(status.window()->rect().contains(QRect(status.mapTo(status.window(), QPoint(0, 0)), status.size())) ==
              true);
        CHECK(getPlaces() == typed);
    };
    checkResult(QStringLiteral("No matches"));
    bound.FindOrNull->setText(QStringLiteral("needle"));
    checkResult(QStringLiteral("1234 matches"));
    bound.FindNextOrNull->click();
    checkResult(QStringLiteral("1 of 1234"));
    bound.FindPreviousOrNull->click();
    checkResult(QStringLiteral("1234 of 1234"));
    bound.RegexOrNull->setChecked(true);
    bound.FindOrNull->setText(QStringLiteral("(needle"));
    checkResult(QStringLiteral("Invalid pattern: "));
    bound.FindOrNull->clear();
    QApplication::processEvents();
    CHECK(bound.StatusOrNull->isVisible() == false);
    CHECK((isNarrow == true || getPlaces() == opened) == true);
}

TEST_CASE("The overlay stays inside the editor when the editor changes width", "[code-editor][find-overlay]")
{
    constexpr int32 PANEL_HEIGHT = 500;
    constexpr int32 WIDE_WIDTH = 1100;
    constexpr int32 MEDIUM_WIDTH = 800;
    constexpr int32 NARROW_WIDTH = 600;
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    CodeFileDocument host = OpenHost(directory, QByteArray("needle\n"));
    BoundOverlay bound(host);
    bound.Panel->setFixedSize(WIDE_WIDTH, PANEL_HEIGHT);
    bound.Panel->show();
    QApplication::processEvents();
    Q_EMIT bound.Editor->FindRequested();
    bound.FindOrNull->setText(QStringLiteral("needle"));
    const QWidget* overlayOrNull = bound.Panel->findChild<QWidget*>(QStringLiteral("codeFindOverlay"));
    REQUIRE(overlayOrNull != nullptr);
    for (const int32 width : {MEDIUM_WIDTH, NARROW_WIDTH, WIDE_WIDTH})
    {
        CAPTURE(width);
        bound.Panel->setFixedSize(width, PANEL_HEIGHT);
        QApplication::processEvents();
        const QWidget* viewport = bound.Editor->viewport();
        const int32 viewportRight = viewport->mapTo(bound.Editor, QPoint(viewport->width(), 0)).x();
        CHECK(overlayOrNull->x() + overlayOrNull->width() <= viewportRight);
        CHECK(overlayOrNull->x() >= viewport->x());
        // Still against the right edge, not left behind when the editor widens again.
        CHECK(viewportRight - (overlayOrNull->x() + overlayOrNull->width()) < overlayOrNull->width());
    }
}

TEST_CASE("Find next wraps at the end of the document", "[code-editor][find-overlay]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    CodeFileDocument host = OpenHost(directory, QByteArray("v V v\n"));
    BoundOverlay bound(host);
    bound.FindOrNull->setText(QStringLiteral("v")); // Case-insensitive: three matches.
    bound.Editor->moveCursor(QTextCursor::End);
    bound.FindNextOrNull->click();
    CHECK(bound.Editor->textCursor().selectionStart() == 0);
    CHECK(bound.Editor->textCursor().selectedText() == QStringLiteral("v"));
}

TEST_CASE("A large regex replace all through the overlay stays linear", "[code-editor][find-overlay]")
{
    constexpr qsizetype LINES = 16384;
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QByteArray original = RepeatLine(QByteArray("float value = 1.0;\n"), LINES);
    CodeFileDocument host = OpenHost(directory, original);
    BoundOverlay bound(host);
    bound.RegexOrNull->setChecked(true);
    bound.FindOrNull->setText(QStringLiteral("float"));
    bound.ReplacementOrNull->setText(QStringLiteral("double"));

    QElapsedTimer timer;
    timer.start();
    bound.ReplaceAllOrNull->click();
    const qint64 elapsedMs = timer.elapsed();

    CHECK(DraftOf(host) == RepeatLine(QByteArray("double value = 1.0;\n"), LINES));
    CHECK(bound.StatusOrNull->text() == QStringLiteral("%1 replacements").arg(LINES));
    CHECK(elapsedMs < LINEAR_WORK_CEILING_MS);
}
