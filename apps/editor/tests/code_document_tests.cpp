#include "focus_fixture.h"
#include "internal/code_assistance.h"
#include "internal/code_completion_sources.h"
#include "internal/code_document_controller.h"
#include "internal/code_edit_scope.h"
#include "internal/code_edit_set.h"
#include "internal/code_editor_panel.h"
#include "internal/code_formatter.h"
#include "internal/code_json_strings.h"
#include "internal/code_language_registry.h"
#include "internal/code_literal_adjustment.h"
#include "internal/code_literal_values.h"
#include "internal/code_navigation.h"
#include "internal/code_reference_assistance.h"
#include "internal/code_snippet.h"
#include "internal/code_structure_view.h"
#include "internal/code_syntax_service.h"
#include "internal/code_text.h"
#include "internal/code_workspace_edit_preview.h"
#include "internal/document_history.h"
#include "internal/language_client.h"
#include "internal/lusl_formatting.h"
#include "internal/slang_formatting.h"

#include <ludus/tooling/shader_language/format_style.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QInputMethodEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMouseEvent>
#include <QProcess>
#include <QPushButton>
#include <QScrollBar>
#include <QSignalSpy>
#include <QSize>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextEdit>
#include <QTextLayout>
#include <QTimer>
#include <QToolTip>
#include <QTreeWidget>
#include <QUrl>

#if defined(Q_OS_UNIX) && !defined(Q_OS_WASM)
#    include <signal.h>
#endif

using namespace ludus::editor;
using namespace ludus::foundation;
namespace
{
#if !defined(Q_OS_WASM)
#    if defined(Q_OS_MACOS)
constexpr Qt::KeyboardModifier ASSISTANCE_MODIFIER = Qt::MetaModifier;
#    else
constexpr Qt::KeyboardModifier ASSISTANCE_MODIFIER = Qt::ControlModifier;
#    endif
#endif
struct MemoryTextState final
{
    QByteArray Text;
    CodeTextSelection Selection;
    bool operator==(const MemoryTextState& other) const
    {
        return Text == other.Text;
    }
};

// Independent single-file document owner: the shared editor has no dependency
// on the render graph's schema, history payload, files or shader compiler.
class MemoryCodeDocument final : public CodeDocumentHost
{
public:
    explicit MemoryCodeDocument(const QByteArray& text)
    {
        mState.Text = text;
    }
    CodeDocumentSnapshot GetSnapshot() const noexcept override
    {
        return {{1, Session, mHistory.Revision()},
                {mState.Text.constData(), static_cast<usize>(mState.Text.size())},
                LimitBytes,
                true};
    }
    CodeEditStatus ApplyEdits(const CodeDocumentIdentity& expected, const CodeEditSet& edits, bool shouldMerge) override
    {
        if (expected != GetSnapshot().Identity)
        {
            return CodeEditStatus::Conflict;
        }
        const BorrowedView<const char> original{mState.Text.constData(), static_cast<usize>(mState.Text.size())};
        QByteArray candidate;
        const CodeEditStatus status = ValidateAndApplyEditSet(original, LimitBytes, edits, candidate);
        if (status != CodeEditStatus::Ok)
        {
            return status;
        }
        if (candidate == mState.Text)
        {
            return CodeEditStatus::Ok;
        }
        const CodeTextSelection before =
            edits.Before.Selections.IsEmpty() == false ? edits.Before.Selections[0] : CodeTextSelection{};
        const CodeTextSelection after =
            edits.After.Selections.IsEmpty() == false ? edits.After.Selections[0] : CodeTextSelection{};
        MemoryTextState previous = mState;
        previous.Selection = before;
        const MemoryTextState next{candidate, after};
        if (mHistory.Commit(previous, next, shouldMerge) == false)
        {
            return CodeEditStatus::Conflict;
        }
        mState = next;
        return CodeEditStatus::Ok;
    }
    void BreakUndoGroup() noexcept override
    {
        mHistory.BreakGroup();
    }
    bool CanUndo() const noexcept override
    {
        return mHistory.CanUndo();
    }
    bool CanRedo() const noexcept override
    {
        return mHistory.CanRedo();
    }
    bool Undo()
    {
        return mHistory.Undo(mState);
    }
    bool Redo()
    {
        return mHistory.Redo(mState);
    }
    const MemoryTextState& GetState() const
    {
        return mState;
    }
    usize LimitBytes = 4096;
    uint64 Session = 1;

private:
    MemoryTextState mState;
    DocumentHistory<MemoryTextState> mHistory;
};

#if !defined(Q_OS_WASM)
/// References to three assets by any `asset` value, standing in for a package's provider.
class AssetReferences final : public CodeReferenceProvider
{
public:
    [[nodiscard]] QList<CodeReference> FindReferences(const QString& text) const override
    {
        QList<CodeReference> references;
        for (const CodeJsonString& string : FindCodeJsonStrings(text))
        {
            if (string.Pointer.endsWith(QStringLiteral("/asset")) == false)
            {
                continue;
            }
            CodeReference reference;
            reference.Start = string.Start;
            reference.End = string.End;
            reference.Value = string.Value;
            reference.Kind = QStringLiteral("asset");
            reference.IsTerminated = string.IsTerminated;
            if (isKnown(string.Value) == false)
            {
                reference.Problem = QStringLiteral("No asset \"%1\". Choose one with Ctrl+Space.").arg(string.Value);
            }
            references.append(reference);
        }
        return references;
    }
    [[nodiscard]] QList<CodeReferenceCandidate> ListCandidates(const CodeReference&) const override
    {
        return {{QStringLiteral("alpha.asset"), QStringLiteral("Texture")},
                {QStringLiteral("beta.asset"), QStringLiteral("Mesh")},
                {QStringLiteral("gamma.asset"), QStringLiteral("Mesh")}};
    }
    [[nodiscard]] QString DescribeReference(const CodeReference& reference) const override
    {
        return reference.Problem.isEmpty() == true ? QStringLiteral("Asset ") + reference.Value : QString();
    }
    [[nodiscard]] bool OpenReference(const CodeReference& reference, QString& outMessage) override
    {
        if (reference.Value == QStringLiteral("gamma.asset"))
        {
            outMessage = QStringLiteral("gamma.asset is locked.");
            return false;
        }
        Opened.append(reference.Value);
        return true;
    }
    [[nodiscard]] QImage GetReferencePreview(const CodeReference& reference) const override
    {
        return reference.Value == QStringLiteral("beta.asset") ? Preview : QImage();
    }
    QStringList Opened;
    /// The preview of beta.asset; null until a test makes it ready.
    QImage Preview;

private:
    [[nodiscard]] bool isKnown(const QString& value) const
    {
        for (const CodeReferenceCandidate& candidate : ListCandidates({}))
        {
            if (candidate.Value == value)
            {
                return true;
            }
        }
        return false;
    }
};

/// Place the caret at `position` of `editor`.
void PlaceCaret(CodeEditor& inoutEditor, int32 position)
{
    QTextCursor cursor = inoutEditor.textCursor();
    cursor.setPosition(position);
    inoutEditor.setTextCursor(cursor);
}
#endif
} // namespace

TEST_CASE("owned text history coalesces typing and routes undo without a Qt stack", "[editor][text][history]")
{
    CodeEditor editor;
    MemoryCodeDocument document(QByteArrayLiteral("prefix "));
    CodeDocumentController controller(editor);
    controller.Bind(&document);
    QObject::connect(&editor, &CodeEditor::UndoRequested, &controller, [&]() {
        if (document.Undo() == true)
        {
            controller.Synchronize();
            controller.RestoreSelection(document.GetState().Selection);
        }
    });
    QObject::connect(&editor, &CodeEditor::RedoRequested, &controller, [&]() {
        if (document.Redo() == true)
        {
            controller.Synchronize();
            controller.RestoreSelection(document.GetState().Selection);
        }
    });
    editor.moveCursor(QTextCursor::End);
    QTest::keyClicks(&editor, QStringLiteral("word"));
    CHECK(document.GetState().Text == QByteArrayLiteral("prefix word"));
    CHECK(document.GetSnapshot().Identity.Revision == 4);
    CHECK(editor.document()->isUndoRedoEnabled() == false);
    CHECK(editor.document()->isUndoAvailable() == false);
    CHECK(editor.CanUndo() == true);
    editor.Undo();
    CHECK(document.GetState().Text == QByteArrayLiteral("prefix "));
    CHECK(editor.toPlainText() == QStringLiteral("prefix "));
    CHECK(editor.textCursor().position() == 7);
    CHECK(editor.CanRedo() == true);
    editor.Redo();
    CHECK(editor.toPlainText() == QStringLiteral("prefix word"));
    CHECK(editor.textCursor().position() == 11);
    QTest::keyClicks(&editor, QStringLiteral(" next"));
    editor.Undo();
    CHECK(editor.toPlainText() == QStringLiteral("prefix word "));
    editor.Undo();
    CHECK(editor.toPlainText() == QStringLiteral("prefix word"));
    editor.Undo();
    CHECK(editor.toPlainText() == QStringLiteral("prefix "));
}

TEST_CASE("a literal scrub is one document history step, apart from the typing before it",
          "[editor][text][history][literal]")
{
    CodeEditor editor;
    editor.SetLanguage(CodeLanguage::Slang);
    MemoryCodeDocument document(QByteArrayLiteral("gain = 0.5;"));
    CodeDocumentController controller(editor);
    controller.Bind(&document);
    QObject::connect(&editor, &CodeEditor::UndoRequested, &controller, [&]() {
        if (document.Undo() == true)
        {
            controller.Synchronize();
            controller.RestoreSelection(document.GetState().Selection);
        }
    });
    editor.moveCursor(QTextCursor::End);
    QTest::keyClicks(&editor, QStringLiteral("x"));
    CodeLiteralAdjustment& adjustment = editor.GetLiteralAdjustment();
    REQUIRE(adjustment.BeginScrub(static_cast<int32>(QStringLiteral("gain = 0").size()), 0) == true);
    // Every step reaches the document as it happens, so Live Preview can follow it.
    constexpr int32 STEPS = 4;
    for (int32 step = 1; step <= STEPS; ++step)
    {
        adjustment.MoveScrub(step * CODE_SCRUB_PIXELS_PER_STEP, Qt::NoModifier);
        CHECK(document.GetState().Text == QStringLiteral("gain = 0.%1;x").arg(5 + step).toUtf8());
    }
    // Shift continues from the value shown at a finer step instead of jumping.
    adjustment.MoveScrub(STEPS * CODE_SCRUB_PIXELS_PER_STEP, Qt::ShiftModifier);
    CHECK(document.GetState().Text == QByteArrayLiteral("gain = 0.90;x"));
    adjustment.MoveScrub((STEPS + 1) * CODE_SCRUB_PIXELS_PER_STEP, Qt::ShiftModifier);
    CHECK(document.GetState().Text == QByteArrayLiteral("gain = 0.91;x"));
    adjustment.EndScrub();
    CHECK(editor.IsAdjustingLiteral() == false);
    editor.Undo();
    CHECK(document.GetState().Text == QByteArrayLiteral("gain = 0.5;x"));
    editor.Undo();
    CHECK(document.GetState().Text == QByteArrayLiteral("gain = 0.5;"));
}

TEST_CASE("multi-line commands are one authoritative history entry", "[editor][text][history]")
{
    CodeEditor editor;
    MemoryCodeDocument document(QByteArrayLiteral("one\ntwo\nthree"));
    CodeDocumentController controller(editor);
    controller.Bind(&document);
    editor.selectAll();
    editor.IndentSelection();
    CHECK(document.GetState().Text == QByteArrayLiteral("    one\n    two\n    three"));
    CHECK(document.GetSnapshot().Identity.Revision == 1);
    REQUIRE(document.Undo() == true);
    controller.Synchronize();
    CHECK(editor.toPlainText() == QStringLiteral("one\ntwo\nthree"));
    CHECK(document.CanUndo() == false);
}

TEST_CASE("replacing the whole text keeps the inserted text in the bound document", "[editor][text][history]")
{
    // setPlainText reports its clear and its insertion at one document revision; both must reach the owner.
    CodeEditor editor;
    MemoryCodeDocument document(QByteArrayLiteral("float3 Red() { return float3(1, 0, 0); }"));
    CodeDocumentController controller(editor);
    controller.Bind(&document);
    REQUIRE(editor.toPlainText() == QStringLiteral("float3 Red() { return float3(1, 0, 0); }"));
    editor.setPlainText(QStringLiteral("float3 Blue() { return float3(0, 0, 1); }"));
    CHECK(document.GetState().Text == QByteArrayLiteral("float3 Blue() { return float3(0, 0, 1); }"));
    CHECK(editor.toPlainText() == QStringLiteral("float3 Blue() { return float3(0, 0, 1); }"));
    // The replacement is one edit: a single undo restores the previous text, not an empty document.
    REQUIRE(document.Undo() == true);
    CHECK(document.GetState().Text == QByteArrayLiteral("float3 Red() { return float3(1, 0, 0); }"));
    CHECK(document.CanUndo() == false);
}

TEST_CASE("syntax reapply survives the document being replaced before its next slice", "[editor][text][syntax]")
{
    // A pending reapply resumes from a block of the replaced text; it must look the block up again.
    CodeEditor editor;
    QString longSource;
    constexpr int32 SOURCE_LINE_COUNT = 2000;
    for (int32 line = 0; line < SOURCE_LINE_COUNT; ++line)
    {
        longSource += QStringLiteral("float value%1 = %1.0;\n").arg(line);
    }
    editor.setPlainText(longSource);
    editor.SetLanguage(CodeLanguage::Slang);
    QCoreApplication::processEvents();
    editor.SetLanguage(CodeLanguage::PlainText);
    editor.SetLanguage(CodeLanguage::Slang);
    editor.setPlainText(QStringLiteral("float shorter = 1.0;"));
    QTest::qWait(0);
    QTest::qWait(0);
    CHECK(editor.toPlainText() == QStringLiteral("float shorter = 1.0;"));
}

TEST_CASE("Unicode input and CRLF survive document history and formatting", "[editor][text][history]")
{
    CodeEditor editor;
    const QByteArray original = QByteArray("\xEF\xBB\xBF") + QString::fromUtf8("文字😀\r\nnext").toUtf8();
    MemoryCodeDocument document(original);
    CodeDocumentController controller(editor);
    controller.Bind(&document);
    QSignalSpy errors(&controller, &CodeDocumentController::Failed);
    CHECK(editor.toPlainText().contains(QString::fromUtf8("文字😀\nnext")) == true);
    editor.GoToLine(2);
    QInputMethodEvent preedit(QStringLiteral("候"), {});
    QApplication::sendEvent(&editor, &preedit);
    CHECK(document.GetSnapshot().Identity.Revision == 0);
    QInputMethodEvent commit;
    commit.setCommitString(QString::fromUtf8("新😀"));
    QApplication::sendEvent(&editor, &commit);
    CHECK(document.GetState().Text == QByteArray("\xEF\xBB\xBF") + QString::fromUtf8("文字😀\r\n新😀next").toUtf8());
    CHECK(errors.count() == 0);
    REQUIRE(document.Undo() == true);
    controller.Synchronize();
    CHECK(document.GetState().Text == original);
    editor.GoToLine(1);
    editor.moveCursor(QTextCursor::EndOfBlock);
    QTest::keyClick(&editor, Qt::Key_Return);
    CHECK(document.GetState().Text == QByteArray("\xEF\xBB\xBF") + QString::fromUtf8("文字😀\r\n\r\nnext").toUtf8());
}

TEST_CASE("Shift Return writes a source newline with the document's line ending", "[editor][text][history]")
{
    CodeEditor editor;
    editor.SetLanguage(CodeLanguage::Slang);
    QByteArray lineEnding = QByteArrayLiteral("\n");
    SECTION("LF") {}
    SECTION("CRLF")
    {
        lineEnding = QByteArrayLiteral("\r\n");
    }
    const QByteArray firstLine = QByteArrayLiteral("void SamplePointOnEdges()");
    const QByteArray original = firstLine + "{}" + lineEnding;
    MemoryCodeDocument document(original);
    CodeDocumentController controller(editor);
    controller.Bind(&document);
    QTextCursor cursor = editor.textCursor();
    cursor.setPosition(static_cast<int32>(firstLine.size()));
    editor.setTextCursor(cursor);

    QTest::keyClick(&editor, Qt::Key_Return, Qt::ShiftModifier);

    CHECK(document.GetState().Text == firstLine + lineEnding + "{}" + lineEnding);
    CHECK(editor.document()->findBlockByNumber(1).text() == QStringLiteral("{}"));
    REQUIRE(document.Undo() == true);
    controller.Synchronize();
    CHECK(document.GetState().Text == original);
    CHECK(editor.textCursor().blockNumber() == 0);
    CHECK(document.CanUndo() == false);
}

TEST_CASE("opening a Slang draft repairs code line separators as one undo step", "[editor][text][history]")
{
    CodeEditor editor;
    editor.SetLanguage(CodeLanguage::Slang);
    const QString prefix = QStringLiteral("\ufeffString text = \"left\\\"\u2028right\";\r\n"
                                          "String raw = R\"tag(left\"\r\n\u2028right)tag\";\r\n"
                                          "/* block \u2028 comment */\r\n"
                                          "// continued \\\r\n\u2028comment\r\n");
    const QString signature = QStringLiteral("void SamplePointOnEdges()");
    const QByteArray original = (prefix + signature + QStringLiteral("\u2028{}\r\n")).toUtf8();
    const QByteArray repaired = (prefix + signature + QStringLiteral("\r\n{}\r\n")).toUtf8();
    MemoryCodeDocument document(original);
    CodeDocumentController controller(editor);
    QSignalSpy accepted(&controller, &CodeDocumentController::TextAccepted);
    controller.Bind(&document);
    editor.moveCursor(QTextCursor::End);
    const int32 position = editor.textCursor().position();
    QCoreApplication::processEvents();

    CHECK(document.GetState().Text == repaired);
    CHECK(editor.textCursor().position() == position);
    CHECK(accepted.count() == 1);
    REQUIRE(document.Undo() == true);
    controller.Synchronize(true);
    QCoreApplication::processEvents();
    CHECK(document.GetState().Text == original);
    CHECK(editor.document()->toRawText().contains(QChar::LineSeparator) == true);
    CHECK(accepted.count() == 1);
    CHECK(document.CanUndo() == false);
}

TEST_CASE("a queued Slang line repair skips a tab that has rebound", "[editor][text][history]")
{
    CodeEditor editor;
    editor.SetLanguage(CodeLanguage::Slang);
    const QByteArray original = QStringLiteral("void Original()\u2028{}").toUtf8();
    MemoryCodeDocument originalDocument(original);
    MemoryCodeDocument currentDocument(QByteArrayLiteral("void Current() {}"));
    CodeDocumentController controller(editor);
    controller.Bind(&originalDocument);
    controller.Bind(&currentDocument);
    QCoreApplication::processEvents();

    CHECK(originalDocument.GetState().Text == original);
    CHECK(currentDocument.GetState().Text == QByteArrayLiteral("void Current() {}"));
    CHECK(currentDocument.CanUndo() == false);
}

TEST_CASE("Slang paste repairs code separators and keeps separators in strings", "[editor][text][history]")
{
    CodeEditor editor;
    editor.SetLanguage(CodeLanguage::Slang);
    const QByteArray original = QByteArrayLiteral("void SamplePointOnEdges(){}\r\n");
    MemoryCodeDocument document(original);
    CodeDocumentController controller(editor);
    controller.Bind(&document);
    QTextCursor cursor = editor.textCursor();
    cursor.setPosition(static_cast<int32>(original.indexOf('{')));
    editor.setTextCursor(cursor);
    QApplication::clipboard()->setText(QStringLiteral("\u2028{ String label = \"left\u2028right\"; }\u2028"));
    editor.paste();

    CHECK(document.GetState().Text ==
          QStringLiteral("void SamplePointOnEdges()\r\n{ String label = \"left\u2028right\"; }\r\n{}\r\n").toUtf8());
    CHECK(editor.textCursor().blockNumber() == 2);
    REQUIRE(document.Undo() == true);
    CHECK(document.GetState().Text == original);
    CHECK(document.CanUndo() == false);
}

TEST_CASE("rejected text input preserves owner and view without an undo entry", "[editor][text][history]")
{
    CodeEditor editor;
    MemoryCodeDocument document(QByteArrayLiteral("ab"));
    document.LimitBytes = 3;
    CodeDocumentController controller(editor);
    controller.Bind(&document);
    QSignalSpy errors(&controller, &CodeDocumentController::Failed);
    editor.selectAll();
    QApplication::clipboard()->setText(QStringLiteral("oversized"));
    editor.paste();
    CHECK(document.GetState().Text == QByteArrayLiteral("ab"));
    CHECK(editor.toPlainText() == QStringLiteral("ab"));
    CHECK(document.CanUndo() == false);
    CHECK(editor.textCursor().selectedText() == QStringLiteral("ab"));
    CHECK(errors.count() == 1);
}

TEST_CASE("stale formatting cannot replace current text or cross a binding", "[editor][text][history]")
{
    CodeEditor editor;
    MemoryCodeDocument document(QByteArrayLiteral("text"));
    CodeDocumentController controller(editor);
    controller.Bind(&document);
    const CodeTextCapture captured = controller.Capture();
    QTest::keyClicks(&editor, QStringLiteral("new"));
    const QByteArray edited = document.GetState().Text;
    CHECK(controller.ApplyServiceText(captured.Identity, QByteArrayLiteral("formatted"), {}) ==
          CodeEditStatus::Conflict);
    CHECK(document.GetState().Text == edited);
    const CodeTextCapture oldBinding = controller.Capture();
    ++document.Session;
    controller.Synchronize();
    CHECK(controller.ApplyServiceText(oldBinding.Identity, QByteArrayLiteral("formatted"), {}) ==
          CodeEditStatus::Conflict);
    CHECK(document.GetState().Text == edited);
}

TEST_CASE("UTF-8 positions distinguish bytes UTF-16 surrogates BOM and CRLF", "[editor][text][positions]")
{
    const QByteArray text = QString::fromUtf8("a😀\r\n文字").toUtf8();
    usize byte = 99;
    REQUIRE(GetCodeByteOffset(text, 3, byte) == true);
    CHECK(byte == 5);
    REQUIRE(GetCodeByteOffset(text, 4, byte) == true);
    CHECK(byte == 7);
    CHECK(GetCodeByteOffset(text, 2, byte) == false);
    CHECK(byte == 7);
    int32 position = 99;
    CHECK(GetCodeCursorPosition(text, 6, position) == false);
    CHECK(position == 99);
    REQUIRE(GetCodeCursorPosition(text, 7, position) == true);
    CHECK(position == 4);
    const QByteArray before = QString::fromUtf8("a😀z").toUtf8();
    const QByteArray after = QString::fromUtf8("a😁z").toUtf8();
    const CodeTextEdit edit = MakeCodeTextEdit(before, after);
    CHECK(edit.StartBytes == 1);
    CHECK(edit.RemovedBytes == 4);
    CHECK(edit.Inserted.GetSize() == 4);
}

