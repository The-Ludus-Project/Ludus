// Shader formatting commands on Slang drafts (shader formatting SF6): the statement at a cursor, a selection
// and the document through the shared adapter, with cursor identity through the edit, Undo and Redo, a second
// view, stale results, the repair menu, and the shader files that open from the Project Explorer.

#include "focus_fixture.h"
#include "internal/automatic_shader_format.h"
#include "internal/code_conflict_banner.h"
#include "internal/code_document_controller.h"
#include "internal/code_document_tab.h"
#include "internal/code_editor.h"
#include "internal/code_editor_area.h"
#include "internal/code_file_document.h"
#include "internal/code_formatter.h"
#include "internal/code_keymap.h"
#include "internal/code_multi_cursor.h"
#include "internal/code_whitespace_map.h"
#include "internal/shader_formatting.h"
#include <QApplication>
#include <QClipboard>
#include <QInputMethodEvent>
#include <QLabel>
#include <ludus/tooling/shader_language/format_style.hpp>
#include <ludus/tooling/shader_language/formatter.hpp>

#include <ludus/foundation/base/core.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <QAction>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QMenu>
#include <QPainter>
#include <QPixmap>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTextDocument>

using namespace ludus::editor;
using namespace ludus::foundation;

namespace
{
constexpr int32 FORMAT_TIMEOUT_MILLISECONDS = 12000;

void WriteFile(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}

#if !defined(Q_OS_WASM)
/// The SampleKnife statement of docs/architecture/shader-formatting.md in Slang.
const QString SLANG_KNIFE =
    QStringLiteral("    const bool hasValidSensorFootprint = TryComputeSensorFootprint(\n"
                   "        launch, float2(0), extent,\n"
                   "        visibleSensorMinWorld, visibleSensorMaxWorld, visibleSensorAreaWorld);\n");

/// One view of a file document with the Undo and Redo wiring of CodeDocumentTab.
struct SlangView final : private ShaderFormatHost
{
    SlangView(CodeFileDocument& inoutHost, const QString& root)
        : Controller(Editor), Formatting(Editor, Controller, Cache, *this), Root(root)
    {
        Editor.SetLanguage(CodeLanguage::Slang);
        Controller.Bind(&inoutHost);
        Formatting.UpdateAvailability();
        QObject::connect(&Formatting, &ShaderFormatting::MessageChanged, &Controller, [this](const QString& message) {
            Message = message;
        });
        QObject::connect(&Editor, &CodeEditor::UndoRequested, &Controller, [this, &inoutHost]() {
            restore(inoutHost, false);
        });
        QObject::connect(&Editor, &CodeEditor::RedoRequested, &Controller, [this, &inoutHost]() {
            restore(inoutHost, true);
        });
    }

    void Select(int32 anchor, int32 caret)
    {
        QTextCursor cursor(Editor.document());
        cursor.setPosition(anchor);
        cursor.setPosition(caret, QTextCursor::KeepAnchor);
        Editor.setTextCursor(cursor);
    }

    /// Run one of the editor's formatting commands and wait for its outcome.
    void Run(const QString& action)
    {
        Trigger(action);
        Wait();
    }

    void Trigger(const QString& action)
    {
        QAction* actionOrNull = Editor.findChild<QAction*>(action);
        REQUIRE(actionOrNull != nullptr);
        REQUIRE(actionOrNull->isEnabled() == true);
        actionOrNull->trigger();
    }

    void Wait()
    {
        const CodeFormatter* formatterOrNull = Formatting.findChild<CodeFormatter*>();
        REQUIRE(formatterOrNull != nullptr);
        REQUIRE(QTest::qWaitFor([formatterOrNull]() { return formatterOrNull->IsRunning() == false; },
                                FORMAT_TIMEOUT_MILLISECONDS) == true);
        QCoreApplication::processEvents();
    }

    CodeEditor Editor;
    CodeDocumentController Controller;
    LuslFormatCache Cache;
    ShaderFormatting Formatting;
    QString Message;
    QString Root;

private:
    [[nodiscard]] ShaderFormatContext GetShaderFormatContext(const CodeDocumentTab* tabOrNull) const override
    {
        CHECK(tabOrNull == nullptr);
        return ShaderFormatContext
        {
            .ProjectRoot = Root,
            .SourcePath = QDir(Root).filePath(QStringLiteral("test.slang")),
            .ToolingRoot = QStringLiteral(LUDUS_TEST_TOOLING_ROOT),
            .PythonPath = QStringLiteral(LUDUS_TEST_PYTHON),
        };
    }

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

/// A Slang file in a project with a 120-column style, so its history and line endings are the production ones.
class SlangDraft final
{
public:
    explicit SlangDraft(const QString& text)
    {
        REQUIRE(mProject.isValid() == true);
        WriteFile(mProject.filePath(QStringLiteral(".lusl-format")),
                  QByteArrayLiteral("IndentWidth: 4\nColumnLimit: 120\n"));
        const QString path = mProject.filePath(QStringLiteral("test.slang"));
        WriteFile(path, text.toUtf8());
        CodeFileLoadResult loaded = LoadCodeFile(path);
        mHost.reset(new CodeFileDocument(Move(loaded), 1));
    }

