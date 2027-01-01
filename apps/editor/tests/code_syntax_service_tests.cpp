#include "internal/code_edit_set.h"
#include "internal/code_editor.h"
#include "internal/code_structure_view.h"
#include "internal/code_syntax_service.h"

#include <ludus/foundation/containers/static_array.hpp>

#include <catch2/catch_test_macros.hpp>

#include <QAction>
#include <QCoreApplication>
#include <QDialog>
#include <QElapsedTimer>
#include <QFontMetrics>
#include <QLabel>
#include <QLineEdit>
#include <QPalette>
#include <QRandomGenerator>
#include <QScrollBar>
#include <QTest>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextLayout>
#include <QTimer>
#include <QToolButton>
#include <QWidget>

using namespace ludus::editor;
using namespace ludus::foundation;

namespace
{
const CodeSyntaxService& GetSyntax(const CodeEditor& editor)
{
    const CodeSyntaxService* serviceOrNull = editor.document()->findChild<CodeSyntaxService*>();
    REQUIRE(serviceOrNull != nullptr);
    return *serviceOrNull;
}

const CodeSyntaxResult& WaitForResult(const CodeEditor& editor)
{
    const CodeSyntaxService& service = GetSyntax(editor);
    REQUIRE(QTest::qWaitFor([&service]() { return service.GetCurrentResultOrNull() != nullptr; }));
    return *service.GetCurrentResultOrNull();
}

bool HasToken(const CodeSyntaxResult& result, const QString& source, const QString& spelling, CodeSyntaxRole role)
{
    for (const CodeSyntaxToken& token : result.Tokens)
    {
        const QStringView text = QStringView(source).sliced(token.GetStart(), token.GetEnd() - token.GetStart());
        if (text.trimmed() == spelling && token.GetRole() == role)
        {
            return true;
        }
    }
    return false;
}

bool HasSymbol(const CodeSyntaxResult& result, QStringView name)
{
    for (int32 index : result.Outline)
    {
        if (result.GetLabel(result.Nodes.at(index)) == name)
        {
            return true;
        }
    }
    return false;
}

void TriggerCommand(CodeEditor& inoutEditor, const QString& label)
{
    for (QAction* action : inoutEditor.actions())
    {
        if (action->text() == label)
        {
            action->trigger();
            return;
        }
    }
    FAIL("Missing code editor command");
}
} // namespace

TEST_CASE("editor syntax publishes tokens and outline from every configured grammar", "[editor][code-editor][syntax]")
{
    struct Case final
    {
        CodeLanguage Language;
        QString Source;
        QString Token;
        CodeSyntaxRole Role;
        QString Symbol;
    };
    for (const Case& item : {
             Case{CodeLanguage::C,
                  QStringLiteral("int Add(int value) {\n  return value + 1;\n}\n"),
                  QStringLiteral("return"),
                  CodeSyntaxRole::Control,
                  QStringLiteral("Add")},
             Case{CodeLanguage::Cpp,
                  QStringLiteral("namespace Space {\nclass Counter {};\n}\n"),
                  QStringLiteral("Space"),
                  CodeSyntaxRole::Namespace,
                  QStringLiteral("Counter")},
             Case{CodeLanguage::Slang,
                  QStringLiteral("float Compute(float value) {\n  return value;\n}\n"),
                  QStringLiteral("Compute"),
                  CodeSyntaxRole::Function,
                  QStringLiteral("Compute")},
             Case{CodeLanguage::Lusl,
                  QStringLiteral("float32 Shade(in float32 normal) {\n  return normal;\n}\n"),
                  QStringLiteral("Shade"),
                  CodeSyntaxRole::Function,
                  QStringLiteral("Shade")},
             Case{CodeLanguage::Luau,
                  QStringLiteral("local function Length(value: number)\n  return value\nend\n"),
                  QStringLiteral("return"),
                  CodeSyntaxRole::Control,
                  QStringLiteral("Length")},
             Case{CodeLanguage::Json,
                  QStringLiteral("{\n  \"name\": \"é😀\",\n  \"values\": [7]\n}\n"),
                  QStringLiteral("\"é😀\""),
                  CodeSyntaxRole::String,
                  QStringLiteral("\"values\"")},
             Case{CodeLanguage::CMake,
                  QStringLiteral("function(Build)\n  message(\"hello\")\nendfunction()\n"),
                  QStringLiteral("message"),
                  CodeSyntaxRole::Function,
                  QStringLiteral("Build")},
             Case{CodeLanguage::Markdown,
                  QStringLiteral("# Overview\n\nText with `inline` code.\n\n## Scope\n\nMore text.\n"),
                  QStringLiteral("`inline`"),
                  CodeSyntaxRole::String,
                  QStringLiteral("## Scope")},
         })
    {
        CAPTURE(static_cast<int32>(item.Language));
        CodeEditor editor;
        editor.SetLanguage(item.Language);
        editor.setPlainText(item.Source);
        const CodeSyntaxResult& result = WaitForResult(editor);
        CHECK(HasToken(result, item.Source, item.Token, item.Role));
        CHECK(HasSymbol(result, item.Symbol));
        CHECK(result.Folds.isEmpty() == false);
        int32 end = 0;
        for (const CodeSyntaxToken& token : result.Tokens)
        {
            CHECK(token.GetStart() >= end);
            CHECK(token.GetEnd() > token.GetStart());
            CHECK(token.GetEnd() <= item.Source.size());
            end = token.GetEnd();
        }
    }
}