TEST_CASE("UTF-8 mapping preserves CRLF and surrogate boundaries after ASCII runs", "[editor][text][positions]")
{
    constexpr int32 ASCII_PREFIX_LENGTHS[] = {15, 16, 17};
    constexpr int32 ASCII_SUFFIX_LENGTH = 19;
    for (const int32 prefixLength : ASCII_PREFIX_LENGTHS)
    {
        CAPTURE(prefixLength);
        const QByteArray text = QByteArray(prefixLength, 'a') + QByteArrayLiteral("\r\n😀") +
                                QByteArray(ASCII_SUFFIX_LENGTH, 'b') + QByteArrayLiteral("\rc");
        const usize byteAfterCrLf = static_cast<usize>(prefixLength) + 2;
        const int32 positionAfterCrLf = prefixLength + 1;
        const usize byteAfterEmoji = byteAfterCrLf + 4;
        const int32 positionAfterEmoji = positionAfterCrLf + 2;
        const usize endByte = static_cast<usize>(text.size());
        const int32 endPosition = positionAfterEmoji + ASCII_SUFFIX_LENGTH + 2;

        // Advance from an unaligned starting boundary, then continue past the
        // multibyte characters to exercise both walks across the ASCII suffix.
        CodePositionOffset fromPosition{ .Position = 1, .OffsetBytes = 1 };
        usize byte = 0;
        REQUIRE(AdvanceCodeByteOffset(text, positionAfterCrLf, fromPosition, byte) == true);
        CHECK(byte == byteAfterCrLf);
        CHECK(AdvanceCodeByteOffset(text, positionAfterCrLf + 1, fromPosition, byte) == false);
        CHECK(byte == byteAfterCrLf);
        CHECK(fromPosition.Position == positionAfterCrLf);
        CHECK(fromPosition.OffsetBytes == byteAfterCrLf);
        REQUIRE(AdvanceCodeByteOffset(text, endPosition, fromPosition, byte) == true);
        CHECK(byte == endByte);

        CodePositionOffset fromByte;
        int32 position = 0;
        CHECK(AdvanceCodeCursorPosition(text, byteAfterCrLf - 1, fromByte, position) == false);
        CHECK(position == 0);
        CHECK(fromByte.Position == 0);
        CHECK(fromByte.OffsetBytes == 0);
        REQUIRE(AdvanceCodeCursorPosition(text, byteAfterEmoji, fromByte, position) == true);
        CHECK(position == positionAfterEmoji);
        REQUIRE(AdvanceCodeCursorPosition(text, endByte, fromByte, position) == true);
        CHECK(position == endPosition);
    }
}

#if !defined(Q_OS_WASM)
namespace
{
/// The shared Slang adapter as RendererWorkspace prepares it, for a source of the project at `root`.
CodeFormatterTool
PrepareSlang(const QString& root, const QString& clangFormat, LuslFormatCache& inoutCache, bool isSelection = false)
{
    const SlangFormatRequest request =
    {
        .ProjectRoot = root,
        .SourcePath = QDir(root).filePath(QStringLiteral("graphs/case.slang")),
        .ClangFormat = clangFormat,
        .ToolingRoot = QStringLiteral(LUDUS_TEST_TOOLING_ROOT),
        .PythonPath = QStringLiteral(LUDUS_TEST_PYTHON),
        .IsSelection = isSelection,
    };
    CodeFormatterTool tool;
    QString problem;
    const bool isPrepared = PrepareSlangFormatter(request, inoutCache, tool, problem);
    INFO(problem.toStdString());
    REQUIRE(isPrepared == true);
    return tool;
}

QByteArray JoinLines(const QJsonValue& lines)
{
    QByteArray text;
    const QJsonArray array = lines.toArray();
    for (const QJsonValueConstRef line : array)
    {
        text += line.toString().toUtf8() + '\n';
    }
    return text;
}

void WriteFile(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}
} // namespace

TEST_CASE("formatter applies one history group and preserves Unicode selection and CRLF", "[editor][text][format]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString program = FindShaderFormatter();
    if (program.isEmpty() == true)
    {
        SKIP("Pinned native clang-format is unavailable");
    }
    QFile style(QDir(directory.path()).filePath(QStringLiteral(".clang-format")));
    REQUIRE(style.open(QIODevice::WriteOnly) == true);
    style.write("BasedOnStyle: LLVM\nIndentWidth: 2\n");
    style.close();
    CodeEditor editor;
    const QByteArray initial =
        QString::fromUtf8("// 文字😀\r\nfloat4 Shade(){return float4(1,2,3,4);}\r\n"
                          "struct Payload{float4 Value;};\r\n"
                          "T Identity<T>(T value){return value;}\r\n"
                          "RWStructuredBuffer<Payload> Output;\r\n"
                          "[shader(\"compute\")]\r\n[numthreads(1,1,1)]\r\n"
                          "void ComputeMain(uint3 dispatchThreadId:SV_DispatchThreadID){Payload payload;"
                          "payload.Value=Identity<float4>(float4(1,2,3,4));Output[dispatchThreadId.x]=payload;}\r\n")
            .toUtf8();
    MemoryCodeDocument document(initial);
    CodeDocumentController controller(editor);
    controller.Bind(&document);
    const isize byte = initial.indexOf("Shade");
    controller.RestoreSelection({static_cast<usize>(byte + 5), static_cast<usize>(byte)});
    LuslFormatCache cache;
    CodeFormatter formatter(controller);
    QSignalSpy finished(&formatter, &CodeFormatter::Finished);
    REQUIRE(formatter.Start(PrepareSlang(directory.path(), program, cache)) == true);
    CHECK(formatter.IsRunning() == true);
    REQUIRE(finished.wait(12000) == true);
    INFO(formatter.GetMessage().toStdString());
    REQUIRE(finished.at(0).at(0).toBool() == true);
    CHECK(document.GetState().Text.contains("float4 Shade() { return float4(1, 2, 3, 4); }") == true);
    CHECK(document.GetState().Text.contains("\r\n") == true);
    CHECK(document.GetState().Text.contains("[numthreads(1, 1, 1)]") == true);
    CHECK(document.GetState().Text.contains("Identity<float4>") == true);
    CHECK(editor.textCursor().selectedText() == QStringLiteral("Shade"));
    CHECK(editor.textCursor().anchor() > editor.textCursor().position());
    CHECK(document.GetSnapshot().Identity.Revision == 1);
    const QByteArray formatted = document.GetState().Text;
    REQUIRE(document.Undo() == true);
    controller.Synchronize();
    CHECK(document.GetState().Text == initial);
    REQUIRE(document.Redo() == true);
    controller.Synchronize();
    CHECK(document.GetState().Text == formatted);
    REQUIRE(formatter.Start(PrepareSlang(directory.path(), program, cache)) == true);
    REQUIRE(finished.wait(12000) == true);
    CHECK(document.GetSnapshot().Identity.Revision == 3); // No-op format adds no history.
}

TEST_CASE("formatter failures cancellation and stale results preserve the authoritative source",
          "[editor][text][format]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const CodeFormatterTool profile = MakeNativeCodeFormatter({}, {});
    const QString fixture = QDir(directory.path()).filePath(QStringLiteral("formatter-") + profile.MinimumVersion);
    REQUIRE(QFile::copy(QString::fromUtf8(LUDUS_FORMATTER_FIXTURE), fixture) == true);
    REQUIRE(QFile::setPermissions(fixture, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner) == true);
    CodeEditor editor;
    MemoryCodeDocument document(QByteArrayLiteral("intx;"));
    CodeDocumentController controller(editor);
    controller.Bind(&document);
    CodeFormatter formatter(controller);
    QSignalSpy finished(&formatter, &CodeFormatter::Finished);
    CodeFormatterTool tool{QString::fromUtf8(LUDUS_TEST_PYTHON),
                           {QStringLiteral("success")},
                           profile.MinimumVersion,
                           {fixture}};
    bool shouldSucceed = false;
    bool isTimeoutExpected = false;
    SECTION("success")
    {
        shouldSucceed = true;
    }
    SECTION("move caret during formatting")
    {
        shouldSucceed = true;
        tool.Arguments = {QStringLiteral("delayed")};
        QTimer::singleShot(20, &controller, [&]() { editor.moveCursor(QTextCursor::End); });
    }
    SECTION("split Unicode scalar")
    {
        editor.setPlainText(QString::fromUtf8("😀text"));
        tool.Arguments = {QStringLiteral("split")};
    }
    SECTION("newer release of the pinned major")
    {
        shouldSucceed = true;
        tool.MinimumVersion = profile.MinimumVersion.section(QLatin1Char('.'), 0, 0) + QStringLiteral(".0.0");
    }
    SECTION("older release of the pinned major")
    {
        tool.MinimumVersion = profile.MinimumVersion.section(QLatin1Char('.'), 0, 0) + QStringLiteral(".999.0");
    }
    SECTION("wrong version")
    {
        tool.MinimumVersion = QStringLiteral("0.0.0");
    }
    SECTION("malformed version")
    {
        tool.MinimumVersion = QStringLiteral("23.1");
    }
    SECTION("missing executable")
    {
        tool.Program += QStringLiteral("-missing");
    }
    SECTION("process failure")
    {
        tool.Arguments = {QStringLiteral("failure")};
    }
    SECTION("malformed XML")
    {
        tool.Arguments = {QStringLiteral("malformed")};
    }
    SECTION("invalid range")
    {
        tool.Arguments = {QStringLiteral("range")};
    }
    SECTION("transport capacity")
    {
        tool.Arguments = {QStringLiteral("transport")};
    }
    SECTION("decoded capacity")
    {
        document.LimitBytes = 5;
    }
    SECTION("timeout")
    {
        // The fixture sleeps far past this deadline; the default deadline would
        // make the suite wait 10 seconds for the same outcome.
        constexpr int32 SHORT_TIMEOUT_MILLISECONDS = 1500;
        isTimeoutExpected = true;
        tool.Arguments = {QStringLiteral("timeout")};
        tool.TimeoutMilliseconds = SHORT_TIMEOUT_MILLISECONDS;
    }
    SECTION("non-positive deadline")
    {
        tool.TimeoutMilliseconds = 0;
        CHECK(formatter.Start(tool) == false);
        CHECK(formatter.IsRunning() == false);
        CHECK(document.GetState().Text == QByteArrayLiteral("intx;"));
        return;
    }
    SECTION("cancel")
    {
        tool.Arguments = {QStringLiteral("delayed")};
        QTimer::singleShot(20, &formatter, &CodeFormatter::Cancel);
    }
    SECTION("edit while formatting")
    {
        tool.Arguments = {QStringLiteral("delayed")};
        QTimer::singleShot(20, &controller, [&]() { editor.insertPlainText(QStringLiteral("//new\n")); });
    }
    SECTION("replace binding while formatting")
    {
        tool.Arguments = {QStringLiteral("delayed")};
        QTimer::singleShot(20, &controller, [&]() {
            ++document.Session;
            controller.Synchronize();
        });
    }
    const QByteArray captured = document.GetState().Text;
    REQUIRE(formatter.Start(tool) == true);
    if (formatter.IsRunning() == true)
    {
        CHECK(formatter.Start(tool) == false); // One in-flight job.
    }
    // QProcess can report a missing executable synchronously on Windows.
    REQUIRE((finished.isEmpty() == false || finished.wait(12000) == true));
    INFO(formatter.GetMessage().toStdString());
    CHECK(finished.at(0).at(0).toBool() == shouldSucceed);
    CHECK(formatter.IsRunning() == false);
    if (isTimeoutExpected == true)
    {
        CHECK(formatter.GetMessage().contains(QStringLiteral("timed out")) == true);
    }
    if (shouldSucceed == true)
    {
        CHECK(document.GetState().Text == QByteArrayLiteral("int x;"));
    }
    else
    {
        CHECK(document.GetState().Text.contains(captured) == true);
    }
    CHECK(document.GetSnapshot().Identity.Revision <= 1);
    // Failure/cancellation leaves the service reusable.
    document.LimitBytes = 4096;
    tool = {QString::fromUtf8(LUDUS_TEST_PYTHON), {QStringLiteral("success")}, profile.MinimumVersion, {fixture}};
    REQUIRE(formatter.Start(tool) == true);
    REQUIRE(finished.wait(12000) == true);
    CHECK(formatter.IsRunning() == false);
}

TEST_CASE("the editor formats the shared Slang cases like the repository tools", "[editor][text][format]")
{
    const QString program = FindShaderFormatter();
    if (program.isEmpty() == true)
    {
        SKIP("Pinned native clang-format is unavailable");
    }
    QFile file(QStringLiteral(LUDUS_TEST_TOOLING_ROOT "/tests/slang_format/cases.json"));
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    const QJsonArray cases = QJsonDocument::fromJson(file.readAll()).array();
    REQUIRE(cases.isEmpty() == false);
    for (const QJsonValueConstRef value : cases)
    {
        const QJsonObject item = value.toObject();
        INFO(item[QStringLiteral("name")].toString().toStdString());
        QTemporaryDir directory;
        REQUIRE(directory.isValid() == true);
        const QJsonObject files = item[QStringLiteral("files")].toObject();
        for (QJsonObject::const_iterator entry = files.begin(); entry != files.end(); ++entry)
        {
            WriteFile(QDir(directory.path()).filePath(entry.key()), JoinLines(entry.value()));
        }
        const QByteArray source = JoinLines(item[QStringLiteral("source")]);
        CodeEditor editor;
        MemoryCodeDocument document(source);
        CodeDocumentController controller(editor);
        controller.Bind(&document);
        LuslFormatCache cache;
        CodeFormatter formatter(controller);
        QSignalSpy finished(&formatter, &CodeFormatter::Finished);
        // A case that names a caret or a range formats only the statements there.
        const QByteArray caret = item[QStringLiteral("caret")].toString().toUtf8();
        const QByteArray range = item[QStringLiteral("range")].toString().toUtf8();
        const bool isSelection = caret.isEmpty() == false || range.isEmpty() == false;
        if (isSelection == true)
        {
            const isize start = source.indexOf(caret + range);
            REQUIRE(start >= 0);
            controller.RestoreSelection({static_cast<usize>(start), static_cast<usize>(start + range.size())});
        }
        REQUIRE(formatter.Request(PrepareSlang(directory.path(), program, cache, isSelection)) == true);
        constexpr int32 FINISH_TIMEOUT_MILLISECONDS = 12000;
        REQUIRE(finished.wait(FINISH_TIMEOUT_MILLISECONDS) == true);
        INFO(formatter.GetMessage().toStdString());
        const QString error = item[QStringLiteral("error")].toString();
        CHECK(finished.at(0).at(0).toBool() == error.isEmpty());
        CHECK(formatter.GetMessage().contains(error) == true);
        CHECK(formatter.GetMessage().contains(item[QStringLiteral("warning")].toString()) == true);
        CHECK(document.GetState().Text.toStdString() ==
              (error.isEmpty() == true ? JoinLines(item[QStringLiteral("expected")]) : source).toStdString());
        // A style warning appears once for each revision of the style.
        CHECK(PrepareSlang(directory.path(), program, cache).ShouldReportWarnings == false);
    }
}

TEST_CASE("an unavailable Slang formatter names its repair and never uses the LUSL printer", "[editor][text][format]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    SlangFormatRequest request =
    {
        .ProjectRoot = directory.path(),
        .SourcePath = QDir(directory.path()).filePath(QStringLiteral("graphs/case.slang")),
        .ClangFormat = QStringLiteral("/missing/clang-format"),
        .ToolingRoot = QStringLiteral(LUDUS_TEST_TOOLING_ROOT),
        .PythonPath = QStringLiteral(LUDUS_TEST_PYTHON),
    };
    QString repair;
    SECTION("no clang-format was found")
    {
        request.ClangFormat.clear();
        repair = QStringLiteral("Choose Formatter");
    }
    SECTION("the tooling checkout moved")
    {
        request.ToolingRoot = directory.path();
        repair = QStringLiteral("Repair project tools");
    }
    SECTION("the interpreter moved")
    {
        request.PythonPath = QDir(directory.path()).filePath(QStringLiteral("python"));
        repair = QStringLiteral("Repair project tools");
    }
    SECTION("the project closed")
    {
        request.ProjectRoot.clear();
        repair = QStringLiteral("Reopen the project folder");
    }
    SECTION("the project style is invalid")
    {
        WriteFile(QDir(directory.path()).filePath(QStringLiteral(".lusl-format")),
                  QByteArrayLiteral("IndentWidht: 2\n"));
        repair = QStringLiteral(".lusl-format:1 IndentWidht");
    }
    LuslFormatCache cache;
    CodeFormatterTool tool;
    QString problem;
    if (repair.isEmpty() == false)
    {
        CHECK(PrepareSlangFormatter(request, cache, tool, problem) == false);
        INFO(problem.toStdString());
        CHECK(problem.contains(repair) == true);
        CHECK(tool.Program.isEmpty() == true);
        return;
    }
    // A chosen executable that has gone is found by the version check.
    REQUIRE(PrepareSlangFormatter(request, cache, tool, problem) == true);
    CodeEditor editor;
    MemoryCodeDocument document(QByteArrayLiteral("int  x;"));
    CodeDocumentController controller(editor);
    controller.Bind(&document);
    CodeFormatter formatter(controller);
    QSignalSpy finished(&formatter, &CodeFormatter::Finished);
    REQUIRE(formatter.Request(tool) == true);
    constexpr int32 FINISH_TIMEOUT_MILLISECONDS = 12000;
    REQUIRE(finished.wait(FINISH_TIMEOUT_MILLISECONDS) == true);
    CHECK(finished.at(0).at(0).toBool() == false);
    CHECK(formatter.GetMessage().contains(QStringLiteral("choose its executable")) == true);
    CHECK(document.GetState().Text == QByteArrayLiteral("int  x;"));
}

TEST_CASE("the formatter keeps one active and the newest pending request", "[editor][text][format]")
{
    constexpr int32 FINISH_TIMEOUT_MILLISECONDS = 12000;
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString version = MakeNativeCodeFormatter({}, {}).MinimumVersion;
    const QString fixture = QDir(directory.path()).filePath(QStringLiteral("formatter-") + version);
    REQUIRE(QFile::copy(QStringLiteral(LUDUS_FORMATTER_FIXTURE), fixture) == true);
    CodeEditor editor;
    MemoryCodeDocument document(QByteArrayLiteral("intx;"));
    CodeDocumentController controller(editor);
    controller.Bind(&document);
    CodeFormatter formatter(controller);
    QSignalSpy finished(&formatter, &CodeFormatter::Finished);
    const auto makeTool = [&fixture, &version](const QString& mode) {
        return CodeFormatterTool{QStringLiteral(LUDUS_TEST_PYTHON), {mode}, version, {fixture}};
    };
    REQUIRE(formatter.Request(makeTool(QStringLiteral("delayed"))) == true);
    SECTION("a newer request replaces the pending one")
    {
        // The edit makes the active result stale. Only the last request formats the new text.
        editor.moveCursor(QTextCursor::End);
        editor.insertPlainText(QStringLiteral("//new"));
        REQUIRE(formatter.Request(makeTool(QStringLiteral("failure"))) == true);
        REQUIRE(formatter.Request(makeTool(QStringLiteral("success"))) == true);
        REQUIRE(QTest::qWaitFor([&finished]() { return finished.size() == 2; }, FINISH_TIMEOUT_MILLISECONDS) == true);
        CHECK(finished.at(0).at(0).toBool() == false);
        CHECK(finished.at(1).at(0).toBool() == true);
        CHECK(document.GetState().Text == QByteArrayLiteral("int x;//new"));
    }
    SECTION("cancelling drops the pending request")
    {
        REQUIRE(formatter.Request(makeTool(QStringLiteral("success"))) == true);
        formatter.Cancel();
        REQUIRE((finished.isEmpty() == false || finished.wait(FINISH_TIMEOUT_MILLISECONDS) == true));
        constexpr int32 SETTLE_MILLISECONDS = 100;
        QTest::qWait(SETTLE_MILLISECONDS);
        CHECK(finished.size() == 1);
        CHECK(document.GetState().Text == QByteArrayLiteral("intx;"));
    }
    SECTION("an unusable request leaves the active one running")
    {
        CodeFormatterTool tool = makeTool(QStringLiteral("success"));
        tool.TimeoutMilliseconds = 0;
        CHECK(formatter.Request(tool) == false);
        REQUIRE(finished.wait(FINISH_TIMEOUT_MILLISECONDS) == true);
        CHECK(finished.at(0).at(0).toBool() == true);
    }
    CHECK(formatter.IsRunning() == false);
}

#    if defined(Q_OS_UNIX)
TEST_CASE("cancelling a Slang request also stops its clang-format", "[editor][text][format]")
{
    constexpr int32 FINISH_TIMEOUT_MILLISECONDS = 12000;
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString program = QDir(directory.path()).filePath(QStringLiteral("clang-format"));
    const QString marker = QDir(directory.path()).filePath(QStringLiteral("process"));
    const QByteArray version = MakeNativeCodeFormatter({}, {}).MinimumVersion.toUtf8();
    WriteFile(program,
              "#!/bin/sh\n[ \"$1\" = --version ] && echo 'clang-format version " + version +
                  "' && exit 0\necho $$ > '" + marker.toUtf8() + ".new' && mv '" + marker.toUtf8() + ".new' '" +
                  marker.toUtf8() + "'\nexec sleep 30\n");
    REQUIRE(QFile::setPermissions(program, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner) == true);
    CodeEditor editor;
    MemoryCodeDocument document(QByteArrayLiteral("int  x;"));
    CodeDocumentController controller(editor);
    controller.Bind(&document);
    LuslFormatCache cache;
    CodeFormatter formatter(controller);
    QSignalSpy finished(&formatter, &CodeFormatter::Finished);
    REQUIRE(formatter.Request(PrepareSlang(directory.path(), program, cache)) == true);
    REQUIRE(QTest::qWaitFor([&marker]() { return QFileInfo::exists(marker); }, FINISH_TIMEOUT_MILLISECONDS) == true);
    QFile file(marker);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    const int32 process = file.readAll().trimmed().toInt();
    REQUIRE(process > 0);
    REQUIRE(::kill(process, 0) == 0);
    formatter.Cancel();
    REQUIRE((finished.isEmpty() == false || finished.wait(FINISH_TIMEOUT_MILLISECONDS) == true));
    CHECK(formatter.GetMessage().contains(QStringLiteral("cancelled")) == true);
    CHECK(document.GetState().Text == QByteArrayLiteral("int  x;"));
    // Signal zero still finds a stopped child until the system reaps it. A zombie runs nothing.
    const QString status = QStringLiteral("/proc/%1/stat").arg(process);
    CHECK(QTest::qWaitFor(
              [process, &status]() {
                  QFile state(status);
                  return ::kill(process, 0) != 0 ||
                         (state.open(QIODevice::ReadOnly) == true && state.readAll().contains(") Z ") == true);
              },
              FINISH_TIMEOUT_MILLISECONDS) == true);
}
#    endif
#endif

