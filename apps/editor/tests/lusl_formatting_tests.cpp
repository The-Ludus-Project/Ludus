// Format Selection or Statement and Format Document on LUSL drafts (shader formatting SF6): cursor
// identity through the edit, Undo, Redo and a second view, the repair menu, folds, and both keymaps.

#include "focus_fixture.h"
#include "internal/code_document_controller.h"
#include "internal/code_editor.h"
#include "internal/code_file_document.h"
#include "internal/code_keymap.h"
#include "internal/code_multi_cursor.h"
#include "internal/code_structure_view.h"
#include "internal/code_syntax_service.h"
#include "internal/code_whitespace_map.h"
#include "internal/lusl_formatting.h"

#include <ludus/foundation/base/core.h>

#include <ludus/tooling/shader_language/format_style.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <QAction>
#include <QFile>
#include <QMenu>
#include <QProcess>
#include <QScrollBar>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextDocument>

using namespace ludus::editor;
using namespace ludus::foundation;

namespace
{
/// The statement of docs/architecture/shader-formatting.md, "The authoring test".
const QString SAMPLE_KNIFE =
    QStringLiteral("    const bool hasValidSensorFootprint = TryComputeSensorFootprint(\n"
                   "        launch, float32x2(0), extent,\n"
                   "        out visibleSensorMinWorld, out visibleSensorMaxWorld, out visibleSensorAreaWorld);\n");
const QString SAMPLE_KNIFE_FORMATTED =
    QStringLiteral("    const bool hasValidSensorFootprint = TryComputeSensorFootprint(launch, float32x2(0), extent,\n"
                   "                                                                   out visibleSensorMinWorld, out "
                   "visibleSensorMaxWorld,\n"
                   "                                                                   out visibleSensorAreaWorld);\n");

/// One view of a file document with the Undo and Redo wiring of CodeDocumentTab.
struct View final
{
    explicit View(CodeFileDocument& inoutHost) : Controller(Editor)
    {
        Editor.SetLanguage(CodeLanguage::Lusl);
        Editor.SetFormatSelectionUnavailableReason({});
        Editor.SetCanFormat(true);
        Controller.Bind(&inoutHost);
        QObject::connect(&Editor, &CodeEditor::UndoRequested, &Controller, [this, &inoutHost]() {
            restore(inoutHost, false);
        });
        QObject::connect(&Editor, &CodeEditor::RedoRequested, &Controller, [this, &inoutHost]() {
            restore(inoutHost, true);
        });
        QObject::connect(&Editor, &CodeEditor::FormatSelectionRequested, &Controller, [this]() { FormatSelection(); });
        QObject::connect(&Editor, &CodeEditor::FormatRequested, &Controller, [this]() {
            Message = FormatLuslDocument(Controller, Root, Path, Cache);
        });
    }

    void FormatSelection()
    {
        Message = FormatLuslSelection(Editor, Controller, Root, Path, Cache);
    }

    void Select(int32 anchor, int32 caret)
    {
        QTextCursor cursor(Editor.document());
        cursor.setPosition(anchor);
        cursor.setPosition(caret, QTextCursor::KeepAnchor);
        Editor.setTextCursor(cursor);
    }

    [[nodiscard]] QMenu* FindRepairMenu() const
    {
        for (QMenu* menu : Editor.findChildren<QMenu*>(QStringLiteral("codeEditorFormatRepair")))
        {
            if (menu->isVisible() == true)
            {
                return menu;
            }
        }
        return nullptr;
    }

    CodeEditor Editor;
    CodeDocumentController Controller;
    LuslFormatCache Cache;
    QString Root;
    QString Path;
    QString Message;

private:
    void restore(CodeFileDocument& inoutHost, bool shouldRedo)
    {
        QList<CodeTextSelection> selections;
        if ((shouldRedo == true ? inoutHost.Redo(selections) : inoutHost.Undo(selections)) == true)
        {
            Controller.Synchronize(true);
            Controller.RestoreSelectionSet({selections.constData(), static_cast<usize>(selections.size())});
        }
    }
};

/// A draft loaded from disk, so its history, line endings and selection sets are the production ones.
class Draft final
{
public:
    explicit Draft(const QString& text)
    {
        REQUIRE(mProject.isValid() == true);
        const QString path = mProject.filePath(QStringLiteral("test.lusl"));
        QFile file(path);
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        const QByteArray bytes = text.toUtf8();
        REQUIRE(file.write(bytes) == bytes.size());
        file.close();
        CodeFileLoadResult loaded = LoadCodeFile(path);
        mHost.reset(new CodeFileDocument(Move(loaded), 1));
    }

    [[nodiscard]] CodeFileDocument& GetHost()
    {
        return *mHost;
    }

