#include "design_tokens.h"
#include "focus_fixture.h"
#include "internal/code_assistance.h"
#include "internal/code_document_controller.h"
#include "internal/code_editor.h"
#include "internal/code_file_document.h"
#include "internal/code_syntax_service.h"
#include "internal/code_workspace_edit_preview.h"
#include "internal/language_client.h"
#include "internal/language_profiles.h"

#include <catch2/catch_test_macros.hpp>

#include <QAction>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QPalette>
#include <QPushButton>
#include <QSet>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextLayout>
#include <QUrl>

using namespace ludus::editor;
using namespace ludus::foundation;

// Directional argument bindings in the code editor (docs/architecture/code-editor.md#lusl-parameter-highlighting), over
// both ways the Editor reaches the LUSL language service: the `luslc lsp` process of the native Editor and the
// in-process service of the browser Editor.
namespace
{
/// A cold sanitizer build checks the scene header slowly (milliseconds).
constexpr int REPLY_WAIT_MILLISECONDS = 15000;
/// Longer than the pauses that follow an edit, for results that must not appear (milliseconds).
constexpr int QUIET_WAIT_MILLISECONDS = 700;

const QString CALL_MIGRATION = QStringLiteral("Write this call's arguments with direction operators");
const QString FILE_MIGRATION = QStringLiteral("Write every call in this file with direction operators");

const QByteArray KNIFE = "struct SceneQueries\n{\n    uint32 Failures;\n};\n"
                         "static const uint32 SCENE_FAILURE_INVALID_ARGUMENT = 3;\n\n"
                         "float32x3 RejectKnifeSample(inout SceneQueries queries, in uint32 reason)\n{\n"
                         "    queries.Failures = queries.Failures + reason;\n    return float32x3(0);\n}\n";

/// `Fail` calls RejectKnifeSample with `arguments`, from a scope holding a local named `queries`.
QByteArray MakeCaller(const QByteArray& arguments)
{
    return KNIFE +
           "float32x3 Fail(in SceneQueries scene, out uint32 count)\n{\n"
           "    SceneQueries queries = scene;\n    count = 1;\n"
           "    return RejectKnifeSample(" +
           arguments + ");\n}\n";
}

const QByteArray BOUND = "\n        queries <=> queries, // keep\n        reason   = SCENE_FAILURE_INVALID_ARGUMENT";

/// One LUSL file open in an editor over the language service, reached through `isInProcess`'s transport.
struct BindingSession final
{
    BindingSession(const QByteArray& text, bool isInProcess, const QStringList& options = {})
        : Root(QFileInfo(Temporary.path()).canonicalFilePath()), Host(writeSource(text), 1), Document(Editor),
          Assistance(Editor, Document), Options(options), IsInProcess(isInProcess)
    {
        Document.Bind(&Host);
        Editor.SetLanguage(CodeLanguage::Lusl);
        QObject::connect(&Assistance, &CodeAssistance::ContextRequested, &Editor, [this]() { SetContext(false); });
        QObject::connect(&Assistance, &CodeAssistance::StatusChanged, &Editor, [this](const QString& message) {
            Status = message;
        });
        Editor.resize(900, 480);
        Editor.show();
        Editor.setFocus();
        SetContext(true);
    }

    void SetContext(bool shouldStart)
    {
        Assistance.SetContext(IsInProcess == true ? QStringLiteral("luslc") : qEnvironmentVariable("LUDUS_LUSLC"),
                              Root,
                              QUrl::fromLocalFile(Host.GetCanonicalPath()).toString(),
                              {},
                              {},
                              QStringList{QStringLiteral("lsp"), QStringLiteral("--root"), Root} + Options,
                              {},
                              IsInProcess == true ? GetInProcessLuslServerProfile() : GetLuslServerProfile(),
                              {},
                              shouldStart);
    }

    [[nodiscard]] QByteArray GetDraft() const
    {
        const CodeDocumentSnapshot snapshot = Host.GetSnapshot();
        return {snapshot.Text.GetDataOrNull(), static_cast<qsizetype>(snapshot.Text.GetSize())};
    }

