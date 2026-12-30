#include "internal/code_diagnostic_callout.h"
#include "internal/code_editor.h"
#include "internal/code_editor_panel.h"
#include "internal/code_syntax_highlighter.h"
#include "internal/render_graph_document.h"

#include <algorithm>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFontDatabase>
#include <QFontInfo>
#include <QHelpEvent>
#include <QInputDialog>
#include <QInputMethodEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPalette>
#include <QPushButton>
#include <QSettings>
#include <QSignalSpy>
#include <QSpinBox>
#include <QStringList>
#include <QSysInfo>
#include <QTest>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextLayout>
#include <QTimer>
#include <QToolButton>
#include <QToolTip>

using namespace ludus::editor;
using namespace ludus::foundation;
namespace
{
void SelectText(CodeEditor& inoutEditor, int32 start, int32 end)
{
    QTextCursor cursor(inoutEditor.document());
    cursor.setPosition(start);
    cursor.setPosition(end, QTextCursor::KeepAnchor);
    inoutEditor.setTextCursor(cursor);
}

void TriggerAction(CodeEditor& inoutEditor, const QString& label)
{
    for (QAction* action : inoutEditor.actions())
    {
        if (action->text() == label)
        {
            action->trigger();
            return;
        }
    }
    FAIL("Missing code editor action");
}

// Open the source context menu over a document position, as the platform does for a right click or the
// menu key, and run the enabled command labelled `label`. Returns whether the menu offered it.
bool RunMenuCommandAt(CodeEditor& inoutEditor, int32 position, QContextMenuEvent::Reason reason, const QString& label)
{
    QTextCursor target(inoutEditor.document());
    target.setPosition(position);
    const QPoint point = inoutEditor.cursorRect(target).center();
    bool hasRun = false;
    QTimer::singleShot(0, &inoutEditor, [&hasRun, &label]() {
        QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (menuOrNull == nullptr)
        {
            return;
        }
        for (QAction* action : menuOrNull->actions())
        {
            if (action->text() == label && action->isEnabled() == true)
            {
                hasRun = true;
                action->trigger();
                break;
            }
        }
        menuOrNull->close();
    });
    if (reason == QContextMenuEvent::Mouse)
    {
        QTest::mousePress(inoutEditor.viewport(), Qt::RightButton, Qt::NoModifier, point);
    }
    QContextMenuEvent event(reason, point, inoutEditor.viewport()->mapToGlobal(point));
    QApplication::sendEvent(inoutEditor.viewport(), &event);
    if (reason == QContextMenuEvent::Mouse)
    {
        QTest::mouseRelease(inoutEditor.viewport(), Qt::RightButton, Qt::NoModifier, point);
    }
    return hasRun;
}

constexpr int32 CALLOUT_TEST_RED_EXCESS = 15;
constexpr int32 WIDE_EDITOR_WIDTH = 1100;
constexpr int32 NARROW_EDITOR_WIDTH = 320;
constexpr int32 EDITOR_HEIGHT = 400;
constexpr int32 FONT_TEST_POINTS = 17;

void FinishHighlighting()
{
    // Qt queues the first highlight and then the coalesced selection update.
    QCoreApplication::processEvents();
    QCoreApplication::processEvents();
}
} // namespace

TEST_CASE("code editing keeps native clipboard selection and undo", "[editor][text]")
{
    CodeEditor editor;
    editor.setPlainText(QStringLiteral("first second"));
    SelectText(editor, 0, 5);
    editor.copy();
    CHECK(QApplication::clipboard()->text() == QStringLiteral("first"));
    editor.cut();
    CHECK(editor.toPlainText() == QStringLiteral(" second"));
    editor.undo();
    CHECK(editor.toPlainText() == QStringLiteral("first second"));
    editor.redo();
    CHECK(editor.toPlainText() == QStringLiteral(" second"));
}

TEST_CASE("selection indentation excludes an end at the next line start", "[editor][text]")
{
    CodeEditor editor;
    const QString original = QStringLiteral("one\ntwo\nthree");
    editor.setPlainText(original);
    SelectText(editor, 0, 8);
    editor.IndentSelection();
    CHECK(editor.toPlainText() == QStringLiteral("    one\n    two\nthree"));
    editor.undo();
    CHECK(editor.toPlainText() == original);
    editor.redo();
    editor.selectAll();
    editor.IndentSelection(true);
    CHECK(editor.toPlainText() == original);
}

TEST_CASE("Tab aligns to a stop and Backtab removes existing indentation", "[editor][text]")
{
    CodeEditor editor;
    editor.setPlainText(QStringLiteral("ab"));
    editor.moveCursor(QTextCursor::End);
    QTest::keyClick(&editor, Qt::Key_Tab);
    CHECK(editor.toPlainText() == QStringLiteral("ab  "));
    editor.setPlainText(QStringLiteral("\tvalue\n  value"));
    editor.selectAll();
    QTest::keyClick(&editor, Qt::Key_Backtab, Qt::ShiftModifier);
    CHECK(editor.toPlainText() == QStringLiteral("value\nvalue"));
    editor.undo();
    CHECK(editor.toPlainText() == QStringLiteral("\tvalue\n  value"));
}

TEST_CASE("newline indentation and committed IME text preserve native undo", "[editor][text][ime]")
{
    CodeEditor editor;
    editor.SetLanguage(CodeLanguage::Slang);
    editor.setPlainText(QStringLiteral("    if (value) {"));
    editor.moveCursor(QTextCursor::End);
    QTest::keyClick(&editor, Qt::Key_Return);
    CHECK(editor.toPlainText() == QStringLiteral("    if (value) {\n        "));
    editor.undo();
    CHECK(editor.toPlainText() == QStringLiteral("    if (value) {"));
    editor.setPlainText({});
    QInputMethodEvent preedit(QStringLiteral("候"), {});
    QApplication::sendEvent(&editor, &preedit);
    CHECK(editor.toPlainText().isEmpty() == true);
    QInputMethodEvent commit;
    const QString text = QString::fromUtf8("文字😀");
    commit.setCommitString(text);
    QApplication::sendEvent(&editor, &commit);
    CHECK(editor.toPlainText() == text);
    editor.undo();
    CHECK(editor.toPlainText().isEmpty() == true);
}

TEST_CASE("line comments preserve indentation and undo as one command", "[editor][text]")
{
    CodeEditor editor;
    editor.SetLanguage(CodeLanguage::Slang);
    const QString original = QStringLiteral("  float value;\n\n\treturn value;");
    editor.setPlainText(original);
    editor.selectAll();
    editor.ToggleLineComment();
    CHECK(editor.toPlainText() == QStringLiteral("  // float value;\n\n\t// return value;"));
    editor.undo();
    CHECK(editor.toPlainText() == original);
    editor.redo();
    editor.selectAll();
    editor.ToggleLineComment();
    CHECK(editor.toPlainText() == original);
    editor.SetLanguage(CodeLanguage::PlainText);
    editor.ToggleLineComment();
    CHECK(editor.toPlainText() == original);
}