    [[nodiscard]] QByteArray GetText() const
    {
        const CodeDocumentSnapshot snapshot = mHost->GetSnapshot();
        return QByteArray(snapshot.Text.GetDataOrNull(), static_cast<isize>(snapshot.Text.GetSize()));
    }

private:
    QTemporaryDir mProject;
    QScopedPointer<CodeFileDocument> mHost;
};

/// The text of each cursor's selection, or the word at a caret with `|` at the caret, primary first.
[[nodiscard]] QStringList DescribeCursors(const CodeEditor& editor)
{
    const QString text = editor.toPlainText();
    QList<CodeSecondaryCursor> cursors = {
        { .Anchor = editor.textCursor().anchor(), .Caret = editor.textCursor().position() }};
    cursors.append(editor.GetMultiCursor().GetSecondaryCursors());
    const auto isWord = [&text](int32 position) {
        return position >= 0 && position < text.size() &&
               (text.at(position).isLetterOrNumber() == true || text.at(position) == QLatin1Char('_'));
    };
    QStringList described;
    for (const CodeSecondaryCursor& cursor : cursors)
    {
        if (cursor.Anchor != cursor.Caret)
        {
            described.append((cursor.Anchor > cursor.Caret ? QStringLiteral("<") : QStringLiteral(">")) +
                             text.sliced(cursor.Start(), cursor.End() - cursor.Start()));
            continue;
        }
        int32 start = cursor.Caret;
        while (isWord(start - 1) == true)
        {
            --start;
        }
        int32 end = cursor.Caret;
        while (isWord(end) == true)
        {
            ++end;
        }
        described.append(text.sliced(start, cursor.Caret - start) + QLatin1Char('|') +
                         text.sliced(cursor.Caret, end - cursor.Caret));
    }
    return described;
}

struct MarkedText final
{
    QString Text;
    int32 Anchor = -1;
    int32 Caret = -1;
};

/// Read `[` as the anchor and `|` as the caret. A caret alone has no anchor mark.
[[nodiscard]] MarkedText ReadMarks(const QString& marked)
{
    MarkedText result;
    for (const QChar character : marked)
    {
        if (character == QLatin1Char('['))
        {
            result.Anchor = static_cast<int32>(result.Text.size());
        }
        else if (character == QLatin1Char('|'))
        {
            result.Caret = static_cast<int32>(result.Text.size());
        }
        else
        {
            result.Text += character;
        }
    }
    result.Anchor = result.Anchor < 0 ? result.Caret : result.Anchor;
    return result;
}

void RequireMapped(const QString& before, const QString& after)
{
    INFO("before:\n" << before.toStdString() << "\nafter:\n" << after.toStdString());
    const MarkedText from = ReadMarks(before);
    const MarkedText to = ReadMarks(after);
    CodeWhitespaceMap map;
    REQUIRE(CodeWhitespaceMap::Make(from.Text, to.Text, map) == true);
    const CodeSecondaryCursor mapped = map.MapSelection({ .Anchor = from.Anchor, .Caret = from.Caret });
    CHECK(mapped.Anchor == to.Anchor);
    CHECK(mapped.Caret == to.Caret);
    QString edited = from.Text;
    const QList<CodeRegionEdit> edits = map.MakeEdits();
    for (isize index = edits.size() - 1; index >= 0; --index)
    {
        const CodeRegionEdit& edit = edits.at(index);
        edited.replace(edit.Start, edit.End - edit.Start, edit.Inserted);
    }
    CHECK(edited == to.Text);
}

void ClearKeymapSettings()
{
    QSettings settings;
    settings.remove(QStringLiteral("codeEditor/keymapProfile"));
    settings.remove(QStringLiteral("codeEditor/keymapOverrides"));
    settings.sync();
}
} // namespace

TEST_CASE("Whitespace maps keep a position with its token", "[editor][text][lusl][format-selection]")
{
    // Inside and at both ends of a token.
    RequireMapped(QStringLiteral("a=  fo|o;"), QStringLiteral("a = fo|o;"));
    RequireMapped(QStringLiteral("a=  |foo;"), QStringLiteral("a = |foo;"));
    RequireMapped(QStringLiteral("a|  =foo;"), QStringLiteral("a| = foo;"));
    // A caret between two tokens that part goes to the word, or to the token after it.
    RequireMapped(QStringLiteral("a|=1;"), QStringLiteral("a| = 1;"));
    RequireMapped(QStringLiteral("a=|1;"), QStringLiteral("a = |1;"));
    RequireMapped(QStringLiteral("{|a;}"), QStringLiteral("{\n    |a;\n}"));
    RequireMapped(QStringLiteral("{a;|}"), QStringLiteral("{\n    a;|\n}"));
    // Whitespace: trailing blanks belong to the line's end, indentation to its token.
    RequireMapped(QStringLiteral("a; | \nb;"), QStringLiteral("a;|\nb;"));
    RequireMapped(QStringLiteral("a;\n | b;"), QStringLiteral("a;\n    |b;"));
    RequireMapped(QStringLiteral("a;\n|  b;"), QStringLiteral("a;\n|    b;"));
    RequireMapped(QStringLiteral("a;\n|\n\n\n  b;"), QStringLiteral("a;\n|\n    b;"));
    RequireMapped(QStringLiteral("a;\n\n\n |\n  b;"), QStringLiteral("a;\n\n|    b;"));
    // Selections shrink to their tokens, and whole lines stay whole.
    RequireMapped(QStringLiteral("a=[  b |;"), QStringLiteral("a = [b|;"));
    RequireMapped(QStringLiteral("a=|  b [;"), QStringLiteral("a = |b[;"));
    // Whitespace that does not change stays selected.
    RequireMapped(QStringLiteral("a=[ b |;"), QStringLiteral("a =[ b|;"));
    RequireMapped(QStringLiteral("x;\n[  a=1;\n|  b;"), QStringLiteral("x;\n[    a = 1;\n|    b;"));
    // Whitespace alone selected inside one run.
    RequireMapped(QStringLiteral("a;[ \n |b;"), QStringLiteral("a;[\n    |b;"));
    // Ends of the text, and non-ASCII tokens.
    RequireMapped(QStringLiteral("|  a;"), QStringLiteral("|a;"));
    RequireMapped(QStringLiteral("a;  |"), QStringLiteral("a;\n|"));
    RequireMapped(QStringLiteral("日😀=| 😀;"), QStringLiteral("日😀 =| 😀;"));

    CodeWhitespaceMap map;
    CHECK(CodeWhitespaceMap::Make(u"a = b;", u"a = c;", map) == false);
    CHECK(CodeWhitespaceMap::Make(u"a b", u"a b c", map) == false);
    CHECK(CodeWhitespaceMap::Make(QStringView{}, u"a", map) == false);
    REQUIRE(CodeWhitespaceMap::Make(u"a b", u"a b", map) == true);
    CHECK(map.IsIdentity() == true);
    CHECK(map.MapCaret(2) == 2);
}