    /// The position of occurrence `index` of `text`.
    [[nodiscard]] int32 Find(const QString& text, int32 index = 0) const
    {
        qsizetype position = Editor.toPlainText().indexOf(text);
        for (int32 skipped = 0; skipped < index && position >= 0; ++skipped)
        {
            position = Editor.toPlainText().indexOf(text, position + 1);
        }
        REQUIRE(position >= 0);
        return static_cast<int32>(position);
    }

    /// The role the language service gave the name at `position`, or Default.
    [[nodiscard]] CodeSyntaxRole GetRole(int32 position) const
    {
        for (const CodeSyntaxToken& token : Editor.GetSemanticTokens())
        {
            if (token.GetStart() <= position && position < token.GetEnd())
            {
                return token.GetRole();
            }
        }
        return CodeSyntaxRole::Default;
    }

    [[nodiscard]] bool WaitForTokens(bool isExpected)
    {
        return QTest::qWaitFor([&]() { return Editor.GetSemanticTokens().isEmpty() != isExpected; },
                               REPLY_WAIT_MILLISECONDS);
    }

    void PlaceCaret(int32 position)
    {
        QTextCursor cursor(Editor.document());
        cursor.setPosition(position);
        Editor.setTextCursor(cursor);
    }

    [[nodiscard]] QListWidget& GetPopup()
    {
        QListWidget* popupOrNull = Editor.findChild<QListWidget*>(QStringLiteral("codeCompletionList"));
        REQUIRE(popupOrNull != nullptr);
        return *popupOrNull;
    }

    /// Ask for completion at `position` and wait for the list.
    [[nodiscard]] QListWidget& Complete(int32 position)
    {
        PlaceCaret(position);
        ludus::editor::tests::SettleFocus(Editor);
        Assistance.Request(false);
        QListWidget& popup = GetPopup();
        REQUIRE(QTest::qWaitFor([&popup]() { return popup.isVisible(); }, REPLY_WAIT_MILLISECONDS));
        return popup;
    }

    /// Ask for the code actions at `position` and return the one titled `title`.
    [[nodiscard]] QAction& FindAction(int32 position, const QString& title)
    {
        PlaceCaret(position);
        ludus::editor::tests::SettleFocus(Editor);
        for (QAction* action : Editor.actions())
        {
            if (action->objectName() == QStringLiteral("codeEditorCodeActions"))
            {
                action->trigger();
            }
        }
        QAction* foundOrNull = nullptr;
        const auto findOpenAction = [&]() {
            for (const QMenu* menu : Editor.findChildren<QMenu*>(QStringLiteral("codeEditorCodeActionMenu")))
            {
                for (QAction* action : menu->isVisible() == true ? menu->actions() : QList<QAction*>{})
                {
                    foundOrNull = action->text().startsWith(title) == true ? action : foundOrNull;
                }
            }
            return foundOrNull != nullptr;
        };
        const bool hasFound = QTest::qWaitFor(findOpenAction, REPLY_WAIT_MILLISECONDS);
        INFO(title.toStdString() << ": " << Status.toStdString());
        REQUIRE(hasFound == true);
        return *foundOrNull;
    }

    void CloseMenus()
    {
        for (QMenu* menu : Editor.findChildren<QMenu*>(QStringLiteral("codeEditorCodeActionMenu")))
        {
            menu->close();
        }
    }

    void ChooseAction(int32 position, const QString& title)
    {
        QAction& action = FindAction(position, title);
        REQUIRE(action.isEnabled() == true);
        action.trigger();
        CloseMenus();
    }

    [[nodiscard]] CodeWorkspaceEditPreview& GetPreview()
    {
        INFO(Status.toStdString());
        CodeWorkspaceEditPreview* previewOrNull = nullptr;
        for (CodeWorkspaceEditPreview* preview : Editor.findChildren<CodeWorkspaceEditPreview*>())
        {
            previewOrNull = preview->isVisible() == true ? preview : previewOrNull;
        }
        REQUIRE(previewOrNull != nullptr);
        return *previewOrNull;
    }