namespace
{
/// The position of `occurrence` (from 0) of the whole word `spelling`, so `hit` does not match inside
/// `shadingHit` and `inout` does not match inside `inoutQueries`. Returns -1 when there is no such occurrence.
int32 FindOccurrence(const QString& text, const QString& spelling, int32 occurrence)
{
    const auto isWordCharacter = [](QChar character) { // ludus-style: inferred-type: lambda closure
        return character.isLetterOrNumber() == true || character == QLatin1Char('_');
    };
    int32 found = -1;
    int32 position = -1;
    while ((position = static_cast<int32>(text.indexOf(spelling, position + 1))) >= 0)
    {
        const int32 end = position + static_cast<int32>(spelling.size());
        const bool isStartBoundary = position == 0 || isWordCharacter(text.at(position - 1)) == false;
        const bool isEndBoundary = end >= text.size() || isWordCharacter(text.at(end)) == false;
        if (isStartBoundary == true && isEndBoundary == true)
        {
            ++found;
            if (found == occurrence)
            {
                return position;
            }
        }
    }
    return -1;
}

/// Passes of the event loop that let the highlighter apply a published syntax result.
constexpr int32 HIGHLIGHT_EVENT_PASSES = 8;

/// The role of the syntax token covering `occurrence` (from 0) of `spelling` in `source`, or Default when
/// no token covers it.
CodeSyntaxRole
GetRoleAt(const CodeSyntaxResult& result, const QString& source, const QString& spelling, int32 occurrence)
{
    const int32 position = FindOccurrence(source, spelling, occurrence);
    REQUIRE(position >= 0);
    for (const CodeSyntaxToken& token : result.Tokens)
    {
        if (token.GetStart() <= position && position < token.GetEnd())
        {
            return token.GetRole();
        }
    }
    return CodeSyntaxRole::Default;
}

/// The colour drawn at `occurrence` (from 0) of `word` in the editor's laid-out text. An unformatted word
/// reports the palette's text colour.
QColor GetDrawnColour(const CodeEditor& editor, const QString& word, int32 occurrence)
{
    const QString text = editor.toPlainText();
    const int32 position = FindOccurrence(text, word, occurrence);
    REQUIRE(position >= 0);
    const QTextBlock block = editor.document()->findBlock(position);
    const int32 column = position - block.position();
    for (const QTextLayout::FormatRange& range : block.layout()->formats())
    {
        if (range.start <= column && column < range.start + range.length &&
            range.format.foreground().style() != Qt::NoBrush)
        {
            return range.format.foreground().color();
        }
    }
    return editor.palette().color(QPalette::Text);
}

/// Waits until the syntax result is published, then lets the highlighter apply it.
void WaitForHighlighting(CodeEditor& inoutEditor)
{
    static_cast<void>(WaitForResult(inoutEditor));
    for (int32 pass = 0; pass < HIGHLIGHT_EVENT_PASSES; ++pass)
    {
        QCoreApplication::processEvents();
    }
}
} // namespace

TEST_CASE("LUSL named-argument labels take the parameter colour, unlike assignments and comparisons",
          "[editor][code-editor][syntax]")
{
    // The call from the reported LUSL source, with its named arguments spread over several lines.
    const QString source = QStringLiteral(
        "void Generate(SceneContext scene, SurfaceHit hit, inout RayQueryContext queries, out Ray ray) {\n"
        "    float32x3 value = float32x3(0.0);\n"
        "    value = value + float32x3(1.0);\n"
        "    if (scene.Count == 0 || scene.Count != 1 || scene.Count <= 2) {\n"
        "        value += float32x3(1.0);\n"
        "    }\n"
        "    SampleLight(scene=scene,\n"
        "                shadingHit=hit,\n"
        "                policy=LightSelectionPolicy::Uniform,\n"
        "                outRay => ray,\n"
        "                queries <=> queries);\n"
        "    SampleLight(scene = scene, shadingHit = hit);\n"
        "}\n");
    CodeEditor editor;
    editor.SetLanguage(CodeLanguage::Lusl);
    editor.setPlainText(source);
    const CodeSyntaxResult& result = WaitForResult(editor);

    // Declaration parameters are already parameters.
    CHECK(GetRoleAt(result, source, QStringLiteral("queries"), 0) == CodeSyntaxRole::Parameter);
    // Named-argument labels, on continuation lines and on one line with spaces around `=`.
    CHECK(GetRoleAt(result, source, QStringLiteral("scene"), 4) == CodeSyntaxRole::Parameter);
    CHECK(GetRoleAt(result, source, QStringLiteral("shadingHit"), 0) == CodeSyntaxRole::Parameter);
    CHECK(GetRoleAt(result, source, QStringLiteral("policy"), 0) == CodeSyntaxRole::Parameter);
    CHECK(GetRoleAt(result, source, QStringLiteral("queries"), 1) == CodeSyntaxRole::Parameter);
    CHECK(GetRoleAt(result, source, QStringLiteral("outRay"), 0) == CodeSyntaxRole::Parameter);
    CHECK(GetRoleAt(result, source, QStringLiteral("scene"), 6) == CodeSyntaxRole::Parameter);
    CHECK(GetRoleAt(result, source, QStringLiteral("shadingHit"), 1) == CodeSyntaxRole::Parameter);
    // The direction in the declaration stays a keyword.
    CHECK(GetRoleAt(result, source, QStringLiteral("inout"), 0) == CodeSyntaxRole::Keyword);
    CHECK(GetRoleAt(result, source, QStringLiteral("out"), 0) == CodeSyntaxRole::Keyword);

    // Argument values keep the variable colour.
    CHECK(GetRoleAt(result, source, QStringLiteral("scene"), 5) == CodeSyntaxRole::Variable);
    CHECK(GetRoleAt(result, source, QStringLiteral("queries"), 2) == CodeSyntaxRole::Variable);
    CHECK(GetRoleAt(result, source, QStringLiteral("ray"), 1) == CodeSyntaxRole::Variable);
    CHECK(GetRoleAt(result, source, QStringLiteral("hit"), 1) == CodeSyntaxRole::Variable);
    // Assignment targets and sources, comparisons and compound assignments are not labels.
    CHECK(GetRoleAt(result, source, QStringLiteral("value"), 0) != CodeSyntaxRole::Parameter);
    CHECK(GetRoleAt(result, source, QStringLiteral("value"), 1) != CodeSyntaxRole::Parameter);
    CHECK(GetRoleAt(result, source, QStringLiteral("value"), 2) != CodeSyntaxRole::Parameter);
    CHECK(GetRoleAt(result, source, QStringLiteral("value"), 3) != CodeSyntaxRole::Parameter);
    CHECK(GetRoleAt(result, source, QStringLiteral("Count"), 0) != CodeSyntaxRole::Parameter);
    CHECK(GetRoleAt(result, source, QStringLiteral("Count"), 1) != CodeSyntaxRole::Parameter);
    CHECK(GetRoleAt(result, source, QStringLiteral("Count"), 2) != CodeSyntaxRole::Parameter);
}