TEST_CASE("unbound editor publishes native undo availability for its command host", "[editor][text][history]")
{
    CodeEditor editor;
    QSignalSpy availability(&editor, &CodeEditor::HistoryAvailabilityChanged);
    editor.insertPlainText(QStringLiteral("text"));
    CHECK(editor.CanUndo() == true);
    CHECK(availability.count() > 0);
    const int32 beforeUndo = static_cast<int32>(availability.count());
    editor.Undo();
    CHECK(editor.CanRedo() == true);
    CHECK(availability.count() > beforeUndo);
}

#if !defined(Q_OS_WASM)
TEST_CASE("Shader completion maps UTF-16 ranges and additional edits into one draft undo group",
          "[editor][text][assistance]")
{
    MemoryCodeDocument host(
        QByteArray("// additional-edit \xF0\x9F\x98\x80\r\nvoid Main() {\r\n    scene.Ve\r\n}\r\n"));
    CodeEditor editor;
    CodeDocumentController document(editor);
    document.Bind(&host);
    editor.SetLanguage(CodeLanguage::Slang);
    CodeAssistance assistance(editor, document);
    QTemporaryDir temporary;
    QObject::connect(&assistance, &CodeAssistance::ContextRequested, &editor, [&]() {
        assistance.SetContext(QString::fromUtf8(LUDUS_TEST_PYTHON),
                              temporary.path(),
                              QUrl::fromLocalFile(temporary.filePath(QStringLiteral("unit.slang"))).toString(),
                              QStringLiteral("// generated\n"),
                              QStringLiteral("\n// generated end"),
                              {QString::fromUtf8(LUDUS_SLANG_FIXTURE)});
    });
    editor.resize(800, 500);
    editor.show();
    editor.setFocus();
    editor.GoToLine(3, 13);
    const QByteArray original = host.GetState().Text;
    QTest::keyClick(&editor, Qt::Key_Space, ASSISTANCE_MODIFIER);
    QListWidget* popupOrNull = editor.findChild<QListWidget*>(QStringLiteral("codeCompletionList"));
    REQUIRE(popupOrNull != nullptr);
    REQUIRE(QTest::qWaitFor([popupOrNull]() { return popupOrNull->isVisible() == true; }));
    REQUIRE(popupOrNull->count() == 1);
    REQUIRE(popupOrNull->item(0)->toolTip().contains(QStringLiteral("&lt;b&gt;untrusted markup&lt;/b&gt;")));
    QTest::keyClick(&editor, Qt::Key_Tab);
    REQUIRE(host.GetState().Text.contains("scene.Version\r\n"));
    REQUIRE(host.GetState().Text.startsWith("// added\r\n// additional-edit"));
    REQUIRE(host.GetState().Text.contains("\xF0\x9F\x98\x80"));
    REQUIRE(host.Undo());
    document.Synchronize(true);
    REQUIRE(host.GetState().Text == original);
    REQUIRE(host.CanUndo() == false);
}

TEST_CASE("Shader assistance rejects generated edits and expands snippets", "[editor][text][assistance]")
{
    for (const QByteArray& marker : {QByteArray("generated-edit"), QByteArray("snippet")})
    {
        MemoryCodeDocument host("// " + marker + "\nscene.Ve");
        CodeEditor editor;
        CodeDocumentController document(editor);
        document.Bind(&host);
        editor.SetLanguage(CodeLanguage::Slang);
        CodeAssistance assistance(editor, document);
        QTemporaryDir temporary;
        QObject::connect(&assistance, &CodeAssistance::ContextRequested, &editor, [&]() {
            assistance.SetContext(QString::fromUtf8(LUDUS_TEST_PYTHON),
                                  temporary.path(),
                                  QUrl::fromLocalFile(temporary.filePath(QStringLiteral("unit.slang"))).toString(),
                                  QStringLiteral("// generated\n"),
                                  {},
                                  {QString::fromUtf8(LUDUS_SLANG_FIXTURE)});
        });
        editor.show();
        editor.setFocus();
        editor.moveCursor(QTextCursor::End);
        QSignalSpy status(&assistance, &CodeAssistance::StatusChanged);
        assistance.Request(false);
        QListWidget* popupOrNull = editor.findChild<QListWidget*>(QStringLiteral("codeCompletionList"));
        REQUIRE(popupOrNull != nullptr);
        REQUIRE(QTest::qWaitFor([popupOrNull]() { return popupOrNull->isVisible() == true; }));
        QTest::keyClick(&editor, Qt::Key_Return);
        if (marker == "snippet")
        {
            // `${1:Version}` inserts its placeholder text and selects it as the first stop.
            REQUIRE(host.GetState().Text.endsWith("scene.Version"));
            CHECK(host.CanUndo() == true);
            CHECK(editor.IsInSnippet() == true);
            CHECK(editor.textCursor().selectedText() == QStringLiteral("Version"));
            continue;
        }
        REQUIRE(host.CanUndo() == false);
        REQUIRE(host.GetState().Text.endsWith("scene.Ve"));
        REQUIRE(status.last().at(0).toString().isEmpty() == false);
    }
}

TEST_CASE("Shader signature help highlights the active parameter and escapes documentation",
          "[editor][text][assistance]")
{
    MemoryCodeDocument host("EvaluateMaterial(scene, ");
    CodeEditor editor;
    CodeDocumentController document(editor);
    document.Bind(&host);
    editor.SetLanguage(CodeLanguage::Slang);
    CodeAssistance assistance(editor, document);
    QTemporaryDir temporary;
    QObject::connect(&assistance, &CodeAssistance::ContextRequested, &editor, [&]() {
        assistance.SetContext(QString::fromUtf8(LUDUS_TEST_PYTHON),
                              temporary.path(),
                              QUrl::fromLocalFile(temporary.filePath(QStringLiteral("unit.slang"))).toString(),
                              {},
                              {},
                              {QString::fromUtf8(LUDUS_SLANG_FIXTURE)});
    });
    editor.show();
    editor.setFocus();
    editor.moveCursor(QTextCursor::End);
    QTest::keyClick(&editor, Qt::Key_Space, ASSISTANCE_MODIFIER | Qt::ShiftModifier);
    QLabel* signatureOrNull = editor.findChild<QLabel*>(QStringLiteral("codeSignatureHelp"));
    REQUIRE(signatureOrNull != nullptr);
    REQUIRE(QTest::qWaitFor([signatureOrNull]() { return signatureOrNull->isVisible() == true; }));
    REQUIRE(signatureOrNull->text().contains(QStringLiteral("<b><u>SurfaceHit hit</u></b>")));
    REQUIRE(signatureOrNull->text().contains(QStringLiteral("&lt;script&gt;")));
    REQUIRE(signatureOrNull->text().contains(QStringLiteral("/private/tmp/generated")) == false);
    QTest::keyClick(&editor, Qt::Key_PageDown, Qt::AltModifier);
    REQUIRE(signatureOrNull->text().contains(QStringLiteral("uint index")));
    QTest::keyClick(&editor, Qt::Key_Escape);
    REQUIRE(signatureOrNull->isVisible() == false);
    REQUIRE(host.CanUndo() == false);
}

TEST_CASE("Shader replies are discarded after text navigation binding and context changes",
          "[editor][text][assistance]")
{
    MemoryCodeDocument host("// hold-response\nscene.Ve");
    CodeEditor editor;
    CodeDocumentController document(editor);
    document.Bind(&host);
    editor.SetLanguage(CodeLanguage::Slang);
    CodeAssistance assistance(editor, document);
    QTemporaryDir temporary;
    QObject::connect(&assistance, &CodeAssistance::ContextRequested, &editor, [&]() {
        assistance.SetContext(QString::fromUtf8(LUDUS_TEST_PYTHON),
                              temporary.path(),
                              QUrl::fromLocalFile(temporary.filePath(QStringLiteral("unit.slang"))).toString(),
                              {},
                              {},
                              {QString::fromUtf8(LUDUS_SLANG_FIXTURE)});
    });
    editor.show();
    editor.setFocus();
    editor.moveCursor(QTextCursor::End);
    assistance.Request(false);
    QTest::qWait(100);
    host.Session = 2;
    document.Synchronize();
    editor.moveCursor(QTextCursor::End);
    assistance.Request(false); // releases the previous binding's reply
    QTest::qWait(100);
    QListWidget* popupOrNull = editor.findChild<QListWidget*>(QStringLiteral("codeCompletionList"));
    REQUIRE(popupOrNull != nullptr);
    REQUIRE(popupOrNull->isVisible() == false);
    assistance.ClearContext();
    editor.insertPlainText(QStringLiteral("r"));
    REQUIRE(host.GetState().Text.endsWith("scene.Ver"));
    REQUIRE(popupOrNull->isVisible() == false);
}

TEST_CASE("Switching shader context never inserts a completion from the previous context", "[editor][text][assistance]")
{
    // Two compiler contexts of one shared source (code editor M7, the PLDI '12 fixture): each
    // generated prefix names the completion its context offers. Alpha's reply is held until the
    // server's next completion request, so it arrives after the switch.
    MemoryCodeDocument host("scene.Ve");
    CodeEditor editor;
    CodeDocumentController document(editor);
    document.Bind(&host);
    editor.SetLanguage(CodeLanguage::Slang);
    CodeAssistance assistance(editor, document);
    QTemporaryDir temporary;
    QString selected = QStringLiteral("Alpha");
    bool shouldHoldAlpha = true;
    bool shouldHoldBeta = false;
    QObject::connect(&assistance, &CodeAssistance::ContextRequested, &editor, [&]() {
        const bool shouldHold = selected == QStringLiteral("Alpha") ? shouldHoldAlpha : shouldHoldBeta;
        const QString hold = shouldHold == true ? QStringLiteral(" hold-response") : QString{};
        assistance.SetContext(QString::fromUtf8(LUDUS_TEST_PYTHON),
                              temporary.path(),
                              QUrl::fromLocalFile(temporary.filePath(selected + QStringLiteral(".slang"))).toString(),
                              QStringLiteral("// completion-label: Version") + selected + hold + QStringLiteral("\n"),
                              {},
                              {QString::fromUtf8(LUDUS_SLANG_FIXTURE)});
    });
    editor.show();
    editor.setFocus();
    editor.moveCursor(QTextCursor::End);
    QListWidget* popupOrNull = editor.findChild<QListWidget*>(QStringLiteral("codeCompletionList"));
    REQUIRE(popupOrNull != nullptr);
    const auto requestInBeta = [&]() {
        selected = QStringLiteral("Beta");
        assistance.Request(false);
        REQUIRE(QTest::qWaitFor([popupOrNull]() { return popupOrNull->isVisible() == true; }));
        REQUIRE(popupOrNull->count() == 1);
        CHECK(popupOrNull->item(0)->text().startsWith(QStringLiteral("VersionBeta")) == true);
        QTest::keyClick(&editor, Qt::Key_Tab);
        REQUIRE(host.GetState().Text == QByteArray("scene.VersionBeta"));
        REQUIRE(host.Undo());
        document.Synchronize(true);
        editor.moveCursor(QTextCursor::End);
    };

    SECTION("The server keeps running and delivers the old reply after the switch")
    {
        assistance.Request(false);
        QTest::qWait(100);
        REQUIRE(popupOrNull->isVisible() == false);
        // Beta's first request releases Alpha's held reply while Beta's own reply is held, so
        // the only reply to arrive in the new context is the old context's.
        shouldHoldBeta = true;
        selected = QStringLiteral("Beta");
        assistance.Request(false);
        QTest::qWait(200);
        REQUIRE(popupOrNull->isVisible() == false);
        REQUIRE(host.GetState().Text == QByteArray("scene.Ve"));
        shouldHoldBeta = false;
        requestInBeta();
    }
    SECTION("Selecting a context clears the client while the reply is pending")
    {
        assistance.Request(false);
        QTest::qWait(100);
        // What the Shader context picker does before preparing the new context.
        assistance.ClearContext();
        QTest::qWait(100);
        REQUIRE(popupOrNull->isVisible() == false);
        REQUIRE(host.GetState().Text == QByteArray("scene.Ve"));
        requestInBeta();
    }
    SECTION("Selecting a context dismisses the previous context's open list")
    {
        shouldHoldAlpha = false;
        assistance.Request(false);
        REQUIRE(QTest::qWaitFor([popupOrNull]() { return popupOrNull->isVisible() == true; }));
        CHECK(popupOrNull->item(0)->text().startsWith(QStringLiteral("VersionAlpha")) == true);
        assistance.ClearContext();
        REQUIRE(popupOrNull->isVisible() == false);
        REQUIRE(host.GetState().Text == QByteArray("scene.Ve"));
        requestInBeta();
    }
    CHECK(host.GetState().Text == QByteArray("scene.Ve"));
}

TEST_CASE("Completion at a call argument ranks context operands by type and marks names other contexts lack",
          "[editor][text][assistance]")
{
    // The PLDI '12 fixture of code editor M7 (#3039). The scripted server lists names in its own
    // order with no detail, as slangd does, and names the signature at the argument.
    MemoryCodeDocument host("float4 PSMain(RasterVarying value)\n{\n    return Shade();\n}\n");
    CodeEditor editor;
    CodeDocumentController document(editor);
    document.Bind(&host);
    editor.SetLanguage(CodeLanguage::Slang);
    CodeAssistance assistance(editor, document);
    QTemporaryDir temporary;
    const auto operand = [](const QString& name, const QString& schema) {
        return CodeContextOperand
        {
            .Name = name,
            .Type = QStringLiteral("ConstantBuffer<%1>").arg(schema),
            .ValueType = schema,
            .IsWritable = false,
        };
    };
    const QList<CodeCompletionContext> contexts{
        {
            .Identity = QStringLiteral("Color"),
            .Operands = {operand(QStringLiteral("material"), QStringLiteral("Material")),
                         operand(QStringLiteral("materialSettings"), QStringLiteral("MaterialSettings"))},
        },
        {
            .Identity = QStringLiteral("Highlight"),
            .Operands = {operand(QStringLiteral("surface"), QStringLiteral("Material")),
                         operand(QStringLiteral("surfaceSettings"), QStringLiteral("MaterialSettings"))},
        },
    };
    QString selected = QStringLiteral("Color");
    QString signature = QStringLiteral("Shade(Material parameters)");
    bool shouldHoldSignature = false;
    QObject::connect(&assistance, &CodeAssistance::ContextRequested, &editor, [&]() {
        const QString names = selected == QStringLiteral("Color")
                                  ? QStringLiteral("value materialSettings material Shade")
                                  : QStringLiteral("value surfaceSettings surface Shade");
        const QString prefix =
            QStringLiteral("// completion-items: %1\n// signature: %2\n%3")
                .arg(names, signature, shouldHoldSignature == true ? QStringLiteral("// hold-signature\n") : QString());
        assistance.SetContext(QString::fromUtf8(LUDUS_TEST_PYTHON),
                              temporary.path(),
                              QUrl::fromLocalFile(temporary.filePath(selected + QStringLiteral(".slang"))).toString(),
                              prefix,
                              {},
                              {QString::fromUtf8(LUDUS_SLANG_FIXTURE)},
                              {},
                              GetSlangServerProfile(),
                              {},
                              false,
                              { .Selected = selected, .Contexts = contexts });
    });
    editor.show();
    editor.setFocus();
    const QByteArray original = host.GetState().Text;
    const int32 argument = static_cast<int32>(QString::fromUtf8(original).indexOf(QStringLiteral("Shade(")) + 6);
    const auto placeCaret = [&]() {
        QTextCursor cursor = editor.textCursor();
        cursor.setPosition(argument);
        editor.setTextCursor(cursor);
    };
    QListWidget* popupOrNull = editor.findChild<QListWidget*>(QStringLiteral("codeCompletionList"));
    REQUIRE(popupOrNull != nullptr);
    const auto rows = [popupOrNull]() {
        QStringList texts;
        for (int32 row = 0; row < popupOrNull->count(); ++row)
        {
            texts.append(popupOrNull->item(row)->text());
        }
        return texts;
    };
    const auto findRow = [&rows](const QString& label) {
        const QStringList texts = rows();
        for (int32 row = 0; row < texts.size(); ++row)
        {
            if (texts.at(row) == label || texts.at(row).startsWith(label + QStringLiteral("  —  ")) == true)
            {
                return row;
            }
        }
        return -1;
    };
    QSignalSpy status(&assistance, &CodeAssistance::StatusChanged);

    SECTION("The compatible operand comes first, the wrong-type one is kept and both are marked")
    {
        placeCaret();
        assistance.Request(false);
        REQUIRE(QTest::qWaitFor([popupOrNull]() { return popupOrNull->isVisible() == true; }));
        INFO(rows().join(QLatin1Char('\n')).toStdString());
        // The four server names, then the built-in snippets.
        REQUIRE(popupOrNull->count() >= 4);
        CHECK(popupOrNull->item(0)->text() ==
              QStringLiteral("material  —  ConstantBuffer<Material> · fits Material parameters · not declared in "
                             "Highlight"));
        CHECK(popupOrNull->item(0)->toolTip().contains(QStringLiteral("Add a material binding to Highlight")) == true);
        const int32 wrongType = findRow(QStringLiteral("materialSettings"));
        REQUIRE(wrongType > 0);
        CHECK(popupOrNull->item(wrongType)->text() ==
              QStringLiteral("materialSettings  —  ConstantBuffer<MaterialSettings> · parameter expects Material · not "
                             "declared in Highlight"));
        // Names the context does not declare keep the server's order, unmarked.
        CHECK(findRow(QStringLiteral("value")) == 1);
        CHECK(popupOrNull->item(1)->text() == QStringLiteral("value"));
        CHECK(status.isEmpty() == false);
        CHECK(status.last().at(0).toString() == QStringLiteral("Names that fit Material parameters come first."));
        QTest::keyClick(&editor, Qt::Key_Tab);
        CHECK(host.GetState().Text.contains("return Shade(material);") == true);
    }
    SECTION("The other context ranks its own operand and names the context that lacks it")
    {
        selected = QStringLiteral("Highlight");
        placeCaret();
        assistance.Request(false);
        REQUIRE(QTest::qWaitFor([popupOrNull]() { return popupOrNull->isVisible() == true; }));
        INFO(rows().join(QLatin1Char('\n')).toStdString());
        CHECK(
            popupOrNull->item(0)->text() ==
            QStringLiteral("surface  —  ConstantBuffer<Material> · fits Material parameters · not declared in Color"));
        CHECK(findRow(QStringLiteral("material")) == -1);
        QTest::keyClick(&editor, Qt::Key_Tab);
        CHECK(host.GetState().Text.contains("return Shade(surface);") == true);
    }
    SECTION("A read-only operand does not fit an inout parameter")
    {
        signature = QStringLiteral("Shade(inout Material parameters)");
        placeCaret();
        assistance.Request(false);
        REQUIRE(QTest::qWaitFor([popupOrNull]() { return popupOrNull->isVisible() == true; }));
        INFO(rows().join(QLatin1Char('\n')).toStdString());
        CHECK(popupOrNull->item(0)->text() == QStringLiteral("value"));
        const int32 material = findRow(QStringLiteral("material"));
        REQUIRE(material > 0);
        CHECK(popupOrNull->item(material)->text().contains(QStringLiteral("read-only")) == true);
    }
    SECTION("A ranked reply never crosses a context switch")
    {
        // Color's signature help is held, so its list waits; the switch cancels it and the held
        // reply arrives while Highlight is asked.
        shouldHoldSignature = true;
        placeCaret();
        assistance.Request(false);
        QTest::qWait(200);
        REQUIRE(popupOrNull->isVisible() == false);
        shouldHoldSignature = false;
        selected = QStringLiteral("Highlight");
        assistance.Request(false);
        REQUIRE(QTest::qWaitFor([popupOrNull]() { return popupOrNull->isVisible() == true; }));
        INFO(rows().join(QLatin1Char('\n')).toStdString());
        CHECK(popupOrNull->item(0)->text().startsWith(QStringLiteral("surface  —  ")) == true);
        CHECK(findRow(QStringLiteral("material")) == -1);
        QTest::keyClick(&editor, Qt::Key_Tab);
        CHECK(host.GetState().Text.contains("return Shade(surface);") == true);
    }
}