    void MoveHistory(bool shouldRedo)
    {
        QList<CodeTextSelection> selections;
        REQUIRE((shouldRedo == true ? Host.Redo(selections) : Host.Undo(selections)) == true);
        Document.Synchronize();
    }

private:
    [[nodiscard]] CodeFileLoadResult writeSource(const QByteArray& text) const
    {
        const QString path = QDir(Root).filePath(QStringLiteral("program.lusl"));
        QFile file(path);
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        REQUIRE(file.write(text) == text.size());
        file.close();
        return LoadCodeFile(path);
    }

public:
    QTemporaryDir Temporary;
    QString Root;
    CodeFileDocument Host;
    CodeEditor Editor;
    CodeDocumentController Document;
    CodeAssistance Assistance;
    QStringList Options;
    QString Status;
    bool IsInProcess;
};

/// Run `check` over the in-process service and, where LUDUS_LUSLC names a build, over `luslc lsp`.
template <typename Check>
void ForEachTransport(const Check& check)
{
    for (const bool isInProcess : {true, false})
    {
        if (isInProcess == false && qEnvironmentVariableIsEmpty("LUDUS_LUSLC") == true)
        {
            continue;
        }
        INFO((isInProcess == true ? "in-process service" : "luslc lsp"));
        check(isInProcess);
    }
}

/// The color the view gives `position`.
QColor GetForeground(const CodeEditor& editor, int32 position)
{
    const QTextBlock block = editor.document()->findBlock(position);
    const int32 column = position - block.position();
    QColor colour;
    for (const QTextLayout::FormatRange& range : block.layout()->formats())
    {
        colour =
            range.start <= column && column < range.start + range.length ? range.format.foreground().color() : colour;
    }
    return colour;
}
} // namespace

TEST_CASE("LUSL parameters keep their declared direction at every bound use",
          "[editor][code-editor][lusl][argument-bindings]")
{
    ForEachTransport([](bool isInProcess) {
        const QByteArray source = MakeCaller(BOUND);
        BindingSession session(source, isInProcess);
        REQUIRE(session.WaitForTokens(true) == true);
        const QString name = QStringLiteral("queries");
        // The declaration, then the write and the read of the same inout parameter.
        for (int32 use = 0; use < 3; ++use)
        {
            CHECK(session.GetRole(session.Find(name, use)) == CodeSyntaxRole::InOutParameter);
        }
        CHECK(session.GetRole(session.Find(QStringLiteral("reason"))) == CodeSyntaxRole::InputParameter);
        CHECK(session.GetRole(session.Find(QStringLiteral("reason;"))) == CodeSyntaxRole::InputParameter);
        CHECK(session.GetRole(session.Find(QStringLiteral("count)"))) == CodeSyntaxRole::OutputParameter);
        CHECK(session.GetRole(session.Find(QStringLiteral("count = 1"))) == CodeSyntaxRole::OutputParameter);
        // The local of the same name has no direction, and neither side of the binding borrows one.
        CHECK(session.GetRole(session.Find(QStringLiteral("queries = scene"))) == CodeSyntaxRole::Default);
        const int32 label = session.Find(QStringLiteral("queries <=> queries"));
        CHECK(session.GetRole(label) == CodeSyntaxRole::Parameter);
        CHECK(session.GetRole(session.Find(QStringLiteral("queries, // keep"))) == CodeSyntaxRole::Default);

        // Coloring is presentation: no edit, save state or history.
        CHECK(session.GetDraft() == source);
        CHECK(session.Host.IsDirty() == false);
        CHECK(session.Host.CanUndo() == false);

        // Hover names the direction, so it does not depend on color.
        Q_EMIT session.Editor.HoverRequested(session.Find(name, 1));
        REQUIRE(QTest::qWaitFor([&]() { return session.Editor.GetHoverText().isEmpty() == false; },
                                REPLY_WAIT_MILLISECONDS));
        CHECK(session.Editor.GetHoverText().contains(QStringLiteral("inout SceneQueries queries")) == true);
    });
}