TEST_CASE("Whitespace maps preserve order and touching tokens at every position",
          "[editor][text][lusl][format-selection]")
{
    const QString before = QStringLiteral("void F( ){a=1 ;\n\n\n  if(b){ c = -d;}  // e\n\n}\n日 = 2;");
    const QString after =
        QStringLiteral("void F()\n{\n    a = 1;\n\n    if (b)\n    {\n        c = -d;\n    } // e\n}\n日=2;\n");
    CodeWhitespaceMap map;
    REQUIRE(CodeWhitespaceMap::Make(before, after, map) == true);
    const auto isInk = [](const QString& text, int32 position) {
        return position >= 0 && position < text.size() && text.at(position).isSpace() == false;
    };
    int32 last = 0;
    for (int32 position = 0; position <= before.size(); ++position)
    {
        INFO("position " << position);
        const int32 mapped = map.MapCaret(position);
        REQUIRE(mapped >= last);
        REQUIRE(mapped <= after.size());
        last = mapped;
        if (isInk(before, position - 1) == true || isInk(before, position) == true)
        {
            const bool hasPrevious = isInk(before, position - 1) == true && isInk(after, mapped - 1) == true &&
                                     before.at(position - 1) == after.at(mapped - 1);
            const bool hasNext = isInk(before, position) == true && isInk(after, mapped) == true &&
                                 before.at(position) == after.at(mapped);
            REQUIRE((hasPrevious == true || hasNext == true));
        }
        for (int32 end = position + 1; end <= before.size(); ++end)
        {
            const CodeSecondaryCursor forward = map.MapSelection({ .Anchor = position, .Caret = end });
            const CodeSecondaryCursor reversed = map.MapSelection({ .Anchor = end, .Caret = position });
            REQUIRE(forward.Anchor <= forward.Caret);
            REQUIRE(forward.Anchor == reversed.Caret);
            REQUIRE(forward.Caret == reversed.Anchor);
            const QString selected = before.sliced(position, end - position);
            const QString kept = after.sliced(forward.Anchor, forward.Caret - forward.Anchor);
            if (selected.trimmed().isEmpty() == false)
            {
                REQUIRE(QString(kept).remove(QLatin1Char(' ')).remove(QLatin1Char('\n')) ==
                        QString(selected).remove(QLatin1Char(' ')).remove(QLatin1Char('\n')));
            }
        }
    }
}