TEST_CASE("JSON references complete, underline, describe and open without a language server",
          "[editor][text][references]")
{
    MemoryCodeDocument host(R"({"asset": "be", "other": "beta.asset", "nested": {"asset": "missing.asset"}})");
    CodeEditor editor;
    CodeDocumentController document(editor);
    document.Bind(&host);
    editor.SetLanguage(CodeLanguage::Json);
    AssetReferences provider;
    CodeReferenceAssistance references(editor, document, provider);
    QStringList statuses;
    QObject::connect(&references,
                     &CodeReferenceAssistance::StatusChanged,
                     &editor,
                     [&statuses](const QString& message) { statuses.append(message); });
    editor.resize(800, 300);
    editor.show();
    editor.activateWindow();
    editor.setFocus();
    // Suggestions show only in the focused editor; nothing else here waits for an event.
    REQUIRE(QTest::qWaitFor([&editor]() { return editor.hasFocus() == true; }));
    const QString text = editor.toPlainText();
    // Only `asset` values are references; both name missing assets.
    REQUIRE(references.GetReferences().size() == 2);
    REQUIRE(editor.GetAnalysisDiagnosticCount() == 2);
    const CodeAnalysisDiagnostic missing = editor.GetAnalysisDiagnostic(1);
    CHECK(missing.Start == text.indexOf(QStringLiteral("\"missing.asset\"")));
    CHECK(missing.End == missing.Start + static_cast<int32>(QStringLiteral("\"missing.asset\"").size()));
    CHECK(missing.Message == QStringLiteral("No asset \"missing.asset\". Choose one with Ctrl+Space."));

    // Ctrl+Space inside "be" lists the values starting with it; Tab replaces the whole value.
    PlaceCaret(editor, static_cast<int32>(text.indexOf(QStringLiteral("\"be\"")) + 3));
    QTest::keyClick(&editor, Qt::Key_Space, ASSISTANCE_MODIFIER);
    QListWidget* popupOrNull = editor.findChild<QListWidget*>(QStringLiteral("codeCompletionList"));
    REQUIRE(popupOrNull != nullptr);
    REQUIRE(popupOrNull->isVisible() == true);
    REQUIRE(popupOrNull->count() == 1);
    CHECK(popupOrNull->item(0)->text() == QStringLiteral("beta.asset"));
    QTest::keyClick(&editor, Qt::Key_Tab);
    REQUIRE(host.GetState().Text ==
            QByteArray(R"({"asset": "beta.asset", "other": "beta.asset", "nested": {"asset": "missing.asset"}})"));
    REQUIRE(editor.GetAnalysisDiagnosticCount() == 1);

    // Hover describes a known reference; a missing one shows its marker's message.
    const QString completed = editor.toPlainText();
    const int32 beta = static_cast<int32>(completed.indexOf(QStringLiteral("beta.asset"))) + 2;
    references.RequestHover(beta);
    CHECK(editor.GetHoverText().contains(QStringLiteral("Asset beta.asset")) == true);
    const int32 absent = static_cast<int32>(completed.indexOf(QStringLiteral("missing.asset"))) + 2;
    references.RequestHover(absent);
    CHECK(editor.GetHoverText().contains(QStringLiteral("No asset")) == true);

    // Ctrl+click (Command+click on macOS) opens the item; a missing one reports its repair.
    QTextCursor link(editor.document());
    link.setPosition(beta);
    const QRect linkRectangle = editor.cursorRect(link);
    const QPoint point(linkRectangle.left() + 2, linkRectangle.center().y());
    // Hold the modifier over the value with a synthetic move, as the Slang Ctrl+click test does.
    // QTest::mouseMove moves the native pointer instead (QCursor::setPos), and with it this click
    // opened nothing on Windows only (batch 47779349260).
    QMouseEvent hover(QEvent::MouseMove,
                      QPointF(point),
                      QPointF(editor.viewport()->mapToGlobal(point)),
                      Qt::NoButton,
                      Qt::NoButton,
                      Qt::ControlModifier);
    QApplication::sendEvent(editor.viewport(), &hover);
    bool hasLink = false;
    for (const QTextEdit::ExtraSelection& selection : editor.extraSelections())
    {
        hasLink = hasLink == true || (selection.format.fontUnderline() == true &&
                                      selection.cursor.selectedText() == QStringLiteral("beta.asset"));
    }
    CHECK(hasLink == true);
    QTest::mouseClick(editor.viewport(), Qt::LeftButton, Qt::ControlModifier, point);
    INFO("Last reference status: " << statuses.value(statuses.size() - 1).toStdString());
    CHECK(provider.Opened == QStringList{QStringLiteral("beta.asset")});
    CHECK(references.Activate(absent) == false);
    CHECK(statuses.constLast().startsWith(QStringLiteral("No asset")) == true);
    CHECK(references.Activate(0) == false);
    CHECK(statuses.constLast().startsWith(QStringLiteral("There is no reference here")) == true);
    // The other key's value is not a reference: no list, a reason, and no edit.
    PlaceCaret(editor, static_cast<int32>(completed.indexOf(QStringLiteral("\"other\"")) + 12));
    QTest::keyClick(&editor, Qt::Key_Space, ASSISTANCE_MODIFIER);
    CHECK(popupOrNull->isVisible() == false);
    CHECK(statuses.constLast().startsWith(QStringLiteral("Complete Symbol here lists references")) == true);

    // One undo step restores the value the suggestion replaced.
    REQUIRE(host.Undo());
    document.Synchronize(true);
    CHECK(host.GetState().Text ==
          QByteArray(R"({"asset": "be", "other": "beta.asset", "nested": {"asset": "missing.asset"}})"));
}

TEST_CASE("A reference hover shows the provider's preview once it is ready", "[editor][text][references]")
{
    MemoryCodeDocument host(R"({"asset": "beta.asset", "nested": {"asset": "missing.asset"}})");
    CodeEditor editor;
    CodeDocumentController document(editor);
    document.Bind(&host);
    editor.SetLanguage(CodeLanguage::Json);
    AssetReferences provider;
    CodeReferenceAssistance references(editor, document, provider);
    editor.resize(800, 300);
    editor.show();
    const QString text = editor.toPlainText();
    const int32 beta = static_cast<int32>(text.indexOf(QStringLiteral("beta.asset"))) + 2;

    // The preview is still being made: the hover shows the text alone.
    references.RequestHover(beta);
    REQUIRE(editor.GetHoverText().contains(QStringLiteral("Asset beta.asset")) == true);
    CHECK(editor.GetHoverPreview().isNull() == true);

    // Once it is ready, the shown hover is drawn again with the image above its text.
    constexpr int32 PREVIEW_SIDE = 48;
    provider.Preview = QImage(PREVIEW_SIDE, PREVIEW_SIDE, QImage::Format_ARGB32);
    provider.Preview.fill(Qt::red);
    references.RefreshHover();
    CHECK(editor.GetHoverPreview().size() == QSize(PREVIEW_SIDE, PREVIEW_SIDE));
    const QString tooltip = QToolTip::text();
    REQUIRE(tooltip.contains(QStringLiteral("data:image/png;base64,")) == true);
    // Rich text decodes the data URL, so the image takes its room in the laid-out tooltip.
    QTextDocument layout;
    layout.setHtml(tooltip);
    CHECK(layout.size().height() >= PREVIEW_SIDE);

    // A missing reference shows its repair without a preview, and a hidden hover is not reshown.
    references.RequestHover(static_cast<int32>(text.indexOf(QStringLiteral("missing.asset"))) + 2);
    CHECK(editor.GetHoverPreview().isNull() == true);
    editor.HideHover();
    references.RefreshHover();
    CHECK(editor.GetHoverText().isEmpty() == true);
    CHECK(editor.GetHoverPreview().isNull() == true);
}