TEST_CASE("LUSL named-argument labels draw in the parameter colour in the dark and light themes",
          "[editor][code-editor][syntax]")
{
    const QString source = QStringLiteral("void Generate(SceneContext scene) {\n"
                                          "    SampleLight(scene=scene,\n"
                                          "                shadingHit=hit);\n"
                                          "}\n");
    for (const bool isDark : {true, false})
    {
        CAPTURE(isDark);
        CodeEditor editor;
        QPalette palette = editor.palette();
        palette.setColor(QPalette::Base, isDark == true ? QColor(Qt::black) : QColor(Qt::white));
        editor.setPalette(palette);
        editor.SetLanguage(CodeLanguage::Lusl);
        editor.setPlainText(source);
        WaitForHighlighting(editor);

        const QColor label = GetDrawnColour(editor, QStringLiteral("scene"), 1);
        const QColor value = GetDrawnColour(editor, QStringLiteral("scene"), 2);
        const QColor declaration = GetDrawnColour(editor, QStringLiteral("scene"), 0);
        const QColor secondLabel = GetDrawnColour(editor, QStringLiteral("shadingHit"), 0);
        const QColor secondValue = GetDrawnColour(editor, QStringLiteral("hit"), 0);
        CHECK(label == declaration);
        CHECK(secondLabel == label);
        CHECK(label != value);
        CHECK(secondLabel != secondValue);
        // Legible against the code background: the label differs from it clearly.
        CHECK(label != editor.palette().color(QPalette::Base));
    }
}

TEST_CASE("same-size malformed edits and language switches reject stale syntax", "[editor][code-editor][syntax]")
{
    CodeEditor editor;
    editor.SetLanguage(CodeLanguage::Json);
    editor.setPlainText(QStringLiteral("{\"é😀\": [42]}"));
    const uint64 initial = WaitForResult(editor).Revision;
    const CodeSyntaxService& service = GetSyntax(editor);
    const QString token = QStringLiteral("42");
    QRandomGenerator random(1262);
    for (int32 iteration = 0; iteration < 16; ++iteration)
    {
        const int32 index = static_cast<int32>(random.bounded(2U));
        QTextCursor cursor(editor.document());
        const int32 digits = static_cast<int32>(editor.toPlainText().indexOf(u'[')) + 1;
        cursor.setPosition(digits + index);
        cursor.setPosition(digits + index + 1, QTextCursor::KeepAnchor);
        cursor.insertText(index == 0 ? QStringLiteral("x") : QStringLiteral("7"));
        CHECK(service.GetCurrentResultOrNull() == nullptr);
        cursor.setPosition(digits);
        cursor.setPosition(digits + token.size(), QTextCursor::KeepAnchor);
        cursor.insertText(token);
        if (iteration % 2 == 0)
        {
            CHECK(HasToken(WaitForResult(editor), editor.toPlainText(), token, CodeSyntaxRole::Number));
        }
    }
    editor.setPlainText(QStringLiteral("{\"x\": [\n   true,\n"));
    const CodeSyntaxResult& malformed = WaitForResult(editor);
    CHECK(malformed.Revision > initial);
    CHECK(HasToken(malformed, editor.toPlainText(), QStringLiteral("true"), CodeSyntaxRole::Constant));
    editor.SetLanguage(CodeLanguage::PlainText);
    CHECK(service.GetCurrentResultOrNull() == nullptr);
    CHECK(WaitForResult(editor).Tokens.isEmpty());
}