    [[nodiscard]] CodeFileDocument& GetHost()
    {
        return *mHost;
    }

    [[nodiscard]] QString GetRoot() const
    {
        return QDir(mProject.path()).canonicalPath();
    }

    [[nodiscard]] QString GetText() const
    {
        const CodeDocumentSnapshot snapshot = mHost->GetSnapshot();
        return QString::fromUtf8(snapshot.Text.GetDataOrNull(), static_cast<isize>(snapshot.Text.GetSize()));
    }

private:
    QTemporaryDir mProject;
    QScopedPointer<CodeFileDocument> mHost;
};

[[nodiscard]] QMenu* FindRepairMenuOrNull(const CodeEditor& editor)
{
    for (QMenu* menu : editor.findChildren<QMenu*>(QStringLiteral("codeEditorFormatRepair")))
    {
        if (menu->isVisible() == true)
        {
            return menu;
        }
    }
    return nullptr;
}

/// The 12 characters after each cursor's low end without layout, and whether it is reversed; primary first.
[[nodiscard]] QStringList DescribeCursors(const CodeEditor& editor)
{
    constexpr isize CONTEXT_CHARACTERS = 12;
    const QString text = editor.toPlainText();
    QList<CodeSecondaryCursor> cursors = {
        { .Anchor = editor.textCursor().anchor(), .Caret = editor.textCursor().position() }};
    cursors.append(editor.GetMultiCursor().GetSecondaryCursors());
    const auto strip = [](QString part) { return part.remove(QLatin1Char(' ')).remove(QLatin1Char('\n')); };
    QStringList described;
    for (const CodeSecondaryCursor& cursor : cursors)
    {
        described.append(
            QStringLiteral("%1%2|%3").arg(cursor.Anchor > cursor.Caret ? QStringLiteral("<") : QStringLiteral(">"),
                                          strip(text.sliced(cursor.Start(), cursor.End() - cursor.Start())),
                                          strip(text.sliced(cursor.End())).left(CONTEXT_CHARACTERS)));
    }
    return described;
}

void SkipWithoutFormatter()
{
    if (CodeFormatter::IsAvailable() == false || FindShaderFormatter().isEmpty() == true)
    {
        SKIP("Pinned native clang-format is unavailable");
    }
}
#endif
} // namespace

TEST_CASE("Shader maps move line continuations with the layout", "[editor][text][slang][format-selection]")
{
    const QString before = QStringLiteral("#define ADD(a,b) \\\n ((a)+(b))\nint x;\n");
    const QString after = QStringLiteral("#define ADD(a, b) ((a) + (b))\nint x;\n");
    CodeWhitespaceMap map;
    CHECK(CodeWhitespaceMap::Make(before, after, map) == false);
    REQUIRE(CodeWhitespaceMap::MakeForShader(before, after, map) == true);
    const int32 from = static_cast<int32>(before.indexOf(QStringLiteral("(b))")));
    const int32 to = static_cast<int32>(after.indexOf(QStringLiteral("(b))")));
    CHECK(map.MapSelection({ .Anchor = from, .Caret = from }).Caret == to);
    // A backslash that continues nothing is code.
    CHECK(CodeWhitespaceMap::MakeForShader(u"a \\ b\n", u"a b\n", map) == false);
}

#if !defined(Q_OS_WASM)
TEST_CASE("Formatting Slang keeps every cursor on its token through one undo step",
          "[editor][text][slang][format-selection]")
{
    SkipWithoutFormatter();
    const bool hasCrLf = GENERATE(false, true);
    const bool isReversed = GENERATE(false, true);
    enum class Command : uint8
    {
        Document,
        Statement,
        Selection,
    };
    const Command command = GENERATE(Command::Document, Command::Statement, Command::Selection);
    CAPTURE(hasCrLf, isReversed, static_cast<int32>(command));
    const auto encode = [hasCrLf](QString text) {
        return hasCrLf == true ? text.replace(QStringLiteral("\n"), QStringLiteral("\r\n")) : text;
    };
    const QString source =
        QStringLiteral("// 日本 😀\nvoid Generate()\n{\n") + SLANG_KNIFE + QStringLiteral("  next( 1 );\n}\n");
    SlangDraft draft(encode(source));
    SlangView view(draft.GetHost(), draft.GetRoot());
    SlangView second(draft.GetHost(), draft.GetRoot());
    QObject::connect(&view.Controller, &CodeDocumentController::DraftTextChanged, &second.Controller, [&second]() {
        second.Controller.Synchronize();
    });
    const auto find = [&source](const QString& text) { return static_cast<int32>(source.indexOf(text)); };
    const int32 token = find(QStringLiteral("visibleSensorAreaWorld"));
    const int32 low = command == Command::Selection ? find(QStringLiteral("const bool")) : token;
    const int32 high = command == Command::Selection ? find(QStringLiteral(";")) + 1 : token;
    view.Select(isReversed == true ? high : low, isReversed == true ? low : high);
    if (command != Command::Selection)
    {
        const int32 extent = find(QStringLiteral("extent"));
        const int32 launch = find(QStringLiteral("launch"));
        view.Editor.GetMultiCursor().AdoptSecondaryCursors(
            {{isReversed == true ? extent + 6 : extent, isReversed == true ? extent : extent + 6}, {launch, launch}});
        if (command == Command::Statement)
        {
            // A cursor with text selects what it covers, which here is part of a statement. Use carets.
            view.Editor.GetMultiCursor().AdoptSecondaryCursors({{extent, extent}, {launch, launch}});
        }
    }
    second.Select(find(QStringLiteral("next")), find(QStringLiteral("next")));
    const QStringList cursors = DescribeCursors(view.Editor);
    const QStringList other = DescribeCursors(second.Editor);

    const QString action =
        command == Command::Document ? QStringLiteral("codeEditorFormat") : QStringLiteral("codeEditorFormatSelection");
    view.Run(action);
    INFO(view.Message.toStdString());
    const QString formatted = draft.GetText();
    CHECK(formatted.contains(QStringLiteral("= TryComputeSensorFootprint(launch, float2(0), extent,")) == true);
    CHECK(formatted.count(QStringLiteral("\r\n")) == (hasCrLf == true ? formatted.count(QLatin1Char('\n')) : 0));
    // Only Format Document reaches the other statement.
    CHECK(formatted.contains(QStringLiteral("    next(1);")) == (command == Command::Document));
    CHECK(formatted.contains(QStringLiteral("  next( 1 );")) == (command != Command::Document));
    CHECK(DescribeCursors(view.Editor) == cursors);
    CHECK(DescribeCursors(second.Editor) == other);
    for (int32 round = 0; round < 2; ++round)
    {
        view.Editor.Undo();
        CHECK(draft.GetText() == encode(source));
        CHECK(draft.GetHost().CanUndo() == false);
        CHECK(DescribeCursors(view.Editor) == cursors);
        CHECK(DescribeCursors(second.Editor) == other);
        view.Editor.Redo();
        CHECK(draft.GetText() == formatted);
        CHECK(DescribeCursors(view.Editor) == cursors);
        CHECK(DescribeCursors(second.Editor) == other);
    }
    // Formatting canonical code publishes nothing.
    const CodeDocumentIdentity identity = view.Controller.Capture().Identity;
    view.Run(action);
    CHECK(view.Controller.Capture().Identity == identity);
}

TEST_CASE("Both keymap profiles format a Slang statement from the keyboard",
          "[editor][keymap][slang][format-selection]")
{
    SkipWithoutFormatter();
    const CodeKeymapProfile profile = GENERATE(CodeKeymapProfile::Ludus, CodeKeymapProfile::VsCode);
    {
        CodeKeymap keymap;
        keymap.SetActiveProfile(profile);
    }
    const QString source = QStringLiteral("void F()\n{\na=1;\nb=2;\n}\n");
    SlangDraft draft(source);
    SlangView view(draft.GetHost(), draft.GetRoot());
    view.Editor.show();
    ludus::editor::tests::SettleFocus(view.Editor);
    const int32 first = static_cast<int32>(source.indexOf(QStringLiteral("a=1")));
    view.Select(first, first);
    QTest::keyClick(&view.Editor, Qt::Key_F, Qt::AltModifier | Qt::ShiftModifier);
    view.Wait();
    CHECK(draft.GetText() == QStringLiteral("void F()\n{\n    a = 1;\nb=2;\n}\n"));
    QSettings().remove(QStringLiteral("codeEditor/keymapProfile"));
}

TEST_CASE("Both keymaps open the shader inspector without changing the document", "[editor][keymap][shader-style]")
{
    const CodeKeymapProfile profile = GENERATE(CodeKeymapProfile::Ludus, CodeKeymapProfile::VsCode);
    CodeKeymap keymap;
    keymap.SetActiveProfile(profile);
    const QString source = QStringLiteral("void F() { a=1; }\n");
    SlangDraft draft(source);
    SlangView view(draft.GetHost(), draft.GetRoot());
    QSettings().remove(QStringLiteral("codeEditor/keymapProfile"));
    view.Editor.show();
    ludus::editor::tests::SettleFocus(view.Editor);
    QTest::keyClick(&view.Editor, Qt::Key_I, Qt::ControlModifier | Qt::AltModifier);
    QDialog* inspectorOrNull = view.Editor.findChild<QDialog*>(QStringLiteral("shaderStyleInspector"));
    REQUIRE(inspectorOrNull != nullptr);
    REQUIRE(inspectorOrNull->isVisible() == true);
    QTest::keyClick(inspectorOrNull, Qt::Key_Escape);
    CHECK(draft.GetText() == source);
    CHECK(view.Editor.toPlainText() == source);
}

TEST_CASE("A Slang selection that cuts a statement offers its repair where the user acted",
          "[editor][text][slang][format-selection]")
{
    SkipWithoutFormatter();
    const QString source = QStringLiteral("void F()\n{\n  a=G(b,c);\n  d=2;\n}\n");
    SlangDraft draft(source);
    SlangView view(draft.GetHost(), draft.GetRoot());
    view.Editor.show();
    const int32 inner = static_cast<int32>(source.indexOf(QStringLiteral("(b,c")));
    view.Select(inner + 4, inner);
    view.Trigger(QStringLiteral("codeEditorFormatSelection"));
    SECTION("Expand to Statement formats it")
    {
        view.Wait();
        QMenu* menuOrNull = FindRepairMenuOrNull(view.Editor);
        REQUIRE(menuOrNull != nullptr);
        CHECK(view.Message.isEmpty() == false);
        CHECK(draft.GetText() == source);
        CHECK(view.Editor.GetProposedRange().selectedText() == QStringLiteral("a=G(b,c);"));
        QTest::keyClick(menuOrNull, Qt::Key_Return);
        view.Wait();
        CHECK(draft.GetText() == QStringLiteral("void F()\n{\n    a = G(b, c);\n  d=2;\n}\n"));
        CHECK(view.Editor.textCursor().selectedText() == QStringLiteral("a = G(b, c);"));
        view.Editor.Undo();
        CHECK(draft.GetText() == source);
        CHECK(draft.GetHost().CanUndo() == false);
    }
    SECTION("Moving the cursor meanwhile keeps the reason and opens no menu")
    {
        view.Select(0, 0);
        view.Wait();
        CHECK(FindRepairMenuOrNull(view.Editor) == nullptr);
        CHECK(view.Message.contains(QStringLiteral("selection has changed")) == true);
        CHECK(draft.GetText() == source);
    }
}

TEST_CASE("Capture the repair menu and its result for review", "[.capture]")
{
    SkipWithoutFormatter();
    const QString directory = qEnvironmentVariable("LUDUS_FORMAT_REPAIR_CAPTURE");
    REQUIRE(directory.isEmpty() == false);
    const QString source = QStringLiteral("void Generate(LaunchInput launch, float2 extent)\n{\n") + SLANG_KNIFE +
                           QStringLiteral("  next( 1 );\n}\n");
    SlangDraft draft(source);
    SlangView view(draft.GetHost(), draft.GetRoot());
    constexpr QSize CAPTURE_SIZE(1320, 290);
    view.Editor.resize(CAPTURE_SIZE);
    view.Editor.show();
    ludus::editor::tests::SettleFocus(view.Editor);
    const int32 low = static_cast<int32>(source.indexOf(QStringLiteral("float2(0)")));
    view.Select(low, static_cast<int32>(source.indexOf(QStringLiteral("extent,"))) + 6);
    view.Run(QStringLiteral("codeEditorFormatSelection"));
    QMenu* menuOrNull = FindRepairMenuOrNull(view.Editor);
    REQUIRE(menuOrNull != nullptr);
    QPixmap shown = view.Editor.grab();
    {
        QPainter painter(&shown);
        painter.drawPixmap(view.Editor.mapFromGlobal(menuOrNull->pos()), menuOrNull->grab());
    }
    REQUIRE(shown.save(QDir(directory).filePath(QStringLiteral("format-repair-menu.png"))) == true);
    QTest::keyClick(menuOrNull, Qt::Key_Return);
    view.Wait();
    REQUIRE(draft.GetText() != source);
    REQUIRE(view.Editor.grab().save(QDir(directory).filePath(QStringLiteral("format-repair-result.png"))) == true);
}

TEST_CASE("A Slang result for older text changes nothing", "[editor][text][slang][format-selection]")
{
    SkipWithoutFormatter();
    const QString source = QStringLiteral("void F()\n{\na=1;\n}\n");
    SlangDraft draft(source);
    SlangView view(draft.GetHost(), draft.GetRoot());
    const int32 first = static_cast<int32>(source.indexOf(QStringLiteral("a=1")));
    view.Select(first, first);
    const bool isSelection = GENERATE(false, true);
    view.Trigger(isSelection == true ? QStringLiteral("codeEditorFormatSelection")
                                     : QStringLiteral("codeEditorFormat"));
    view.Editor.insertPlainText(QStringLiteral("b"));
    const QString edited = QStringLiteral("void F()\n{\nba=1;\n}\n");
    REQUIRE(draft.GetText() == edited);
    view.Wait();
    CHECK(draft.GetText() == edited);
    CHECK(view.Editor.textCursor().position() == first + 1);
    CHECK(view.Message.isEmpty() == false);
    CHECK(view.Message.contains(QStringLiteral("Save publishes")) == false);
}
#endif

TEST_CASE("Shader files opened without a render graph format in place", "[code-editor][slang][lusl][format-selection]")
{
    const bool isSlang = GENERATE(false, true);
    const bool isStaged = GENERATE(false, true);
    CAPTURE(isSlang, isStaged);
#if defined(Q_OS_WASM)
    if (isSlang == true)
    {
        SKIP("A browser cannot run clang-format");
    }
#else
    if (isSlang == true)
    {
        SkipWithoutFormatter();
    }
#endif
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    WriteFile(project.filePath(QStringLiteral(".lusl-format")), QByteArrayLiteral("IndentWidth: 2\n"));
    const QString path = project.filePath(isSlang == true ? QStringLiteral("a.slang") : QStringLiteral("a.lusl"));
    const QString source = QStringLiteral("void F()\n{\na=1;\nb=2;\n}\n");
    WriteFile(path, source.toUtf8());
    ShaderFileFormatting formatting(QStringLiteral(LUDUS_TEST_TOOLING_ROOT), QStringLiteral(LUDUS_TEST_PYTHON));
    CodeEditorArea area;
    QObject::connect(&area, &CodeEditorArea::FileTabOpened, &formatting, [&formatting](CodeDocumentTab* tab) {
        formatting.Attach(*tab);
    });
    formatting.SetProjectRoot(project.path());
    area.SetProjectEpoch(1);
    REQUIRE((isStaged == true ? area.OpenFileFromProjectExplorer(path) : area.OpenFile(path, false)) == true);
    CodeDocumentTab* tabOrNull = area.GetActiveTabOrNull();
    REQUIRE(tabOrNull != nullptr);
    REQUIRE(QTest::qWaitFor([tabOrNull]() { return tabOrNull->IsOpening() == false; }) == true);
    CodeEditor& editor = tabOrNull->GetEditor();
    QAction* selectionOrNull = editor.findChild<QAction*>(QStringLiteral("codeEditorFormatSelection"));
    QAction* documentOrNull = editor.findChild<QAction*>(QStringLiteral("codeEditorFormat"));
    REQUIRE(selectionOrNull != nullptr);
    REQUIRE(documentOrNull != nullptr);
    REQUIRE(selectionOrNull->isEnabled() == true);
    REQUIRE(documentOrNull->isEnabled() == true);
    QSignalSpy messages(&formatting, &ShaderFileFormatting::MessageChanged);
    QTextCursor cursor(editor.document());
    cursor.setPosition(static_cast<int32>(source.indexOf(QStringLiteral("a=1"))));
    editor.setTextCursor(cursor);
    selectionOrNull->trigger();
    const QString statement = QStringLiteral("void F()\n{\n  a = 1;\nb=2;\n}\n");
    CHECK(QTest::qWaitFor([&editor, &statement]() { return editor.toPlainText() == statement; },
                          FORMAT_TIMEOUT_MILLISECONDS) == true);
    CHECK(messages.isEmpty() == false);
    documentOrNull->trigger();
    const QString document = QStringLiteral("void F()\n{\n  a = 1;\n  b = 2;\n}\n");
    CHECK(QTest::qWaitFor([&editor, &document]() { return editor.toPlainText() == document; },
                          FORMAT_TIMEOUT_MILLISECONDS) == true);
    editor.Undo();
    CHECK(editor.toPlainText() == statement);
    editor.Undo();
    CHECK(editor.toPlainText() == source);
}

#if !defined(Q_OS_WASM)
namespace
{
struct AutomaticSettings final
{
    explicit AutomaticSettings(bool isSlang)
        : Prefix(isSlang == true ? QStringLiteral("codeEditor/slang/") : QStringLiteral("codeEditor/lusl/"))
    {
        QSettings().setValue(Prefix + QStringLiteral("formatOnSave"), true);
        QSettings().setValue(Prefix + QStringLiteral("onBrace"), true);
        QSettings().setValue(Prefix + QStringLiteral("onSemicolon"), true);
    }

