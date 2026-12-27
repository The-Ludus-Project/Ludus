#include "internal/code_format_repair.h"

#include "internal/code_editor.h"
#include "internal/code_text.h"

#include <ludus/foundation/base/core.h>

#include <QAction>
#include <QList>
#include <QMenu>
#include <QPoint>
#include <QPointer>
#include <QString>
#include <QTextCursor>
#include <QTextDocument>
#include <QWidget>

namespace ludus::editor
{
namespace
{
using namespace foundation;

/// Select `extent` in place of the refused selection. Cursors inside it are part of it now.
void ReplaceSelection(CodeDocumentController& inoutDocument, usize selectionIndex, CodeTextSelection extent)
{
    const QList<CodeTextSelection> current = inoutDocument.CaptureSelectionSet();
    QList<CodeTextSelection> selections;
    selections.reserve(current.size());
    // The primary cursor moves to the repaired code, where the user is looking.
    selections.append(extent);
    for (isize index = 0; index < current.size(); ++index)
    {
        const CodeTextSelection& selection = current.at(index);
        const usize low = qMin(selection.AnchorBytes, selection.CaretBytes);
        const usize high = qMax(selection.AnchorBytes, selection.CaretBytes);
        const bool isOutside = high < extent.AnchorBytes || low > extent.CaretBytes;
        if (static_cast<usize>(index) != selectionIndex && isOutside == true)
        {
            // The rest stay ascending; only the former primary can be out of place.
            isize place = 1;
            while (place < selections.size() && selections.at(place).AnchorBytes < low)
            {
                ++place;
            }
            selections.insert(place, selection);
        }
    }
    inoutDocument.RestoreSelectionSet({selections.constData(), static_cast<usize>(selections.size())});
}

/// Below the statement the repair would format, so its highlight stays visible, or below the caret.
[[nodiscard]] QPoint FindMenuPosition(const CodeEditor& editor, const CodeFormatRepair& repair)
{
    const QPoint caret = editor.cursorRect().bottomLeft();
    int32 end = 0;
    if (repair.Statement.AnchorBytes >= repair.Statement.CaretBytes ||
        GetCodeCursorPosition(repair.Capture.Text, repair.Statement.CaretBytes, end) == false)
    {
        return caret;
    }
    QTextCursor last(editor.document());
    last.setPosition(end);
    const int32 bottom = editor.cursorRect(last).bottom();
    return bottom > caret.y() && bottom < editor.viewport()->height() ? QPoint(caret.x(), bottom) : caret;
}
} // namespace

void ShowCodeFormatRepair(CodeEditor& inoutEditor,
                          CodeDocumentController& inoutDocument,
                          const CodeFormatRepair& repair)
{
    QMenu* menu = new QMenu(&inoutEditor);
    menu->setObjectName(QStringLiteral("codeEditorFormatRepair"));
    menu->setAttribute(Qt::WA_DeleteOnClose);
    // One sentence per line keeps the cause and its repair readable on a narrow screen.
    for (const QString& sentence :
         QString(repair.Reason).replace(QStringLiteral(". "), QStringLiteral(".\n")).split(QLatin1Char('\n')))
    {
        QAction* reason = menu->addAction(QString(sentence).replace(QLatin1Char('&'), QStringLiteral("&&")));
        reason->setObjectName(QStringLiteral("codeEditorFormatRepairReason"));
        reason->setEnabled(false);
    }
    menu->addSeparator();

    const QPointer<CodeDocumentController> document(&inoutDocument);
    CodeEditor* editor = &inoutEditor;
    const auto addRepair = [&](const QString& label, const QString& name, CodeTextSelection extent) {
        int32 start = 0;
        int32 end = 0;
        if (extent.AnchorBytes >= extent.CaretBytes ||
            GetCodeCursorPosition(repair.Capture.Text, extent.AnchorBytes, start) == false ||
            GetCodeCursorPosition(repair.Capture.Text, extent.CaretBytes, end) == false)
        {
            return;
        }
        QAction* action = menu->addAction(label);
        action->setObjectName(name);
        QTextCursor highlight(inoutEditor.document());
        highlight.setPosition(start);
        highlight.setPosition(end, QTextCursor::KeepAnchor);
        QObject::connect(action, &QAction::hovered, editor, [editor, highlight]() {
            editor->SetProposedRange(highlight);
        });
        const CodeDocumentIdentity identity = repair.Capture.Identity;
        const usize selectionIndex = repair.SelectionIndex;
        QObject::connect(action, &QAction::triggered, editor, [editor, document, identity, selectionIndex, extent]() {
            if (document.isNull() == true || document->Capture().Identity != identity)
            {
                Q_EMIT editor->UnavailableCommandRequested(
                    QStringLiteral("The source changed. Run Format Selection or Statement again."));
                return;
            }
            ReplaceSelection(*document, selectionIndex, extent);
            Q_EMIT editor->FormatSelectionRequested();
        });
    };
    addRepair(QStringLiteral("Expand to Statement"), QStringLiteral("codeEditorFormatStatement"), repair.Statement);
    addRepair(QStringLiteral("Select Enclosing Declaration"),
              QStringLiteral("codeEditorFormatDeclaration"),
              repair.Declaration);
    QAction* whole = menu->addAction(QStringLiteral("Format Document"));
    whole->setObjectName(QStringLiteral("codeEditorFormatWhole"));
    QObject::connect(whole, &QAction::hovered, editor, [editor]() { editor->SetProposedRange({}); });
    QObject::connect(whole, &QAction::triggered, editor, &CodeEditor::FormatRequested);

    QObject::connect(menu, &QMenu::aboutToHide, editor, [editor]() { editor->SetProposedRange({}); });
    // Syntax colors arrive on their own and raise the document's revision too, so compare the text.
    const QString text = inoutEditor.toPlainText();
    QObject::connect(inoutEditor.document(), &QTextDocument::contentsChanged, menu, [menu, editor, text]() {
        if (editor->toPlainText() != text)
        {
            menu->close();
        }
    });
    menu->popup(inoutEditor.viewport()->mapToGlobal(FindMenuPosition(inoutEditor, repair)));
    for (QAction* action : menu->actions())
    {
        if (action->isEnabled() == true && action->isSeparator() == false)
        {
            menu->setActiveAction(action);
            break;
        }
    }
}
} // namespace ludus::editor