TEST_CASE("incremental syntax products equal clean parsing after random local edits", "[editor][code-editor][syntax]")
{
    constexpr int32 DECLARATION_COUNT = 24;
    constexpr int32 EDIT_COUNT = 12;
    QString source;
    for (int32 index = 0; index < DECLARATION_COUNT; ++index)
    {
        source += QStringLiteral("int Run%1() {\n  // Unicode é😀\n  return 1;\n}\n").arg(index);
    }
    CodeEditor incremental;
    incremental.SetLanguage(CodeLanguage::Cpp);
    incremental.setPlainText(source);
    static_cast<void>(WaitForResult(incremental));
    QRandomGenerator random(1262);
    bool hasReusedProducts = false;
    for (int32 index = 0; index < EDIT_COUNT; ++index)
    {
        const int32 declaration = static_cast<int32>(random.bounded(static_cast<uint32>(DECLARATION_COUNT)));
        const QString current = incremental.toPlainText();
        const qsizetype start = current.indexOf(QStringLiteral("int Run%1()").arg(declaration));
        const qsizetype value = current.indexOf(QStringLiteral("return "), start) + QStringView(u"return ").size();
        const qsizetype end = current.indexOf(u';', value);
        QTextCursor edit(incremental.document());
        edit.setPosition(static_cast<int32>(value));
        edit.setPosition(static_cast<int32>(end), QTextCursor::KeepAnchor);
        edit.insertText(index % 2 == 0 ? QStringLiteral("99") : QStringLiteral("1 +\n      2"));
        CHECK(GetSyntax(incremental).GetCurrentResultOrNull() == nullptr);
        const CodeSyntaxResult& updated = WaitForResult(incremental);
        hasReusedProducts = hasReusedProducts == true || updated.HasReusedProducts == true;
        CodeEditor clean;
        clean.SetLanguage(CodeLanguage::Cpp);
        clean.setPlainText(incremental.toPlainText());
        const CodeSyntaxResult& expected = WaitForResult(clean);
        CHECK(updated.Tokens == expected.Tokens);
        CHECK(updated.Outline == expected.Outline);
        CHECK(updated.Labels == expected.Labels);
        REQUIRE(updated.Nodes.size() == expected.Nodes.size());
        for (qsizetype nodeIndex = 0; nodeIndex < updated.Nodes.size(); ++nodeIndex)
        {
            CHECK(updated.Nodes.at(nodeIndex).Range == expected.Nodes.at(nodeIndex).Range);
            CHECK(updated.Nodes.at(nodeIndex).Parent == expected.Nodes.at(nodeIndex).Parent);
        }
        REQUIRE(updated.Folds.size() == expected.Folds.size());
        for (const CodeSyntaxFold& fold : expected.Folds)
        {
            CHECK(updated.Folds.contains(fold));
        }
    }
    CHECK(hasReusedProducts);
}

TEST_CASE("fold commands retain visible controls across randomized changes", "[editor][code-editor][syntax]")
{
    CodeEditor editor;
    editor.SetLanguage(CodeLanguage::Cpp);
    editor.setPlainText(QStringLiteral("void Outer() {\n  if (true) {\n    Work();\n  }\n}\n"
                                       "// #region More\n/* hello\n   world */\n// #endregion\n"));
    static_cast<void>(WaitForResult(editor));
    TriggerCommand(editor, QStringLiteral("Fold Recursively"));
    CHECK(editor.document()->findBlockByNumber(2).isVisible() == false);
    TriggerCommand(editor, QStringLiteral("Unfold Recursively"));
    CHECK(editor.document()->findBlockByNumber(2).isVisible());
    TriggerCommand(editor, QStringLiteral("Fold All Comments"));
    CHECK(editor.document()->findBlockByNumber(7).isVisible() == false);
    TriggerCommand(editor, QStringLiteral("Unfold All"));
    TriggerCommand(editor, QStringLiteral("Fold All Regions"));
    CHECK(editor.document()->findBlockByNumber(8).isVisible() == false);
    TriggerCommand(editor, QStringLiteral("Unfold All"));
    TriggerCommand(editor, QStringLiteral("Fold Level 2"));
    CHECK(editor.document()->findBlockByNumber(1).isVisible());
    CHECK(editor.document()->findBlockByNumber(2).isVisible() == false);
    QRandomGenerator random(1262);
    constexpr int32 ACTION_COUNT = 24;
    for (int32 index = 0; index < ACTION_COUNT; ++index)
    {
        switch (random.bounded(4U))
        {
            case 0:
                editor.GetStructure().FoldAll();
                break;
            case 1:
                editor.GetStructure().UnfoldAll();
                break;
            case 2:
                editor.GetStructure().ToggleFold(static_cast<int32>(random.bounded(9U)));
                break;
            default: {
                QTextCursor edit(editor.document()->findBlockByNumber(2));
                edit.insertText(QStringLiteral(" "));
                static_cast<void>(WaitForResult(editor));
                break;
            }
        }
        int32 coveredThrough = -1;
        for (QTextBlock block = editor.document()->firstBlock(); block.isValid() == true; block = block.next())
        {
            const int32 line = block.blockNumber();
            if (block.isVisible() == true)
            {
                coveredThrough = editor.GetStructure().GetLastCollapsedLine(line);
            }
            else
            {
                CHECK(line <= coveredThrough);
            }
        }
        CHECK(editor.textCursor().block().isVisible());
    }
    editor.GetStructure().UnfoldAll();
    for (QTextBlock block = editor.document()->firstBlock(); block.isValid() == true; block = block.next())
    {
        CHECK(block.isVisible());
    }
}