TEST_CASE("A reference suggestion closes an open value and is refused for changed text", "[editor][text][references]")
{
    MemoryCodeDocument host(R"({"asset": "al)");
    CodeEditor editor;
    CodeDocumentController document(editor);
    document.Bind(&host);
    editor.SetLanguage(CodeLanguage::Json);
    AssetReferences provider;
    CodeReferenceAssistance references(editor, document, provider);
    QStringList statuses;
    QObject::connect(&references,
                     &CodeReferenceAssistance::StatusChanged,
                     &editor,
                     [&statuses](const QString& message) { statuses.append(message); });
    editor.show();
    editor.activateWindow();
    editor.setFocus();
    REQUIRE(QTest::qWaitFor([&editor]() { return editor.hasFocus() == true; }));
    editor.moveCursor(QTextCursor::End);
    QListWidget* popupOrNull = editor.findChild<QListWidget*>(QStringLiteral("codeCompletionList"));
    REQUIRE(popupOrNull != nullptr);

    // The closing quote is still missing: accepting adds it.
    QTest::keyClick(&editor, Qt::Key_Space, ASSISTANCE_MODIFIER);
    REQUIRE(popupOrNull->isVisible() == true);
    QTest::keyClick(&editor, Qt::Key_Return);
    REQUIRE(host.GetState().Text == QByteArray(R"({"asset": "alpha.asset")"));
    REQUIRE(host.Undo());
    document.Synchronize(true);
    editor.moveCursor(QTextCursor::End);

    // The text changes after the list was shown: the late choice edits nothing.
    QTest::keyClick(&editor, Qt::Key_Space, ASSISTANCE_MODIFIER);
    REQUIRE(popupOrNull->isVisible() == true);
    editor.insertPlainText(QStringLiteral("p"));
    REQUIRE(host.GetState().Text == QByteArray(R"({"asset": "alp)"));
    Q_EMIT editor.ReferenceCompletionChosen(0);
    CHECK(host.GetState().Text == QByteArray(R"({"asset": "alp)"));
    CHECK(statuses.constLast().startsWith(QStringLiteral("The source changed")) == true);

    // A language with a server lists references inside a reference literal and keeps its own
    // completion everywhere else.
    QSignalSpy server(&editor, &CodeEditor::AssistanceRequested);
    QSignalSpy reference(&editor, &CodeEditor::ReferenceCompletionRequested);
    editor.SetLanguage(CodeLanguage::Slang);
    QTest::keyClick(&editor, Qt::Key_Space, ASSISTANCE_MODIFIER);
    CHECK(server.count() == 0);
    CHECK(reference.count() == 1);
    editor.moveCursor(QTextCursor::Start);
    QTest::keyClick(&editor, Qt::Key_Space, ASSISTANCE_MODIFIER);
    CHECK(server.count() == 1);
    CHECK(reference.count() == 1);
}

TEST_CASE("Slang protocol failures and crashes preserve text and allow a fresh retry", "[editor][text][assistance]")
{
    for (const QByteArray& marker : {QByteArray("malformed-server"), QByteArray("crash-server")})
    {
        MemoryCodeDocument host("// " + marker + "\nscene.Ve");
        CodeEditor editor;
        CodeDocumentController document(editor);
        document.Bind(&host);
        editor.SetLanguage(CodeLanguage::Slang);
        CodeAssistance assistance(editor, document);
        QTemporaryDir temporary;
        QObject::connect(&assistance, &CodeAssistance::ContextRequested, &editor, [&]() {
            assistance.SetContext(QString::fromUtf8(LUDUS_TEST_PYTHON),
                                  temporary.path(),
                                  QUrl::fromLocalFile(temporary.filePath(QStringLiteral("unit.slang"))).toString(),
                                  {},
                                  {},
                                  {QString::fromUtf8(LUDUS_SLANG_FIXTURE)});
        });
        editor.show();
        editor.setFocus();
        editor.moveCursor(QTextCursor::End);
        QSignalSpy status(&assistance, &CodeAssistance::StatusChanged);
        assistance.Request(false);
        REQUIRE(QTest::qWaitFor([&status]() {
            return status.isEmpty() == false && status.last().at(0).toString().contains(QStringLiteral("Slang"));
        }));
        REQUIRE(host.CanUndo() == false);
        const CodeTextCapture capture = document.Capture();
        const QByteArray repaired("// repaired\nscene.Ve");
        REQUIRE(document.ApplyServiceText(capture.Identity,
                                          repaired,
                                          {static_cast<usize>(repaired.size()), static_cast<usize>(repaired.size())}) ==
                CodeEditStatus::Ok);
        assistance.Request(false);
        QListWidget* popupOrNull = editor.findChild<QListWidget*>(QStringLiteral("codeCompletionList"));
        REQUIRE(popupOrNull != nullptr);
        REQUIRE(QTest::qWaitFor([popupOrNull]() { return popupOrNull->isVisible() == true; }));
        QTest::keyClick(&editor, Qt::Key_Return);
        REQUIRE(host.GetState().Text.endsWith("scene.Version"));
    }
}

TEST_CASE("Capability dispatch disables unadvertised assistance and follows server trigger characters",
          "[editor][text][assistance]")
{
    MemoryCodeDocument host("Ite");
    CodeEditor editor;
    CodeDocumentController document(editor);
    document.Bind(&host);
    editor.SetLanguage(CodeLanguage::Lusl);
    CodeAssistance assistance(editor, document);
    QTemporaryDir temporary;
    QObject::connect(&assistance, &CodeAssistance::ContextRequested, &editor, [&]() {
        assistance.SetContext(
            QString::fromUtf8(LUDUS_TEST_PYTHON),
            temporary.path(),
            QUrl::fromLocalFile(temporary.filePath(QStringLiteral("unit.lusl"))).toString(),
            {},
            {},
            {QString::fromUtf8(LUDUS_LANGUAGE_SERVER_FIXTURE),
             QStringLiteral("--capabilities"),
             QStringLiteral(R"({"completionProvider": {"triggerCharacters": [":"]}, "referencesProvider": true})")},
            {},
            GetLuslServerProfile());
    });
    editor.show();
    editor.setFocus();
    editor.moveCursor(QTextCursor::End);
    assistance.Request(false);
    QListWidget* popupOrNull = editor.findChild<QListWidget*>(QStringLiteral("codeCompletionList"));
    REQUIRE(popupOrNull != nullptr);
    // A server without signature help still serves completion (LUSL before M4 failed here).
    REQUIRE(QTest::qWaitFor([popupOrNull]() { return popupOrNull->isVisible() == true; }));
    // "Ite" matches the server's item only: no built-in snippet prefix fits it.
    REQUIRE(popupOrNull->count() == 1);
    CHECK(popupOrNull->item(0)->text().startsWith(QStringLiteral("Item")) == true);
    QTest::keyClick(&editor, Qt::Key_Escape);
    QAction* signatureOrNull = nullptr;
    for (QAction* action : editor.actions())
    {
        signatureOrNull = action->objectName() == QStringLiteral("codeEditorSignature") ? action : signatureOrNull;
    }
    REQUIRE(signatureOrNull != nullptr);
    CHECK(signatureOrNull->isEnabled() == false);
    CHECK(signatureOrNull->toolTip() == QStringLiteral("The selected luslc does not support signatureHelp."));
    for (QAction* action : editor.GetNavigation().GetActions())
    {
        if (action->text() == QStringLiteral("Go to Definition"))
        {
            CHECK(action->isEnabled() == false);
            CHECK(action->toolTip().contains(QStringLiteral("does not support definition")) == true);
        }
        if (action->text() == QStringLiteral("Find References"))
        {
            CHECK(action->isEnabled() == true);
        }
    }
    // The server's trigger character requests completion while typing.
    QTest::keyClick(&editor, Qt::Key_End);
    QTest::keyClicks(&editor, QStringLiteral(":"));
    REQUIRE(QTest::qWaitFor([popupOrNull]() { return popupOrNull->isVisible() == true; }));
    CHECK(host.CanUndo() == true);
    // A new context returns to the defaults until its server reports capabilities.
    assistance.ClearContext();
    CHECK(signatureOrNull->isEnabled() == true);
}

namespace
{
/// A Slang assistance session against language_server_fixture.py with `options`.
/// Its context prefix contains the diagnosed word, so generated surroundings
/// must never produce markers in the authored text.
struct FakeAssistanceSession final
{
    FakeAssistanceSession(const QByteArray& text, const QStringList& options)
        : Host(text), Document(Editor), Assistance(Editor, Document)
    {
        Document.Bind(&Host);
        Editor.SetLanguage(CodeLanguage::Slang);
        QStringList arguments{QString::fromUtf8(LUDUS_LANGUAGE_SERVER_FIXTURE)};
        arguments.append(options);
        QObject::connect(&Assistance, &CodeAssistance::ContextRequested, &Editor, [this, arguments]() {
            Assistance.SetContext(QString::fromUtf8(LUDUS_TEST_PYTHON),
                                  Temporary.path(),
                                  QUrl::fromLocalFile(Temporary.filePath(QStringLiteral("unit.slang"))).toString(),
                                  QStringLiteral("// generated missing\n"),
                                  {},
                                  arguments);
        });
        Editor.resize(800, 400);
        Editor.show();
        Editor.setFocus();
    }

    /// Prepare the context through an ordinary completion intent.
    void Prepare()
    {
        Editor.moveCursor(QTextCursor::End);
        Assistance.Request(false);
    }

    MemoryCodeDocument Host;
    CodeEditor Editor;
    CodeDocumentController Document;
    CodeAssistance Assistance;
    QTemporaryDir Temporary;
};

const QStringList DIAGNOSING_SERVER{QStringLiteral("--capabilities"),
                                    QStringLiteral(R"({"completionProvider": {}, "hoverProvider": true})"),
                                    QStringLiteral("--diagnose"),
                                    QStringLiteral("missing")};
} // namespace

TEST_CASE("Analysis diagnostics follow the draft and stay apart from build results", "[editor][text][assistance]")
{
    FakeAssistanceSession session("float a = missing;\nfloat b = 2;\n", DIAGNOSING_SERVER);
    session.Prepare();
    CodeEditor& editor = session.Editor;
    REQUIRE(QTest::qWaitFor([&editor]() { return editor.GetAnalysisDiagnosticCount() == 1; }));
    CHECK(editor.GetAnalysisDiagnosticRange(0).selectedText() == QStringLiteral("missing"));
    const int32 marked = editor.GetAnalysisDiagnosticRange(0).selectionStart() + 2;
    CHECK(editor.DescribeDiagnosticsAt(marked) == QStringLiteral("Analysis (slangd) error: unknown name missing"));
    // Build results stay their own layer and the build report keeps its label.
    editor.SetDiagnostics({{ .Line = 2, .Column = 7, .Length = 1, .Message = QStringLiteral("build says b") }}, true);
    CHECK(editor.GetDiagnosticCount() == 1);
    CHECK(editor.GetAnalysisDiagnosticCount() == 1);
    CHECK(editor.DescribeLineDiagnostics(1) == QStringLiteral("Error: build says b"));
    // Typing re-synchronizes after a pause and the next report replaces the markers.
    editor.moveCursor(QTextCursor::End);
    QTest::keyClicks(&editor, QStringLiteral("missing"));
    CHECK(editor.GetAnalysisDiagnosticCount() == 0);
    REQUIRE(QTest::qWaitFor([&editor]() { return editor.GetAnalysisDiagnosticCount() == 2; }));
    CHECK(editor.GetDiagnosticCount() == 1);
    // A new context clears analysis; the build report is not the client's to clear.
    session.Assistance.ClearContext();
    CHECK(editor.GetAnalysisDiagnosticCount() == 0);
    CHECK(editor.GetDiagnosticCount() == 1);
}

TEST_CASE("A shader repair drops old analysis while the server is quiet", "[editor][text][assistance]")
{
    QTemporaryDir records;
    const QString record = records.filePath(QStringLiteral("record.jsonl"));
    FakeAssistanceSession session("float a = unknownSampler;\n",
                                  {QStringLiteral("--diagnose"),
                                   QStringLiteral("unknownSampler"),
                                   QStringLiteral("--omit-empty-diagnostics"),
                                   QStringLiteral("--record"),
                                   record});
    session.Prepare();
    CodeEditor& editor = session.Editor;
    REQUIRE(QTest::qWaitFor([&editor]() { return editor.GetAnalysisDiagnosticCount() == 1; }));
    editor.SetDiagnostics({{ .Line = 1, .Column = 1, .Length = 1, .Message = QStringLiteral("build report") }}, true);

    QTextCursor cursor = editor.GetAnalysisDiagnosticRange(0);
    cursor.insertText(QStringLiteral("1"));
    CHECK(editor.GetAnalysisDiagnosticCount() == 0);
    // Undo before the debounce returns the virtual unit to the last sent bytes.
    REQUIRE(session.Host.Undo() == true);
    session.Document.Synchronize(true);
    REQUIRE(QTest::qWaitFor([&editor]() { return editor.GetAnalysisDiagnosticCount() == 1; }));

    cursor = editor.GetAnalysisDiagnosticRange(0);
    cursor.insertText(QStringLiteral("1"));
    CHECK(editor.GetAnalysisDiagnosticCount() == 0);
    CHECK(editor.GetDiagnosticCount() == 1);
    REQUIRE(QTest::qWaitFor([&record]() {
        QFile file(record);
        return file.open(QIODevice::ReadOnly) == true && file.readAll().contains("float a = 1;") == true;
    }));

    // A newer report can still add a diagnostic, including after a host-side undo.
    REQUIRE(session.Host.Undo() == true);
    session.Document.Synchronize(true);
    REQUIRE(QTest::qWaitFor([&editor]() { return editor.GetAnalysisDiagnosticCount() == 1; }));
    REQUIRE(session.Host.Redo() == true);
    session.Document.Synchronize(true);
    CHECK(editor.GetAnalysisDiagnosticCount() == 0);
    CHECK(editor.GetDiagnosticCount() == 1);
}

TEST_CASE("Native Slang republishes a surviving warning after a shader edit",
          "[editor][text][assistance][slang-native]")
{
    const QString server = qEnvironmentVariable("LUDUS_TEST_SLANGD");
    if (server.isEmpty() == true)
    {
        SKIP("Set LUDUS_TEST_SLANGD to exercise the installed Slang server.");
    }
    const QString source = QStringLiteral("#if MODE == 0\nfloat Probe() { return 0; }\n#endif\n");
    const QString prefix = QStringLiteral("// generated shader context\n");
    MemoryCodeDocument host(source.toUtf8());
    CodeEditor editor;
    CodeDocumentController document(editor);
    document.Bind(&host);
    editor.SetLanguage(CodeLanguage::Slang);
    QTemporaryDir temporary;
    QFile unit(temporary.filePath(QStringLiteral("unit.slang")));
    REQUIRE(unit.open(QIODevice::WriteOnly) == true);
    REQUIRE(unit.write((prefix + source).toUtf8()) > 0);
    unit.close();
    QFile capturedSource(temporary.filePath(QStringLiteral("source.slang")));
    REQUIRE(capturedSource.open(QIODevice::WriteOnly) == true);
    REQUIRE(capturedSource.write(source.toUtf8()) > 0);
    capturedSource.close();
    CodeAssistance assistance(editor, document);
    QObject::connect(&assistance, &CodeAssistance::ContextRequested, &editor, [&]() {
        assistance.SetContext(server,
                              temporary.path(),
                              QUrl::fromLocalFile(unit.fileName()).toString(),
                              prefix,
                              {},
                              {},
                              {},
                              GetSlangServerProfile(),
                              QUrl::fromLocalFile(QFileInfo(capturedSource).canonicalFilePath()).toString());
    });
    const auto hasMacroWarning = [&editor]() {
        return editor.GetAnalysisDiagnosticCount() == 1 &&
               editor.GetAnalysisDiagnostic(0).Message.contains(QStringLiteral("undefined identifier 'MODE'"));
    };
    assistance.Request(false);
    REQUIRE(QTest::qWaitFor(hasMacroWarning));
    for (const QString& edit : {QStringLiteral("// first edit\n"), QStringLiteral("// second edit\n")})
    {
        CAPTURE(edit.toStdString());
        editor.moveCursor(QTextCursor::End);
        editor.insertPlainText(edit);
        CHECK(editor.GetAnalysisDiagnosticCount() == 0);
        REQUIRE(QTest::qWaitFor(hasMacroWarning));
    }
    editor.moveCursor(QTextCursor::Start);
    editor.insertPlainText(QStringLiteral("#define MODE 1\n#if NEXT_CHECK\n#endif\n"));
    CHECK(editor.GetAnalysisDiagnosticCount() == 0);
    REQUIRE(QTest::qWaitFor([&editor]() {
        return editor.GetAnalysisDiagnosticCount() == 1 &&
               editor.GetAnalysisDiagnostic(0).Message.contains(QStringLiteral("undefined identifier 'NEXT_CHECK'"));
    }));
}

TEST_CASE("Analysis reports for an older version are discarded", "[editor][text][assistance]")
{
    QStringList options = DIAGNOSING_SERVER;
    options.append(QStringLiteral("--stale-diagnostics"));
    FakeAssistanceSession session("float a = missing;\n", options);
    QSignalSpy status(&session.Assistance, &CodeAssistance::StatusChanged);
    session.Prepare();
    REQUIRE(QTest::qWaitFor([&status]() { return status.isEmpty() == false; }));
    QTest::qWait(500);
    CHECK(session.Editor.GetAnalysisDiagnosticCount() == 0);
}

TEST_CASE("Hover shows the server's text with diagnostics and never prepares a context", "[editor][text][assistance]")
{
    QStringList options = DIAGNOSING_SERVER;
    options.append({QStringLiteral("--hold"), QStringLiteral("textDocument/hover")});
    FakeAssistanceSession session("float a = missing;\n", options);
    CodeEditor& editor = session.Editor;
    QSignalSpy contexts(&session.Assistance, &CodeAssistance::ContextRequested);
    QAction* hoverOrNull = nullptr;
    for (QAction* action : editor.actions())
    {
        hoverOrNull = action->objectName() == QStringLiteral("codeEditorHover") ? action : hoverOrNull;
    }
    REQUIRE(hoverOrNull != nullptr);
    // No context yet: hover describes local diagnostics only and starts nothing.
    hoverOrNull->trigger();
    QTest::qWait(100);
    CHECK(contexts.isEmpty() == true);
    CHECK(editor.GetHoverText().isEmpty() == true);
    session.Prepare();
    REQUIRE(QTest::qWaitFor([&editor]() { return editor.GetAnalysisDiagnosticCount() == 1; }));
    QTest::keyClick(&editor, Qt::Key_Escape);
    QTextCursor cursor = editor.textCursor();
    cursor.setPosition(editor.GetAnalysisDiagnosticRange(0).selectionStart() + 1);
    editor.setTextCursor(cursor);
    // The first hover reply is held; an edit makes it stale before it arrives.
    hoverOrNull->trigger();
    QTest::qWait(100);
    editor.moveCursor(QTextCursor::End);
    QTest::keyClicks(&editor, QStringLiteral("x"));
    session.Assistance.Request(false); // any request releases the held reply
    QTest::qWait(300);
    CHECK(editor.GetHoverText().isEmpty() == true);
    QTest::keyClick(&editor, Qt::Key_Escape);
    editor.setTextCursor(cursor);
    hoverOrNull->trigger();
    REQUIRE(QTest::qWaitFor([&editor]() { return editor.GetHoverText().isEmpty() == false; }));
    CHECK(editor.GetHoverText().startsWith(QStringLiteral("hover ")) == true);
    CHECK(editor.GetHoverText().contains(QStringLiteral("Analysis (slangd) error: unknown name missing")) == true);
    // Resting the pointer requests a hover where it rests.
    QSignalSpy requests(&editor, &CodeEditor::HoverRequested);
    QTest::mouseMove(editor.viewport(), editor.cursorRect(cursor).center());
    REQUIRE(QTest::qWaitFor([&requests]() { return requests.isEmpty() == false; }));
}

TEST_CASE("Go to Declaration, Type Definition and Symbol in Workspace follow the server's capabilities",
          "[editor][text][assistance][code-navigation]")
{
    FakeAssistanceSession session(
        "struct Target {};\nTarget value;\n",
        {QStringLiteral("--capabilities"),
         QStringLiteral(R"({"completionProvider": {}, "declarationProvider": true, "typeDefinitionProvider": true,
                            "workspaceSymbolProvider": true})"),
         QStringLiteral("--target"),
         QStringLiteral("Target")});
    CodeEditor& editor = session.Editor;
    const auto findAction = [&editor](const QString& text) {
        QAction* foundOrNull = nullptr;
        for (QAction* action : editor.GetNavigation().GetActions())
        {
            foundOrNull = action->text() == text ? action : foundOrNull;
        }
        REQUIRE(foundOrNull != nullptr);
        return foundOrNull;
    };
    QAction* implementation = findAction(QStringLiteral("Go to Implementation"));
    session.Prepare();
    // Capability dispatch: the server advertises no implementation provider.
    REQUIRE(QTest::qWaitFor([implementation]() { return implementation->isEnabled() == false; }));
    CHECK(implementation->toolTip().contains(QStringLiteral("does not support implementation")) == true);
    CHECK(implementation->shortcut() == QKeySequence(Qt::CTRL | Qt::Key_F12));
    QTest::keyClick(&editor, Qt::Key_Escape);
    const auto placeCaret = [&editor]() {
        QTextCursor cursor(editor.document());
        cursor.setPosition(static_cast<int32>(editor.toPlainText().lastIndexOf(QStringLiteral("Target"))) + 2);
        editor.setTextCursor(cursor);
    };
    for (const CodeNavigationKind kind : {CodeNavigationKind::Declaration, CodeNavigationKind::TypeDefinition})
    {
        placeCaret();
        session.Assistance.RequestNavigation(kind);
        // A single location jumps straight to it, as Go to Definition does.
        REQUIRE(QTest::qWaitFor([&editor]() { return editor.textCursor().blockNumber() == 0; }));
        CHECK(editor.textCursor().selectedText() == QStringLiteral("Target"));
    }
    placeCaret();
    session.Assistance.RequestNavigation(CodeNavigationKind::WorkspaceSymbols);
    REQUIRE(QTest::qWaitFor([&editor]() { return editor.GetNavigation().IsChoosing() == true; }));
    QListWidget* resultsOrNull = editor.findChild<QListWidget*>(QStringLiteral("codeNavigationResults"));
    REQUIRE(resultsOrNull != nullptr);
    REQUIRE(resultsOrNull->count() == 1);
    CHECK(resultsOrNull->item(0)->text().startsWith(QStringLiteral("Target")) == true);
    CHECK(session.Host.CanUndo() == false);
}

TEST_CASE("Semantic tokens and folding ranges follow the draft and drop stale replies", "[editor][text][assistance]")
{
    // The context prefix "// generated missing\n" holds a token and the start of a
    // range on its line 0: generated text must not produce either.
    FakeAssistanceSession session("float a = missing;\nfloat b = missing;\nfloat c;\n",
                                  {QStringLiteral("--capabilities"),
                                   QStringLiteral(R"({"completionProvider": {}, "foldingRangeProvider": true,
                            "semanticTokensProvider": {"legend": {"tokenTypes": ["function"], "tokenModifiers": []},
                                                       "full": true}})"),
                                   QStringLiteral("--tokens"),
                                   QStringLiteral("missing"),
                                   QStringLiteral("--folding-ranges"),
                                   QStringLiteral(R"([{"startLine": 1, "endLine": 3, "kind": "imports"},
                           {"startLine": 0, "endLine": 2, "kind": "imports"}])")});
    CodeEditor& editor = session.Editor;
    const auto areTokensOnWord = [&editor]() {
        const QString text = editor.toPlainText();
        for (const CodeSyntaxToken& token : editor.GetSemanticTokens())
        {
            if (QStringView(text).sliced(token.GetStart(), token.GetEnd() - token.GetStart()) !=
                    QStringLiteral("missing") ||
                token.GetRole() != CodeSyntaxRole::Function)
            {
                return false;
            }
        }
        return true;
    };
    session.Prepare();
    REQUIRE(QTest::qWaitFor([&editor]() { return editor.GetSemanticTokens().size() == 2; }));
    CHECK(areTokensOnWord() == true);
    REQUIRE(QTest::qWaitFor([&editor]() { return editor.GetStructure().GetServerFolds().size() == 1; }));
    const CodeSyntaxFold fold = editor.GetStructure().GetServerFolds().constFirst();
    CHECK(fold.FirstLine == 0);
    CHECK(fold.LastLine == 2);
    CHECK(fold.Kind == CodeFoldKind::Imports);
    QTest::keyClick(&editor, Qt::Key_Escape);

    // Typing moves the shown tokens at once, and the next synchronization asks again.
    QTextCursor cursor(editor.document());
    editor.setTextCursor(cursor);
    QTest::keyClicks(&editor, QStringLiteral("x"));
    CHECK(editor.GetSemanticTokens().size() == 2);
    CHECK(areTokensOnWord() == true);
    editor.moveCursor(QTextCursor::End);
    QTest::keyClicks(&editor, QStringLiteral("missing"));
    REQUIRE(QTest::qWaitFor([&editor]() { return editor.GetSemanticTokens().size() == 3; }));
    CHECK(areTokensOnWord() == true);

    // A new context removes both layers.
    session.Assistance.ClearContext();
    CHECK(editor.GetSemanticTokens().isEmpty() == true);
    CHECK(editor.GetStructure().GetServerFolds().isEmpty() == true);
}

namespace
{
const QString RENAMING_CAPABILITIES =
    QStringLiteral(R"({"completionProvider": {}, "renameProvider": {"prepareProvider": true}})");

QAction* FindRenameAction(CodeEditor& inoutEditor)
{
    QAction* renameOrNull = nullptr;
    for (QAction* action : inoutEditor.actions())
    {
        renameOrNull = action->objectName() == QStringLiteral("codeEditorRename") ? action : renameOrNull;
    }
    REQUIRE(renameOrNull != nullptr);
    return renameOrNull;
}

/// Put the caret inside the last `word` and run Rename Symbol until the box opens.
QLineEdit& OpenRenameBox(CodeEditor& inoutEditor, const QString& word)
{
    QTextCursor cursor(inoutEditor.document());
    cursor.setPosition(static_cast<int32>(inoutEditor.toPlainText().lastIndexOf(word)) + 1);
    inoutEditor.setTextCursor(cursor);
    FindRenameAction(inoutEditor)->trigger();
    QLineEdit* boxOrNull = inoutEditor.findChild<QLineEdit*>(QStringLiteral("codeEditorRenameBox"));
    REQUIRE(boxOrNull != nullptr);
    REQUIRE(QTest::qWaitFor([boxOrNull]() { return boxOrNull->isVisible() == true; }));
    return *boxOrNull;
}
} // namespace

TEST_CASE("Rename Symbol renames every use as one undoable edit", "[editor][text][assistance]")
{
    FakeAssistanceSession session(
        "float value = 1;\nfloat b = value;\n",
        {QStringLiteral("--capabilities"), RENAMING_CAPABILITIES, QStringLiteral("--rename"), QStringLiteral("value")});
    CodeEditor& editor = session.Editor;
    QSignalSpy status(&session.Assistance, &CodeAssistance::StatusChanged);
    QLineEdit& box = OpenRenameBox(editor, QStringLiteral("value"));
    CHECK(box.text() == QStringLiteral("value"));
    CHECK(box.selectedText() == QStringLiteral("value"));
    QTest::keyClicks(&box, QStringLiteral("amount"));
    QTest::keyClick(&box, Qt::Key_Return);
    REQUIRE(QTest::qWaitFor(
        [&session]() { return session.Host.GetState().Text == "float amount = 1;\nfloat b = amount;\n"; }));
    CHECK(box.isVisible() == false);
    CHECK(editor.textCursor().position() ==
          static_cast<int32>(editor.toPlainText().lastIndexOf(QStringLiteral("amount"))));
    CHECK(status.last().first().toString().startsWith(QStringLiteral("Renamed 'value' to 'amount'")) == true);
    // One edit: a single Undo restores both uses.
    REQUIRE(session.Host.Undo() == true);
    session.Document.Synchronize(true);
    CHECK(session.Host.GetState().Text == "float value = 1;\nfloat b = value;\n");
    CHECK(session.Host.CanUndo() == false);

    // Escape leaves the text alone and sends nothing.
    QLineEdit& again = OpenRenameBox(editor, QStringLiteral("value"));
    QTest::keyClicks(&again, QStringLiteral("other"));
    QTest::keyClick(&again, Qt::Key_Escape);
    QTest::qWait(200);
    CHECK(session.Host.GetState().Text == "float value = 1;\nfloat b = value;\n");
}

TEST_CASE("Shift+Enter previews a rename before applying it", "[editor][text][assistance]")
{
    FakeAssistanceSession session(
        "float value = 1;\nfloat b = value;\n",
        {QStringLiteral("--capabilities"), RENAMING_CAPABILITIES, QStringLiteral("--rename"), QStringLiteral("value")});
    CodeEditor& editor = session.Editor;
    for (const bool shouldApply : {false, true})
    {
        QLineEdit& box = OpenRenameBox(editor, QStringLiteral("value"));
        QTest::keyClicks(&box, QStringLiteral("amount"));
        QTest::keyClick(&box, Qt::Key_Return, Qt::ShiftModifier);
        CodeWorkspaceEditPreview* previewOrNull = nullptr;
        REQUIRE(QTest::qWaitFor([&]() {
            previewOrNull = editor.findChild<CodeWorkspaceEditPreview*>();
            return previewOrNull != nullptr && previewOrNull->isVisible() == true;
        }));
        CHECK(previewOrNull->GetEditCount() == 2);
        CHECK(session.Host.GetState().Text == "float value = 1;\nfloat b = value;\n");
        QTreeWidget* filesOrNull = previewOrNull->findChild<QTreeWidget*>(QStringLiteral("codeWorkspaceEditFiles"));
        REQUIRE(filesOrNull != nullptr);
        REQUIRE(filesOrNull->topLevelItemCount() == 1);
        CHECK(filesOrNull->topLevelItem(0)->child(1)->text(0) ==
              QStringLiteral("line 2, column 11: 'value' → 'amount'"));
        if (shouldApply == false)
        {
            previewOrNull->reject();
            QTest::qWait(100);
            CHECK(session.Host.GetState().Text == "float value = 1;\nfloat b = value;\n");
            continue;
        }
        QPushButton* applyOrNull = previewOrNull->findChild<QPushButton*>(QStringLiteral("codeWorkspaceEditApply"));
        REQUIRE(applyOrNull != nullptr);
        applyOrNull->click();
        CHECK(session.Host.GetState().Text == "float amount = 1;\nfloat b = amount;\n");
    }
}

TEST_CASE("A rename that reaches generated text or an older version changes nothing", "[editor][text][assistance]")
{
    // The context prefix "// generated missing" holds the name too.
    for (const bool isStale : {false, true})
    {
        QStringList options{QStringLiteral("--capabilities"),
                            RENAMING_CAPABILITIES,
                            QStringLiteral("--rename"),
                            isStale == true ? QStringLiteral("value") : QStringLiteral("missing")};
        if (isStale == true)
        {
            options.append(QStringLiteral("--stale-rename"));
        }
        FakeAssistanceSession session("float value = missing;\n", options);
        CodeEditor& editor = session.Editor;
        QSignalSpy status(&session.Assistance, &CodeAssistance::StatusChanged);
        QLineEdit& box = OpenRenameBox(editor, isStale == true ? QStringLiteral("value") : QStringLiteral("missing"));
        QTest::keyClicks(&box, QStringLiteral("renamed"));
        QTest::keyClick(&box, Qt::Key_Return);
        const QString phrase = isStale == true ? QStringLiteral("earlier version") : QStringLiteral("generated");
        REQUIRE(QTest::qWaitFor([&status, &phrase]() {
            return status.isEmpty() == false && status.last().first().toString().contains(phrase) == true;
        }));
        CHECK(session.Host.GetState().Text == "float value = missing;\n");
        CHECK(session.Host.CanUndo() == false);
    }
}

TEST_CASE("Rename Symbol is disabled with its reason when the server cannot rename", "[editor][text][assistance]")
{
    FakeAssistanceSession session("float value = 1;\n",
                                  {QStringLiteral("--capabilities"), QStringLiteral(R"({"completionProvider": {}})")});
    CodeEditor& editor = session.Editor;
    QAction* rename = FindRenameAction(editor);
    CHECK(rename->shortcut() == QKeySequence(Qt::Key_F2));
    CHECK(rename->isEnabled() == true);
    session.Prepare();
    REQUIRE(QTest::qWaitFor([rename]() { return rename->isEnabled() == false; }));
    CHECK(rename->toolTip() == QStringLiteral("The selected slangd does not support rename."));
}

TEST_CASE("Shortcuts of unsupported commands report their reason where they were pressed",
          "[editor][text][assistance][code-navigation]")
{
    // A disabled action's shortcut never reaches its handler, so Cmd+T (Ctrl+T)
    // against the pinned slangd used to do nothing at all (issue 1263).
    FakeAssistanceSession session("float value = 1;\n",
                                  {QStringLiteral("--capabilities"),
                                   QStringLiteral(R"({"completionProvider": {}, "definitionProvider": true})")});
    CodeEditor& editor = session.Editor;
    QAction* rename = FindRenameAction(editor);
    QAction* workspaceOrNull = nullptr;
    for (QAction* action : editor.GetNavigation().GetActions())
    {
        workspaceOrNull = action->text() == QStringLiteral("Go to Symbol in Workspace") ? action : workspaceOrNull;
    }
    REQUIRE(workspaceOrNull != nullptr);
    CHECK(workspaceOrNull->shortcut() == QKeySequence(Qt::CTRL | Qt::Key_T));
    session.Prepare();
    REQUIRE(QTest::qWaitFor(
        [rename, workspaceOrNull]() { return rename->isEnabled() == false && workspaceOrNull->isEnabled() == false; }));
    QTest::keyClick(&editor, Qt::Key_Escape);
    QSignalSpy status(&session.Assistance, &CodeAssistance::StatusChanged);
    const auto hasStatus = [&status](const QString& message) {
        for (const QList<QVariant>& arguments : status)
        {
            if (arguments.first().toString() == message)
            {
                return true;
            }
        }
        return false;
    };
    QTest::keyClick(&editor, Qt::Key_T, Qt::ControlModifier);
    CHECK(hasStatus(QStringLiteral("Go to Symbol in Workspace is unavailable. The selected slangd does not support "
                                   "workspace/symbol. Use Find for text matches.")) == true);
    QTest::keyClick(&editor, Qt::Key_F2);
    CHECK(hasStatus(QStringLiteral("Rename Symbol is unavailable. The selected slangd does not support rename.")) ==
          true);
    // The shortcuts change nothing: no text, no undo step and no rename box.
    CHECK(session.Host.GetState().Text == "float value = 1;\n");
    CHECK(session.Host.CanUndo() == false);
    QLineEdit* renameBoxOrNull = editor.findChild<QLineEdit*>(QStringLiteral("codeEditorRenameBox"));
    REQUIRE(renameBoxOrNull != nullptr);
    CHECK(renameBoxOrNull->isVisible() == false);
}

namespace
{
// The prefix "// generated missing" is the unit's line 0, so the source starts on line 1.
const QString CODE_ACTIONS = QStringLiteral(R"([
    {"title": "Run command", "command": {"title": "Run", "command": "slang.run"}},
    {"title": "Declare missing", "kind": "quickfix", "isPreferred": true,
     "edit": {"changes": {"$URI": [{"range": {"start": {"line": 1, "character": 0}, "end": {"line": 1, "character": 0}},
                                    "newText": "float missing;\n"}]}}},
    {"title": "Not here", "disabled": {"reason": "Select a whole statement."}},
    {"title": "Resolve me", "data": 3},
    {"title": "Touch generated",
     "edit": {"changes": {"$URI": [{"range": {"start": {"line": 0, "character": 0}, "end": {"line": 0, "character": 2}},
                                    "newText": "##"}]}}}
])");

QStringList MakeCodeActionServer(const QString& record)
{
    QStringList options = DIAGNOSING_SERVER;
    options[1] = QStringLiteral(R"({"completionProvider": {}, "codeActionProvider": {"resolveProvider": true}})");
    options.append({QStringLiteral("--actions"),
                    CODE_ACTIONS,
                    QStringLiteral("--resolve-action-edit"),
                    QStringLiteral(R"({"changes": {"$URI": [{"range": {"start": {"line": 1, "character": 0},
                        "end": {"line": 1, "character": 0}}, "newText": "// resolved\n"}]}})"),
                    QStringLiteral("--record"),
                    record});
    return options;
}

/// Run Show Code Actions and return the list once it is open.
QMenu& OpenCodeActionMenu(CodeEditor& inoutEditor)
{
    QAction* actionsOrNull = nullptr;
    for (QAction* action : inoutEditor.actions())
    {
        actionsOrNull = action->objectName() == QStringLiteral("codeEditorCodeActions") ? action : actionsOrNull;
    }
    REQUIRE(actionsOrNull != nullptr);
    ludus::editor::tests::SettleFocus(inoutEditor);
    actionsOrNull->trigger();
    QMenu* menuOrNull = nullptr;
    REQUIRE(QTest::qWaitFor([&]() {
        for (QMenu* menu : inoutEditor.findChildren<QMenu*>(QStringLiteral("codeEditorCodeActionMenu")))
        {
            menuOrNull = menu->isVisible() == true ? menu : menuOrNull;
        }
        return menuOrNull != nullptr;
    }));
    return *menuOrNull;
}

void ChooseCodeAction(QMenu& inoutMenu, const QString& title)
{
    for (QAction* action : inoutMenu.actions())
    {
        if (action->text() == title)
        {
            action->trigger();
            inoutMenu.close();
            return;
        }
    }
    FAIL("Missing code action");
}
} // namespace