TEST_CASE("whole line commands handle selection boundaries and the final line", "[editor][text]")
{
    CodeEditor editor;
    const QString original = QStringLiteral("one\ntwo\nthree");
    editor.setPlainText(original);
    SECTION("duplicate selected lines")
    {
        SelectText(editor, 0, 8);
        editor.DuplicateLines();
        CHECK(editor.toPlainText() == QStringLiteral("one\ntwo\none\ntwo\nthree"));
    }
    SECTION("move selected lines down")
    {
        SelectText(editor, 0, 8);
        editor.MoveLines(true);
        CHECK(editor.toPlainText() == QStringLiteral("three\none\ntwo"));
        editor.MoveLines(false);
        CHECK(editor.toPlainText() == original);
        editor.MoveLines(false);
        CHECK(editor.toPlainText() == original);
        return;
    }
    SECTION("move final line up")
    {
        editor.moveCursor(QTextCursor::End);
        editor.MoveLines(false);
        CHECK(editor.toPlainText() == QStringLiteral("one\nthree\ntwo"));
    }
    SECTION("delete final line")
    {
        editor.moveCursor(QTextCursor::End);
        editor.DeleteLines();
        CHECK(editor.toPlainText() == QStringLiteral("one\ntwo"));
    }
    SECTION("delete middle line")
    {
        editor.GoToLine(2);
        editor.DeleteLines();
        CHECK(editor.toPlainText() == QStringLiteral("one\nthree"));
    }
    SECTION("delete all lines")
    {
        editor.selectAll();
        editor.DeleteLines();
        CHECK(editor.toPlainText().isEmpty() == true);
    }
    editor.undo();
    CHECK(editor.toPlainText() == original);
}

TEST_CASE("read-only code buffers reject all modifying commands", "[editor][text]")
{
    CodeEditor editor;
    editor.SetLanguage(CodeLanguage::Slang);
    const QString original = QStringLiteral("float value;\nreturn value;");
    editor.setPlainText(original);
    editor.selectAll();
    editor.setReadOnly(true);
    editor.IndentSelection();
    editor.IndentSelection(true);
    editor.ToggleLineComment();
    editor.DuplicateLines();
    editor.MoveLines(true);
    editor.DeleteLines();
    QTest::keyClick(&editor, Qt::Key_Return);
    CHECK(editor.toPlainText() == original);
    CHECK(editor.document()->isUndoAvailable() == false);
}

TEST_CASE("Slang lexical state crosses lines and excludes strings from bracket matching", "[editor][text]")
{
    CodeEditor editor;
    editor.SetLanguage(CodeLanguage::Slang);
    editor.setPlainText(
        QStringLiteral("float4 Main() { /* }\nstill comment ] */\n\"} \\\" [\"; // )\nreturn value;\n}"));
    FinishHighlighting();
    const QTextBlock first = editor.document()->firstBlock();
    const QTextBlock second = first.next();
    const QTextBlock third = second.next();
    REQUIRE(first.userData() != nullptr);
    REQUIRE(second.userData() != nullptr);
    REQUIRE(third.userData() != nullptr);
    CHECK(static_cast<CodeBlockData*>(first.userData())->Brackets.size() == 3);
    CHECK(static_cast<CodeBlockData*>(second.userData())->Brackets.isEmpty() == true);
    CHECK(static_cast<CodeBlockData*>(third.userData())->Brackets.isEmpty() == true);
    const int32 commentState = first.userState();
    const CodeBlockData& firstData = *static_cast<CodeBlockData*>(first.userData());
    REQUIRE(firstData.ExcludedRanges.isEmpty() == false);
    CHECK(firstData.ExcludedRanges.constLast().IsOpenEnded);
    CHECK(second.userState() != commentState);
    CHECK(first.layout()->formats().isEmpty() == false);
    editor.GoToLine(5);
    FinishHighlighting();
    REQUIRE(editor.extraSelections().size() == 3);
    CHECK(editor.extraSelections().at(1).cursor.selectedText() == QStringLiteral("}"));
    CHECK(editor.extraSelections().at(2).cursor.selectedText() == QStringLiteral("{"));
    // Removing the opening comment invalidates the following block's state.
    SelectText(editor, 16, 18);
    editor.textCursor().removeSelectedText();
    FinishHighlighting();
    CHECK(editor.document()->firstBlock().userState() != commentState);
    editor.undo();
    FinishHighlighting();
    CHECK(editor.document()->firstBlock().userState() == commentState);
}

TEST_CASE("Slang coloring distinguishes functions, constants and user type names", "[editor][text]")
{
    CodeEditor editor;
    editor.SetLanguage(CodeLanguage::Slang);
    const QString text = QStringLiteral("struct Ray { float3 Origin; };\n"
                                        "Ray Spawn(Ray ray) { return MakeRay(LUDUS_COUNT, ray.Origin); }");
    editor.setPlainText(text);
    FinishHighlighting();
    const auto getColorAt = [&editor, &text](const QString& word, int32 occurrence) {
        int32 position = -1;
        for (int32 index = 0; index <= occurrence; ++index)
        {
            position = static_cast<int32>(text.indexOf(word, position + 1));
        }
        REQUIRE(position >= 0);
        const QTextBlock block = editor.document()->findBlock(position);
        const int32 column = position - block.position();
        for (const QTextLayout::FormatRange& range : block.layout()->formats())
        {
            if (range.start <= column && column < range.start + range.length)
            {
                REQUIRE(range.start == column);
                REQUIRE(range.length == word.size());
                return range.format.foreground().color();
            }
        }
        return QColor();
    };
    const QColor type = getColorAt(QStringLiteral("float3"), 0);
    const QColor keyword = getColorAt(QStringLiteral("return"), 0);
    const QColor function = getColorAt(QStringLiteral("Spawn"), 0);
    const QColor constant = getColorAt(QStringLiteral("LUDUS_COUNT"), 0);
    CHECK(type.isValid() == true);
    CHECK(function.isValid() == true);
    CHECK(constant.isValid() == true);
    // Declared by struct, used as a return type, and used as a parameter type.
    CHECK(getColorAt(QStringLiteral("Ray"), 0) == type);
    CHECK(getColorAt(QStringLiteral("Ray"), 1) == type);
    CHECK(getColorAt(QStringLiteral("Ray"), 2) == type);
    CHECK(getColorAt(QStringLiteral("MakeRay"), 0) == function);
    CHECK(function != type);
    CHECK(function != keyword);
    CHECK(constant != type);
    CHECK(constant != keyword);
    CHECK(constant != function);
    // Parameters, locals and members keep the editor's text color.
    CHECK(getColorAt(QStringLiteral("ray"), 0).isValid() == false);
    CHECK(getColorAt(QStringLiteral("Origin"), 1).isValid() == false);
}