TEST_CASE("Formatting the SampleKnife statement keeps every cursor on its token",
          "[editor][text][lusl][format-selection]")
{
    const bool hasCrLf = GENERATE(false, true);
    const bool hasUnicode = GENERATE(false, true);
    const bool isReversed = GENERATE(false, true);
    enum class Command : uint8
    {
        Document,
        Statement,
        Selection,
    };
    const Command command = GENERATE(Command::Document, Command::Statement, Command::Selection);
    CAPTURE(hasCrLf, hasUnicode, isReversed, static_cast<int32>(command));
    const QString prefix = hasUnicode == true ? QStringLiteral("// 日本 😀\nvoid Generate()\n{\n")
                                              : QStringLiteral("void Generate()\n{\n");
    const auto encode = [hasCrLf](QString text) {
        return (hasCrLf == true ? text.replace(QStringLiteral("\n"), QStringLiteral("\r\n")) : text).toUtf8();
    };
    const QString source = prefix + SAMPLE_KNIFE + QStringLiteral("}\n");
    const QString formatted = prefix + SAMPLE_KNIFE_FORMATTED + QStringLiteral("}\n");
    Draft draft(QString::fromUtf8(encode(source)));
    View view(draft.GetHost());
    View second(draft.GetHost());
    QObject::connect(&view.Controller, &CodeDocumentController::DraftTextChanged, &second.Controller, [&second]() {
        second.Controller.Synchronize();
    });

    const QString token = QStringLiteral("visibleSensorAreaWorld");
    const int32 start = static_cast<int32>(source.indexOf(token));
    const int32 end = start + static_cast<int32>(token.size());
    const int32 zero = static_cast<int32>(source.indexOf(QStringLiteral("float32x2(0)"))) + 10;
    const int32 minimum = static_cast<int32>(source.indexOf(QStringLiteral("SensorMinWorld")));
    const int32 statement = static_cast<int32>(source.indexOf(QStringLiteral("const bool")));
    const int32 low = command == Command::Selection ? statement : start;
    const int32 high = command == Command::Selection   ? static_cast<int32>(source.indexOf(QLatin1Char(';'))) + 1
                       : command == Command::Statement ? start
                                                       : end;
    view.Select(isReversed == true ? high : low, isReversed == true ? low : high);
    if (command != Command::Selection)
    {
        view.Editor.GetMultiCursor().AdoptSecondaryCursors({{zero, zero}, {minimum, minimum}});
    }
    second.Select(start + 7, start + 7);
    // A selection keeps its tokens; the whitespace inside this one changes with the layout.
    const auto describe = [](const View& shown) {
        QStringList cursors = DescribeCursors(shown.Editor);
        for (QString& cursor : cursors)
        {
            cursor.remove(QLatin1Char(' ')).remove(QLatin1Char('\n'));
        }
        return cursors;
    };
    const QStringList cursors = describe(view);
    REQUIRE(cursors.size() == (command == Command::Selection ? 1 : 3));
    if (command == Command::Document)
    {
        REQUIRE(cursors == QStringList({(isReversed == true ? QStringLiteral("<") : QStringLiteral(">")) + token,
                                        QStringLiteral("|0"),
                                        QStringLiteral("visible|SensorMinWorld")}));
    }
    const QStringList other = describe(second);
    REQUIRE(other == QStringList({QStringLiteral("visible|SensorAreaWorld")}));
    const auto findToken = [&view, &token]() { return view.Controller.Capture().Text.indexOf(token.toUtf8()); };
    const isize offset = findToken();

    if (command == Command::Document)
    {
        Q_EMIT view.Editor.FormatRequested();
        CHECK(view.Message == QStringLiteral("Source formatted; Save publishes the draft."));
    }
    else
    {
        view.FormatSelection();
        CHECK(view.Message == (command == Command::Selection
                                   ? QStringLiteral("Selection formatted; Save publishes the draft.")
                                   : QStringLiteral("Statement formatted; Save publishes the draft.")));
    }
    CHECK(view.Editor.toPlainText() == formatted);
    CHECK(second.Editor.toPlainText() == formatted);
    CHECK(draft.GetText() == encode(formatted));
    CHECK(describe(view) == cursors);
    CHECK(describe(second) == other);
    if (hasCrLf == false)
    {
        constexpr isize MOVED_BYTES = 117;
        CHECK(findToken() == offset + MOVED_BYTES);
    }

    // One step restores the text and every cursor, in both directions and both views.
    for (int32 round = 0; round < 2; ++round)
    {
        view.Editor.Undo();
        CHECK(draft.GetText() == encode(source));
        CHECK(describe(view) == cursors);
        CHECK(describe(second) == other);
        CHECK(draft.GetHost().CanUndo() == false);
        view.Editor.Redo();
        CHECK(draft.GetText() == encode(formatted));
        CHECK(describe(view) == cursors);
        CHECK(describe(second) == other);
        CHECK(draft.GetHost().CanRedo() == false);
    }

    // Formatting canonical code publishes nothing.
    const CodeDocumentIdentity identity = view.Controller.Capture().Identity;
    Q_EMIT view.Editor.FormatRequested();
    CHECK(view.Message == QStringLiteral("Source is already formatted."));
    CHECK(view.Controller.Capture().Identity == identity);
}

TEST_CASE("Verified prose reflow keeps both LUSL views on their words", "[editor][text][lusl][formatter]")
{
    const QString source = QStringLiteral("/// A short\n/// description.\n/// @param x input\nvoid F(uint32 x);\n");
    const QString expected = QStringLiteral("/// A short description.\n///\n/// @param x input\nvoid F(uint32 x);\n");
    Draft draft(source);
    View view(draft.GetHost());
    View second(draft.GetHost());
    QObject::connect(&view.Controller, &CodeDocumentController::DraftTextChanged, &second.Controller, [&second]() {
        second.Controller.Synchronize();
    });
    const int32 word = static_cast<int32>(source.indexOf(QStringLiteral("description")));
    const int32 parameter = static_cast<int32>(source.indexOf(QStringLiteral("input")));
    view.Select(word + 1, word + 1);
    second.Select(parameter + 1, parameter + 1);
    const auto checkViews = [&](const QString& text) {
        CHECK(view.Editor.toPlainText() == text);
        CHECK(second.Editor.toPlainText() == text);
        CHECK(DescribeCursors(view.Editor) == QStringList{QStringLiteral("d|escription")});
        CHECK(DescribeCursors(second.Editor) == QStringList{QStringLiteral("i|nput")});
    };
    Q_EMIT view.Editor.FormatRequested();
    REQUIRE(draft.GetText() == expected.toUtf8());
    checkViews(expected);
    view.Editor.Undo();
    checkViews(source);
    CHECK(draft.GetHost().CanUndo() == false);
    view.Editor.Redo();
    checkViews(expected);
}