TEST_CASE("Code actions show a light bulb and apply the chosen fix as one edit", "[editor][text][assistance]")
{
    QTemporaryDir records;
    const QString record = records.filePath(QStringLiteral("record.jsonl"));
    FakeAssistanceSession session("float a = missing;\n", MakeCodeActionServer(record));
    CodeEditor& editor = session.Editor;
    QSignalSpy status(&session.Assistance, &CodeAssistance::StatusChanged);
    session.Prepare();
    REQUIRE(QTest::qWaitFor([&editor]() { return editor.GetAnalysisDiagnosticCount() == 1; }));
    QTest::keyClick(&editor, Qt::Key_Escape);
    QTextCursor cursor(editor.document());
    cursor.setPosition(static_cast<int32>(editor.toPlainText().indexOf(QStringLiteral("missing"))) + 2);
    editor.setTextCursor(cursor);
    // Resting the caret asks for actions; the light bulb shows when there are some.
    REQUIRE(QTest::qWaitFor([&editor]() { return editor.HasCodeActions() == true; }));

    QMenu& menu = OpenCodeActionMenu(editor);
    const QList<QAction*> entries = menu.actions();
    REQUIRE(entries.size() == 5);
    CHECK(entries.at(0)->text() == QStringLiteral("Declare missing"));
    CHECK(entries.at(0)->font().bold() == true);
    CHECK(entries.at(1)->isEnabled() == false);
    CHECK(entries.at(1)->toolTip().contains(QStringLiteral("server command")) == true);
    CHECK(entries.at(2)->isEnabled() == false);
    CHECK(entries.at(2)->toolTip() == QStringLiteral("Select a whole statement."));
    CHECK(entries.at(3)->isEnabled() == true);
    ChooseCodeAction(menu, QStringLiteral("Declare missing"));
    REQUIRE(session.Host.GetState().Text == "float missing;\nfloat a = missing;\n");
    CHECK(status.last().first().toString().startsWith(QStringLiteral("Applied 'Declare missing'")) == true);
    CHECK(editor.HasCodeActions() == false);
    REQUIRE(session.Host.Undo() == true);
    CHECK(session.Host.CanUndo() == false);

    // The request carried the analysis diagnostic at the caret.
    QFile file(record);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    bool hasDiagnostic = false;
    for (const QByteArray& line : file.readAll().split('\n'))
    {
        const QJsonObject message = QJsonDocument::fromJson(line).object();
        if (message.value(QStringLiteral("method")).toString() == QStringLiteral("textDocument/codeAction"))
        {
            const QJsonObject context =
                message.value(QStringLiteral("params")).toObject().value(QStringLiteral("context")).toObject();
            hasDiagnostic = hasDiagnostic == true || context.value(QStringLiteral("diagnostics")).toArray().size() == 1;
        }
    }
    CHECK(hasDiagnostic == true);
}

TEST_CASE("A resolved code action applies its edit; one touching generated text changes nothing",
          "[editor][text][assistance]")
{
    QTemporaryDir records;
    FakeAssistanceSession session("float a = missing;\n",
                                  MakeCodeActionServer(records.filePath(QStringLiteral("record.jsonl"))));
    CodeEditor& editor = session.Editor;
    QSignalSpy status(&session.Assistance, &CodeAssistance::StatusChanged);
    session.Prepare();
    REQUIRE(QTest::qWaitFor([&editor]() { return editor.GetAnalysisDiagnosticCount() == 1; }));
    QTest::keyClick(&editor, Qt::Key_Escape);
    ChooseCodeAction(OpenCodeActionMenu(editor), QStringLiteral("Resolve me"));
    REQUIRE(
        QTest::qWaitFor([&session]() { return session.Host.GetState().Text == "// resolved\nfloat a = missing;\n"; }));
    REQUIRE(session.Host.Undo() == true);
    session.Document.Synchronize(true);
    ChooseCodeAction(OpenCodeActionMenu(editor), QStringLiteral("Touch generated"));
    REQUIRE(QTest::qWaitFor([&status]() {
        return status.isEmpty() == false && status.last().first().toString().contains(QStringLiteral("generated"));
    }));
    CHECK(session.Host.GetState().Text == "float a = missing;\n");
    CHECK(session.Host.CanUndo() == false);
}

TEST_CASE("A LUSL diagnostic fix from luslc applies as one undoable edit and clears the diagnostic",
          "[editor][text][assistance][lusl]")
{
    // The build tree's luslc, as render-graph LUSL sources start it (`luslc lsp --root <context>`).
    const QString server = qEnvironmentVariable("LUDUS_LUSLC");
    if (server.isEmpty() == true)
    {
        SKIP("Set LUDUS_LUSLC to exercise the LUSL language server.");
    }
    const QByteArray source = "bool Invert(in bool isLit)\n{\n    return !isLit;\n}\n";
    MemoryCodeDocument host(source);
    CodeEditor editor;
    CodeDocumentController document(editor);
    document.Bind(&host);
    editor.SetLanguage(CodeLanguage::Lusl);
    QTemporaryDir temporary;
    const QString root = QFileInfo(temporary.path()).canonicalFilePath();
    QFile unit(QDir(root).filePath(QStringLiteral("program.lusl")));
    REQUIRE(unit.open(QIODevice::WriteOnly) == true);
    REQUIRE(unit.write(source) == source.size());
    unit.close();
    CodeAssistance assistance(editor, document);
    QSignalSpy status(&assistance, &CodeAssistance::StatusChanged);
    QObject::connect(&assistance, &CodeAssistance::ContextRequested, &editor, [&]() {
        assistance.SetContext(server,
                              root,
                              QUrl::fromLocalFile(unit.fileName()).toString(),
                              {},
                              {},
                              {QStringLiteral("lsp"), QStringLiteral("--root"), root},
                              {},
                              GetLuslServerProfile());
    });
    editor.resize(800, 400);
    editor.show();
    editor.setFocus();
    editor.moveCursor(QTextCursor::End);
    assistance.Request(false);
    const auto hasLogicalNot = [&editor]() {
        return editor.GetAnalysisDiagnosticCount() == 1 &&
               editor.GetAnalysisDiagnostic(0).Message.contains(QStringLiteral("logical-not"));
    };
    REQUIRE(QTest::qWaitFor(hasLogicalNot));
    QTest::keyClick(&editor, Qt::Key_Escape);
    QTextCursor cursor(editor.document());
    cursor.setPosition(static_cast<int32>(editor.toPlainText().indexOf(QLatin1Char('!'))));
    editor.setTextCursor(cursor);

    QMenu& menu = OpenCodeActionMenu(editor);
    const QList<QAction*> entries = menu.actions();
    REQUIRE(entries.size() == 1);
    CHECK(entries.at(0)->text() == QStringLiteral("Change `!isLit` to `isLit == false`"));
    CHECK(entries.at(0)->font().bold() == true);
    ChooseCodeAction(menu, entries.at(0)->text());
    REQUIRE(host.GetState().Text == "bool Invert(in bool isLit)\n{\n    return isLit == false;\n}\n");
    CHECK(status.last().first().toString().startsWith(QStringLiteral("Applied 'Change")) == true);
    // The server checks the repaired draft and withdraws the diagnostic.
    REQUIRE(QTest::qWaitFor([&editor]() { return editor.GetAnalysisDiagnosticCount() == 0; }));
    QTest::qWait(500);
    CHECK(editor.GetAnalysisDiagnosticCount() == 0);
    // One undo step restores the authored source.
    REQUIRE(host.Undo() == true);
    CHECK(host.GetState().Text == source);
    CHECK(host.CanUndo() == false);
}

TEST_CASE("The surface receiver fix previews with Cancel as default and never applies to a changed draft",
          "[editor][text][assistance][lusl][visibility-fix]")
{
    // The browser Editor's in-process service, and the native Editor's `luslc lsp`.
    const bool isInProcess = GENERATE(true, false);
    const QString server = isInProcess == true ? QStringLiteral("luslc") : qEnvironmentVariable("LUDUS_LUSLC");
    if (server.isEmpty() == true)
    {
        SKIP("Set LUDUS_LUSLC to exercise the LUSL language server.");
    }
    QTemporaryDir temporary;
    const QString root = QFileInfo(temporary.path()).canonicalFilePath();
    for (const char* header : {LUDUS_SCENE_SHADER_HEADER, LUDUS_MATH_SHADER_HEADER})
    {
        const QString source = QString::fromUtf8(header);
        REQUIRE(QFile::copy(source, QDir(root).filePath(QFileInfo(source).fileName())) == true);
    }
    // CRLF lines, and non-ASCII text before the edits on their own line.
    const QByteArray warned =
        "#include \"scene_shader.luslh\"\r\n"
        "SceneQuery Shade(in SceneContext scene, in IncidentLightSample light,\r\n"
        "                 inout RayQueryContext queries)\r\n{\r\n"
        "    SurfaceHit hit = GetSurfaceHit(scene, 0, float32x2(0.0));\r\n"
        "    return TestVisibility(scene = scene, queries <=> queries,\r\n"
        "        /* \xc3\xa9\xf0\x9f\x98\x80 */ originWorld = hit.PositionWorld, light = light);\r\n"
        "}\r\n";
    QByteArray repaired = warned;
    repaired.replace("originWorld = hit.PositionWorld", "receiver = hit");
    MemoryCodeDocument host(warned);
    CodeEditor editor;
    CodeDocumentController document(editor);
    document.Bind(&host);
    editor.SetLanguage(CodeLanguage::Lusl);
    QFile unit(QDir(root).filePath(QStringLiteral("program.lusl")));
    REQUIRE(unit.open(QIODevice::WriteOnly) == true);
    REQUIRE(unit.write(warned) == warned.size());
    unit.close();
    CodeAssistance assistance(editor, document);
    QSignalSpy status(&assistance, &CodeAssistance::StatusChanged);
    QObject::connect(&assistance, &CodeAssistance::ContextRequested, &editor, [&]() {
        assistance.SetContext(server,
                              root,
                              QUrl::fromLocalFile(unit.fileName()).toString(),
                              {},
                              {},
                              {QStringLiteral("lsp"), QStringLiteral("--root"), root},
                              {},
                              isInProcess == true ? GetInProcessLuslServerProfile() : GetLuslServerProfile());
    });
    editor.resize(900, 480);
    editor.show();
    editor.setFocus();
    assistance.Request(false);
    const auto hasWarning = [&editor]() {
        return editor.GetAnalysisDiagnosticCount() == 1 &&
               editor.GetAnalysisDiagnostic(0).Message.contains(QStringLiteral("surface-visibility-origin"));
    };
    REQUIRE(QTest::qWaitFor(hasWarning, 15000));
    QTest::keyClick(&editor, Qt::Key_Escape);
    const QString title = QStringLiteral("Use surface hit as visibility receiver");
    const auto placeCaret = [&editor]() {
        QTextCursor cursor(editor.document());
        cursor.setPosition(static_cast<int32>(editor.toPlainText().indexOf(QStringLiteral("hit.PositionWorld"))));
        editor.setTextCursor(cursor);
    };
    const auto openPreview = [&]() -> CodeWorkspaceEditPreview& {
        placeCaret();
        QMenu& menu = OpenCodeActionMenu(editor);
        // The repair leads; argument migrations follow it.
        REQUIRE(menu.actions().isEmpty() == false);
        CHECK(menu.actions().at(0)->text() == title);
        CHECK(menu.actions().at(0)->font().bold() == true);
        ChooseCodeAction(menu, title);
        CodeWorkspaceEditPreview* previewOrNull = nullptr;
        for (CodeWorkspaceEditPreview* preview : editor.findChildren<CodeWorkspaceEditPreview*>())
        {
            previewOrNull = preview->isVisible() == true ? preview : previewOrNull;
        }
        REQUIRE(previewOrNull != nullptr);
        return *previewOrNull;
    };
    const auto clickApply = [](CodeWorkspaceEditPreview& inoutPreview) {
        QPushButton* applyOrNull = inoutPreview.findChild<QPushButton*>(QStringLiteral("codeWorkspaceEditApply"));
        REQUIRE(applyOrNull != nullptr);
        applyOrNull->click();
    };

    // The preview names the change and its effect; Enter cancels.
    CodeWorkspaceEditPreview& first = openPreview();
    QLabel* reasonOrNull = first.findChild<QLabel*>(QStringLiteral("codeWorkspaceEditWarning"));
    REQUIRE(reasonOrNull != nullptr);
    CHECK(reasonOrNull->text().startsWith(
              QStringLiteral("Change `originWorld = hit.PositionWorld` to `receiver = hit`.")) == true);
    QTreeWidget* filesOrNull = first.findChild<QTreeWidget*>(QStringLiteral("codeWorkspaceEditFiles"));
    REQUIRE(filesOrNull != nullptr);
    REQUIRE(filesOrNull->topLevelItem(0)->childCount() == 2);
    CHECK(filesOrNull->topLevelItem(0)->child(0)->text(0) ==
          QStringLiteral("line 7, column 19: 'originWorld' → 'receiver'"));
    CHECK(filesOrNull->topLevelItem(0)->child(1)->text(0) ==
          QStringLiteral("line 7, column 36: '.PositionWorld' → ''"));
    CHECK(host.GetState().Text == warned);
    QTest::keyClick(&first, Qt::Key_Return);
    CHECK(first.isVisible() == false);
    CHECK(host.GetState().Text == warned);
    CHECK(host.CanUndo() == false);
    CHECK(status.last().first().toString().startsWith(QStringLiteral("Cancelled")) == true);

    // The draft changes while the preview is open: applying it then changes nothing.
    CodeWorkspaceEditPreview& stale = openPreview();
    QTextCursor typing(editor.document());
    typing.movePosition(QTextCursor::End);
    typing.insertText(QStringLiteral("// typed"));
    const QByteArray typed = host.GetState().Text;
    REQUIRE(typed != warned);
    clickApply(stale);
    CHECK(host.GetState().Text == typed);
    CHECK(status.last().first().toString().contains(QStringLiteral("nothing was changed")) == true);
    REQUIRE(host.Undo() == true);
    document.Synchronize();
    REQUIRE(host.GetState().Text == warned);
    REQUIRE(QTest::qWaitFor(hasWarning, 15000));

    // A reply for text that changed before it arrived opens no menu.
    placeCaret();
    QTest::qWait(500);
    assistance.RequestCodeActions();
    typing = QTextCursor(editor.document());
    typing.movePosition(QTextCursor::End);
    typing.insertText(QStringLiteral("// typed"));
    QTest::qWait(500);
    for (const QMenu* menu : editor.findChildren<QMenu*>(QStringLiteral("codeEditorCodeActionMenu")))
    {
        CHECK(menu->isVisible() == false);
    }
    CHECK(host.GetState().Text == typed);
    REQUIRE(host.Undo() == true);
    document.Synchronize();
    REQUIRE(QTest::qWaitFor(hasWarning, 15000));

    // Applying is one undo step for both edits; the next check withdraws the warning.
    clickApply(openPreview());
    REQUIRE(host.GetState().Text == repaired);
    CHECK(status.last().first().toString().startsWith(QStringLiteral("Applied")) == true);
    REQUIRE(QTest::qWaitFor([&editor]() { return editor.GetAnalysisDiagnosticCount() == 0; }, 15000));
    REQUIRE(host.Undo() == true);
    CHECK(host.GetState().Text == warned);
    CHECK(host.CanUndo() == false);
    document.Synchronize();
    REQUIRE(QTest::qWaitFor(hasWarning, 15000));

    // Replacing the context retires the server the fix came from, and its preview with it.
    const CodeWorkspaceEditPreview& retired = openPreview();
    assistance.ClearContext();
    CHECK(retired.isVisible() == false);
    CHECK(host.GetState().Text == warned);
}

TEST_CASE("LUSL signature help from luslc explains visibility receivers and drops cancelled and stale replies",
          "[editor][text][assistance][lusl]")
{
    // The build tree's luslc with the SDK scene header, as a render-graph program's context stages it.
    const QString server = qEnvironmentVariable("LUDUS_LUSLC");
    if (server.isEmpty() == true)
    {
        SKIP("Set LUDUS_LUSLC to exercise the LUSL language server.");
    }
    QTemporaryDir temporary;
    const QString root = QFileInfo(temporary.path()).canonicalFilePath();
    for (const char* header : {LUDUS_SCENE_SHADER_HEADER, LUDUS_MATH_SHADER_HEADER})
    {
        const QString source = QString::fromUtf8(header);
        REQUIRE(QFile::copy(source, QDir(root).filePath(QFileInfo(source).fileName())) == true);
    }
    const QByteArray head =
        "#include \"scene_shader.luslh\"\n"
        "float32x3 Shade(in SceneContext scene, in SurfaceHit hit, in IncidentLightSample incident,\n"
        "                inout RayQueryContext queries)\n{\n"
        "    SceneQuery query = TestVisibility(scene = scene, queries <=> queries, ";
    const QByteArray tail = "\n    return float32x3(0.0);\n}\n";
    const QByteArray source = head + tail;
    MemoryCodeDocument host(source);
    CodeEditor editor;
    CodeDocumentController document(editor);
    document.Bind(&host);
    editor.SetLanguage(CodeLanguage::Lusl);
    QFile unit(QDir(root).filePath(QStringLiteral("program.lusl")));
    REQUIRE(unit.open(QIODevice::WriteOnly) == true);
    REQUIRE(unit.write(source) == source.size());
    unit.close();
    CodeAssistance assistance(editor, document);
    QObject::connect(&assistance, &CodeAssistance::ContextRequested, &editor, [&]() {
        assistance.SetContext(server,
                              root,
                              QUrl::fromLocalFile(unit.fileName()).toString(),
                              {},
                              {},
                              {QStringLiteral("lsp"), QStringLiteral("--root"), root},
                              {},
                              GetLuslServerProfile());
    });
    editor.resize(900, 480);
    editor.show();
    editor.setFocus();
    QTextCursor cursor(editor.document());
    cursor.setPosition(static_cast<int32>(head.size()));
    editor.setTextCursor(cursor);
    assistance.Request(true);
    QLabel* signatureOrNull = editor.findChild<QLabel*>(QStringLiteral("codeSignatureHelp"));
    REQUIRE(signatureOrNull != nullptr);
    REQUIRE(QTest::qWaitFor([signatureOrNull]() { return signatureOrNull->isVisible() == true; }, 15000));
    // The unfinished call lists every receiver form; the first declared is the exact point origin.
    QString text = signatureOrNull->text();
    CHECK(text.contains(QStringLiteral("<b><u>in float32x3 originWorld</u></b>")) == true);
    CHECK(text.contains(QStringLiteral("cannot shadow itself")) == true);
    CHECK(text.contains(QStringLiteral("no offset is applied")) == true);
    CHECK(text.contains(QStringLiteral("1 / 6")) == true);
    QTest::keyClick(&editor, Qt::Key_PageDown, Qt::AltModifier);
    text = signatureOrNull->text();
    CHECK(text.contains(QStringLiteral("<b><u>in SurfaceHit receiver</u></b>")) == true);
    CHECK(text.contains(QStringLiteral("offset from its triangle by SpawnSurfaceRay")) == true);
    CHECK(text.contains(QStringLiteral("2 / 6")) == true);
    QTest::keyClick(&editor, Qt::Key_Escape);
    REQUIRE(signatureOrNull->isVisible() == false);

    // A request dismissed before its reply arrives shows nothing.
    LanguageClient* clientOrNull = assistance.findChild<LanguageClient*>();
    REQUIRE(clientOrNull != nullptr);
    int32 replies = 0;
    bool hasShownStale = false;
    bool shouldWatchStale = false;
    QObject::connect(clientOrNull,
                     &LanguageClient::Replied,
                     &editor,
                     [&](int32, LanguageRequestKind kind, const QJsonValue&) {
                         if (kind != LanguageRequestKind::SignatureHelp)
                         {
                             return;
                         }
                         ++replies;
                         hasShownStale = hasShownStale == true ||
                                         (shouldWatchStale == true && signatureOrNull->isVisible() == true &&
                                          signatureOrNull->text().contains(QStringLiteral("TestVisibility(")) == true);
                     });
    assistance.Request(true);
    QTest::keyClick(&editor, Qt::Key_Escape);
    QTest::qWait(500);
    CHECK(signatureOrNull->isVisible() == false);

    // A reply for text that changed before it arrived is stale: only the call now at the caret shows.
    assistance.Request(true);
    shouldWatchStale = true;
    const QByteArray nested = head + "SpawnSurfaceRay(hit, ";
    const usize caret = static_cast<usize>(nested.size());
    REQUIRE(document.ApplyServiceText(document.Capture().Identity, nested + tail, {caret, caret}) ==
            CodeEditStatus::Ok);
    REQUIRE(QTest::qWaitFor(
        [signatureOrNull]() {
            return signatureOrNull->isVisible() == true &&
                   signatureOrNull->text().contains(QStringLiteral("<b><u>in float32x3 directionWorld</u></b>")) ==
                       true;
        },
        15000));
    QTest::qWait(300);
    CHECK(replies >= 1);
    CHECK(hasShownStale == false);
    CHECK(signatureOrNull->text().contains(QStringLiteral("TestVisibility(")) == false);
    QTest::keyClick(&editor, Qt::Key_Escape);
}

TEST_CASE("Replies for a document the editor no longer shows are discarded", "[editor][text][assistance]")
{
    QStringList options{
        QStringLiteral("--capabilities"),
        QStringLiteral(R"({"completionProvider": {}, "hoverProvider": true, "codeActionProvider": {}})"),
        QStringLiteral("--actions"),
        CODE_ACTIONS,
    };
    bool isHover = false;
    SECTION("code actions") {}
    SECTION("hover")
    {
        isHover = true;
    }
    options.append(
        {QStringLiteral("--hold"),
         isHover == true ? QStringLiteral("textDocument/hover") : QStringLiteral("textDocument/codeAction")});
    FakeAssistanceSession session("float a = missing;\n", options);
    CodeEditor& editor = session.Editor;
    session.Prepare();
    QListWidget* popupOrNull = editor.findChild<QListWidget*>(QStringLiteral("codeCompletionList"));
    REQUIRE(popupOrNull != nullptr);
    REQUIRE(QTest::qWaitFor([popupOrNull]() { return popupOrNull->isVisible() == true; }));
    QTest::keyClick(&editor, Qt::Key_Escape);
    QTextCursor cursor(editor.document());
    cursor.setPosition(static_cast<int32>(editor.toPlainText().indexOf(QStringLiteral("missing"))) + 2);
    editor.setTextCursor(cursor);
    // The reply to this request is held by the server.
    const QString command =
        isHover == true ? QStringLiteral("codeEditorHover") : QStringLiteral("codeEditorCodeActions");
    for (QAction* action : editor.actions())
    {
        if (action->objectName() == command)
        {
            action->trigger();
        }
    }
    QTest::qWait(200);
    // The editor now shows another document; the next request releases the held reply.
    MemoryCodeDocument other("float b = 1;\n");
    session.Document.Bind(&other);
    session.Prepare();
    REQUIRE(QTest::qWaitFor([popupOrNull]() { return popupOrNull->isVisible() == true; }));
    QTest::qWait(200);
    CHECK(editor.GetHoverText().isEmpty() == true);
    CHECK(editor.HasCodeActions() == false);
    bool isMenuShown = false;
    for (const QMenu* menu : editor.findChildren<QMenu*>(QStringLiteral("codeEditorCodeActionMenu")))
    {
        isMenuShown = isMenuShown == true || menu->isVisible() == true;
    }
    CHECK(isMenuShown == false);
    CHECK(other.GetState().Text == "float b = 1;\n");
    CHECK(session.Host.GetState().Text == "float a = missing;\n");
    session.Document.Bind(&session.Host);
}