TEST_CASE("fold controls preserve the full text and reveal a navigation destination", "[editor][code-editor][syntax]")
{
    CodeEditor editor;
    editor.SetLanguage(CodeLanguage::Cpp);
    const QString source = QStringLiteral("int Run()\n{\n  if (true) {\n    return 1;\n  }\n}\n\nint next;\n");
    editor.setPlainText(source);
    static_cast<void>(WaitForResult(editor));
    CodeStructureView& structure = editor.GetStructure();
    REQUIRE(structure.HasFold(1));
    structure.ToggleFold(1);
    REQUIRE(editor.document()->findBlockByNumber(1).isVisible());
    CHECK(editor.document()->findBlockByNumber(3).isVisible() == false);
    CHECK(editor.toPlainText() == source);
    CHECK(editor.document()->isUndoAvailable() == false);
    const QJsonArray state = structure.SaveFolds();
    REQUIRE(state.size() == 1);
    editor.GoToLine(4);
    CHECK(editor.textCursor().blockNumber() == 3);
    CHECK(editor.document()->findBlockByNumber(3).isVisible());
    editor.GoToLine(2);
    structure.RestoreFolds(state);
    CHECK(editor.document()->findBlockByNumber(3).isVisible() == false);
    editor.GoToLine(2);
    QTest::keyClick(&editor, Qt::Key_Down);
    CHECK(editor.textCursor().blockNumber() == 6);
    CHECK(editor.document()->findBlockByNumber(3).isVisible() == false);
    structure.UnfoldAll();
    CHECK(editor.document()->findBlockByNumber(3).isVisible());
}

TEST_CASE("syntax navigation expands selection and restores the earlier caret", "[editor][code-editor][syntax]")
{
    CodeEditor editor;
    editor.SetLanguage(CodeLanguage::Cpp);
    editor.setPlainText(QStringLiteral("int Add() {\n  return (value + 2);\n}\n"));
    static_cast<void>(WaitForResult(editor));
    QTextCursor caret = editor.document()->find(QStringLiteral("value"));
    caret.setPosition(caret.selectionStart() + 1);
    editor.setTextCursor(caret);
    const QToolButton* breadcrumbsOrNull = editor.findChild<QToolButton*>(QStringLiteral("codeSyntaxBreadcrumbs"));
    REQUIRE(breadcrumbsOrNull != nullptr);
    CHECK(breadcrumbsOrNull->text().contains(QStringLiteral("Add")));
    TriggerCommand(editor, QStringLiteral("Expand Selection"));
    CHECK(editor.textCursor().selectedText() == QStringLiteral("value"));
    TriggerCommand(editor, QStringLiteral("Expand Selection"));
    CHECK(editor.textCursor().selectedText() == QStringLiteral("value + 2"));
    TriggerCommand(editor, QStringLiteral("Shrink Selection"));
    CHECK(editor.textCursor().selectedText() == QStringLiteral("value"));
    TriggerCommand(editor, QStringLiteral("Shrink Selection"));
    CHECK(editor.textCursor() == caret);
}

TEST_CASE("disjoint format edits remap collapsed opening and closing lines", "[editor][code-editor][syntax]")
{
    CodeEditor editor;
    editor.SetLanguage(CodeLanguage::Cpp);
    const QByteArray before("int top;\nvoid Run() {\n  Work();\n}\nint tail;\n");
    editor.setPlainText(QString::fromUtf8(before));
    static_cast<void>(WaitForResult(editor));
    CodeStructureView& structure = editor.GetStructure();
    structure.ToggleFold(1);
    const QByteArray inserted("// format\n");
    const QByteArray second("  ");
    const usize inside = static_cast<usize>(before.indexOf("Work"));
    constexpr usize EDIT_COUNT = 2;
    const StaticArray<CodeTextEdit, EDIT_COUNT> replacements = {{
        {0, 0, {inserted.constData(), static_cast<usize>(inserted.size())}},
        {inside, 0, {second.constData(), static_cast<usize>(second.size())}},
    }};
    CodeEditSet edits;
    edits.Edits = {replacements.GetData(), replacements.GetSize()};
    const QList<CodeFoldEditRange> mapped = structure.MapFolds(before, edits);
    REQUIRE(mapped.size() == 1);
    QByteArray after = before;
    after.insert(static_cast<qsizetype>(inside), second);
    after.prepend(inserted);
    editor.setPlainText(QString::fromUtf8(after));
    structure.RestoreMappedFolds(mapped, after);
    CHECK(editor.document()->findBlockByNumber(3).isVisible() == false);
    static_cast<void>(WaitForResult(editor));
    CHECK(editor.document()->findBlockByNumber(3).isVisible() == false);
    CHECK(editor.toPlainText().toUtf8() == after);
}

TEST_CASE("outline and sticky navigation jump to the current declaration", "[editor][code-editor][syntax]")
{
    CodeEditor editor;
    editor.resize(640, 240);
    editor.SetLanguage(CodeLanguage::Cpp);
    QString source = QStringLiteral("int First() {\n");
    source += QStringLiteral("  Work();\n").repeated(60);
    source += QStringLiteral("}\nint Second() {}\n");
    editor.setPlainText(source);
    editor.show();
    static_cast<void>(WaitForResult(editor));
    QToolButton* stickyOrNull = editor.findChild<QToolButton*>(QStringLiteral("codeSyntaxSticky"));
    REQUIRE(stickyOrNull != nullptr);
    editor.GoToLine(30);
    editor.centerCursor();
    REQUIRE(QTest::qWaitFor([stickyOrNull]() { return stickyOrNull->isVisible(); }));
    CHECK(stickyOrNull->text() == QStringLiteral("First"));
    stickyOrNull->click();
    CHECK(editor.textCursor().blockNumber() == 0);

    TriggerCommand(editor, QStringLiteral("Outline"));
    QDialog* outlineOrNull = editor.findChild<QDialog*>();
    REQUIRE(outlineOrNull != nullptr);
    QLineEdit* filterOrNull = outlineOrNull->findChild<QLineEdit*>();
    REQUIRE(filterOrNull != nullptr);
    filterOrNull->setText(QStringLiteral("Second"));
    QTest::keyClick(filterOrNull, Qt::Key_Return);
    CHECK(editor.textCursor().blockNumber() == editor.blockCount() - 2);
}