TEST_CASE("Formatting one statement leaves the others and their lines alone", "[editor][text][lusl][format-selection]")
{
    Draft draft(QStringLiteral("void F()\n{\n  a=1;\n  b=2;\n  c=3;\n}\n"));
    View view(draft.GetHost());
    const int32 first = static_cast<int32>(view.Editor.toPlainText().indexOf(QStringLiteral("a=1")));
    const int32 third = static_cast<int32>(view.Editor.toPlainText().indexOf(QStringLiteral("c=3")));
    QTextBlock second = view.Editor.document()->findBlockByNumber(3);
    second.setUserState(77);
    view.Select(first, first);
    view.Editor.GetMultiCursor().AdoptSecondaryCursors({{third, third}});
    view.FormatSelection();
    CHECK(draft.GetText() == QByteArrayLiteral("void F()\n{\n    a = 1;\n  b=2;\n    c = 3;\n}\n"));
    CHECK(DescribeCursors(view.Editor) == QStringList({QStringLiteral("|a"), QStringLiteral("|c")}));
    // The untouched line is the same QTextBlock, not a replacement with the same text.
    CHECK((view.Editor.document()->findBlockByNumber(3) == second) == true);
    view.Editor.Undo();
    CHECK(draft.GetText() == QByteArrayLiteral("void F()\n{\n  a=1;\n  b=2;\n  c=3;\n}\n"));
    CHECK(DescribeCursors(view.Editor) == QStringList({QStringLiteral("|a"), QStringLiteral("|c")}));
}

TEST_CASE("Formatting keeps folds and the first visible line", "[editor][text][lusl][format-selection]")
{
    QString source = QStringLiteral("void Folded(){\n  a=1;\n  b=2;\n}\n");
    for (int32 index = 0; index < 80; ++index)
    {
        source += QStringLiteral("void F%1(){ a=%1; }\n").arg(index);
    }
    Draft draft(source);
    View view(draft.GetHost());
    view.Editor.resize(600, 300);
    view.Editor.show();
    const auto wait = [&view]() {
        const CodeSyntaxService* syntaxOrNull = view.Editor.document()->findChild<CodeSyntaxService*>();
        REQUIRE(syntaxOrNull != nullptr);
        REQUIRE(QTest::qWaitFor([syntaxOrNull]() { return syntaxOrNull->GetCurrentResultOrNull() != nullptr; }) ==
                true);
    };
    wait();
    CodeStructureView& structure = view.Editor.GetStructure();
    structure.ToggleFold(0);
    REQUIRE(view.Editor.document()->findBlockByNumber(1).isVisible() == false);
    const int32 visible = static_cast<int32>(view.Editor.toPlainText().indexOf(QStringLiteral("F40")));
    view.Select(visible, visible);
    view.Editor.verticalScrollBar()->setValue(view.Editor.document()->findBlock(visible).firstLineNumber());
    const QString top = structure.GetFirstVisibleLine().block().text();
    REQUIRE(top.contains(QStringLiteral("F40")) == true);

    Q_EMIT view.Editor.FormatRequested();
    REQUIRE(view.Message == QStringLiteral("Source formatted; Save publishes the draft."));
    wait();
    QCoreApplication::processEvents();
    const auto checkFolded = [&view](bool isExpected) {
        const QTextDocument& document = *view.Editor.document();
        int32 hidden = 0;
        for (QTextBlock block = document.firstBlock(); block.isValid() == true; block = block.next())
        {
            if (block.isVisible() == false)
            {
                ++hidden;
                CHECK(block.blockNumber() < 6);
            }
        }
        CHECK((hidden > 0) == isExpected);
    };
    checkFolded(true);
    CHECK(structure.GetFirstVisibleLine().block().text() == QStringLiteral("void F40()"));
    CHECK(DescribeCursors(view.Editor) == QStringList({QStringLiteral("|F40")}));
    view.Editor.Undo();
    wait();
    QCoreApplication::processEvents();
    checkFolded(true);
    CHECK(structure.GetFirstVisibleLine().block().text() == top);
    structure.UnfoldAll();
    checkFolded(false);
}