TEST_CASE("Show Code Actions is disabled with its reason when the server has none", "[editor][text][assistance]")
{
    FakeAssistanceSession session("float a = 1;\n",
                                  {QStringLiteral("--capabilities"), QStringLiteral(R"({"completionProvider": {}})")});
    CodeEditor& editor = session.Editor;
    QAction* actionsOrNull = nullptr;
    for (QAction* action : editor.actions())
    {
        actionsOrNull = action->objectName() == QStringLiteral("codeEditorCodeActions") ? action : actionsOrNull;
    }
    REQUIRE(actionsOrNull != nullptr);
    CHECK(actionsOrNull->shortcut() == QKeySequence(Qt::CTRL | Qt::Key_Period));
    session.Prepare();
    REQUIRE(QTest::qWaitFor([actionsOrNull]() { return actionsOrNull->isEnabled() == false; }));
    CHECK(actionsOrNull->toolTip() == QStringLiteral("The selected slangd does not support codeAction."));
    CHECK(editor.HasCodeActions() == false);
}

TEST_CASE("Completion merges words from open editors and built-in snippets", "[editor][text][assistance]")
{
    FakeAssistanceSession session("float accumulated = 1;\nfloat b = acc",
                                  {QStringLiteral("--capabilities"), QStringLiteral(R"({"completionProvider": {}})")});
    CodeEditor& editor = session.Editor;
    // Another open shader contributes its words; an open file in another language does not.
    CodeEditor shader;
    shader.SetLanguage(CodeLanguage::Slang);
    shader.setPlainText(QStringLiteral("float accelerate;\n"));
    CodeEditor script;
    script.SetLanguage(CodeLanguage::Luau);
    script.setPlainText(QStringLiteral("local accent = 1\n"));
    session.Prepare();
    QListWidget* popupOrNull = editor.findChild<QListWidget*>(QStringLiteral("codeCompletionList"));
    REQUIRE(popupOrNull != nullptr);
    REQUIRE(QTest::qWaitFor([popupOrNull]() { return popupOrNull->isVisible() == true; }));
    // The server's "Item" does not match "acc"; the words do.
    REQUIRE(popupOrNull->count() == 2);
    CHECK(popupOrNull->item(0)->text() == QStringLiteral("accumulated  —  word in an open file"));
    CHECK(popupOrNull->item(1)->text().startsWith(QStringLiteral("accelerate")) == true);
    QTest::keyClick(&editor, Qt::Key_Return);
    CHECK(session.Host.GetState().Text == "float accumulated = 1;\nfloat b = accumulated");
}

TEST_CASE("A built-in snippet completes indented to its line", "[editor][text][assistance]")
{
    FakeAssistanceSession session("void Run()\n{\n    fo",
                                  {QStringLiteral("--capabilities"), QStringLiteral(R"({"completionProvider": {}})")});
    CodeEditor& editor = session.Editor;
    session.Prepare();
    QListWidget* popupOrNull = editor.findChild<QListWidget*>(QStringLiteral("codeCompletionList"));
    REQUIRE(popupOrNull != nullptr);
    REQUIRE(QTest::qWaitFor([popupOrNull]() { return popupOrNull->isVisible() == true; }));
    REQUIRE(popupOrNull->count() == 1);
    CHECK(popupOrNull->item(0)->text() == QStringLiteral("for  —  for loop (snippet)"));
    CHECK(editor.GetCompletionDocumentation().startsWith(QStringLiteral("for (uint i = 0; i < count; ++i)")) == true);
    QTest::keyClick(&editor, Qt::Key_Return);
    CHECK(session.Host.GetState().Text ==
          "void Run()\n{\n    for (uint i = 0; i < count; ++i)\n    {\n        \n    }");
    CHECK(editor.IsInSnippet() == true);
    CHECK(editor.textCursor().selectedText() == QStringLiteral("i"));
    // The loop variable's mirrors follow it.
    QTest::keyClicks(&editor, QStringLiteral("row"));
    CHECK(session.Host.GetState().Text ==
          "void Run()\n{\n    for (uint row = 0; row < count; ++row)\n    {\n        \n    }");
}

TEST_CASE("Snippet tab stops edit mirrors together and end at the final position", "[editor][text][assistance]")
{
    CodeSnippet snippet;
    REQUIRE(ParseCodeSnippet(QStringLiteral("${1:value} = ${2:other} + $1;$0"), snippet) == true);
    MemoryCodeDocument host(snippet.Text.toUtf8() + "\n");
    CodeEditor editor;
    CodeDocumentController document(editor);
    document.Bind(&host);
    editor.SetLanguage(CodeLanguage::Slang);
    editor.show();
    editor.setFocus();
    editor.StartSnippet(0, snippet);
    REQUIRE(editor.IsInSnippet() == true);
    CHECK(editor.textCursor().selectedText() == QStringLiteral("value"));
    // The mirror is a secondary cursor, so typing replaces both.
    QTest::keyClicks(&editor, QStringLiteral("x"));
    CHECK(editor.toPlainText() == QStringLiteral("x = other + x;\n"));
    QTest::keyClick(&editor, Qt::Key_Tab);
    CHECK(editor.textCursor().selectedText() == QStringLiteral("other"));
    QTest::keyClick(&editor, Qt::Key_Backtab);
    CHECK(editor.textCursor().selectedText() == QStringLiteral("x"));
    QTest::keyClick(&editor, Qt::Key_Tab);
    QTest::keyClicks(&editor, QStringLiteral("y"));
    // Past the last stop the caret goes to $0 and Tab indents again.
    QTest::keyClick(&editor, Qt::Key_Tab);
    CHECK(editor.IsInSnippet() == false);
    CHECK(editor.textCursor().position() == static_cast<int32>(QStringLiteral("x = y + x;").size()));
    CHECK(editor.toPlainText() == QStringLiteral("x = y + x;\n"));

    // Escape, or moving the caret out of the snippet, ends it as well.
    REQUIRE(ParseCodeSnippet(QStringLiteral("${1:x} = ${2:y} + $1;"), snippet) == true);
    REQUIRE(editor.toPlainText().startsWith(snippet.Text) == true);
    editor.StartSnippet(0, snippet);
    REQUIRE(editor.IsInSnippet() == true);
    QTest::keyClick(&editor, Qt::Key_Escape);
    CHECK(editor.IsInSnippet() == false);
    editor.StartSnippet(0, snippet);
    REQUIRE(editor.IsInSnippet() == true);
    editor.moveCursor(QTextCursor::End);
    CHECK(editor.IsInSnippet() == false);
    // A snippet longer than the document starts nothing.
    REQUIRE(ParseCodeSnippet(QStringLiteral("${1:a much longer placeholder than the text}"), snippet) == true);
    editor.StartSnippet(0, snippet);
    CHECK(editor.IsInSnippet() == false);
}

TEST_CASE("Snippet completions expand and visit their stops", "[editor][text][assistance]")
{
    FakeAssistanceSession session("float a = ",
                                  {QStringLiteral("--capabilities"),
                                   QStringLiteral(R"({"completionProvider": {}})"),
                                   QStringLiteral("--snippet"),
                                   QStringLiteral("Call(${1:value}, ${2:factor})$0")});
    CodeEditor& editor = session.Editor;
    session.Prepare();
    QListWidget* popupOrNull = editor.findChild<QListWidget*>(QStringLiteral("codeCompletionList"));
    REQUIRE(popupOrNull != nullptr);
    REQUIRE(QTest::qWaitFor([popupOrNull]() { return popupOrNull->isVisible() == true; }));
    QTest::keyClick(&editor, Qt::Key_Return);
    REQUIRE(session.Host.GetState().Text == "float a = Call(value, factor)");
    CHECK(editor.IsInSnippet() == true);
    CHECK(editor.textCursor().selectedText() == QStringLiteral("value"));
    QTest::keyClicks(&editor, QStringLiteral("1"));
    QTest::keyClick(&editor, Qt::Key_Tab);
    CHECK(editor.textCursor().selectedText() == QStringLiteral("factor"));
    QTest::keyClicks(&editor, QStringLiteral("2"));
    QTest::keyClick(&editor, Qt::Key_Tab);
    CHECK(editor.IsInSnippet() == false);
    CHECK(session.Host.GetState().Text == "float a = Call(1, 2)");
    CHECK(editor.textCursor().position() == static_cast<int32>(editor.toPlainText().size()));
}

TEST_CASE("A snippet transform is refused without editing", "[editor][text][assistance]")
{
    FakeAssistanceSession session("float a = ",
                                  {QStringLiteral("--capabilities"),
                                   QStringLiteral(R"({"completionProvider": {}})"),
                                   QStringLiteral("--snippet"),
                                   QStringLiteral("${1/(.*)/upper/}")});
    CodeEditor& editor = session.Editor;
    QSignalSpy status(&session.Assistance, &CodeAssistance::StatusChanged);
    session.Prepare();
    QListWidget* popupOrNull = editor.findChild<QListWidget*>(QStringLiteral("codeCompletionList"));
    REQUIRE(popupOrNull != nullptr);
    REQUIRE(QTest::qWaitFor([popupOrNull]() { return popupOrNull->isVisible() == true; }));
    QTest::keyClick(&editor, Qt::Key_Return);
    CHECK(session.Host.GetState().Text == "float a = ");
    CHECK(session.Host.CanUndo() == false);
    REQUIRE(status.isEmpty() == false);
    CHECK(status.last().first().toString().contains(QStringLiteral("snippet transform")) == true);
}

TEST_CASE("Completion resolve fills in the highlighted suggestion's documentation", "[editor][text][assistance]")
{
    FakeAssistanceSession session("float a = ",
                                  {QStringLiteral("--capabilities"),
                                   QStringLiteral(R"({"completionProvider": {"resolveProvider": true}})"),
                                   QStringLiteral("--resolve")});
    CodeEditor& editor = session.Editor;
    session.Prepare();
    QListWidget* popupOrNull = editor.findChild<QListWidget*>(QStringLiteral("codeCompletionList"));
    REQUIRE(popupOrNull != nullptr);
    REQUIRE(QTest::qWaitFor([popupOrNull]() { return popupOrNull->isVisible() == true; }));
    REQUIRE(popupOrNull->count() == 2 + static_cast<int32>(GetCodeSnippetTemplates(CodeLanguage::Slang).GetSize()));
    // Only the highlighted item is resolved, and only once.
    REQUIRE(QTest::qWaitFor([&editor]() {
        return editor.GetCompletionDocumentation().startsWith(QStringLiteral("Documentation for Item")) == true;
    }));
    CHECK(popupOrNull->item(0)->text().endsWith(QStringLiteral("resolved detail")) == true);
    CHECK(popupOrNull->item(1)->text().contains(QStringLiteral("resolved")) == false);
    QTest::keyClick(&editor, Qt::Key_Down);
    REQUIRE(QTest::qWaitFor([&editor]() {
        return editor.GetCompletionDocumentation().startsWith(QStringLiteral("Documentation for Other")) == true;
    }));
    QTest::keyClick(&editor, Qt::Key_Up);
    CHECK(editor.GetCompletionDocumentation().startsWith(QStringLiteral("Documentation for Item")) == true);
    QTest::keyClick(&editor, Qt::Key_Escape);
    CHECK(editor.GetCompletionDocumentation().isEmpty() == true);
}

TEST_CASE("Inlay hints cover the authored source and follow a server refresh", "[editor][text][assistance]")
{
    // The first reply has no hints; the server then asks for a refresh.
    FakeAssistanceSession session("float a = Call(missing);\nfloat b = Call(missing);\n",
                                  {QStringLiteral("--capabilities"),
                                   QStringLiteral(R"({"completionProvider": {}, "inlayHintProvider": true})"),
                                   QStringLiteral("--hints"),
                                   QStringLiteral("missing"),
                                   QStringLiteral("--refresh-hints")});
    CodeEditor& editor = session.Editor;
    session.Prepare();
    REQUIRE(QTest::qWaitFor([&editor]() { return editor.GetInlayHints().size() == 2; }));
    const QString text = editor.toPlainText();
    CHECK(editor.GetInlayHints().at(0).Position == text.indexOf(QStringLiteral("missing")));
    CHECK(editor.GetInlayHints().at(1).Position == text.lastIndexOf(QStringLiteral("missing")));
    CHECK(editor.GetInlayHints().at(0).Label == QStringLiteral("name:"));
    CHECK(editor.GetInlayHints().at(0).Kind == CodeInlayHintKind::Parameter);
    CHECK(session.Host.CanUndo() == false);
    QTest::keyClick(&editor, Qt::Key_Escape);
    editor.moveCursor(QTextCursor::End);
    QTest::keyClicks(&editor, QStringLiteral("Call(missing);"));
    REQUIRE(QTest::qWaitFor([&editor]() { return editor.GetInlayHints().size() == 3; }));
    session.Assistance.ClearContext();
    CHECK(editor.GetInlayHints().isEmpty() == true);
}

TEST_CASE("A semantic token reply for an earlier draft is discarded", "[editor][text][assistance]")
{
    FakeAssistanceSession session("float a = missing;\n",
                                  {QStringLiteral("--capabilities"),
                                   QStringLiteral(R"({"completionProvider": {}, "hoverProvider": true,
                            "semanticTokensProvider": {"legend": {"tokenTypes": ["function"], "tokenModifiers": []},
                                                       "full": true}})"),
                                   QStringLiteral("--tokens"),
                                   QStringLiteral("missing"),
                                   QStringLiteral("--hold"),
                                   QStringLiteral("textDocument/semanticTokens/full")});
    CodeEditor& editor = session.Editor;
    QAction* hoverOrNull = nullptr;
    for (QAction* action : editor.actions())
    {
        hoverOrNull = action->objectName() == QStringLiteral("codeEditorHover") ? action : hoverOrNull;
    }
    REQUIRE(hoverOrNull != nullptr);
    session.Prepare();
    QListWidget* popupOrNull = editor.findChild<QListWidget*>(QStringLiteral("codeCompletionList"));
    REQUIRE(popupOrNull != nullptr);
    REQUIRE(QTest::qWaitFor([popupOrNull]() { return popupOrNull->isVisible() == true; }));
    QTest::keyClick(&editor, Qt::Key_Escape);
    // The first token reply is held. An edit at the start makes it describe the
    // previous text; a hover, which sends the draft without asking for layers,
    // releases it before the next synchronization asks again.
    QTextCursor cursor(editor.document());
    editor.setTextCursor(cursor);
    QTest::keyClicks(&editor, QStringLiteral("x"));
    hoverOrNull->trigger();
    REQUIRE(QTest::qWaitFor([&editor]() { return editor.GetHoverText().isEmpty() == false; }));
    // Applied, the stale reply would mark "issing" at the old offset.
    const QString text = editor.toPlainText();
    for (const CodeSyntaxToken& token : editor.GetSemanticTokens())
    {
        CHECK(QStringView(text).sliced(token.GetStart(), token.GetEnd() - token.GetStart()) ==
              QStringLiteral("missing"));
    }
    REQUIRE(QTest::qWaitFor([&editor]() { return editor.GetSemanticTokens().size() == 1; }));
    CHECK(editor.GetSemanticTokens().constFirst().GetStart() == text.indexOf(QStringLiteral("missing")));
}

TEST_CASE("Escape cancels pending shader assistance before a delayed reply", "[editor][text][assistance]")
{
    MemoryCodeDocument host("// hold-response\nscene.Ve");
    CodeEditor editor;
    CodeDocumentController document(editor);
    document.Bind(&host);
    editor.SetLanguage(CodeLanguage::Slang);
    CodeAssistance assistance(editor, document);
    QTemporaryDir temporary;
    QObject::connect(&assistance, &CodeAssistance::ContextRequested, &editor, [&]() {
        assistance.SetContext(QString::fromUtf8(LUDUS_TEST_PYTHON),
                              temporary.path(),
                              QUrl::fromLocalFile(temporary.filePath(QStringLiteral("unit.slang"))).toString(),
                              {},
                              {},
                              {QString::fromUtf8(LUDUS_SLANG_FIXTURE)});
    });
    editor.show();
    editor.setFocus();
    editor.moveCursor(QTextCursor::End);
    assistance.Request(false);
    QTest::qWait(100);
    QTest::keyClick(&editor, Qt::Key_Escape);
    QTest::qWait(100);
    QListWidget* popupOrNull = editor.findChild<QListWidget*>(QStringLiteral("codeCompletionList"));
    REQUIRE(popupOrNull != nullptr);
    REQUIRE(popupOrNull->isVisible() == false);
    REQUIRE(host.CanUndo() == false);
}

TEST_CASE("Typing while shader assistance starts retains the latest completion intent", "[editor][text][assistance]")
{
    MemoryCodeDocument host("scene.Ve");
    CodeEditor editor;
    CodeDocumentController document(editor);
    document.Bind(&host);
    editor.SetLanguage(CodeLanguage::Slang);
    CodeAssistance assistance(editor, document);
    QTemporaryDir temporary;
    QObject::connect(&assistance, &CodeAssistance::ContextRequested, &editor, [&]() {
        QTimer::singleShot(200, &assistance, [&]() {
            assistance.SetContext(QString::fromUtf8(LUDUS_TEST_PYTHON),
                                  temporary.path(),
                                  QUrl::fromLocalFile(temporary.filePath(QStringLiteral("unit.slang"))).toString(),
                                  {},
                                  {},
                                  {QString::fromUtf8(LUDUS_SLANG_FIXTURE)});
        });
    });
    editor.show();
    editor.setFocus();
    editor.moveCursor(QTextCursor::End);
    assistance.Request(false);
    QTest::keyClicks(&editor, QStringLiteral("r"));
    QListWidget* popupOrNull = editor.findChild<QListWidget*>(QStringLiteral("codeCompletionList"));
    REQUIRE(popupOrNull != nullptr);
    REQUIRE(QTest::qWaitFor([popupOrNull]() { return popupOrNull->isVisible() == true; }));
    QTest::keyClick(&editor, Qt::Key_Tab);
    REQUIRE(host.GetState().Text == QByteArray("scene.Version"));
    REQUIRE(host.Undo());
    document.Synchronize(true);
    REQUIRE(host.GetState().Text == QByteArray("scene.Ver"));
}

TEST_CASE("Completion capacity rejection is visible beside the unchanged source", "[editor][text][assistance]")
{
    MemoryCodeDocument host("scene.Ve");
    host.LimitBytes = static_cast<usize>(host.GetState().Text.size());
    CodeEditor editor;
    CodeDocumentController document(editor);
    document.Bind(&host);
    editor.SetLanguage(CodeLanguage::Slang);
    CodeAssistance assistance(editor, document);
    QTemporaryDir temporary;
    QObject::connect(&assistance, &CodeAssistance::ContextRequested, &editor, [&]() {
        assistance.SetContext(QString::fromUtf8(LUDUS_TEST_PYTHON),
                              temporary.path(),
                              QUrl::fromLocalFile(temporary.filePath(QStringLiteral("unit.slang"))).toString(),
                              {},
                              {},
                              {QString::fromUtf8(LUDUS_SLANG_FIXTURE)});
    });
    editor.show();
    editor.setFocus();
    editor.moveCursor(QTextCursor::End);
    QSignalSpy status(&assistance, &CodeAssistance::StatusChanged);
    assistance.Request(false);
    QListWidget* popupOrNull = editor.findChild<QListWidget*>(QStringLiteral("codeCompletionList"));
    REQUIRE(popupOrNull != nullptr);
    REQUIRE(QTest::qWaitFor([popupOrNull]() { return popupOrNull->isVisible() == true; }));
    QTest::keyClick(&editor, Qt::Key_Tab);
    REQUIRE(host.GetState().Text == QByteArray("scene.Ve"));
    REQUIRE(host.CanUndo() == false);
    REQUIRE(status.last().at(0).toString().contains(QStringLiteral("byte limit")));
}

TEST_CASE("Native Slang completion and signature help share the versioned editing controller",
          "[editor][text][assistance][slang-native]")
{
    const QString server = qEnvironmentVariable("LUDUS_TEST_SLANGD");
    if (server.isEmpty() == true)
    {
        SKIP("Set LUDUS_TEST_SLANGD to exercise the installed Slang server.");
    }
    const QString prefix = QStringLiteral("struct SceneContext { uint Version; };\nfloat EvaluateMaterial(SceneContext "
                                          "scene, float value) { return value; }\n");
    const QString source = QStringLiteral("// Unicode: \U0001f600\nvoid Main(SceneContext scene) { scene.Ve; }\n");
    MemoryCodeDocument host(source.toUtf8());
    CodeEditor editor;
    CodeDocumentController document(editor);
    document.Bind(&host);
    editor.SetLanguage(CodeLanguage::Slang);
    CodeAssistance assistance(editor, document);
    QTemporaryDir temporary;
    QFile unit(temporary.filePath(QStringLiteral("unit.slang")));
    REQUIRE(unit.open(QIODevice::WriteOnly) == true);
    REQUIRE(unit.write((prefix + source).toUtf8()) > 0);
    unit.close();
    QObject::connect(&assistance, &CodeAssistance::ContextRequested, &editor, [&]() {
        assistance.SetContext(server, temporary.path(), QUrl::fromLocalFile(unit.fileName()).toString(), prefix, {});
    });
    editor.resize(900, 480);
    editor.show();
    editor.setFocus();
    QTextCursor cursor = editor.textCursor();
    cursor.setPosition(static_cast<int32>(source.indexOf(QStringLiteral("Ve"))) + 2);
    editor.setTextCursor(cursor);
    assistance.Request(false);
    QListWidget* popupOrNull = editor.findChild<QListWidget*>(QStringLiteral("codeCompletionList"));
    REQUIRE(popupOrNull != nullptr);
    REQUIRE(QTest::qWaitFor([popupOrNull]() { return popupOrNull->isVisible() == true; }, 15000));
    REQUIRE(popupOrNull->item(0)->text().startsWith(QStringLiteral("Version")));
    const QString capture = qEnvironmentVariable("LUDUS_ASSISTANCE_CAPTURE_DIR");
    if (capture.isEmpty() == false)
    {
        REQUIRE(QDir().mkpath(capture) == true);
        REQUIRE(editor.grab().save(QDir(capture).filePath(QStringLiteral("source.png"))) == true);
        REQUIRE(popupOrNull->grab().save(QDir(capture).filePath(QStringLiteral("completion.png"))) == true);
    }
    QTest::keyClick(&editor, Qt::Key_Tab);
    REQUIRE(host.GetState().Text.contains("scene.Version;"));
    const QByteArray call("void Main(SceneContext scene) { EvaluateMaterial(scene, ); }\n");
    const usize caret = static_cast<usize>(call.indexOf(", ")) + 2;
    REQUIRE(document.ApplyServiceText(document.Capture().Identity, call, {caret, caret}) == CodeEditStatus::Ok);
    assistance.Request(true);
    QLabel* signatureOrNull = editor.findChild<QLabel*>(QStringLiteral("codeSignatureHelp"));
    REQUIRE(signatureOrNull != nullptr);
    REQUIRE(QTest::qWaitFor([signatureOrNull]() { return signatureOrNull->isVisible() == true; }, 15000));
    REQUIRE(signatureOrNull->text().contains(QStringLiteral("<b><u>float value</u></b>")));
    if (capture.isEmpty() == false)
    {
        REQUIRE(signatureOrNull->grab().save(QDir(capture).filePath(QStringLiteral("signature.png"))) == true);
    }
}