TEST_CASE("Parameter directions have distinct colors in every theme", "[editor][code-editor][lusl][argument-bindings]")
{
    BindingSession session(MakeCaller(BOUND), true);
    REQUIRE(session.WaitForTokens(true) == true);
    using design::ThemeColour;
    for (const bool isDark : {false, true})
    {
        for (const bool isHighContrast : {false, true})
        {
            INFO("dark " << isDark << ", high contrast " << isHighContrast);
            const auto getColour = [isDark, isHighContrast](ThemeColour role) {
                return QColor::fromRgb(design::GetThemeArgb(role, isDark, isHighContrast));
            };
            QPalette palette;
            palette.setColor(QPalette::Base, getColour(ThemeColour::SurfacePanel));
            palette.setColor(QPalette::Text, getColour(ThemeColour::TextPrimary));
            session.Editor.setPalette(palette);
            const int32 update = session.Find(QStringLiteral("queries.Failures"));
            const int32 input = session.Find(QStringLiteral("reason;"));
            const int32 output = session.Find(QStringLiteral("count = 1"));
            const auto hasColours = [&]() {
                return GetForeground(session.Editor, update) == getColour(ThemeColour::SyntaxParameterUpdate) &&
                       GetForeground(session.Editor, input) == getColour(ThemeColour::SyntaxParameterInput) &&
                       GetForeground(session.Editor, output) == getColour(ThemeColour::SyntaxParameterOutput);
            };
            CHECK(QTest::qWaitFor(hasColours) == true);
            const QSet<QRgb> distinct{getColour(ThemeColour::SyntaxParameterUpdate).rgb(),
                                      getColour(ThemeColour::SyntaxParameterInput).rgb(),
                                      getColour(ThemeColour::SyntaxParameterOutput).rgb(),
                                      getColour(ThemeColour::SyntaxParameter).rgb(),
                                      getColour(ThemeColour::SyntaxVariable).rgb()};
            CHECK(distinct.size() == 5);
        }
    }
}

TEST_CASE("Parameter colors follow edits and shader contexts and fall back to syntax colors",
          "[editor][code-editor][lusl][argument-bindings]")
{
    ForEachTransport([](bool isInProcess) {
        const QByteArray source = "#if IS_OUTPUT\nvoid Load(out uint32 value)\n#else\nvoid Load(inout uint32 value)\n"
                                  "#endif\n{\n    value = 1;\n}\n";
        BindingSession session(source, isInProcess, {QStringLiteral("--define"), QStringLiteral("IS_OUTPUT=1")});
        REQUIRE(session.WaitForTokens(true) == true);
        const QString use = QStringLiteral("value = 1");
        CHECK(session.GetRole(session.Find(use)) == CodeSyntaxRole::OutputParameter);

        // Another program's configuration declares another direction for the same text.
        session.Options = {QStringLiteral("--define"), QStringLiteral("IS_OUTPUT=0")};
        session.Assistance.ClearContext();
        CHECK(session.Editor.GetSemanticTokens().isEmpty() == true);
        session.SetContext(true);
        REQUIRE(session.WaitForTokens(true) == true);
        CHECK(session.GetRole(session.Find(use)) == CodeSyntaxRole::InOutParameter);

        // A name declared inside the body takes over from the parameter there.
        QTextCursor cursor(session.Editor.document());
        cursor.setPosition(session.Find(use));
        cursor.insertText(QStringLiteral("value = 2;\n    { uint32 value = 0; value = 3; }\n    "));
        REQUIRE(QTest::qWaitFor(
            [&]() {
                return session.GetRole(session.Find(QStringLiteral("value = 2"))) == CodeSyntaxRole::InOutParameter;
            },
            REPLY_WAIT_MILLISECONDS));
        CHECK(session.GetRole(session.Find(QStringLiteral("value = 3"))) == CodeSyntaxRole::Default);
        CHECK(session.GetRole(session.Find(use)) == CodeSyntaxRole::InOutParameter);

        // Text that no longer resolves loses the roles and keeps its syntax colors.
        cursor.setPosition(session.Find(use));
        cursor.insertText(QStringLiteral("return (;\n    "));
        REQUIRE(session.WaitForTokens(false) == true);
        CHECK(QTest::qWaitFor([&]() {
                  return GetForeground(session.Editor, session.Find(QStringLiteral("return"))).isValid();
              }) == true);
    });
}

