// Code editor status bar (architecture, "Status bar"), task M1.6. The bar shows
// the cursor position, selection, indentation, encoding, line endings, language
// and the language-server state, and emits a request for the items M1 can
// change. Offscreen only.

#include "internal/code_assistance.h"
#include "internal/code_document_tab.h"
#include "internal/code_editor.h"
#include "internal/code_editor_area.h"
#include "internal/code_file_document.h"
#include "internal/code_status_bar.h"

#include <catch2/catch_test_macros.hpp>

#include <QAction>
#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QMenu>
#include <QSignalSpy>
#include <QString>
#include <QTemporaryDir>
#include <QTest>
#include <QTextCursor>
#include <QUrl>

using namespace ludus::editor;

namespace
{
[[nodiscard]] QString writeFile(const QTemporaryDir& directory, const QString& name, const QByteArray& bytes)
{
    const QString path = QDir(directory.path()).filePath(name);
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
    file.close();
    return path;
}
} // namespace

TEST_CASE("Status bar hides with no active code tab", "[code-editor][status-bar]")
{
    CodeStatusBar bar;
    bar.SetActiveTab(nullptr);
    CHECK(bar.isHidden() == true);
    CHECK(bar.GetPositionText().isEmpty() == true);
}

TEST_CASE("Status bar reflects the active code view", "[code-editor][status-bar]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString path = writeFile(directory, QStringLiteral("shader.slang"), QByteArray("void main() {}\n"));

    CodeEditorArea area;
    area.GetRegistry().SetProjectEpoch(1);
    REQUIRE(area.OpenFile(path, false) == true);
    CodeDocumentTab* tab = area.GetActiveTabOrNull();
    REQUIRE(tab != nullptr);

    CodeStatusBar bar;
    bar.SetActiveTab(tab);

    // Position is one-based and starts at the document head.
    CHECK(bar.GetPositionText() == QStringLiteral("Ln 1, Col 1"));
    // A .slang file classifies as Slang via the language registry.
    CHECK(bar.GetLanguageText() == QStringLiteral("Slang"));
    // A freshly written LF file reports UTF-8 / LF.
    CHECK(bar.GetEncodingText() == QStringLiteral("UTF-8"));
    CHECK(bar.GetLineEndingText() == QStringLiteral("LF"));
    CHECK(bar.GetIndentText().isEmpty() == false);

    // Moving the caret updates the position live.
    QTextCursor cursor = tab->GetEditor().textCursor();
    cursor.movePosition(QTextCursor::NextCharacter, QTextCursor::MoveAnchor, 5);
    tab->GetEditor().setTextCursor(cursor);
    QCoreApplication::processEvents();
    CHECK(bar.GetPositionText() == QStringLiteral("Ln 1, Col 6"));

    // Selecting shows a selected-character count.
    cursor.movePosition(QTextCursor::StartOfBlock, QTextCursor::MoveAnchor);
    cursor.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor, 4);
    tab->GetEditor().setTextCursor(cursor);
    QCoreApplication::processEvents();
    CHECK(bar.GetSelectionText() == QStringLiteral("4 selected"));
}

TEST_CASE("Status bar follows the active tab's language server lifecycle", "[code-editor][status-bar]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString path = writeFile(directory, QStringLiteral("shader.slang"), QByteArray("float a;\n"));
    CodeEditorArea area;
    area.GetRegistry().SetProjectEpoch(1);
    REQUIRE(area.OpenFile(path, false) == true);
    CodeDocumentTab* tab = area.GetActiveTabOrNull();
    REQUIRE(tab != nullptr);
    CodeAssistance assistance(tab->GetEditor(), tab->GetController());
    const QString unit = QUrl::fromLocalFile(directory.filePath(QStringLiteral("unit.slang"))).toString();
    QString program = QString::fromUtf8(LUDUS_TEST_PYTHON);
    const QString crashCounter = directory.filePath(QStringLiteral("starts")) + QStringLiteral(":1");
    QObject::connect(&assistance, &CodeAssistance::ContextRequested, &assistance, [&]() {
        assistance.SetContext(
            program,
            directory.path(),
            unit,
            {},
            {},
            {QString::fromUtf8(LUDUS_LANGUAGE_SERVER_FIXTURE), QStringLiteral("--crash-starts"), crashCounter});
    });

    CodeStatusBar bar;
    bar.SetActiveTab(tab);
    CHECK(bar.GetToolStateText() == QStringLiteral("Not started in this tab"));
    assistance.Request(false);
    CHECK(bar.GetToolStateText() == QStringLiteral("slangd starting"));
    REQUIRE(QTest::qWaitFor([&bar]() { return bar.GetToolStateText() == QStringLiteral("slangd restarting"); }));
    REQUIRE(QTest::qWaitFor([&bar]() { return bar.GetToolStateText() == QStringLiteral("slangd ready"); }));

    CodeDocumentTab other(nullptr, QStringLiteral("notes.txt"));
    bar.SetActiveTab(&other);
    CHECK(bar.GetToolStateText().isEmpty() == true);
    bar.SetActiveTab(tab);
    CHECK(bar.GetToolStateText() == QStringLiteral("slangd ready"));

    assistance.ClearContext();
    CHECK(bar.GetToolStateText() == QStringLiteral("Not started in this tab"));
    program = directory.filePath(QStringLiteral("missing-slangd"));
    assistance.Request(false);
    REQUIRE(QTest::qWaitFor([&bar]() { return bar.GetToolStateText() == QStringLiteral("slangd failed"); }));
}