TEST_CASE("switching a lexical profile preserves contents history and selection", "[editor][text]")
{
    CodeEditor editor;
    editor.setPlainText(QStringLiteral("float value"));
    editor.moveCursor(QTextCursor::End);
    editor.insertPlainText(QStringLiteral(";"));
    const int32 position = editor.textCursor().position();
    editor.SetLanguage(CodeLanguage::Slang);
    FinishHighlighting();
    CHECK(editor.textCursor().position() == position);
    CHECK(editor.toPlainText() == QStringLiteral("float value;"));
    editor.SetLanguage(CodeLanguage::PlainText);
    FinishHighlighting();
    CHECK(editor.document()->firstBlock().layout()->formats().isEmpty() == true);
    editor.undo();
    CHECK(editor.toPlainText() == QStringLiteral("float value"));
}

TEST_CASE("find wraps and replace-all is finite and one undo group", "[editor][text][search]")
{
    CodeEditor* editor = new CodeEditor;
    CodeEditorPanel panel(editor);
    editor->setPlainText(QStringLiteral("value VALUE value"));
    TriggerAction(*editor, QStringLiteral("Replace"));
    QLineEdit* findOrNull = panel.findChild<QLineEdit*>(QStringLiteral("codeEditorFind"));
    QLineEdit* replacementOrNull = panel.findChild<QLineEdit*>(QStringLiteral("codeEditorReplacement"));
    QPushButton* replaceOrNull = panel.findChild<QPushButton*>(QStringLiteral("codeEditorReplaceAll"));
    REQUIRE(findOrNull != nullptr);
    REQUIRE(replacementOrNull != nullptr);
    REQUIRE(replaceOrNull != nullptr);
    findOrNull->setText(QStringLiteral("value"));
    replacementOrNull->setText(QStringLiteral("valuevalue"));
    replaceOrNull->click();
    CHECK(editor->toPlainText() == QStringLiteral("valuevalue valuevalue valuevalue"));
    editor->undo();
    CHECK(editor->toPlainText() == QStringLiteral("value VALUE value"));
    editor->moveCursor(QTextCursor::End);
    QTest::keyClick(findOrNull, Qt::Key_Return);
    CHECK(editor->textCursor().selectionStart() == 0);
    CHECK(editor->textCursor().selectedText() == QStringLiteral("value"));
    findOrNull->setText(QStringLiteral("absent"));
    QTest::keyClick(findOrNull, Qt::Key_Return);
    QLabel* statusOrNull = panel.findChild<QLabel*>(QStringLiteral("codeEditorFindStatus"));
    REQUIRE(statusOrNull != nullptr);
    CHECK(statusOrNull->text() == QStringLiteral("No matches"));
    editor->setReadOnly(true);
    findOrNull->setText(QStringLiteral("value"));
    replaceOrNull->click();
    CHECK(editor->toPlainText() == QStringLiteral("value VALUE value"));
}

TEST_CASE("Go to Line prompts once in a standalone or panel code view", "[editor][text][go-to-line]")
{
    const auto exercisePrompt = [](CodeEditor& inoutEditor, bool shouldAccept) {
        const QString original = QStringLiteral("one\ntwo\nthree");
        inoutEditor.setPlainText(original);
        inoutEditor.GoToLine(2);
        const bool isReadOnly = inoutEditor.isReadOnly();
        int32 promptCount = 0;
        bool hasExpectedPrompt = false;
        // Answer each modal prompt, even if a second handler accidentally opens another one.
        QTimer responder;
        QObject::connect(&responder, &QTimer::timeout, &inoutEditor, [&]() {
            QInputDialog* dialogOrNull = qobject_cast<QInputDialog*>(QApplication::activeModalWidget());
            if (dialogOrNull == nullptr)
            {
                return;
            }
            ++promptCount;
            hasExpectedPrompt = dialogOrNull->parentWidget() == &inoutEditor && dialogOrNull->intValue() == 2 &&
                                dialogOrNull->intMinimum() == 1 && dialogOrNull->intMaximum() == 3;
            dialogOrNull->setIntValue(3);
            if (shouldAccept == true)
            {
                dialogOrNull->accept();
            }
            else
            {
                dialogOrNull->reject();
            }
        });
        responder.start();
        TriggerAction(inoutEditor, QStringLiteral("Go to Line"));
        responder.stop();
        CHECK(promptCount == 1);
        CHECK(hasExpectedPrompt == true);
        CHECK(inoutEditor.textCursor().blockNumber() == (shouldAccept == true ? 2 : 1));
        CHECK(inoutEditor.toPlainText() == original);
        CHECK(inoutEditor.isReadOnly() == isReadOnly);
        CHECK(inoutEditor.document()->isUndoAvailable() == false);
    };

    SECTION("read-only generated text without a panel")
    {
        CodeEditor editor;
        editor.setReadOnly(true);
        exercisePrompt(editor, false);
        exercisePrompt(editor, true);
    }
    SECTION("editable source in a panel")
    {
        CodeEditor* editor = new CodeEditor;
        CodeEditorPanel panel(editor);
        exercisePrompt(*editor, true);
    }
}

TEST_CASE("go to line clamps and the gutter grows with the line count", "[editor][text]")
{
    CodeEditor editor;
    editor.setPlainText(QStringLiteral("one\ntwo\nthree"));
    QWidget* gutterOrNull = editor.findChild<QWidget*>(QStringLiteral("codeEditorGutter"));
    REQUIRE(gutterOrNull != nullptr);
    const int32 initialWidth = gutterOrNull->width();
    editor.GoToLine(100);
    CHECK(editor.textCursor().blockNumber() == 2);
    editor.GoToLine(0);
    CHECK(editor.textCursor().blockNumber() == 0);
    editor.setPlainText(QString(100, QLatin1Char('\n')));
    CHECK(gutterOrNull->width() > initialWidth);
    editor.resize(640, 480);
    editor.show();
    FinishHighlighting();
    CHECK(editor.grab().isNull() == false);
}

TEST_CASE("bracket matching rejects mismatched nesting and bounds distant matches", "[editor][text]")
{
    CodeEditor editor;
    editor.SetLanguage(CodeLanguage::Slang);
    SECTION("mismatched nesting")
    {
        editor.setPlainText(QStringLiteral("([)]"));
    }
    SECTION("distant match")
    {
        constexpr int32 DISTANT_BRACKET_CHARACTERS = 40000;
        editor.setPlainText(QLatin1Char('(') + QString(DISTANT_BRACKET_CHARACTERS, QLatin1Char(' ')) +
                            QLatin1Char(')'));
    }
    SelectText(editor, 0, 0);
    FinishHighlighting();
    CHECK(editor.extraSelections().size() == 1);
}

