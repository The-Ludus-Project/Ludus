#include "internal/code_format_repair.h"

#include "internal/code_editor.h"
#include "internal/code_text.h"

#include <ludus/foundation/base/core.h>

#include <QAction>
#include <QList>
#include <QMenu>
#include <QPointer>
#include <QTextCursor>
#include <QTextDocument>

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
} // namespace

void ShowCodeFormatRepair(CodeEditor& inoutEditor,
                          CodeDocumentController& inoutDocument,
                          const CodeFormatRepair& repair)
{
    QMenu* menu = new QMenu(&inoutEditor);
    menu->setObjectName(QStringLiteral("codeEditorFormatRepair"));
    menu->setAttribute(Qt::WA_DeleteOnClose);
    QAction* reason = menu->addAction(repair.Reason);
    reason->setObjectName(QStringLiteral("codeEditorFormatRepairReason"));
    reason->setEnabled(false);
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
    // Syntax colors also report a change, so compare the text revision.
    const int32 revision = inoutEditor.document()->revision();
    QObject::connect(inoutEditor.document(), &QTextDocument::contentsChanged, menu, [menu, editor, revision]() {
        if (editor->document()->revision() != revision)
        {
            menu->close();
        }
    });
    menu->popup(inoutEditor.viewport()->mapToGlobal(inoutEditor.cursorRect().bottomLeft()));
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