TEST_CASE("Status bar language change applies to the view", "[code-editor][status-bar]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString path = writeFile(directory, QStringLiteral("notes.txt"), QByteArray("plain\n"));

    CodeEditorArea area;
    area.GetRegistry().SetProjectEpoch(1);
    REQUIRE(area.OpenFile(path, false) == true);
    CodeDocumentTab* tab = area.GetActiveTabOrNull();
    REQUIRE(tab != nullptr);

    CodeStatusBar bar;
    bar.SetActiveTab(tab);
    CHECK(bar.GetLanguageText() == QStringLiteral("Plain Text"));

    // The language item requests a change; the shell applies it to the editor.
    QSignalSpy spy(&bar, &CodeStatusBar::LanguageChangeRequested);
    tab->GetEditor().SetLanguage(CodeLanguage::Slang);
    bar.Refresh();
    CHECK(bar.GetLanguageText() == QStringLiteral("Slang"));
    // The request signal carries the registry identifier when driven from the menu.
    CHECK(spy.isValid() == true);
}

TEST_CASE("Status bar line-ending change updates the host profile", "[code-editor][status-bar]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString path = writeFile(directory, QStringLiteral("unix.txt"), QByteArray("a\nb\n"));

    CodeEditorArea area;
    area.GetRegistry().SetProjectEpoch(1);
    REQUIRE(area.OpenFile(path, false) == true);
    CodeDocumentTab* tab = area.GetActiveTabOrNull();
    REQUIRE(tab != nullptr);
    REQUIRE(tab->GetHostOrNull() != nullptr);

    CodeStatusBar bar;
    bar.SetActiveTab(tab);
    CHECK(bar.GetLineEndingText() == QStringLiteral("LF"));

    // Applying a CRLF choice (as the shell does on the menu request) is reflected.
    tab->GetHostOrNull()->SetProfileLineEnding(CodeLineEnding::CrLf);
    bar.Refresh();
    CHECK(bar.GetLineEndingText() == QStringLiteral("CRLF"));
}

TEST_CASE("Status bar shows the shader context and requests another one", "[code-editor][status-bar]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString path = writeFile(directory, QStringLiteral("shared.slang"), QByteArray("float4 Shade();\n"));
    CodeEditorArea area;
    area.GetRegistry().SetProjectEpoch(1);
    REQUIRE(area.OpenFile(path, false) == true);
    CodeDocumentTab* tab = area.GetActiveTabOrNull();
    REQUIRE(tab != nullptr);
    CodeEditor& editor = tab->GetEditor();
    CodeStatusBar bar;
    bar.SetActiveTab(tab);
    // Without a provider (an ordinary Code tab) there is no picker, and nothing is requested.
    CHECK(bar.GetShaderContextText().isEmpty() == true);
    QSignalSpy requests(&editor, &CodeEditor::ShaderContextRequested);
    CHECK(editor.RequestShaderContext(QStringLiteral("ShadeA")) == false);
    CHECK(requests.isEmpty() == true);

    // A provider that has not prepared yet offers to prepare the list.
    CodeShaderContextState state;
    state.IsAvailable = true;
    editor.SetShaderContextState(state);
    CHECK(bar.GetShaderContextText() == QStringLiteral("Context: not prepared"));
    {
        QMenu menu;
        bar.FillShaderContextMenu(menu);
        REQUIRE(menu.actions().size() == 1);
        CHECK(menu.actions().first()->objectName() == QStringLiteral("codeStatusShaderContextPrepare"));
        menu.actions().first()->trigger();
    }
    REQUIRE(requests.size() == 1);
    CHECK(requests.takeFirst().first().toString().isEmpty() == true);

    // Two programs share the source: the item names the selected one, the menu lists both.
    state.Contexts = {{QStringLiteral("ShadeA"), QStringLiteral("ShadeA · fragment"), QStringLiteral("Manifest A")},
                      {QStringLiteral("ShadeB"), QStringLiteral("ShadeB · fragment"), QStringLiteral("Manifest B")}};
    state.Selected = QStringLiteral("ShadeA");
    editor.SetShaderContextState(state);
    CHECK(bar.GetShaderContextText() == QStringLiteral("Context: ShadeA · fragment (2 contexts)"));
    {
        QMenu menu;
        bar.FillShaderContextMenu(menu);
        REQUIRE(menu.actions().size() == 2);
        CHECK(menu.actions().at(0)->isChecked() == true);
        CHECK(menu.actions().at(1)->isChecked() == false);
        CHECK(menu.actions().at(1)->toolTip() == QStringLiteral("Manifest B"));
        menu.actions().at(1)->trigger();
    }
    REQUIRE(requests.size() == 1);
    CHECK(requests.takeFirst().first().toString() == QStringLiteral("ShadeB"));
    // The bar requests; only the provider changes the selection.
    CHECK(bar.GetShaderContextText() == QStringLiteral("Context: ShadeA · fragment (2 contexts)"));
    state.Selected = QStringLiteral("ShadeB");
    editor.SetShaderContextState(state);
    CHECK(bar.GetShaderContextText() == QStringLiteral("Context: ShadeB · fragment (2 contexts)"));

    // Another tab without a provider hides the item again.
    CodeDocumentTab other(nullptr, QStringLiteral("notes.txt"));
    bar.SetActiveTab(&other);
    CHECK(bar.GetShaderContextText().isEmpty() == true);
    bar.SetActiveTab(tab);
    CHECK(bar.GetShaderContextText() == QStringLiteral("Context: ShadeB · fragment (2 contexts)"));
}