TEST_CASE("diagnostics map scalar columns, points and whole lines into the text", "[editor][text][diagnostics]")
{
    CodeEditor editor;
    editor.SetLanguage(CodeLanguage::Slang);
    // U+1F600 occupies two UTF-16 units but one scalar column.
    editor.setPlainText(QStringLiteral("float a = 1;\n/*\U0001F600*/ bad;\n    return\n\n"));
    editor.SetDiagnostics(
        {
            { .Line = 2, .Column = 7, .Length = 3, .Message = QStringLiteral("undefined identifier 'bad'.") },
            { .Line = 3, .Column = 11, .Severity = CodeDiagnosticSeverity::Warning, .Message = QStringLiteral("eol") },
            { .Line = 1, .Message = QStringLiteral("line only") },
            { .Line = 4, .Message = QStringLiteral("empty line") },
            { .Line = 99, .Message = QStringLiteral("outside") },
            { .Line = 0, .Message = QStringLiteral("no line") },
        },
        true);
    REQUIRE(editor.GetDiagnosticCount() == 4);
    CHECK(editor.GetDiagnosticRange(0).selectedText() == QStringLiteral("bad"));
    CHECK(editor.GetDiagnosticRange(1).hasSelection() == false);
    CHECK(editor.GetDiagnosticRange(1).atBlockEnd() == true);
    CHECK(editor.GetDiagnosticRange(2).selectedText() == QStringLiteral("float a = 1;"));
    CHECK(editor.GetDiagnosticRange(4).isNull() == true);
    FinishHighlighting();
    int32 underlines = 0;
    for (const QTextEdit::ExtraSelection& selection : editor.extraSelections())
    {
        underlines += selection.format.underlineStyle() == QTextCharFormat::WaveUnderline ? 1 : 0;
    }
    // The empty line keeps only its gutter marker; the point underlines its preceding character.
    CHECK(underlines == 3);
    const int32 badStart = editor.GetDiagnosticRange(0).selectionStart();
    CHECK(editor.DescribeDiagnosticsAt(badStart + 1) == QStringLiteral("Error: undefined identifier 'bad'."));
    CHECK(editor.DescribeDiagnosticsAt(badStart - 3).isEmpty() == true);
    CHECK(editor.DescribeDiagnosticsAt(editor.GetDiagnosticRange(1).position() - 1) == QStringLiteral("Warning: eol"));
    CHECK(editor.DescribeLineDiagnostics(3) == QStringLiteral("Error: empty line"));
    editor.GoToLine(2, 7);
    CHECK(editor.textCursor().position() == badStart);
    editor.GoToLine(2, 100);
    CHECK(editor.textCursor().atBlockEnd() == true);
}

TEST_CASE("diagnostics follow edits and go out of date only when text changes", "[editor][text][diagnostics]")
{
    CodeEditor editor;
    editor.SetLanguage(CodeLanguage::Slang);
    editor.setPlainText(QStringLiteral("float v = missing;"));
    editor.SetDiagnostics({{ .Line = 1, .Column = 11, .Length = 7, .Message = QStringLiteral("undefined") }}, true);
    FinishHighlighting();
    // Lexical reformatting reports same-length document changes without editing text.
    editor.SetLanguage(CodeLanguage::PlainText);
    editor.SetLanguage(CodeLanguage::Slang);
    editor.setPalette(QPalette(Qt::black));
    FinishHighlighting();
    CHECK(editor.AreDiagnosticsCurrent() == true);
    QTextCursor cursor(editor.document());
    cursor.insertText(QStringLiteral("// note\n"));
    CHECK(editor.AreDiagnosticsCurrent() == false);
    REQUIRE(editor.GetDiagnosticCount() == 1);
    CHECK(editor.GetDiagnosticRange(0).selectedText() == QStringLiteral("missing"));
    CHECK(editor.GetDiagnosticRange(0).block().blockNumber() == 1);
    CHECK(editor.DescribeLineDiagnostics(1).startsWith(QStringLiteral("Out of date:")) == true);
    FinishHighlighting();
    // An out-of-date report keeps its squiggle, fainter, so the error can still be found.
    bool hasFaintSquiggle = false;
    for (const QTextEdit::ExtraSelection& selection : editor.extraSelections())
    {
        hasFaintSquiggle = hasFaintSquiggle || (selection.format.underlineStyle() == QTextCharFormat::WaveUnderline &&
                                                selection.format.underlineColor().alpha() < 255);
    }
    CHECK(hasFaintSquiggle == true);

    SECTION("a same-length replacement is an edit")
    {
        editor.SetDiagnostics({{ .Line = 2, .Column = 11, .Length = 7, .Message = QStringLiteral("again") }}, true);
        QTextCursor replace(editor.document());
        replace.setPosition(0);
        replace.setPosition(1, QTextCursor::KeepAnchor);
        replace.insertText(QStringLiteral("#"));
        CHECK(editor.AreDiagnosticsCurrent() == false);
    }
    SECTION("replacing the whole text removes the markers")
    {
        editor.setPlainText(QStringLiteral("other file"));
        CHECK(editor.GetDiagnosticCount() == 0);
    }
    SECTION("a report for an earlier version starts out of date")
    {
        editor.SetDiagnostics({{ .Line = 1, .Message = QStringLiteral("old") }}, false);
        CHECK(editor.AreDiagnosticsCurrent() == false);
        editor.SetDiagnostics({}, true);
        CHECK(editor.GetDiagnosticCount() == 0);
        CHECK(editor.DescribeLineDiagnostics(0).isEmpty() == true);
    }
}

TEST_CASE("the caret line's diagnostic message is drawn under the line until that text is edited",
          "[editor][text][diagnostics]")
{
    CodeEditor editor;
    editor.SetLanguage(CodeLanguage::Slang);
    editor.setPlainText(QStringLiteral("float a;\nfloat b = bad;\nfloat c;\nfloat d;"));
    editor.resize(480, 260);
    editor.show();
    editor.SetDiagnostics(
        {{ .Line = 2, .Column = 11, .Length = 3, .Message = QStringLiteral("undefined identifier 'bad'.") }},
        true);
    editor.GoToLine(2, 11);
    FinishHighlighting();
    const QTextCursor nextLine(editor.document()->findBlockByNumber(2));
    const QRect nextLineCursor = editor.cursorRect(nextLine);
    const QRect below(0, nextLineCursor.top(), editor.viewport()->width(), nextLineCursor.height());
    const auto grabBelow = [&editor, &below]() { return editor.viewport()->grab(below).toImage(); };
    const QImage withCallout = grabBelow();
    // The same text with no marker is the reference for what the line below normally looks like.
    editor.SetDiagnostics({}, true);
    FinishHighlighting();
    const QImage plain = grabBelow();
    CHECK(withCallout != plain);
    // A report that is already out of date still explains itself.
    editor.SetDiagnostics(
        {{ .Line = 2, .Column = 11, .Length = 3, .Message = QStringLiteral("undefined identifier 'bad'.") }},
        false);
    FinishHighlighting();
    CHECK(grabBelow() != plain);
    // Typing on that line makes way: the message describes text that is being replaced.
    editor.GoToLine(2, 11);
    QTextCursor cursor = editor.textCursor();
    cursor.insertText(QStringLiteral("x"));
    FinishHighlighting();
    CHECK(grabBelow() == plain);
    // Another line has no message to show.
    editor.SetDiagnostics(
        {{ .Line = 2, .Column = 11, .Length = 3, .Message = QStringLiteral("undefined identifier 'bad'.") }},
        true);
    editor.GoToLine(4, 1);
    FinishHighlighting();
    CHECK(editor.viewport()->grab(below).toImage() == plain);
}