TEST_CASE("Accepting a same-name binding replaces only the typed prefix as one edit",
          "[editor][code-editor][lusl][argument-bindings][completion]")
{
    ForEachTransport([](bool isInProcess) {
        const QByteArray typed =
            MakeCaller("\n        quer, // keep\n        reason   = SCENE_FAILURE_INVALID_ARGUMENT");
        const QByteArray completed = MakeCaller(BOUND);
        BindingSession session(typed, isInProcess);
        const int32 caret = session.Find(QStringLiteral("quer,")) + 4;
        QListWidget& popup = session.Complete(caret);
        CHECK(popup.item(0)->text().startsWith(QStringLiteral("queries <=> queries")) == true);
        CHECK(popup.currentRow() == 0);

        // Dismissing changes nothing.
        QTest::keyClick(&session.Editor, Qt::Key_Escape);
        CHECK(popup.isVisible() == false);
        CHECK(session.GetDraft() == typed);
        CHECK(session.Host.CanUndo() == false);

        static_cast<void>(session.Complete(caret));
        QTest::keyClick(&session.Editor, Qt::Key_Return);
        CHECK(session.GetDraft() == completed);
        // The shared checker accepts the call.
        REQUIRE(session.WaitForTokens(true) == true);
        CHECK(session.Editor.GetAnalysisDiagnosticCount() == 0);
        session.MoveHistory(false);
        CHECK(session.GetDraft() == typed);
        CHECK(session.Host.CanUndo() == false);
        session.MoveHistory(true);
        CHECK(session.GetDraft() == completed);
    });
}

TEST_CASE("Completion selects each direction and withholds unsuitable bindings but not other names",
          "[editor][code-editor][lusl][argument-bindings][completion]")
{
    struct Case final
    {
        QByteArray Function;
        QString Prefix;
        /// The binding offered, or empty.
        QString Expected;
    };
    const QByteArray declarations =
        KNIFE + "void Generate(in uint32 launch, out uint32 ray)\n{\n    ray = launch;\n}\n";
    const QList<Case> cases{
        {"void Use(in uint32 launch)\n{\n    uint32 ray;\n    Generate(laun, ray => ray);\n}\n",
         QStringLiteral("laun"),
         QStringLiteral("launch = launch")},
        {"void Use(in uint32 launch)\n{\n    uint32 ray;\n    Generate(launch = launch, ra);\n}\n",
         QStringLiteral("ra"),
         QStringLiteral("ray => ray")},
        // Valid for out, but inout reads it first.
        {"void Use()\n{\n    SceneQueries queries;\n    RejectKnifeSample(quer, reason = 1);\n}\n",
         QStringLiteral("quer"),
         {}},
        // Already bound.
        {"void Use(inout SceneQueries queries)\n{\n    RejectKnifeSample(queries <=> queries, quer);\n}\n",
         QStringLiteral("quer"),
         {}},
    };
    for (const Case& entry : cases)
    {
        INFO(entry.Function.constData());
        BindingSession session(declarations + entry.Function, true);
        const QString text = session.Editor.toPlainText();
        // The prefix ends at the argument's own separator, after the declarations.
        const qsizetype call = text.lastIndexOf(QStringLiteral("(")) + 1;
        qsizetype start = text.indexOf(entry.Prefix + QLatin1Char(','), call);
        start = start >= 0 ? start : text.indexOf(entry.Prefix + QLatin1Char(')'), call);
        REQUIRE(start >= 0);
        const QListWidget& popup = session.Complete(static_cast<int32>(start + entry.Prefix.size()));
        QStringList bindings;
        QStringList others;
        for (int32 row = 0; row < popup.count(); ++row)
        {
            const QString label = popup.item(row)->text().section(QStringLiteral("  "), 0, 0);
            (label.contains(QLatin1Char('=')) == true ? bindings : others).append(label);
        }
        CHECK(bindings == (entry.Expected.isEmpty() == true ? QStringList{} : QStringList{entry.Expected}));
        CHECK(others.isEmpty() == false);
    }
}

TEST_CASE("A completion reply for old text or an old context never shows",
          "[editor][code-editor][lusl][argument-bindings][completion]")
{
    ForEachTransport([](bool isInProcess) {
        const QByteArray typed = MakeCaller("quer, reason = 1");
        BindingSession session(typed, isInProcess);
        REQUIRE(QTest::qWaitFor([&]() { return session.Editor.GetAnalysisDiagnosticCount() > 0; },
                                REPLY_WAIT_MILLISECONDS));
        const int32 caret = session.Find(QStringLiteral("quer,")) + 4;
        const QListWidget& popup = session.GetPopup();

        // The name changes while the request runs: its binding does not match the new text.
        session.PlaceCaret(caret);
        session.Assistance.Request(false);
        session.Editor.textCursor().insertText(QStringLiteral("Z"));
        QTest::qWait(QUIET_WAIT_MILLISECONDS);
        CHECK(popup.isVisible() == false);
        QByteArray edited = typed;
        edited.replace("(quer,", "(querZ,");
        CHECK(session.GetDraft() == edited);

        // The shader context goes away while the request runs.
        session.MoveHistory(false);
        static_cast<void>(session.Complete(caret));
        QTest::keyClick(&session.Editor, Qt::Key_Escape);
        session.Assistance.Request(false);
        session.Assistance.ClearContext();
        QTest::qWait(QUIET_WAIT_MILLISECONDS);
        CHECK(popup.isVisible() == false);
        CHECK(session.GetDraft() == typed);
    });
}