TEST_CASE("an unmatched outline search explains itself and Return keeps the outline open",
          "[editor][code-editor][syntax][empty-search]")
{
    CodeEditor editor;
    editor.SetLanguage(CodeLanguage::Cpp);
    editor.setPlainText(QStringLiteral("int First() {}\nint Second() {}\nint last;\n"));
    editor.show();
    static_cast<void>(WaitForResult(editor));
    editor.GoToLine(3);
    const QTextCursor before = editor.textCursor();
    TriggerCommand(editor, QStringLiteral("Outline"));
    QDialog* outlineOrNull = editor.findChild<QDialog*>();
    REQUIRE(outlineOrNull != nullptr);
    QLineEdit* filterOrNull = outlineOrNull->findChild<QLineEdit*>();
    const QLabel* noMatchesOrNull = outlineOrNull->findChild<QLabel*>(QStringLiteral("codeOutlineNoMatches"));
    REQUIRE(filterOrNull != nullptr);
    REQUIRE(noMatchesOrNull != nullptr);
    CHECK(noMatchesOrNull->isVisible() == false);

    QTest::keyClicks(filterOrNull, QStringLiteral("<i>Third"));
    CHECK(noMatchesOrNull->isVisible() == true);
    CHECK(noMatchesOrNull->textFormat() == Qt::PlainText);
    CHECK(noMatchesOrNull->text() ==
          QStringLiteral("No symbols match “<i>Third”. Clear the search to show every symbol."));
    QTest::keyClick(filterOrNull, Qt::Key_Return);
    CHECK(outlineOrNull->isVisible() == true);
    CHECK(outlineOrNull->focusWidget() == filterOrNull);
    CHECK(editor.textCursor() == before);

    filterOrNull->clear();
    CHECK(noMatchesOrNull->isVisible() == false);
    filterOrNull->setText(QStringLiteral("absent"));
    CHECK(noMatchesOrNull->isVisible() == true);
    filterOrNull->setText(QStringLiteral(" Second "));
    CHECK(noMatchesOrNull->isVisible() == false);
    QTest::keyClick(filterOrNull, Qt::Key_Return);
    CHECK(editor.textCursor().blockNumber() == 1);
}

TEST_CASE("the scope header shows a pinned scope once and still shows a different pinned scope",
          "[editor][code-editor][syntax][code-header]")
{
    CodeEditor editor;
    constexpr int32 WIDTH = 640;
    constexpr int32 HEIGHT = 240;
    editor.resize(WIDTH, HEIGHT);
    editor.SetLanguage(CodeLanguage::Cpp);
    QString source = QStringLiteral("int First() {\n");
    constexpr int32 BODY_LINES = 60;
    source += QStringLiteral("  Work();\n").repeated(BODY_LINES);
    source += QStringLiteral("}\nint Second() {\n  return 2;\n}\n");
    editor.setPlainText(source);
    editor.show();
    static_cast<void>(WaitForResult(editor));
    QToolButton* stickyOrNull = editor.findChild<QToolButton*>(QStringLiteral("codeSyntaxSticky"));
    QToolButton* breadcrumbsOrNull = editor.findChild<QToolButton*>(QStringLiteral("codeSyntaxBreadcrumbs"));
    REQUIRE(stickyOrNull != nullptr);
    REQUIRE(breadcrumbsOrNull != nullptr);
    constexpr int32 MIDDLE_LINE = 30;
    editor.GoToLine(MIDDLE_LINE);
    editor.centerCursor();
    editor.GetStructure().UpdateHeader();
    REQUIRE(QTest::qWaitFor([stickyOrNull]() { return stickyOrNull->isVisible(); }) == true);
    CHECK(stickyOrNull->text() == QStringLiteral("First"));
    CHECK(breadcrumbsOrNull->isVisible() == false);
    const int32 singleHeight = editor.GetStructure().GetHeaderHeight();
    QToolButton* outlineOrNull = editor.findChild<QToolButton*>(QStringLiteral("codeSyntaxOutline"));
    REQUIRE(outlineOrNull != nullptr);
    REQUIRE(QTest::qWaitFor([stickyOrNull, outlineOrNull]() {
                return stickyOrNull->geometry().top() <= outlineOrNull->geometry().center().y() &&
                       stickyOrNull->geometry().bottom() >= outlineOrNull->geometry().center().y();
            }) == true);
    CHECK(stickyOrNull->geometry().intersects(outlineOrNull->geometry()) == false);

    const int32 secondLine = editor.document()->find(QStringLiteral("return 2;")).blockNumber();
    // The caret can be in another function while the viewport still shows the first one.
    editor.GoToLine(secondLine + 1, 3, false);
    QScrollBar* scroll = editor.verticalScrollBar();
    editor.GoToLine(MIDDLE_LINE, 1, false);
    const int32 middleScroll = scroll->value();
    editor.GoToLine(secondLine + 1, 3, false);
    scroll->setValue(middleScroll);
    editor.GetStructure().UpdateHeader();
    REQUIRE(editor.textCursor().blockNumber() == secondLine);
    CHECK(breadcrumbsOrNull->isVisible() == true);
    CHECK(breadcrumbsOrNull->text().contains(QStringLiteral("Second")) == true);
    CHECK(stickyOrNull->isVisible() == true);
    CHECK(stickyOrNull->text() == QStringLiteral("First"));
    CHECK(editor.GetStructure().GetHeaderHeight() > singleHeight);

    stickyOrNull->click();
    CHECK(editor.textCursor().blockNumber() == 0);
}