TEST_CASE("A selection that cuts a statement offers its repair where the user acted",
          "[editor][text][lusl][format-selection]")
{
    const QString source = QStringLiteral("void F()\n{\n  a=G(b,c);\n  d=2;\n}\n");
    Draft draft(source);
    View view(draft.GetHost());
    view.Editor.show();
    const int32 inner = static_cast<int32>(source.indexOf(QStringLiteral("(b,c")));
    const int32 last = static_cast<int32>(source.indexOf(QStringLiteral("d=2")));
    view.Select(inner + 4, inner);
    view.Editor.GetMultiCursor().AdoptSecondaryCursors({{last, last}});
    view.FormatSelection();
    QMenu* menu = view.FindRepairMenu();
    REQUIRE(menu != nullptr);
    CHECK(draft.GetText() == source.toUtf8());
    CHECK(draft.GetHost().CanUndo() == false);
    QStringList reasons;
    for (const QAction* reason : menu->findChildren<QAction*>(QStringLiteral("codeEditorFormatRepairReason")))
    {
        CHECK(reason->isEnabled() == false);
        reasons.append(reason->text());
    }
    QAction* statement = menu->findChild<QAction*>(QStringLiteral("codeEditorFormatStatement"));
    QAction* declaration = menu->findChild<QAction*>(QStringLiteral("codeEditorFormatDeclaration"));
    REQUIRE(statement != nullptr);
    REQUIRE(declaration != nullptr);
    CHECK(reasons.size() == 2);
    CHECK(view.Message == reasons.join(QLatin1Char(' ')));
    // The menu opens below the statement, whose highlight stays in view.
    QTextCursor end(view.Editor.document());
    end.setPosition(static_cast<int32>(source.indexOf(QLatin1Char(';'))) + 1);
    CHECK(view.Editor.viewport()->mapFromGlobal(menu->pos()).y() >= view.Editor.cursorRect(end).bottom());
    // The first repair is current, and its extent is highlighted before anything is chosen.
    CHECK(view.Editor.GetProposedRange().selectedText() == QStringLiteral("a=G(b,c);"));
    QTest::keyClick(menu, Qt::Key_Down);
    CHECK(menu->activeAction() == declaration);
    CHECK(view.Editor.GetProposedRange().selectedText().startsWith(QStringLiteral("void F()")) == true);
    CHECK(view.Editor.GetProposedRange().selectedText().endsWith(QLatin1Char('}')) == true);

    SECTION("Expand to Statement formats it and keeps the other cursor")
    {
        QTest::keyClick(menu, Qt::Key_Up);
        QTest::keyClick(menu, Qt::Key_Return);
        CHECK(draft.GetText() == QByteArrayLiteral("void F()\n{\n    a = G(b, c);\n    d = 2;\n}\n"));
        CHECK(DescribeCursors(view.Editor) == QStringList({QStringLiteral(">a = G(b, c);"), QStringLiteral("|d")}));
        CHECK(view.Editor.GetProposedRange().hasSelection() == false);
        view.Editor.Undo();
        CHECK(draft.GetText() == source.toUtf8());
        CHECK(draft.GetHost().CanUndo() == false);
    }
    SECTION("Select Enclosing Declaration formats the function")
    {
        QTest::keyClick(menu, Qt::Key_Return);
        CHECK(draft.GetText() == QByteArrayLiteral("void F()\n{\n    a = G(b, c);\n    d = 2;\n}\n"));
        CHECK(view.Editor.textCursor().selectedText().startsWith(QStringLiteral("void F()")) == true);
        CHECK(view.Editor.GetMultiCursor().HasSecondaryCursors() == false);
    }
    SECTION("Escape changes nothing")
    {
        QTest::keyClick(menu, Qt::Key_Escape);
        CHECK(menu->isVisible() == false);
        CHECK(view.Editor.GetProposedRange().hasSelection() == false);
        CHECK(view.Editor.textCursor().selectedText() == QStringLiteral("(b,c"));
        CHECK(draft.GetText() == source.toUtf8());
    }
    SECTION("A change from elsewhere closes the menu and rejects the old extent")
    {
        QSignalSpy unavailable(&view.Editor, &CodeEditor::UnavailableCommandRequested);
        const CodeTextEdit edit{ .StartBytes = 0, .RemovedBytes = 0, .Inserted = {"// x\n", 5} };
        REQUIRE(draft.GetHost().ApplyEdit(draft.GetHost().GetSnapshot().Identity, edit, {}, {}, false) ==
                CodeEditStatus::Ok);
        // The host is ahead of this view, as when another view has just published.
        statement->trigger();
        REQUIRE(unavailable.size() == 1);
        CHECK(unavailable.first().first().toString().contains(QStringLiteral("source changed")) == true);
        view.Controller.Synchronize();
        CHECK(menu->isVisible() == false);
        CHECK(draft.GetText() == QByteArrayLiteral("// x\n") + source.toUtf8());
    }
}