#endif

#if !defined(Q_OS_WASM)
TEST_CASE("Semantic navigation uses current draft context and does not create document edits",
          "[editor][code-navigation][assistance]")
{
    MemoryCodeDocument host("// 😀\nfloat Value() { return 1; }\nfloat Main() { return Value(); }\n");
    CodeEditor editor;
    CodeDocumentController document(editor);
    document.Bind(&host);
    editor.SetLanguage(CodeLanguage::Slang);
    CodeAssistance assistance(editor, document);
    QTemporaryDir temporary;
    QObject::connect(&assistance, &CodeAssistance::ContextRequested, &editor, [&]() {
        assistance.SetContext(QString::fromUtf8(LUDUS_TEST_PYTHON),
                              temporary.path(),
                              QUrl::fromLocalFile(temporary.filePath(QStringLiteral("unit.slang"))).toString(),
                              QStringLiteral("// generated\n"),
                              {},
                              {QString::fromUtf8(LUDUS_SLANG_FIXTURE)});
    });
    editor.show();
    editor.setFocus();
    editor.moveCursor(QTextCursor::End);
    const CodeDocumentIdentity identity = host.GetSnapshot().Identity;
    assistance.RequestNavigation(CodeNavigationKind::Definition);
    REQUIRE(QTest::qWaitFor([&]() { return editor.textCursor().selectedText() == QStringLiteral("Value"); }));
    CHECK(host.GetSnapshot().Identity == identity);
    CHECK(host.CanUndo() == false);
    editor.GetNavigation().Back();
    CHECK(editor.textCursor().position() == editor.toPlainText().size());
    assistance.RequestNavigation(CodeNavigationKind::Symbols);
    REQUIRE(QTest::qWaitFor([&]() { return editor.GetNavigation().IsChoosing(); }));
    QLineEdit* filterOrNull = editor.findChild<QLineEdit*>(QStringLiteral("codeNavigationFilter"));
    REQUIRE(filterOrNull != nullptr);
    QTest::keyClick(filterOrNull, Qt::Key_Return);
    REQUIRE(editor.textCursor().selectedText() == QStringLiteral("Value"));
    CHECK(host.GetSnapshot().Identity == identity);
    assistance.RequestNavigation(CodeNavigationKind::References);
    REQUIRE(QTest::qWaitFor([&]() { return editor.GetNavigation().IsChoosing(); }));
    QTest::keyClick(filterOrNull, Qt::Key_Escape);
    CHECK(host.GetSnapshot().Identity == identity);
}

TEST_CASE("Pending navigation cannot publish after caret binding context or text changes",
          "[editor][code-navigation][assistance]")
{
    MemoryCodeDocument host("// hold-navigation\nfloat Value() { return 1; }\n");
    CodeEditor editor;
    CodeDocumentController document(editor);
    document.Bind(&host);
    editor.SetLanguage(CodeLanguage::Slang);
    CodeAssistance assistance(editor, document);
    QTemporaryDir temporary;
    QObject::connect(&assistance, &CodeAssistance::ContextRequested, &editor, [&]() {
        assistance.SetContext(QString::fromUtf8(LUDUS_TEST_PYTHON),
                              temporary.path(),
                              QUrl::fromLocalFile(temporary.filePath(QStringLiteral("unit.slang"))).toString(),
                              {},
                              {},
                              {QString::fromUtf8(LUDUS_SLANG_FIXTURE)});
    });
    editor.show();
    editor.setFocus();
    editor.moveCursor(QTextCursor::End);
    assistance.RequestNavigation(CodeNavigationKind::Definition);
    QTest::qWait(150);
    SECTION("Caret changed")
    {
        editor.moveCursor(QTextCursor::Start);
    }
    SECTION("Binding changed")
    {
        ++host.Session;
        document.Synchronize();
    }
    SECTION("Context changed")
    {
        assistance.ClearContext();
    }
    SECTION("Text changed")
    {
        editor.insertPlainText(QStringLiteral("// changed"));
    }
    const int32 position = editor.textCursor().position();
    assistance.RequestNavigation(CodeNavigationKind::References); // peer releases obsolete definition first
    QTest::qWait(150);
    CHECK(editor.textCursor().position() == position);
    CHECK(editor.GetNavigation().IsChoosing() == false);
    CHECK(editor.textCursor().selectedText() != QStringLiteral("Value"));
}
#endif

#if !defined(Q_OS_WASM)
TEST_CASE("Native Slang resolves authored symbols references and generated API definitions",
          "[editor][code-navigation][slang-native]")
{
    const QString server = qEnvironmentVariable("LUDUS_TEST_SLANGD");
    if (server.isEmpty() == true)
    {
        SKIP("Set LUDUS_TEST_SLANGD for compiler-backed navigation acceptance.");
    }
    const QString prefix = QStringLiteral("struct SceneContext { float Exposure; };\n");
    const QString source = QStringLiteral(
        "// Unicode: \U0001f600\nfloat Value() { return 1; }\nfloat Main(SceneContext scene) { return Value(); }\n"
        "float Twice(float amount) { return amount * 2; }\nfloat Use() { return Twice(3); }\n");
    MemoryCodeDocument host(source.toUtf8());
    CodeEditor editor;
    CodeDocumentController document(editor);
    document.Bind(&host);
    editor.SetLanguage(CodeLanguage::Slang);
    CodeAssistance assistance(editor, document);
    QTemporaryDir temporary;
    QFile unit(temporary.filePath(QStringLiteral("unit.slang")));
    REQUIRE(unit.open(QIODevice::WriteOnly) == true);
    REQUIRE(unit.write((prefix + source).toUtf8()) > 0);
    unit.close();
    QObject::connect(&assistance, &CodeAssistance::ContextRequested, &editor, [&]() {
        assistance.SetContext(server, temporary.path(), QUrl::fromLocalFile(unit.fileName()).toString(), prefix, {});
    });
    editor.resize(900, 480);
    editor.show();
    editor.setFocus();
    QTextCursor cursor(editor.document());
    cursor.setPosition(static_cast<int32>(source.lastIndexOf(QStringLiteral("Value"))) + 2);
    editor.setTextCursor(cursor);
    assistance.RequestNavigation(CodeNavigationKind::Definition);
    REQUIRE(
        QTest::qWaitFor([&]() { return editor.textCursor().selectedText().contains(QStringLiteral("Value")); }, 15000));
    CHECK(editor.textCursor().blockNumber() == 1);
    CHECK(host.CanUndo() == false);
    // slangd's semantic tokens color authored names after the astral character on
    // the first line; the generated prefix's names never reach the view.
    const auto hasToken = [&editor, &source](const QString& name, CodeSyntaxRole role) {
        for (const CodeSyntaxToken& token : editor.GetSemanticTokens())
        {
            if (token.GetRole() == role &&
                QStringView(source).sliced(token.GetStart(), token.GetEnd() - token.GetStart()) == name)
            {
                return true;
            }
        }
        return false;
    };
    REQUIRE(QTest::qWaitFor([&]() { return hasToken(QStringLiteral("Value"), CodeSyntaxRole::Function); }, 15000));
    CHECK(hasToken(QStringLiteral("SceneContext"), CodeSyntaxRole::Type) == true);
    CHECK(hasToken(QStringLiteral("scene"), CodeSyntaxRole::Parameter) == true);
    // Inlay hints name the parameter an argument binds.
    // slangd sends none until it has read its configuration, then asks for a refresh.
    const int32 argument = static_cast<int32>(source.lastIndexOf(QStringLiteral("3)")));
    REQUIRE(QTest::qWaitFor(
        [&]() {
            for (const CodeInlayHint& hint : editor.GetInlayHints())
            {
                if (hint.Position == argument && hint.Kind == CodeInlayHintKind::Parameter &&
                    hint.Label.startsWith(QStringLiteral("amount")) == true)
                {
                    return true;
                }
            }
            return false;
        },
        15000));
    const QString assistanceCapture = qEnvironmentVariable("LUDUS_NAVIGATION_CAPTURE_DIR");
    if (assistanceCapture.isEmpty() == false)
    {
        // Semantic colors and inlay hints from the real server, for visual acceptance.
        QTest::qWait(500);
        REQUIRE(QDir().mkpath(assistanceCapture) == true);
        REQUIRE(editor.grab().save(QDir(assistanceCapture).filePath(QStringLiteral("assistance.png"))) == true);
    }
    assistance.RequestNavigation(CodeNavigationKind::Symbols);
    REQUIRE(QTest::qWaitFor([&]() { return editor.GetNavigation().IsChoosing(); }, 15000));
    QListWidget* resultsOrNull = editor.findChild<QListWidget*>(QStringLiteral("codeNavigationResults"));
    REQUIRE(resultsOrNull != nullptr);
    REQUIRE(resultsOrNull->count() >= 2);
    const QString capture = qEnvironmentVariable("LUDUS_NAVIGATION_CAPTURE_DIR");
    if (capture.isEmpty() == false)
    {
        REQUIRE(QDir().mkpath(capture) == true);
        REQUIRE(editor.grab().save(QDir(capture).filePath(QStringLiteral("source.png"))) == true);
        REQUIRE(resultsOrNull->parentWidget()->grab().save(QDir(capture).filePath(QStringLiteral("symbols.png"))) ==
                true);
    }
    editor.GetNavigation().Dismiss();
    editor.setFocus();
    cursor.setPosition(static_cast<int32>(source.lastIndexOf(QStringLiteral("Value"))) + 2);
    editor.setTextCursor(cursor);
    QSignalSpy referenceStatus(&assistance, &CodeAssistance::StatusChanged);
    assistance.RequestNavigation(CodeNavigationKind::References);
    REQUIRE(QTest::qWaitFor(
        [&]() {
            return editor.GetNavigation().IsChoosing() == true ||
                   (referenceStatus.isEmpty() == false &&
                    referenceStatus.last().first().toString().contains(QStringLiteral("does not support")) == true);
        },
        15000));
    if (editor.GetNavigation().IsChoosing() == true)
    {
        CHECK(resultsOrNull->count() >= 1);
        editor.GetNavigation().Dismiss();
    }
    else
    {
        for (QAction* action : editor.GetNavigation().GetActions())
        {
            if (action->text() == QStringLiteral("Find References"))
            {
                CHECK(action->isEnabled() == false);
            }
        }
    }
    editor.setFocus();
    cursor.setPosition(static_cast<int32>(source.indexOf(QStringLiteral("SceneContext"))) + 2);
    editor.setTextCursor(cursor);
    class DefinitionViewHost final : public CodeNavigationViewHost
    {
    public:
        CodeNavigation* OpenNavigationTarget(const CodeNavigationTarget& target) override
        {
            Destination = target;
            Preview.setPlainText(target.Text);
            return &Preview.GetNavigation();
        }

        CodeNavigation* ActivateNavigationView(CodeNavigation* viewOrNull, const QString&) override
        {
            return viewOrNull;
        }

        CodeNavigationTarget Destination;
        CodeEditor Preview;
    };
    DefinitionViewHost views;
    editor.GetNavigation().SetViewHost(&views);
    assistance.RequestNavigation(CodeNavigationKind::Definition);
    REQUIRE(QTest::qWaitFor([&]() { return views.Destination.IsReadOnly == true; }, 15000));
    CHECK(views.Destination.Text.contains(prefix) == true);
    CHECK(views.Preview.textCursor().selectedText() == QStringLiteral("SceneContext"));
    editor.GetNavigation().SetViewHost(nullptr);
    CHECK(host.GetState().Text == source.toUtf8());
    CHECK(host.CanUndo() == false);
}
#endif

namespace
{
/// The foreground of the character at `position` in the editor's document, as its highlighter set it.
QColor GetForeground(const CodeEditor& editor, int position)
{
    const QTextBlock block = editor.document()->findBlock(position);
    const int offset = position - block.position();
    for (const QTextLayout::FormatRange& range : block.layout()->formats())
    {
        if (offset >= range.start && offset < range.start + range.length)
        {
            return range.format.foreground().color();
        }
    }
    return {};
}
} // namespace

TEST_CASE("A large hosted source colors visible code before the event loop runs", "[editor][text][history]")
{
    constexpr int32 SOURCE_LINES = 5000;
    const QByteArray line = QByteArrayLiteral("void Paint();\n");
    const QByteArray text = line.repeated(SOURCE_LINES);
    CodeEditor editor;
    editor.resize(900, 640);
    editor.SetLanguage(CodeLanguage::Cpp);
    MemoryCodeDocument document(text);
    CodeDocumentController controller(editor);
    SECTION("The source is bound before the editor is shown")
    {
        controller.Bind(&document);
        editor.show();
    }
    SECTION("The view replaces its binding while already visible")
    {
        MemoryCodeDocument previous(QByteArrayLiteral("void Previous();\n"));
        controller.Bind(&previous);
        editor.show();
        editor.moveCursor(QTextCursor::End);
        controller.Bind(&document);
    }
    CHECK(editor.textCursor().position() == 0);
    CHECK(editor.document()->blockCount() == SOURCE_LINES + 1);
    CHECK(GetForeground(editor, 0).isValid() == true);
    CHECK(GetForeground(editor, static_cast<int32>(line.size())).isValid() == true);
    CHECK(document.GetState().Text == text);
    CHECK(document.CanUndo() == false);
}

TEST_CASE("LUSL sources color their keywords and fixed-width types", "[editor][text][lusl]")
{
    CodeEditor editor;
    editor.setPlainText(QStringLiteral("concept Opaque<T> = true;\nstruct Light\n{\n    float32x3 Color;\n};\n"));
    editor.SetLanguage(CodeLanguage::Lusl);
    const QString text = editor.toPlainText();
    const QColor conceptKeyword = GetForeground(editor, static_cast<int>(text.indexOf(QStringLiteral("concept"))));
    const QColor structure = GetForeground(editor, static_cast<int>(text.indexOf(QStringLiteral("struct"))));
    const QColor vector = GetForeground(editor, static_cast<int>(text.indexOf(QStringLiteral("float32x3"))));
    const QColor light = GetForeground(editor, static_cast<int>(text.indexOf(QStringLiteral("Light"))));
    // `concept` is a LUSL keyword the Slang lexer does not know.
    CHECK(conceptKeyword.isValid() == true);
    CHECK(conceptKeyword == structure);
    CHECK(vector.isValid() == true);
    CHECK(vector != structure);
    // A name after `struct` is a declared type.
    CHECK(light == vector);
    editor.SetLanguage(CodeLanguage::Slang);
    CHECK(GetForeground(editor, static_cast<int>(text.indexOf(QStringLiteral("concept")))) != structure);
}

TEST_CASE("LUSL formats in process as one undoable edit", "[editor][text][lusl]")
{
    CodeEditor editor;
    MemoryCodeDocument document(QByteArrayLiteral("static const uint32 COUNT=4;\n"));
    CodeDocumentController controller(editor);
    controller.Bind(&document);
    editor.SetLanguage(CodeLanguage::Lusl);
    QObject::connect(&editor, &CodeEditor::UndoRequested, &controller, [&]() {
        if (document.Undo() == true)
        {
            controller.Synchronize();
            controller.RestoreSelection(document.GetState().Selection);
        }
    });
    CHECK(FormatLuslDocument(controller) == QStringLiteral("Source formatted; Save publishes the draft."));
    CHECK(document.GetState().Text == QByteArrayLiteral("static const uint32 COUNT = 4;\n"));
    CHECK(editor.toPlainText() == QStringLiteral("static const uint32 COUNT = 4;\n"));
    CHECK(FormatLuslDocument(controller) == QStringLiteral("Source is already formatted."));
    editor.Undo();
    CHECK(document.GetState().Text == QByteArrayLiteral("static const uint32 COUNT=4;\n"));

    MemoryCodeDocument broken(QByteArrayLiteral("/* unterminated\n"));
    controller.Bind(&broken);
    CHECK(FormatLuslDocument(controller).contains(QStringLiteral("source was retained")) == true);
    CHECK(broken.GetState().Text == QByteArrayLiteral("/* unterminated\n"));
}

TEST_CASE("LUSL editor and CLI agree on protected code and documentation", "[editor][text][lusl][formatter]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString name = QStringLiteral("comments.lusl");
    const QString path = project.filePath(name);
    const QByteArray draft = QByteArrayLiteral("/// A brief\n/// description.\n/// @param x input\n"
                                               "void F(uint32 x){\n// lusl-format skip\n  x= 1;\nx=2;// result\n}\n");
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(draft) == draft.size());
    file.close();
    CodeEditor editor;
    MemoryCodeDocument document(draft);
    CodeDocumentController controller(editor);
    controller.Bind(&document);
    editor.SetLanguage(CodeLanguage::Lusl);
    LuslFormatCache cache;
    const auto format = [&]() { return FormatLuslDocument(controller, project.path(), path, cache); };
    REQUIRE(format().contains(QStringLiteral("Source formatted")) == true);
    CHECK(document.GetState().Text == QByteArrayLiteral("/// A brief description.\n///\n/// @param x input\n"
                                                        "void F(uint32 x)\n{\n    // lusl-format skip\n  x= 1;\n"
                                                        "    x = 2;  // result\n}\n"));
    CHECK(format() == QStringLiteral("Source is already formatted."));
    const QString program = qEnvironmentVariable("LUDUS_LUSLC");
    if (program.isEmpty() == false)
    {
        QProcess headless;
        headless.start(program, {QStringLiteral("format"), QStringLiteral("--root"), project.path(), name});
        REQUIRE(headless.waitForFinished() == true);
        REQUIRE(headless.exitCode() == 0);
        CHECK(headless.readAllStandardOutput() == document.GetState().Text);
    }
    REQUIRE(document.Undo() == true);
    CHECK(document.GetState().Text == draft);
    MemoryCodeDocument broken(QByteArrayLiteral("// lusl-format off\nx=0;"));
    controller.Bind(&broken);
    CHECK(format().contains(QStringLiteral("lusl-format on")) == true);
    CHECK(broken.GetState().Text == QByteArrayLiteral("// lusl-format off\nx=0;"));
    CHECK(broken.CanUndo() == false);
}

TEST_CASE("LUSL editor and luslc share style origins and revalidate the authored path", "[editor][text][lusl][style]")
{
    namespace language = ludus::tooling::shader_language;
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    REQUIRE(QDir(project.path()).mkpath(QStringLiteral("Shaders/Water")) == true);
    const QString relative = QStringLiteral("Shaders/Water/Foam.lusl");
    const QString path = project.filePath(relative);
    const auto write = [&project](const QString& name, const QByteArray& bytes) {
        QFile file(project.filePath(name));
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        REQUIRE(file.write(bytes) == bytes.size());
    };
    write(QStringLiteral(".clang-format"), QByteArrayLiteral("ColumnLimit: 140\nIndentWidth: 4\n"));
    write(QStringLiteral(".lusl-format"), QByteArrayLiteral("BasedOnStyle: InheritClangFormat\nColumnLimit: 120\n"));
    write(QStringLiteral("Shaders/Water/.lusl-format"), QByteArrayLiteral("BasedOnStyle: InheritParentConfig\n"));
    const QByteArray draft = QByteArrayLiteral("void Test(){return;}\n");
    CodeEditor editor;
    MemoryCodeDocument document(draft);
    CodeDocumentController controller(editor);
    controller.Bind(&document);
    editor.SetLanguage(CodeLanguage::Lusl);
    LuslFormatCache cache;
    const auto format = [&]() { return FormatLuslDocument(controller, project.path(), path, cache); };
    // The source is still virtual. The authored path determines the ancestor chain.
    REQUIRE(format().contains(QStringLiteral("Source formatted")) == true);
    CHECK(document.GetState().Text.contains("    return;") == true);
    REQUIRE(cache.StyleOrNull.Get() != nullptr);
    const language::FormatStyle& style = *cache.StyleOrNull;
    const Sha256Digest first = style.Revision;
    const QString parent = QStringLiteral("Shaders/.lusl-format");
    write(parent, QByteArrayLiteral("BasedOnStyle: InheritParentConfig\nIndentWidth: 2\n"));
    REQUIRE(format().contains(QStringLiteral("Source formatted")) == true);
    CHECK(style.Revision != first);
    CHECK(document.GetState().Text == QByteArrayLiteral("void Test()\n{\n  return;\n}\n"));
    write(relative, draft);
    const QString program = qEnvironmentVariable("LUDUS_LUSLC");
    if (program.isEmpty() == false)
    {
        QProcess headless;
        headless.start(program,
                       {QStringLiteral("format"),
                        QStringLiteral("--root"),
                        project.path(),
                        QStringLiteral("--show-style"),
                        relative});
        REQUIRE(headless.waitForFinished() == true);
        REQUIRE(headless.exitCode() == 0);
        const QByteArray report = headless.readAllStandardOutput();
        for (const language::StyleProperty& property : style.Properties)
        {
            const QByteArray row = QByteArray(property.Path.GetData()) + ':' +
                                   QByteArray::number(static_cast<qulonglong>(property.Line)) + ": " +
                                   property.Key.GetData() + " = " + property.Value.GetData() + '\n';
            CHECK(report.contains(row) == true);
        }
        headless.start(program, {QStringLiteral("format"), QStringLiteral("--root"), project.path(), relative});
        REQUIRE(headless.waitForFinished() == true);
        REQUIRE(headless.exitCode() == 0);
        CHECK(headless.readAllStandardOutput() == document.GetState().Text);
    }
    const Sha256Digest second = style.Revision;
    write(parent, QByteArrayLiteral("BasedOnStyle: InheritParentConfig\nIndentWidth: 3\n"));
    REQUIRE(format().contains(QStringLiteral("Source formatted")) == true);
    CHECK(style.Revision != second);
    const QByteArray accepted = document.GetState().Text;
    CHECK(accepted.contains("   return;") == true);
    write(parent, QByteArrayLiteral("IndentWidht: 2\n"));
    const QString error = format();
    CHECK(error.contains(QStringLiteral("Shaders/.lusl-format:1")) == true);
    CHECK(error.contains(QStringLiteral("IndentWidth")) == true);
    CHECK(document.GetState().Text == accepted);
    REQUIRE(QFile::remove(project.filePath(parent)) == true);
    REQUIRE(format().contains(QStringLiteral("Source formatted")) == true);
    CHECK(style.Revision == first);
}