TEST_CASE("The code breadcrumb fits the pane at every width and keeps the innermost scope",
          "[editor][code-editor][syntax]")
{
    // A child, because Windows limits a window of its own to about the width of the screen.
    QWidget window;
    CodeEditor editor(&window);
    editor.SetLanguage(CodeLanguage::Cpp);
    constexpr int32 HEIGHT = 180;
    constexpr int32 WIDE = 2400;
    editor.resize(WIDE, HEIGHT);
    editor.setPlainText(QStringLiteral("namespace environment_lighting {\nnamespace importance_sampling {\n"
                                       "struct DirectionalDistribution {\nint EvaluateProbability() {\n"
                                       "  return 2;\n}\n};\n}\n}\n"));
    window.show();
    static_cast<void>(WaitForResult(editor));
    constexpr int32 INNER_LINE = 5;
    editor.GoToLine(INNER_LINE);
    const QToolButton* breadcrumbsOrNull = editor.findChild<QToolButton*>(QStringLiteral("codeSyntaxBreadcrumbs"));
    REQUIRE(breadcrumbsOrNull != nullptr);
    REQUIRE(QTest::qWaitFor([breadcrumbsOrNull]() { return breadcrumbsOrNull->isVisible(); }) == true);
    const QString whole = QStringLiteral(
        "environment_lighting  ›  importance_sampling  ›  DirectionalDistribution  ›  EvaluateProbability");
    CHECK(breadcrumbsOrNull->toolTip().toStdString() == whole.toStdString());
    CHECK(breadcrumbsOrNull->text().toStdString() == whole.toStdString());

    // A pane with room for the innermost scope only, whatever font the platform uses.
    const QString innermost = QStringLiteral("…  ›  EvaluateProbability");
    const QFontMetrics metrics = breadcrumbsOrNull->fontMetrics();
    const int32 padding = breadcrumbsOrNull->sizeHint().width() - metrics.horizontalAdvance(whole);
    const int32 narrow = editor.width() - breadcrumbsOrNull->parentWidget()->width() +
                         breadcrumbsOrNull->geometry().left() + padding + metrics.horizontalAdvance(innermost);
    REQUIRE(narrow < WIDE);
    // Only the width changes here: no caret move or scroll updates the header.
    editor.resize(narrow, HEIGHT);
    QCoreApplication::processEvents();
    CHECK(breadcrumbsOrNull->text().toStdString() == innermost.toStdString());
    CHECK(breadcrumbsOrNull->toolTip().toStdString() == whole.toStdString());
    CHECK(breadcrumbsOrNull->width() >= breadcrumbsOrNull->sizeHint().width());
    CHECK(breadcrumbsOrNull->geometry().right() < breadcrumbsOrNull->parentWidget()->width());
    const QString capture = qEnvironmentVariable("LUDUS_CODE_BREADCRUMB_CAPTURE");
    if (capture.isEmpty() == false)
    {
        CHECK(editor.grab().save(capture) == true);
    }

    editor.resize(WIDE, HEIGHT);
    QCoreApplication::processEvents();
    CHECK(breadcrumbsOrNull->text().toStdString() == whole.toStdString());
}

TEST_CASE("a large syntax request leaves the event loop available and folds by indentation",
          "[editor][code-editor][syntax]")
{
    CodeEditor editor;
    editor.SetLanguage(CodeLanguage::Cpp);
    constexpr int32 LARGE_LINE_COUNT = 200001;
    QString source = QStringLiteral("first\n  second\nlast\n");
    source += QStringLiteral("int item;\n").repeated(LARGE_LINE_COUNT);
    editor.setPlainText(source);
    bool hasProcessedInput = false;
    QTimer::singleShot(0, &editor, [&hasProcessedInput]() { hasProcessedInput = true; });
    CHECK(GetSyntax(editor).GetCurrentResultOrNull() == nullptr);
    const CodeSyntaxResult& result = WaitForResult(editor);
    CHECK(hasProcessedInput);
    CHECK(result.Tokens.isEmpty());
    CHECK(result.Outline.isEmpty());
    REQUIRE(result.Folds.size() == 1);
    CHECK(result.Folds.constFirst().Kind == CodeFoldKind::Indentation);
    editor.GetStructure().FoldAll();
    CHECK(editor.document()->findBlockByNumber(1).isVisible() == false);
    editor.GetStructure().UnfoldAll();
    CHECK(editor.document()->findBlockByNumber(1).isVisible());
}

TEST_CASE("folded text participates in line commands and stale folds are removed", "[editor][code-editor][syntax]")
{
    CodeEditor editor;
    editor.SetLanguage(CodeLanguage::Cpp);
    const QString source = QStringLiteral("void Run() {\n  Work();\n}\n");
    editor.setPlainText(source);
    static_cast<void>(WaitForResult(editor));
    editor.GetStructure().ToggleFold(0);
    editor.DuplicateLines();
    CHECK(editor.toPlainText() == source + source);
    CHECK(editor.document()->findBlockByNumber(1).isVisible() == false);
    CHECK(editor.document()->findBlockByNumber(4).isVisible() == false);
    static_cast<void>(WaitForResult(editor));
    QTextCursor edit(editor.document()->firstBlock());
    edit.select(QTextCursor::BlockUnderCursor);
    edit.removeSelectedText();
    static_cast<void>(WaitForResult(editor));
    CHECK(editor.document()->findBlockByNumber(1).isVisible());
    editor.GetStructure().UnfoldAll();
    for (QTextBlock block = editor.document()->firstBlock(); block.isValid() == true; block = block.next())
    {
        CHECK(block.isVisible());
    }
}