TEST_CASE("The repair menu stays open while syntax colors arrive", "[editor][text][lusl][format-selection]")
{
    Draft draft(QStringLiteral("void F()\n{\n  a=G(b,c);\n}\n"));
    View view(draft.GetHost());
    view.Editor.show();
    tests::SettleFocus(view.Editor);
    const CodeSyntaxService* syntaxOrNull = view.Editor.document()->findChild<CodeSyntaxService*>();
    REQUIRE(syntaxOrNull != nullptr);
    // Syntax runs behind a debounce, so a selection formatted right after typing opens the menu first.
    const int32 inner = static_cast<int32>(view.Editor.toPlainText().indexOf(QStringLiteral("(b")));
    view.Select(inner, inner);
    QTest::keyClicks(&view.Editor, QStringLiteral(" "));
    view.Select(inner, inner + 3);
    REQUIRE(syntaxOrNull->GetCurrentResultOrNull() == nullptr);
    view.FormatSelection();
    REQUIRE(view.FindRepairMenu() != nullptr);
    const int32 revision = view.Editor.document()->revision();
    REQUIRE(QTest::qWaitFor([&view, revision]() { return view.Editor.document()->revision() != revision; }) == true);
    REQUIRE(QTest::qWaitFor([syntaxOrNull]() { return syntaxOrNull->GetCurrentResultOrNull() != nullptr; }) == true);
    QCoreApplication::processEvents();
    QMenu* menu = view.FindRepairMenu();
    REQUIRE(menu != nullptr);
    QTest::keyClick(menu, Qt::Key_Return);
    CHECK(draft.GetText() == QByteArrayLiteral("void F()\n{\n    a = G(b, c);\n}\n"));
}

TEST_CASE("Carets without a statement and broken code explain themselves", "[editor][text][lusl][format-selection]")
{
    Draft draft(QStringLiteral("a=1;\n\n\n\nb=2;\n"));
    View view(draft.GetHost());
    view.Editor.show();
    view.Select(6, 6);
    view.FormatSelection();
    QMenu* menu = view.FindRepairMenu();
    REQUIRE(menu != nullptr);
    CHECK(menu->findChild<QAction*>(QStringLiteral("codeEditorFormatStatement")) == nullptr);
    QAction* whole = menu->findChild<QAction*>(QStringLiteral("codeEditorFormatWhole"));
    REQUIRE(whole != nullptr);
    CHECK(draft.GetHost().CanUndo() == false);
    whole->trigger();
    CHECK(draft.GetText().startsWith("a = 1;\n") == true);

    Draft broken(QStringLiteral("a=1;\n/* open\n"));
    View other(broken.GetHost());
    other.Select(1, 1);
    other.FormatSelection();
    CHECK(other.Message.contains(QStringLiteral("source was retained")) == true);
    CHECK(broken.GetHost().CanUndo() == false);
}

TEST_CASE("A repair uses the style in force when it runs", "[editor][text][lusl][format-selection][style]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const auto write = [&project](const QByteArray& style) {
        QFile file(project.filePath(QStringLiteral(".lusl-format")));
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        REQUIRE(file.write(style) == style.size());
    };
    write(QByteArrayLiteral("BasedOnStyle: Ludus\nIndentWidth: 4\n"));
    Draft draft(QStringLiteral("void F()\n{\na=G(b);\n}\n"));
    View view(draft.GetHost());
    view.Root = project.path();
    view.Path = project.filePath(QStringLiteral("test.lusl"));
    view.Editor.show();
    const int32 inner = static_cast<int32>(view.Editor.toPlainText().indexOf(QStringLiteral("(b")));
    view.Select(inner, inner + 2);
    view.FormatSelection();
    INFO(view.Message.toStdString());
    QMenu* menu = view.FindRepairMenu();
    REQUIRE(menu != nullptr);
    const Sha256Digest shown = view.Cache.StyleOrNull->Revision;
    write(QByteArrayLiteral("BasedOnStyle: Ludus\nIndentWidth: 2\n"));
    QTest::keyClick(menu, Qt::Key_Return);
    CHECK(view.Cache.StyleOrNull->Revision != shown);
    CHECK(draft.GetText() == QByteArrayLiteral("void F()\n{\n  a = G(b);\n}\n"));
    // A broken style changes nothing.
    write(QByteArrayLiteral("IndentWidht: 4\n"));
    const QByteArray accepted = draft.GetText();
    view.FormatSelection();
    CHECK(view.Message.contains(QStringLiteral("source was retained")) == true);
    CHECK(draft.GetText() == accepted);
}