TEST_CASE("the diagnostic callout reserves its full height below its line and leaves the lines below alone",
          "[editor][text][diagnostics]")
{
    CodeEditor editor;
    editor.SetLanguage(CodeLanguage::Slang);
    editor.setPlainText(
        QStringLiteral("float a;\nSampleLight(scene=scene, queries=queries);\nSampleLight(scene=scene);\n}\n"));
    const QList<CodeDiagnostic> diagnostics{
        {
            .Line = 2,
            .Column = 1,
            .Length = 11,
            .Message = QStringLiteral(
                "error LUSL0510 no matching overload; none of the 4 overloads of 'SampleLight' accept these arguments"),
        },
    };
    const auto nextLineTop = [&editor]() {
        return editor.cursorRect(QTextCursor(editor.document()->findBlockByNumber(2))).top();
    };
    const auto lineHeight = [&editor]() {
        return editor.cursorRect(QTextCursor(editor.document()->findBlockByNumber(2))).height();
    };

    SECTION("a wide editor shows the message on one line")
    {
        editor.resize(WIDE_EDITOR_WIDTH, EDITOR_HEIGHT);
    }
    SECTION("a narrow editor wraps the message onto several lines")
    {
        editor.resize(NARROW_EDITOR_WIDTH, EDITOR_HEIGHT);
    }
    editor.show();
    FinishHighlighting();
    editor.GoToLine(4, 1);
    FinishHighlighting();
    const int32 plainTop = nextLineTop();
    const int32 height = lineHeight();

    editor.SetDiagnostics(diagnostics, true);
    editor.GoToLine(2, 1);
    FinishHighlighting();
    const int32 reservedTop = nextLineTop();
    // The lines below moved down by the callout, which is taller than the line it follows.
    CHECK(reservedTop - plainTop > height);

    // The callout fills the reserved space and stops above the next source line.
    const QImage image = editor.viewport()->grab().toImage();
    const qreal ratio = image.devicePixelRatio();
    const auto isCalloutFill = [&image, ratio](int32 x, int32 y) {
        const QColor colour = image.pixelColor(qRound(x * ratio), qRound(y * ratio));
        return colour.red() > colour.green() + CALLOUT_TEST_RED_EXCESS;
    };
    bool hasCalloutAboveNextLine = false;
    for (int32 y = plainTop; y < reservedTop; ++y)
    {
        for (int32 x = 0; x < editor.viewport()->width(); ++x)
        {
            hasCalloutAboveNextLine = hasCalloutAboveNextLine || isCalloutFill(x, y);
        }
    }
    CHECK(hasCalloutAboveNextLine == true);
    // Compare the next two source lines with the same lines drawn without a callout. Their colors cannot tell the two
    // apart: Windows' subpixel text smoothing gives glyph edges a red fringe too.
    const int32 nextLinesHeight = 2 * height;
    REQUIRE(reservedTop + nextLinesHeight <= editor.viewport()->height());
    const QRect nextLinesArea(0, reservedTop, editor.viewport()->width(), nextLinesHeight);
    const QImage nextLinesWithCallout = editor.viewport()->grab(nextLinesArea).toImage();

    // Moving the caret off the line gives the space back.
    editor.GoToLine(4, 1);
    FinishHighlighting();
    CHECK(nextLineTop() == plainTop);

    // The caret waits above both lines, so neither has the caret line's highlight.
    editor.SetDiagnostics({}, true);
    editor.GoToLine(1, 1);
    FinishHighlighting();
    const QRect plainLinesArea(0, nextLineTop(), editor.viewport()->width(), nextLinesHeight);
    CHECK(nextLinesWithCallout == editor.viewport()->grab(plainLinesArea).toImage());
}

TEST_CASE("the diagnostic callout bounds an aggregated report to the caret line", "[editor][text][diagnostics]")
{
    CodeEditor editor;
    editor.SetLanguage(CodeLanguage::Slang);
    QString source = QStringLiteral("float a;\nSampleLight(scene, ray);\n");
    constexpr int32 FOLLOWING_LINES = 40;
    for (int32 index = 0; index < FOLLOWING_LINES; ++index)
    {
        source += QStringLiteral("float next;\n");
    }
    editor.setPlainText(source);

    QStringList report;
    constexpr int32 REPORT_COUNT = 12;
    for (int32 index = 0; index < REPORT_COUNT; ++index)
    {
        const int32 line = index < 2 ? 2 : index + 10;
        report.append(QStringLiteral("main_shaders/slab.luslh:%1:%2: error: LUSL0562 problem %3")
                          .arg(line)
                          .arg(index + 2)
                          .arg(index + 1));
    }
    const QString aggregate = QStringLiteral("main_shaders/trace.lusl: ") + report.join(QChar::LineFeed);

    SECTION("wide")
    {
        editor.resize(WIDE_EDITOR_WIDTH, EDITOR_HEIGHT);
    }
    SECTION("narrow")
    {
        editor.resize(NARROW_EDITOR_WIDTH, EDITOR_HEIGHT);
    }
    editor.show();
    FinishHighlighting();
    editor.GoToLine(4, 1);
    FinishHighlighting();
    const auto nextLineTop = [&editor]() {
        return editor.cursorRect(QTextCursor(editor.document()->findBlockByNumber(2))).top();
    };
    const int32 plainTop = nextLineTop();
    editor.SetDiagnostics({{ .Line = 2, .Column = 2, .Length = 5, .Message = aggregate }}, true);
    editor.GoToLine(2, 2);
    FinishHighlighting();
    const int32 reserved = nextLineTop() - plainTop;
    constexpr int32 MAXIMUM_RESERVED_LINES = 8;
    CHECK(reserved > 0);
    CHECK(reserved <= editor.fontMetrics().lineSpacing() * MAXIMUM_RESERVED_LINES);
    CHECK(editor.GetDiagnosticCount() == 1);
    CHECK(editor.DescribeLineDiagnostics(1).contains(aggregate) == true);

    // Hovering the callout returns the complete original report.
    const QFontMetrics metrics(editor.font());
    const QRect caret = editor.cursorRect(editor.textCursor());
    bool hasFullTooltip = false;
    for (int32 y = caret.bottom() + 1; y < nextLineTop(); ++y)
    {
        for (int32 x = 0; x < editor.viewport()->width(); x += qMax(1, metrics.averageCharWidth()))
        {
            const QPoint point(x, y);
            QToolTip::hideText();
            QHelpEvent help(QEvent::ToolTip, point, editor.viewport()->mapToGlobal(point));
            QCoreApplication::sendEvent(editor.viewport(), &help);
            if (QToolTip::text().contains(report.last().toHtmlEscaped()) == true)
            {
                hasFullTooltip = true;
                break;
            }
        }
        if (hasFullTooltip == true)
        {
            break;
        }
    }
    CHECK(hasFullTooltip == true);
    QToolTip::hideText();

    // A single very long message is bounded too.
    const QString longMessage =
        QStringLiteral("A long diagnostic explanation ").repeated(static_cast<qsizetype>(REPORT_COUNT) * REPORT_COUNT);
    editor.SetDiagnostics({{ .Line = 2, .Column = 2, .Length = 5, .Message = longMessage }}, true);
    editor.GoToLine(2, 2);
    FinishHighlighting();
    CHECK(nextLineTop() - plainTop > 0);
    CHECK(nextLineTop() - plainTop <= metrics.lineSpacing() * MAXIMUM_RESERVED_LINES);
    CHECK(editor.DescribeLineDiagnostics(1).contains(longMessage.trimmed()) == true);

    editor.GoToLine(3, 1);
    editor.SetDiagnostics({}, true);
    FinishHighlighting();
}