TEST_CASE("A call migrates to direction operators as one edit after its blocked place is repaired",
          "[editor][code-editor][lusl][argument-bindings][migration]")
{
    ForEachTransport([](bool isInProcess) {
        // CRLF lines, and characters of two and four UTF-8 bytes before the edits on their line.
        const QByteArray blocked = QByteArray("#define UPDATED inout queries\n" +
                                              MakeCaller("/* \xc3\xa9\xf0\x9f\x98\x80 */ UPDATED, /* why */ 1"))
                                       .replace("\n", "\r\n");
        QByteArray repaired = blocked;
        repaired.replace("UPDATED,", "inout queries,");
        QByteArray migrated = blocked;
        migrated.replace("UPDATED, /* why */ 1", "queries <=> queries, /* why */ reason = 1");
        BindingSession session(blocked, isInProcess);
        const QString call = QStringLiteral("RejectKnifeSample(/*");

        // The macro owns the text: the edit is refused with its reason, and nothing changes.
        const QAction& refused = session.FindAction(session.Find(call), CALL_MIGRATION);
        CHECK(refused.isEnabled() == false);
        CHECK((refused.text() + refused.toolTip()).contains(QStringLiteral("macro")) == true);
        session.CloseMenus();
        CHECK(session.GetDraft() == blocked);
        CHECK(session.Host.CanUndo() == false);

        QTextCursor cursor(session.Editor.document());
        const int32 use = session.Find(QStringLiteral("UPDATED,"));
        cursor.setPosition(use);
        cursor.setPosition(use + 7, QTextCursor::KeepAnchor);
        cursor.insertText(QStringLiteral("inout queries"));
        REQUIRE(session.GetDraft() == repaired);
        session.ChooseAction(session.Find(call), CALL_MIGRATION);
        INFO(session.Status.toStdString());
        CHECK(session.GetDraft() == migrated);
        session.MoveHistory(false);
        CHECK(session.GetDraft() == repaired);
        session.MoveHistory(true);
        CHECK(session.GetDraft() == migrated);
    });
}

TEST_CASE("Migrating a file previews, rejects a changed draft and then applies as one edit",
          "[editor][code-editor][lusl][argument-bindings][migration]")
{
    ForEachTransport([](bool isInProcess) {
        const QByteArray source = MakeCaller("inout queries, 1");
        BindingSession session(source, isInProcess);
        const QString call = QStringLiteral("RejectKnifeSample(inout queries");
        session.ChooseAction(session.Find(call), FILE_MIGRATION);
        session.GetPreview().reject();
        CHECK(session.GetDraft() == source);

        // The draft changes while the preview is open: applying it changes nothing and says so.
        session.ChooseAction(session.Find(call), FILE_MIGRATION);
        CodeWorkspaceEditPreview& stale = session.GetPreview();
        QTextCursor cursor(session.Editor.document());
        cursor.movePosition(QTextCursor::End);
        cursor.insertText(QStringLiteral("// typed\n"));
        session.Status.clear();
        stale.accept();
        CHECK(session.GetDraft() == source + "// typed\n");
        CHECK(session.Status.isEmpty() == false);

        session.ChooseAction(session.Find(call), FILE_MIGRATION);
        session.GetPreview().accept();
        CHECK(session.GetDraft() == MakeCaller("queries <=> queries, reason = 1") + "// typed\n");
        session.MoveHistory(false);
        CHECK(session.GetDraft() == source + "// typed\n");
    });
}