TEST_CASE("a 100,000-line document can publish and toggle all folds", "[editor][code-editor][.benchmark][syntax]")
{
    constexpr int32 FUNCTIONS = 20000;
    const QString source = QStringLiteral("void Run()\n{\n  Work();\n}\n\n").repeated(FUNCTIONS);
    CodeEditor editor;
    editor.resize(900, 640);
    editor.SetLanguage(CodeLanguage::Cpp);
    QElapsedTimer clock;
    clock.start();
    editor.setPlainText(source);
    editor.show();
    QCoreApplication::processEvents();
    const int64 firstPaintMilliseconds = clock.elapsed();
    const CodeSyntaxResult& result = WaitForResult(editor);
    const int64 publishMilliseconds = clock.elapsed();
    REQUIRE(result.Folds.isEmpty() == false);
    clock.restart();
    editor.GetStructure().FoldAll();
    const int64 foldMilliseconds = clock.elapsed();
    CHECK(editor.document()->findBlockByNumber(2).isVisible() == false);
    clock.restart();
    editor.GetStructure().UnfoldAll();
    const int64 unfoldMilliseconds = clock.elapsed();
    CHECK(editor.document()->findBlockByNumber(2).isVisible());
    WARN(QStringLiteral("M3 | %1 lines | open and paint %2 ms | syntax ready %3 ms (includes debounce) | "
                        "Fold All %4 ms | Unfold All %5 ms")
             .arg(editor.blockCount())
             .arg(firstPaintMilliseconds)
             .arg(publishMilliseconds)
             .arg(foldMilliseconds)
             .arg(unfoldMilliseconds)
             .toStdString());
}

TEST_CASE("syntax edit and scroll latency on the M3 corpus", "[editor][code-editor][.benchmark][syntax]")
{
    constexpr int32 ONE_MIB = 1024 * 1024;
    const QString declaration = QStringLiteral("int Sample%1() {\n  const int scale = 7;\n"
                                               "  return scale + 12;\n}\n");
    QString source;
    for (int32 index = 0; source.size() < ONE_MIB; ++index)
    {
        source += declaration.arg(index);
    }
    CodeEditor editor;
    editor.resize(900, 640);
    editor.show();
    QCoreApplication::processEvents();
    QElapsedTimer clock;
    clock.start();
    editor.SetLanguage(CodeLanguage::Cpp);
    editor.setPlainText(source);
    editor.viewport()->repaint();
    const int64 firstPaint = clock.elapsed();
    QPlainTextEdit baseline;
    baseline.setFont(editor.font());
    baseline.setLineWrapMode(editor.lineWrapMode());
    baseline.resize(editor.size());
    baseline.show();
    QCoreApplication::processEvents();
    clock.restart();
    baseline.setPlainText(source);
    baseline.viewport()->repaint();
    const int64 plainQtPaint = clock.elapsed();
    baseline.hide();
    static_cast<void>(WaitForResult(editor));
    const int32 offset = static_cast<int32>(source.indexOf(QStringLiteral("return scale + "), source.size() / 2));
    REQUIRE(offset > 0);
    QTextCursor edit(editor.document());
    edit.setPosition(offset + static_cast<int32>(QStringView(u"return scale + ").size()));
    edit.insertText(QStringLiteral("3"));
    const CodeSyntaxResult& updated = WaitForResult(editor);
    const int64 reparse = updated.WorkerMicroseconds;
    const bool hasReusedProducts = updated.HasReusedProducts;
    QScrollBar* scroll = editor.verticalScrollBar();
    constexpr int32 SAMPLES = 20;
    int64 longestPaint = 0;
    for (int32 sample = 0; sample < SAMPLES; ++sample)
    {
        clock.restart();
        scroll->setValue(scroll->maximum() * sample / SAMPLES);
        editor.viewport()->repaint();
        longestPaint = qMax(longestPaint, clock.nsecsElapsed());
    }
    constexpr int64 NANOSECONDS_PER_MICROSECOND = 1000;
    WARN(QStringLiteral("M3 | %1 units | first paint %2 ms (plain Qt %3 ms) | reparse %4 us | reused %5 | "
                        "worst sampled scroll + paint %6 us")
             .arg(source.size())
             .arg(firstPaint)
             .arg(plainQtPaint)
             .arg(reparse)
             .arg(hasReusedProducts == true ? QStringLiteral("yes") : QStringLiteral("no"))
             .arg(longestPaint / NANOSECONDS_PER_MICROSECOND)
             .toStdString());
}

TEST_CASE("first paint of the M3 8 MiB JSON corpus", "[editor][code-editor][.benchmark][syntax]")
{
    constexpr int32 CORPUS_UNITS = 8 * 1024 * 1024;
    const QString row =
        QStringLiteral("  {\"name\": \"sample\", \"id\": 7, \"description\": \"representative document row\"},\n");
    const QString source =
        QStringLiteral("[\n") + row.repeated(CORPUS_UNITS / row.size() - 1) + QStringLiteral("{}\n]\n");
    CodeEditor editor;
    editor.SetLanguage(CodeLanguage::Json);
    editor.resize(900, 640);
    editor.show();
    QCoreApplication::processEvents();
    QElapsedTimer clock;
    clock.start();
    editor.setPlainText(source);
    editor.viewport()->repaint();
    const int64 firstPaint = clock.elapsed();
    CHECK(editor.document()->characterCount() == source.size() + 1);
    WARN(QStringLiteral("M3 | %1 UTF-16 units | first paint %2 ms").arg(source.size()).arg(firstPaint).toStdString());
}