TEST_CASE("the diagnostic callout text keeps this line's messages and says how many are hidden",
          "[editor][text][diagnostics][code-callout]")
{
    const QFont font;
    constexpr int32 WIDTH = 1000;
    constexpr int32 LINE = 106;
    constexpr int32 OTHER_LINE = 118;
    const QString aggregate =
        QStringLiteral("main_shaders/trace.lusl: main_shaders/slab.luslh:106:22: error: LUSL0562 first problem\n"
                       "main_shaders/slab.luslh:118:25: error: LUSL0562 second problem\n"
                       "main_shaders/slab.luslh:106:29: error: LUSL0562 third problem\n"
                       "main_shaders/slab.luslh:118:32: warning: LUSL0562 fourth problem");
    const CodeDiagnosticCalloutText first = MakeCodeDiagnosticCalloutText({aggregate}, LINE, 1, font, WIDTH);
    CHECK(first.Text.contains(QStringLiteral("error: LUSL0562 first problem")) == true);
    CHECK(first.Text.contains(QStringLiteral("error: LUSL0562 third problem")) == true);
    CHECK(first.Text.contains(QStringLiteral("second problem")) == false);
    CHECK(first.Text.contains(QStringLiteral("slab.luslh")) == false);
    CHECK(first.Text.endsWith(QStringLiteral("+2 more, see Error List")) == true);

    const CodeDiagnosticCalloutText other = MakeCodeDiagnosticCalloutText({aggregate}, OTHER_LINE, 1, font, WIDTH);
    CHECK(other.Text.contains(QStringLiteral("second problem")) == true);
    CHECK(other.Text.contains(QStringLiteral("fourth problem")) == true);
    CHECK(other.Text.contains(QStringLiteral("first problem")) == false);

    const CodeDiagnosticCalloutText plain = MakeCodeDiagnosticCalloutText({QStringLiteral("expected"),
                                                                           QStringLiteral("repair"),
                                                                           QStringLiteral("third"),
                                                                           QStringLiteral("fourth"),
                                                                           QStringLiteral("fifth")},
                                                                          LINE,
                                                                          1,
                                                                          font,
                                                                          WIDTH);
    CHECK(plain.Text.endsWith(QStringLiteral("+2 more, see Error List")) == true);

    constexpr int32 NARROW_WIDTH = 240;
    const QString longMessage = QStringLiteral("unbroken").repeated(WIDTH);
    const CodeDiagnosticCalloutText shortened =
        MakeCodeDiagnosticCalloutText({longMessage}, LINE, 1, font, NARROW_WIDTH);
    CHECK(shortened.Text.contains(QStringLiteral("Message shortened, see Error List")) == true);
    CHECK(shortened.Size.width() <= NARROW_WIDTH);
    constexpr int32 MAXIMUM_LINES = 6;
    CHECK(shortened.Text.split(QChar::LineFeed).size() <= MAXIMUM_LINES);

    const CodeDiagnosticCalloutText shortMessage =
        MakeCodeDiagnosticCalloutText({QStringLiteral("short message")}, LINE, 1, font, WIDTH);
    CHECK(shortMessage.Text == QStringLiteral("short message"));
}

TEST_CASE("diagnostic hover shows escaped messages over text and gutter", "[editor][text][diagnostics]")
{
    CodeEditor editor;
    editor.setPlainText(QStringLiteral("vector<float, 3> v = bad;\nfine"));
    editor.SetDiagnostics({
    {
        .Line = 1,
        .Column = 22,
        .Length = 3,
        .Message = QStringLiteral("vector<float, 3> & bad"),
    }},
                          true);
    editor.resize(640, 480);
    editor.show();
    FinishHighlighting();
    QTextCursor inside(editor.document());
    inside.setPosition(22);
    const QRect caret = editor.cursorRect(inside);
    QHelpEvent textHelp(QEvent::ToolTip, caret.center(), editor.viewport()->mapToGlobal(caret.center()));
    QCoreApplication::sendEvent(editor.viewport(), &textHelp);
    CHECK(QToolTip::text().contains(QStringLiteral("vector&lt;float, 3&gt; &amp; bad")) == true);
    QToolTip::hideText();
    QWidget* gutterOrNull = editor.findChild<QWidget*>(QStringLiteral("codeEditorGutter"));
    REQUIRE(gutterOrNull != nullptr);
    const QPoint line(gutterOrNull->width() / 2, caret.center().y());
    QHelpEvent gutterHelp(QEvent::ToolTip, line, gutterOrNull->mapToGlobal(line));
    QCoreApplication::sendEvent(gutterOrNull, &gutterHelp);
    CHECK(QToolTip::text().contains(QStringLiteral("Error: vector&lt;float")) == true);
    QToolTip::hideText();
    const QPoint below(gutterOrNull->width() / 2,
                       editor.cursorRect(QTextCursor(editor.document()->lastBlock())).center().y());
    QHelpEvent emptyHelp(QEvent::ToolTip, below, gutterOrNull->mapToGlobal(below));
    QCoreApplication::sendEvent(gutterOrNull, &emptyHelp);
    CHECK(emptyHelp.isAccepted() == false);
    CHECK(editor.grab().isNull() == false);
}

TEST_CASE("shader-size text input records an offscreen latency baseline", "[.benchmark][editor][text]")
{
    CodeEditor editor;
    editor.SetLanguage(CodeLanguage::Slang);
    QString source;
    SECTION("many ordinary lines")
    {
        const QString line = QStringLiteral("float4 Shade(float4 value) { return value; }\n");
        while (source.size() + line.size() <= RenderGraphDocument::MAX_FILE_BYTES)
        {
            source += line;
        }
    }
    SECTION("one long line")
    {
        source = QString(RenderGraphDocument::MAX_FILE_BYTES - 1, QLatin1Char('x'));
    }
    editor.resize(800, 600);
    editor.setPlainText(source);
    editor.show();
    editor.GoToLine(editor.blockCount() / 2);
    editor.moveCursor(QTextCursor::EndOfBlock);
    FinishHighlighting();
    constexpr int32 SAMPLE_COUNT = 20;
    QVector<int64> samples;
    for (int32 sample = 0; sample < SAMPLE_COUNT; ++sample)
    {
        QElapsedTimer timer;
        timer.start();
        editor.insertPlainText(QStringLiteral("x"));
        FinishHighlighting();
        samples.append(timer.nsecsElapsed());
        editor.undo();
        FinishHighlighting();
    }
    std::sort(samples.begin(), samples.end());
    INFO("Offscreen synthetic baseline; includes Qt event processing, excludes native input/compositor latency.");
    INFO("System: " << QSysInfo::prettyProductName().toStdString() << " / "
                    << QSysInfo::currentCpuArchitecture().toStdString() << "; Qt " << qVersion());
    INFO("Characters=" << source.size() << ", blocks=" << editor.blockCount() << ", edit nanoseconds p50="
                       << samples.at(SAMPLE_COUNT / 2) << ", p95=" << samples.at(SAMPLE_COUNT - 1));
    CHECK(editor.toPlainText().compare(source) == 0);
}