TEST_CASE("The in-process LUSL service refuses arguments it does not know", "[editor][code-editor][lusl]")
{
    QTemporaryDir temporary;
    LanguageClient client;
    QSignalSpy ready(&client, &LanguageClient::Ready);
    QSignalSpy failed(&client, &LanguageClient::Failed);
    const QStringList arguments{QStringLiteral("lsp"), QStringLiteral("--root"), temporary.path()};
    client.Start(GetInProcessLuslServerProfile(), {}, temporary.path(), arguments);
    REQUIRE(QTest::qWaitFor([&]() { return ready.size() == 1; }, REPLY_WAIT_MILLISECONDS));
    CHECK(client.IsReady() == true);
    client.Stop();
    CHECK(client.IsReady() == false);
    for (const QStringList& rejected : {QStringList{},
                                        QStringList{QStringLiteral("check")},
                                        arguments + QStringList{QStringLiteral("--define")},
                                        arguments + QStringList{QStringLiteral("--write"), QStringLiteral("now")}})
    {
        failed.clear();
        client.Start(GetInProcessLuslServerProfile(), {}, temporary.path(), rejected);
        REQUIRE(QTest::qWaitFor([&]() { return failed.size() == 1; }, REPLY_WAIT_MILLISECONDS));
        CHECK(failed.first().first().toString().contains(QStringLiteral("Retry assistance")) == true);
        CHECK(client.IsReady() == false);
    }
}