    ~AutomaticSettings()
    {
        QSettings().remove(Prefix.chopped(1));
    }
    QString Prefix;
};

QByteArray ReadShader(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}
} // namespace

TEST_CASE("Automatic shader targets reject separators, comments, directives, literals and initializer braces",
          "[editor][automatic-format]")
{
    namespace shader = ludus::tooling::shader_language;
    const shader::ShaderDialect dialect = GENERATE(shader::ShaderDialect::Lusl, shader::ShaderDialect::Slang);
    const auto hasTarget = [dialect](const QByteArray& text, const QByteArray& marker) {
        const isize position = text.indexOf(marker);
        REQUIRE(position >= 0);
        Array<shader::FormatSpan> targets;
        const shader::Status status =
            shader::FindAutomaticFormatTargets({text.constData(), static_cast<usize>(text.size())},
                                               {},
                                               dialect,
                                               shader::AutomaticFormatScope::Typed,
                                               static_cast<usize>(position),
                                               targets);
        return status == shader::Status::Ready && targets.IsEmpty() == false;
    };
    CHECK(hasTarget("for (int i=0;i<5;++i) { x=1; }", ";i") == false);
    CHECK(hasTarget("for (int i=0;i<5;++i) { x=1; }", ";+") == false);
    CHECK(hasTarget("float a=2; // ;x", ";x") == false);
    CHECK(hasTarget("/* ; */ int b=3;", ";") == false);
    CHECK(hasTarget("const char* s=\";\";", ";") == false);
    CHECK(hasTarget("#define F(x) \\\n x;\n", ";") == false);
    CHECK(hasTarget("S a = { .X = 1 };", "}") == false);
    CHECK(hasTarget("void F(){a=1;}", ";") == true);
    CHECK(hasTarget("void F(){a=1;}", "}") == true);
}

TEST_CASE("Shader Save compares complete units with accepted bytes and honors the language scope",
          "[editor][automatic-format]")
{
    const bool isSlang = GENERATE(false, true);
    if (isSlang == true)
    {
        SkipWithoutFormatter();
    }
    AutomaticSettings settings(isSlang);
    QTemporaryDir project;
    const CodeLanguage language = isSlang == true ? CodeLanguage::Slang : CodeLanguage::Lusl;
    const ShaderFormatContext context{
        project.path(),
        project.filePath(isSlang == true ? QStringLiteral("test.slang") : QStringLiteral("test.lusl")),
        QStringLiteral(LUDUS_TEST_TOOLING_ROOT),
        QStringLiteral(LUDUS_TEST_PYTHON)};
    const QByteArray neighbor = "void B()\n{\nx=3;\n}\n";
    const QByteArray first = "void A()\n{\na=1;\nb=2;\n\nc=3;\n}\n";
    const QByteArray saved = first + neighbor;
    const QByteArray draft = QByteArray(saved).replace("a=1", "a=4");
    // Test scope independently of process startup on busy hosts. The file tests exercise real deadlines.
    const auto prepare = [&](const QByteArray& source) {
        const ShaderSaveLayout layout =
            PrepareShaderSave(language, context, source, saved, FORMAT_TIMEOUT_MILLISECONDS);
        INFO(layout.Warning.toStdString());
        REQUIRE(layout.Warning.isEmpty() == true);
        return layout.Replacement;
    };
    CHECK(prepare(saved).isNull() == true);
    CHECK(prepare(neighbor).isNull() == true);
    const QByteArray functions = prepare(draft);
    CHECK(functions.contains("c = 3;") == true);
    CHECK(functions.endsWith(neighbor) == true);
    // The two printers may pad the type differently to align the following declaration.
    const QByteArray global = prepare(QByteArray("int count=4;\n") + saved);
    CHECK(global.startsWith("int ") == true);
    CHECK(global.endsWith(QByteArray("count = 4;\n") + saved) == true);
    CHECK(prepare(QByteArray(saved).replace("b=2;\n", "")).contains("c = 3;") == true);
    const QByteArray documented = "/// A\n[noinline] void A()\n{\na=1;\n}\n";
    const ShaderSaveLayout comment = PrepareShaderSave(language,
                                                       context,
                                                       QByteArray(documented).replace("/// A", "/// B") + neighbor,
                                                       documented + neighbor,
                                                       FORMAT_TIMEOUT_MILLISECONDS);
    CHECK(comment.Replacement.contains("a = 1;") == true);
    CHECK(comment.Replacement.endsWith(neighbor) == true);
    const QByteArray protectedText = isSlang == true ? "// clang-format off\nint   x=1;\n// clang-format on\n"
                                                     : "// lusl-format off\nint   x=1;\n// lusl-format on\n";
    const ShaderSaveLayout fresh =
        PrepareShaderSave(language, context, protectedText + first, {}, FORMAT_TIMEOUT_MILLISECONDS);
    INFO(fresh.Warning.toStdString());
    REQUIRE(fresh.Warning.isEmpty() == true);
    CHECK(fresh.Replacement.startsWith(protectedText) == true);
    CHECK(fresh.Replacement.contains("a = 1;") == true);
    QSettings().setValue(settings.Prefix + QStringLiteral("saveScope"), 1);
    const QByteArray regions = prepare(draft);
    CHECK(regions.contains("a = 4;") == true);
    CHECK(regions.contains("b = 2;") == true);
    CHECK(regions.contains("c=3;") == true);
    CHECK(regions.endsWith(neighbor) == true);
    QSettings().setValue(settings.Prefix + QStringLiteral("saveScope"), 3);
    CHECK(prepare(draft).contains("x = 3;") == true);
    const ShaderSaveLayout late = PrepareShaderSave(language, context, draft, saved, 0);
    CHECK(late.Warning.contains(QStringLiteral("Saved without formatting")) == true);
    CHECK(late.Replacement.isNull() == true);
    QSettings().setValue(settings.Prefix + QStringLiteral("formatOnSave"), false);
    CHECK(prepare(draft).isNull() == true);
}

TEST_CASE("Project shader save keeps the accepted baseline through undo, conflicts and formatter failure",
          "[editor][automatic-format]")
{
    AutomaticSettings settings(false);
    QTemporaryDir project;
    const QString path = project.filePath(QStringLiteral("a.lusl"));
    const QByteArray original = "int a=1;\nint b=2;\n";
    WriteFile(path, original);
    ShaderFileFormatting formatting(QStringLiteral(LUDUS_TEST_TOOLING_ROOT), QStringLiteral(LUDUS_TEST_PYTHON));
    CodeEditorArea area;
    QObject::connect(&area, &CodeEditorArea::FileTabOpened, &formatting, [&formatting](CodeDocumentTab* tab) {
        formatting.Attach(*tab);
    });
    formatting.SetProjectRoot(project.path());
    area.SetProjectEpoch(1);
    REQUIRE(area.OpenFile(path, false) == true);
    CodeDocumentTab* tab = area.GetActiveTabOrNull();
    REQUIRE(tab != nullptr);
    CodeEditor& editor = tab->GetEditor();
    const auto change = [&editor]() {
        QTextCursor cursor(editor.document());
        cursor.setPosition(6);
        editor.setTextCursor(cursor);
        QTest::keyClicks(&editor, QStringLiteral("9"));
    };
    change();
    editor.Undo();
    REQUIRE(area.SaveActiveTab() == true);
    CHECK(ReadShader(path) == original);
    change();
    WriteFile(path, "int external=7;\n");
    CHECK(area.SaveActiveTab() == false);
    CHECK(ReadShader(path) == "int external=7;\n");
    CodeFileDocument* host = tab->GetHostOrNull();
    REQUIRE(host != nullptr);
    CHECK(host->GetSavedBytes() == original);
    host->AdoptAsBaseline();
    WriteFile(project.filePath(QStringLiteral(".lusl-format")), "IndentWidth: broken\n");
    REQUIRE(area.SaveActiveTab() == true);
    CHECK(ReadShader(path) == "int a=91;\nint b=2;\n");
    CHECK(host->GetSavedBytes() == ReadShader(path));
    bool hasWarning = false;
    for (QLabel* label : tab->GetBanner().findChildren<QLabel*>())
    {
        hasWarning = hasWarning == true || label->text().contains(QStringLiteral("Saved without formatting"));
    }
    CHECK(hasWarning == true);
    WriteFile(project.filePath(QStringLiteral(".lusl-format")), "IndentWidth: 4\n");
    change();
    REQUIRE(area.SaveActiveTab() == true);
    CHECK(ReadShader(path) == "int a = 991;\nint b=2;\n");
    editor.Undo();
    CHECK(host->IsDirty() == true);
    CHECK(editor.toPlainText() == QStringLiteral("int a=991;\nint b=2;\n"));
}

TEST_CASE("Typed shader units format only the requested statement or block and keep newer edits",
          "[editor][automatic-format]")
{
    const bool isSlang = GENERATE(false, true);
    if (isSlang == true)
    {
        SkipWithoutFormatter();
    }
    AutomaticSettings settings(isSlang);
    SlangDraft draft(QStringLiteral("void F()\n{\na=1\nb=2;\n}\n"));
    SlangView view(draft.GetHost(), draft.GetRoot());
    if (isSlang == false)
    {
        view.Editor.SetLanguage(CodeLanguage::Lusl);
    }
    const int32 position = static_cast<int32>(draft.GetText().indexOf(QStringLiteral("\nb=")));
    view.Select(position, position);
    QTest::keyClicks(&view.Editor, QStringLiteral(";"));
    REQUIRE(QTest::qWaitFor([&draft]() { return draft.GetText().contains(QStringLiteral("a = 1;")); },
                            FORMAT_TIMEOUT_MILLISECONDS) == true);
    CHECK(draft.GetText().contains(QStringLiteral("b=2;")) == true);
    view.Editor.Undo();
    CHECK(draft.GetText().contains(QStringLiteral("a=1;")) == true);
    const int32 close = static_cast<int32>(draft.GetText().indexOf(QLatin1Char('}')));
    view.Select(close, close + 1);
    QTest::keyClicks(&view.Editor, QStringLiteral("}"));
    REQUIRE(QTest::qWaitFor([&draft]() { return draft.GetText().contains(QStringLiteral("b = 2;")); },
                            FORMAT_TIMEOUT_MILLISECONDS) == true);
    view.Editor.Undo();
    view.Select(position, position + 1);
    QTest::keyClicks(&view.Editor, QStringLiteral(";x"));
    QTest::qWait(120);
    CHECK(draft.GetText().contains(QStringLiteral("a=1;x")) == true);
}

TEST_CASE("Enter continues shader documentation and hanging arguments in one edit", "[editor][automatic-format]")
{
    const QString prefix = GENERATE(QStringLiteral("/// Point"), QStringLiteral("    Call(arg,"));
    SlangDraft draft(prefix);
    SlangView view(draft.GetHost(), draft.GetRoot());
    const int32 end = static_cast<int32>(prefix.size());
    view.Select(end, end);
    QTest::keyClick(&view.Editor, Qt::Key_Return);
    CHECK(draft.GetText() ==
          prefix + QLatin1Char('\n') +
              (prefix.startsWith(QLatin1Char('/')) == true ? QStringLiteral("/// ") : QString(9, QLatin1Char(' '))));
    view.Editor.Undo();
    CHECK(draft.GetText() == prefix);
}

TEST_CASE("Timeout writes only the requested Slang snapshot and never cleans newer input", "[editor][automatic-format]")
{
    SkipWithoutFormatter();
    AutomaticSettings settings(true);
    QTemporaryDir project;
    const QString path = project.filePath(QStringLiteral("slow.slang"));
    WriteFile(path, "int a=1;\n");
    const QString adapter = QStringLiteral("scripts/python/ludus_tools");
    REQUIRE(QDir(project.path()).mkpath(adapter) == true);
    WriteFile(project.filePath(adapter + QStringLiteral("/slang_format.py")),
              "import sys,time\nsys.stdin.read()\ntime.sleep(2)\nprint('int a = 1;')\n");
    ShaderFileFormatting formatting(project.path(), QStringLiteral(LUDUS_TEST_PYTHON));
    CodeEditorArea area;
    QObject::connect(&area, &CodeEditorArea::FileTabOpened, &formatting, [&formatting](CodeDocumentTab* tab) {
        formatting.Attach(*tab);
    });
    formatting.SetProjectRoot(project.path());
    area.SetProjectEpoch(1);
    REQUIRE(area.OpenFile(path, false) == true);
    CodeDocumentTab* tab = area.GetActiveTabOrNull();
    REQUIRE(tab != nullptr);
    CodeEditor& editor = tab->GetEditor();
    editor.moveCursor(QTextCursor::Start);
    QTest::keyClicks(&editor, QStringLiteral("static "));
    REQUIRE(area.SaveActiveTab() == true);
    REQUIRE(ReadShader(path) == "static int a=1;\n");
    QTest::keyClicks(&editor, QStringLiteral("const "));
    QTest::qWait(80);
    CHECK(editor.toPlainText() == QStringLiteral("static const int a=1;\n"));
    CHECK(tab->GetHostOrNull()->IsDirty() == true);
    CHECK(ReadShader(path) == "static int a=1;\n");
    bool hasWarning = false;
    for (QLabel* label : tab->GetBanner().findChildren<QLabel*>())
    {
        hasWarning = hasWarning == true || label->text().contains(QStringLiteral("timed out"));
    }
    CHECK(hasWarning == true);
}

TEST_CASE("IME commit, active completion and pasted shader punctuation do not start formatting",
          "[editor][automatic-format]")
{
    AutomaticSettings settings(true);
    SlangDraft draft(QStringLiteral("int a=1"));
    SlangView view(draft.GetHost(), draft.GetRoot());
    view.Editor.show();
    tests::SettleFocus(view.Editor);
    view.Editor.moveCursor(QTextCursor::End);
    QSignalSpy triggers(&view.Editor, &CodeEditor::ShaderTerminatorTyped);
    QInputMethodEvent preedit(QStringLiteral("a"), {});
    QCoreApplication::sendEvent(&view.Editor, &preedit);
    QInputMethodEvent commit;
    commit.setCommitString(QStringLiteral(";"));
    QCoreApplication::sendEvent(&view.Editor, &commit);
    QApplication::clipboard()->setText(QStringLiteral("int b=2;"));
    view.Editor.paste();
    view.Editor.ShowCompletions({QStringLiteral("word")}, {QStringLiteral("info")});
    QTest::keyClicks(&view.Editor, QStringLiteral(";"));
    CHECK(triggers.isEmpty() == true);
}

TEST_CASE("The shader context menu keeps save and typing preferences separate by language",
          "[editor][automatic-format]")
{
    AutomaticSettings settings(false);
    QMenu menu;
    PopulateShaderFormattingMenu(menu, CodeLanguage::Lusl);
    REQUIRE(menu.actions().size() == 1);
    QMenu* submenuOrNull = menu.actions().first()->menu();
    REQUIRE(submenuOrNull != nullptr);
    const QString capture = qEnvironmentVariable("LUDUS_AUTOMATIC_FORMAT_CAPTURE");
    if (capture.isEmpty() == false)
    {
        submenuOrNull->adjustSize();
        REQUIRE(submenuOrNull->grab().save(capture) == true);
    }
    const auto findAction = [submenuOrNull](const QString& label) -> QAction* {
        for (QAction* action : submenuOrNull->actions())
        {
            if (action->text() == label)
            {
                return action;
            }
        }
        FAIL("Missing automatic formatting action");
        return nullptr;
    };
    CHECK(findAction(QStringLiteral("Modified functions"))->isChecked() == true);
    findAction(QStringLiteral("Off"))->trigger();
    findAction(QStringLiteral("Format block on }"))->trigger();
    const QSettings preferences;
    CHECK(preferences.value(settings.Prefix + QStringLiteral("formatOnSave")).toBool() == false);
    CHECK(preferences.value(settings.Prefix + QStringLiteral("onBrace")).toBool() == false);
    CHECK(preferences.value(settings.Prefix + QStringLiteral("onSemicolon")).toBool() == true);
    CHECK(preferences.contains(QStringLiteral("codeEditor/slang/formatOnSave")) == false);
}

TEST_CASE("Shader terminator input to paint distribution", "[.benchmark][shader-latency]")
{
    const bool isSlang = GENERATE(false, true);
    const bool isEnabled = GENERATE(false, true);
    AutomaticSettings settings(isSlang);
    QSettings().setValue(settings.Prefix + QStringLiteral("onSemicolon"), isEnabled);
    SlangDraft draft(QStringLiteral("void F()\n{\n    int variable=1\n}\n"));
    SlangView view(draft.GetHost(), draft.GetRoot());
    view.Editor.SetLanguage(isSlang == true ? CodeLanguage::Slang : CodeLanguage::Lusl);
    view.Editor.show();
    tests::SettleFocus(view.Editor);
    CodeLatencyProbe& probe = view.Editor.GetLatencyProbe();
    const int32 position = static_cast<int32>(draft.GetText().indexOf(QStringLiteral("\n}")));
    view.Select(position, position);
    probe.Start();
    for (int32 iteration = 0; iteration < 100; ++iteration)
    {
        QTest::keyClicks(&view.Editor, QStringLiteral(";"));
        view.Editor.viewport()->repaint();
        QCoreApplication::processEvents();
        view.Editor.Undo();
    }
    probe.Stop();
    CAPTURE(isSlang, isEnabled);
    REQUIRE(probe.GetSampleCount() == 100);
    WARN("Key to paint ns, Slang " << isSlang << ", enabled " << isEnabled << ", p50 "
                                   << probe.GetPercentileNanoseconds(50) << ", p95 "
                                   << probe.GetPercentileNanoseconds(95) << ", p99 "
                                   << probe.GetPercentileNanoseconds(99));
}
#endif