TEST_CASE("plain Qt long-line input records the comparison baseline", "[.benchmark][editor][text]")
{
    QPlainTextEdit editor;
    editor.setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    editor.setLineWrapMode(QPlainTextEdit::NoWrap);
    const QString source(RenderGraphDocument::MAX_FILE_BYTES - 1, QLatin1Char('x'));
    editor.resize(800, 600);
    editor.setPlainText(source);
    editor.show();
    editor.moveCursor(QTextCursor::End);
    FinishHighlighting();
    constexpr int32 SAMPLE_COUNT = 20;
    QVector<int64> samples;
    for (int32 sample = 0; sample < SAMPLE_COUNT; ++sample)
    {
        QElapsedTimer timer;
        timer.start();
        editor.insertPlainText(QStringLiteral("x"));
        FinishHighlighting();
        samples.append(timer.nsecsElapsed());
        editor.undo();
        FinishHighlighting();
    }
    std::sort(samples.begin(), samples.end());
    INFO("Plain Qt comparison, same font and NoWrap, characters=" << source.size() << ", nanoseconds p50="
                                                                  << samples.at(SAMPLE_COUNT / 2)
                                                                  << ", p95=" << samples.at(SAMPLE_COUNT - 1));
    CHECK(editor.toPlainText().compare(source) == 0);
}

TEST_CASE("native shortcut dispatch reaches the shared find command", "[editor][text][keyboard]")
{
    CodeEditor editor;
    QSignalSpy requested(&editor, &CodeEditor::FindRequested);
    editor.show();
    editor.activateWindow();
    editor.setFocus();
    FinishHighlighting();
    QTest::keySequence(&editor, QKeySequence(QKeySequence::Find));
    CHECK(requested.count() == 1);
}

TEST_CASE("presentation preferences preserve source selection and undo", "[editor][text][presentation]")
{
    CodeEditor* editor = new CodeEditor;
    CodeEditorPanel panel(editor);
    for (const QString& family : QFontDatabase::families())
    {
        if (QFontDatabase::isFixedPitch(family) == true)
        {
            CHECK(QFontInfo(editor->font()).fixedPitch() == true);
            break;
        }
    }
    editor->setPlainText(QStringLiteral("    float4 Color();"));
    SelectText(*editor, 4, 10);
    editor->insertPlainText(QStringLiteral("float3"));
    const QTextCursor selection = editor->textCursor();
    const QString text = editor->toPlainText();
    editor->SetFontPointSize(18);
    editor->SetWordWrap(true);
    editor->SetIndentGuidesVisible(false);
    CHECK(editor->toPlainText() == text);
    CHECK(editor->textCursor().position() == selection.position());
    CHECK(editor->CanUndo() == true);
    QSpinBox* size = panel.findChild<QSpinBox*>(QStringLiteral("codeEditorTextSize"));
    REQUIRE(size != nullptr);
    CHECK(size->value() == 18);
    CHECK(editor->lineWrapMode() == QPlainTextEdit::WidgetWidth);
    CodeEditor reopened;
    CHECK(reopened.font().pointSize() == 18);
    CHECK(reopened.lineWrapMode() == QPlainTextEdit::WidgetWidth);
    CHECK(reopened.property("indentGuidesVisible").toBool() == false);
    editor->SetFontPointSize(1000);
    CHECK(editor->font().pointSize() == CodeEditor::MAXIMUM_FONT_POINTS);
    TriggerAction(*editor, QStringLiteral("Reset Text Size"));
    CHECK(size->value() == CodeEditor::DEFAULT_FONT_POINTS);
    editor->Undo();
    CHECK(editor->toPlainText() == QStringLiteral("    float4 Color();"));
    editor->SetWordWrap(false);
    editor->SetIndentGuidesVisible(true);
}

TEST_CASE("an installed fixed-width font is chosen from the strip and kept for later views", "[editor][text][font]")
{
    const QString preference = QStringLiteral("codeEditor/fontFamily");
    QSettings().remove(preference);
    CodeEditor* editor = new CodeEditor;
    CodeEditorPanel panel(editor);
    editor->setPlainText(QStringLiteral("\tfloat4 Color();"));
    editor->SetFontPointSize(FONT_TEST_POINTS);
    CHECK(editor->GetFontFamily().isEmpty() == true);
    const QString systemFamily = editor->font().family();

    const QToolButton* button = panel.findChild<QToolButton*>(QStringLiteral("codeEditorFont"));
    REQUIRE(button != nullptr);
    QMenu* menu = button->menu();
    REQUIRE(menu != nullptr);
    const auto findChoice = [menu](const QString& family) -> QAction* {
        for (QAction* action : menu->actions())
        {
            if (action->isSeparator() == false && action->data().toString() == family)
            {
                return action;
            }
        }
        return nullptr;
    };
    Q_EMIT menu->aboutToShow();
    REQUIRE(findChoice(QString()) != nullptr);
    CHECK(findChoice(QString())->isChecked() == true);
    const QStringList families = CodeEditor::GetFixedPitchFontFamilies();
    for (const QString& family : families)
    {
        CHECK(QFontDatabase::isFixedPitch(family) == true);
        CHECK(findChoice(family) != nullptr);
    }

    // Hosts without a second fixed-width font still check the default and the rejections below.
    for (const QString& family : families)
    {
        if (family == systemFamily)
        {
            continue;
        }
        INFO("Chosen family: " << family.toStdString());
        findChoice(family)->trigger();
        CHECK(editor->GetFontFamily() == family);
        CHECK(editor->font().family() == family);
        CHECK(editor->font().pointSize() == FONT_TEST_POINTS);
        CHECK(editor->toPlainText() == QStringLiteral("\tfloat4 Color();"));
        CHECK(editor->CanUndo() == false);
        CHECK(button->toolTip().contains(family) == true);
        const CodeEditor reopened;
        CHECK(reopened.GetFontFamily() == family);
        CHECK(reopened.font().family() == family);
        Q_EMIT menu->aboutToShow();
        REQUIRE(findChoice(QString()) != nullptr);
        CHECK(findChoice(family)->isChecked() == true);
        findChoice(QString())->trigger();
        CHECK(editor->font().family() == systemFamily);
        CHECK(QSettings().contains(preference) == false);
        break;
    }

    // A family that is not installed changes nothing, and a saved one waits for its return.
    const QString missing = QStringLiteral("Ludus Missing Test Font");
    CHECK(editor->SetFontFamily(missing) == false);
    CHECK(editor->font().family() == systemFamily);
    CHECK(QSettings().contains(preference) == false);
    QSettings().setValue(preference, missing);
    const CodeEditor fallback;
    CHECK(fallback.GetFontFamily().isEmpty() == true);
    CHECK(fallback.font().family() == systemFamily);
    CHECK(QSettings().value(preference).toString() == missing);
    // Columns align only when every advance is equal, so a proportional family is refused.
    for (const QString& family : QFontDatabase::families())
    {
        if (QFontDatabase::isFixedPitch(family) == false && QFontDatabase::isPrivateFamily(family) == false)
        {
            CHECK(editor->SetFontFamily(family) == false);
            break;
        }
    }
    QSettings().remove(preference);
    editor->SetFontPointSize(CodeEditor::DEFAULT_FONT_POINTS);
}