TEST_CASE("LUSL output initializers show required destinations, refresh after header edits and format twice",
          "[editor][code-editor][lusl][output-initializers]")
{
    ForEachTransport([](bool isInProcess) {
        const QByteArray header = "#pragma once\n"
                                  "struct Ray\n{\n    float32 Range;\n};\n"
                                  "struct RayQueryContext\n{\n    uint32 Failures;\n};\n"
                                  "bool TryAcceptSample(in float32 scale = 1,\n"
                                  "                     out Ray ray = 0,\n"
                                  "                     out float32 plain,\n"
                                  "                     inout RayQueryContext queries)\n{\n"
                                  "    if (scale <= 0)\n    {\n        plain = 0;\n        return false;\n    }\n"
                                  "    plain = scale;\n"
                                  "    queries.Failures += 1;\n"
                                  "    return true;\n}\n";
        const QByteArray complete =
            "#include \"sampling.luslh\"\n"
            "bool Use(inout RayQueryContext queries)\n{\n"
            "    float32 scale = 1; // keep\n"
            "    Ray ray;\n"
            "    float32 plain;\n"
            "    return TryAcceptSample(scale = scale, ray => ray, plain => plain, queries <=> queries);\n"
            "}\n";
        BindingSession session("// waiting for header\n", isInProcess);
        const QString headerPath = QDir(session.Root).filePath(QStringLiteral("sampling.luslh"));
        const auto writeHeader = [&headerPath](const QByteArray& content) {
            QFile file(headerPath);
            REQUIRE(file.open(QIODevice::WriteOnly) == true);
            REQUIRE(file.write(content) == content.size());
            file.close();
        };
        writeHeader(header);
        session.Editor.selectAll();
        session.Editor.textCursor().insertText(QString::fromUtf8(complete));
        session.Document.Synchronize();
        REQUIRE(session.WaitForTokens(true) == true);
        REQUIRE(QTest::qWaitFor([&]() { return session.Editor.GetAnalysisDiagnosticCount() == 0; },
                                REPLY_WAIT_MILLISECONDS));

        QLabel* signatureOrNull = session.Editor.findChild<QLabel*>(QStringLiteral("codeSignatureHelp"));
        REQUIRE(signatureOrNull != nullptr);
        const auto requestSignature = [&](int32 caret) {
            session.PlaceCaret(caret);
            ludus::editor::tests::SettleFocus(session.Editor);
            session.Assistance.Request(true);
            REQUIRE(QTest::qWaitFor([&]() { return signatureOrNull->isVisible() == true; }, REPLY_WAIT_MILLISECONDS));
            return signatureOrNull->text();
        };

        // Signature help shows all four parameter kinds and explains the initialized output.
        const QString signatureHtml = requestSignature(session.Find(QStringLiteral("ray => ray")) + 7);
        CHECK(signatureHtml.contains(QStringLiteral("in float32 scale = 1")) == true);
        CHECK(signatureHtml.contains(QStringLiteral("out Ray ray = 0")) == true);
        CHECK(signatureHtml.contains(QStringLiteral("out float32 plain")) == true);
        CHECK(signatureHtml.contains(QStringLiteral("inout RayQueryContext queries")) == true);
        CHECK(signatureHtml.contains(
                  QStringLiteral("Required destination. The function initializes ray to zero on entry.")) == true);

        // Hover explains the initialized output directly on the argument label.
        const int32 labelPosition = session.Find(QStringLiteral("ray => ray"));
        Q_EMIT session.Editor.HoverRequested(labelPosition);
        REQUIRE(QTest::qWaitFor([&]() { return session.Editor.GetHoverText().isEmpty() == false; },
                                REPLY_WAIT_MILLISECONDS));
        CHECK(session.Editor.GetHoverText().contains(QStringLiteral("out Ray ray = 0")) == true);
        CHECK(session.Editor.GetHoverText().contains(
                  QStringLiteral("Required destination. The function initializes ray to zero on entry.")) == true);

        // Completion never omits the initialized output even when `ray` is uninitialized.
        const QByteArray typed = QByteArray(complete).replace("ray => ray", "ra");
        session.Editor.selectAll();
        session.Editor.textCursor().insertText(QString::fromUtf8(typed));
        session.Document.Synchronize();
        const int32 caret = session.Find(QStringLiteral("ra, plain")) + 2;
        const QListWidget& popup = session.Complete(caret);
        QString bindingText;
        for (int32 row = 0; row < popup.count(); ++row)
        {
            if (popup.item(row)->text().startsWith(QStringLiteral("ray => ray")) == true)
            {
                bindingText = popup.item(row)->text();
            }
        }
        CHECK(bindingText.contains(QStringLiteral("out Ray ray = 0")) == true);
        QTest::keyClick(&session.Editor, Qt::Key_Escape);

        // Removing the output destination produces a local actionable diagnostic and highlights `ray`.
        const QByteArray removed = QByteArray(complete).replace("ray => ray, ", "");
        session.Editor.selectAll();
        session.Editor.textCursor().insertText(QString::fromUtf8(removed));
        session.Document.Synchronize();
        REQUIRE(QTest::qWaitFor([&]() { return session.Editor.GetAnalysisDiagnosticCount() > 0; },
                                REPLY_WAIT_MILLISECONDS));
        const QString diagnosticText =
            session.Editor.DescribeDiagnosticsAt(session.Find(QStringLiteral("TryAcceptSample(")));
        CHECK(diagnosticText.contains(QStringLiteral("needs a destination for parameter 'ray'")) == true);
        CHECK(diagnosticText.contains(QStringLiteral("initialized on entry, still required")) == true);
        CHECK(diagnosticText.contains(QStringLiteral("add 'ray => value'")) == true);

        // Signature help points at `out Ray ray = 0` in the emptied slot.
        const QByteArray slot =
            QByteArray(removed).replace("scale = scale, plain => plain", "scale = scale, , plain => plain");
        session.Editor.selectAll();
        session.Editor.textCursor().insertText(QString::fromUtf8(slot));
        session.Document.Synchronize();
        const QString missingSignatureHtml = requestSignature(session.Find(QStringLiteral(", , plain")) + 2);
        CHECK(missingSignatureHtml.contains(QStringLiteral("<b><u>out Ray ray = 0</u></b>")) == true);

        // Restoring the output destination clears the diagnostic.
        session.Editor.selectAll();
        session.Editor.textCursor().insertText(QString::fromUtf8(complete));
        session.Document.Synchronize();
        REQUIRE(QTest::qWaitFor([&]() { return session.Editor.GetAnalysisDiagnosticCount() == 0; },
                                REPLY_WAIT_MILLISECONDS));

        // Editing the included header refreshes signature help without changing the call.
        QByteArray updatedHeader = header;
        updatedHeader.replace("out Ray ray = 0,", "out Ray ray = { .Range = 2.0 },");
        writeHeader(updatedHeader);
        const QString refreshedHtml = requestSignature(session.Find(QStringLiteral("ray => ray")) + 7);
        CHECK(refreshedHtml.contains(QStringLiteral("out Ray ray = { .Range = 2.0 }")) == true);
        CHECK(refreshedHtml.contains(QStringLiteral(
                  "Required destination. The function initializes ray to { .Range = 2.0 } on entry.")) == true);
    });
}