TEST_CASE("The editor and luslc format a range identically", "[editor][text][lusl][format-selection][luslc]")
{
    const QString luslc = qEnvironmentVariable("LUDUS_LUSLC");
    if (luslc.isEmpty() == true)
    {
        SKIP("Set LUDUS_LUSLC to compare the editor with luslc.");
    }
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const auto write = [&project](const QString& name, const QByteArray& bytes) {
        QFile file(project.filePath(name));
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        REQUIRE(file.write(bytes) == bytes.size());
    };
    write(QStringLiteral(".lusl-format"), QByteArrayLiteral("BasedOnStyle: Ludus\nIndentWidth: 2\nColumnLimit: 90\n"));
    const QString source = QStringLiteral("// 日本 😀\r\nvoid Generate()\r\n{\r\n") +
                           QString(SAMPLE_KNIFE).replace(QStringLiteral("\n"), QStringLiteral("\r\n")) +
                           QStringLiteral("  next=1;\r\n}\r\n");
    const QString name = QStringLiteral("test.lusl");
    write(name, source.toUtf8());
    Draft draft(source);
    View view(draft.GetHost());
    view.Root = project.path();
    view.Path = project.filePath(name);
    const QString token = QStringLiteral("visibleSensorMaxWorld");
    const int32 caret = static_cast<int32>(view.Editor.toPlainText().indexOf(token));
    view.Select(caret, caret);
    view.FormatSelection();
    INFO(view.Message.toStdString());
    REQUIRE(draft.GetText() != source.toUtf8());
    QProcess process;
    process.start(luslc,
                  {QStringLiteral("format"),
                   QStringLiteral("--root"),
                   project.path(),
                   QStringLiteral("--write"),
                   QStringLiteral("--range"),
                   QStringLiteral("%1:0").arg(source.toUtf8().indexOf(token.toUtf8())),
                   name});
    REQUIRE(process.waitForFinished() == true);
    INFO(process.readAllStandardError().toStdString());
    CHECK(process.exitCode() == 0);
    QFile written(project.filePath(name));
    REQUIRE(written.open(QIODevice::ReadOnly) == true);
    CHECK(written.readAll() == draft.GetText());
}

TEST_CASE("Whitespace edits reject stale text and any other change", "[editor][text][lusl][format-selection]")
{
    Draft draft(QStringLiteral("a=1;\n"));
    View view(draft.GetHost());
    const CodeDocumentIdentity stale = view.Controller.Capture().Identity;
    const CodeTextEdit token{ .StartBytes = 0, .RemovedBytes = 1, .Inserted = {"b", 1} };
    CHECK(view.Controller.ApplyWhitespaceEdits(stale, {&token, 1}) == CodeEditStatus::InvalidText);
    CHECK(draft.GetHost().CanUndo() == false);
    QTest::keyClicks(&view.Editor, QStringLiteral(" "));
    const QByteArray current = draft.GetText();
    const CodeTextEdit space{ .StartBytes = 1, .RemovedBytes = 0, .Inserted = {" ", 1} };
    CHECK(view.Controller.ApplyWhitespaceEdits(stale, {&space, 1}) == CodeEditStatus::Conflict);
    CHECK(draft.GetText() == current);
    view.Editor.setReadOnly(true);
    CHECK(view.Controller.ApplyWhitespaceEdits(view.Controller.Capture().Identity, {&space, 1}) ==
          CodeEditStatus::Unavailable);
}

TEST_CASE("Both keymap profiles run and rebind the formatting commands", "[editor][keymap][lusl][format-selection]")
{
    ClearKeymapSettings();
    const CodeKeymapProfile profile = GENERATE(CodeKeymapProfile::Ludus, CodeKeymapProfile::VsCode);
    {
        CodeKeymap keymap;
        keymap.SetActiveProfile(profile);
    }
    Draft draft(QStringLiteral("void F()\n{\na=1;\nb=2;\n}\n"));
    {
        View view(draft.GetHost());
        view.Editor.show();
        tests::SettleFocus(view.Editor);
        const int32 first = static_cast<int32>(view.Editor.toPlainText().indexOf(QStringLiteral("a=1")));
        view.Select(first, first);
        QTest::keyClick(&view.Editor, Qt::Key_F, Qt::AltModifier | Qt::ShiftModifier);
        CHECK(draft.GetText() == QByteArrayLiteral("void F()\n{\n    a = 1;\nb=2;\n}\n"));
        QTest::keyClick(&view.Editor, Qt::Key_I, Qt::ControlModifier | Qt::ShiftModifier);
        CHECK(draft.GetText() == QByteArrayLiteral("void F()\n{\n    a = 1;\n    b = 2;\n}\n"));

        // Pressing the shortcut where it cannot run says why.
        QSignalSpy unavailable(&view.Editor, &CodeEditor::UnavailableCommandRequested);
        view.Editor.SetFormatSelectionUnavailableReason(DescribeRangeFormatting(CodeLanguage::Slang));
        QTest::keyClick(&view.Editor, Qt::Key_F, Qt::AltModifier | Qt::ShiftModifier);
        REQUIRE(unavailable.size() == 1);
        CHECK(unavailable.first().first().toString().contains(QStringLiteral("Use Format Document")) == true);
        CHECK(view.Editor.toPlainText().contains(QLatin1Char('F')) == true);
    }
    {
        CodeKeymap keymap;
        keymap.SetUserOverride(QStringLiteral("codeEditorFormatSelection"), QStringLiteral("Ctrl+Alt+J"));
        CHECK(keymap.DetectConflicts().isEmpty() == true);
    }
    CodeEditor rebound;
    const QAction* action = rebound.findChild<QAction*>(QStringLiteral("codeEditorFormatSelection"));
    REQUIRE(action != nullptr);
    CHECK(action->shortcut() == QKeySequence(QStringLiteral("Ctrl+Alt+J")));
    CHECK(rebound.actions().contains(const_cast<QAction*>(action)) == true);
    CHECK(action->isEnabled() == false);
    ClearKeymapSettings();
}