TEST_CASE("diagnostic navigation orders unsorted messages and wraps without changing text",
          "[editor][text][diagnostics]")
{
    CodeEditor* editor = new CodeEditor;
    CodeEditorPanel panel(editor);
    editor->setPlainText(QStringLiteral("one\ntwo\nthree"));
    editor->SetDiagnostics({{3, 1, 1, CodeDiagnosticSeverity::Warning, QStringLiteral("third")},
                            {1, 2, 1, CodeDiagnosticSeverity::Error, QStringLiteral("first")}},
                           true);
    editor->GoToLine(1);
    editor->GoToDiagnostic();
    CHECK(editor->textCursor().selectionStart() == 1);
    editor->GoToDiagnostic();
    CHECK(editor->textCursor().blockNumber() == 2);
    editor->GoToDiagnostic();
    CHECK(editor->textCursor().selectionStart() == 1);
    editor->GoToDiagnostic(true);
    CHECK(editor->textCursor().blockNumber() == 2);
    editor->insertPlainText(QStringLiteral("changed"));
    QPushButton* issues = panel.findChild<QPushButton*>(QStringLiteral("codeEditorDiagnostics"));
    REQUIRE(issues != nullptr);
    CHECK(issues->text().contains(QStringLiteral("stale")) == true);
    editor->SetDiagnostics({}, true);
    CHECK(issues->isEnabled() == false);
}

TEST_CASE("automatic bracket pairs respect comments strings and native undo", "[editor][text][keyboard]")
{
    CodeEditor editor;
    editor.SetLanguage(CodeLanguage::Slang);
    QTest::keyClicks(&editor, QStringLiteral("("));
    CHECK(editor.toPlainText() == QStringLiteral("()"));
    CHECK(editor.textCursor().position() == 1);
    editor.Undo();
    CHECK(editor.toPlainText().isEmpty() == true);
    editor.Redo();
    SelectText(editor, 1, 1);
    QTest::keyClick(&editor, Qt::Key_Backspace);
    CHECK(editor.toPlainText().isEmpty() == true);
    QTest::keyClicks(&editor, QStringLiteral("[]"));
    CHECK(editor.toPlainText() == QStringLiteral("[]"));
    CHECK(editor.textCursor().position() == 2);
    for (const QString& prefix :
         {QStringLiteral("// comment "), QStringLiteral("/* comment "), QStringLiteral("\"string ")})
    {
        editor.setPlainText(prefix);
        editor.moveCursor(QTextCursor::End);
        QTest::keyClicks(&editor, QStringLiteral("("));
        CHECK(editor.toPlainText() == prefix + QStringLiteral("("));
    }
    editor.setPlainText(QStringLiteral("\"closed\" "));
    editor.moveCursor(QTextCursor::End);
    QTest::keyClicks(&editor, QStringLiteral("{"));
    CHECK(editor.toPlainText() == QStringLiteral("\"closed\" {}"));
    QTest::keyClick(&editor, Qt::Key_Return);
    CHECK(editor.toPlainText() == QStringLiteral("\"closed\" {\n    \n}"));
    CHECK(editor.textCursor().blockNumber() == 1);
    CHECK(editor.textCursor().positionInBlock() == 4);
    editor.Undo();
    CHECK(editor.toPlainText() == QStringLiteral("\"closed\" {}"));
    editor.setReadOnly(true);
    const QString before = editor.toPlainText();
    QTest::keyClicks(&editor, QStringLiteral("("));
    CHECK(editor.toPlainText() == before);
}

TEST_CASE("the source context menu acts on the text under the pointer", "[editor][text][context-menu]")
{
    const QString source = QStringLiteral("alpha beta\ngamma delta\n");
    const int32 inBeta = static_cast<int32>(source.indexOf(QStringLiteral("beta"))) + 2;
    const int32 inDelta = static_cast<int32>(source.indexOf(QStringLiteral("delta"))) + 2;
    const QString duplicate = QStringLiteral("Duplicate Lines");
    // The two menus are built separately: one for a document that owns the history, one for a plain view.
    const bool hasDocumentHistory = GENERATE(false, true);
    CAPTURE(hasDocumentHistory);
    CodeEditor editor;
    editor.resize(WIDE_EDITOR_WIDTH, EDITOR_HEIGHT);
    editor.setPlainText(source);
    editor.SetDocumentHistory(hasDocumentHistory);
    editor.show();
    editor.setFocus();
    FinishHighlighting();
    SelectText(editor, 0, 0);

    SECTION("a right click moves the caret there first")
    {
        REQUIRE(RunMenuCommandAt(editor, inDelta, QContextMenuEvent::Mouse, duplicate) == true);
        CHECK(editor.toPlainText() == QStringLiteral("alpha beta\ngamma delta\ngamma delta\n"));
    }
    SECTION("a right click inside the selection keeps it")
    {
        SelectText(editor, 0, static_cast<int32>(source.indexOf(QLatin1Char('\n'))));
        REQUIRE(RunMenuCommandAt(editor, inBeta, QContextMenuEvent::Mouse, QStringLiteral("Find")) == true);
        CHECK(editor.textCursor().selectedText() == QStringLiteral("alpha beta"));
    }
    SECTION("a right click outside the selection replaces it with the caret")
    {
        SelectText(editor, 0, static_cast<int32>(source.indexOf(QLatin1Char('\n'))));
        REQUIRE(RunMenuCommandAt(editor, inDelta, QContextMenuEvent::Mouse, QStringLiteral("Find")) == true);
        CHECK(editor.textCursor().hasSelection() == false);
        CHECK(editor.textCursor().position() == inDelta);
    }
    SECTION("the menu key keeps the caret and acts there")
    {
        REQUIRE(RunMenuCommandAt(editor, inDelta, QContextMenuEvent::Keyboard, duplicate) == true);
        CHECK(editor.toPlainText() == QStringLiteral("alpha beta\nalpha beta\ngamma delta\n"));
    }
}
