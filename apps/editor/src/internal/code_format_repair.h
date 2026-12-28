#pragma once

#include "internal/code_document_controller.h"

#include <ludus/foundation/base/types.h>

#include <QString>

namespace ludus::editor
{
/// Why a selection was not formatted, and the code that would repair it, as UTF-8 boundaries of
/// the captured text. An empty extent is not offered.
struct CodeFormatRepair final
{
    CodeTextCapture Capture;
    QString Reason;
    /// Index into CaptureSelectionSet() of the refused selection.
    foundation::usize SelectionIndex = 0;
    CodeTextSelection Statement;
    CodeTextSelection Declaration;
};

/// Show the reason at the caret with Expand to Statement and Select Enclosing Declaration. The
/// proposed code is highlighted while its command is current. Choosing one selects that code and
/// runs Format Selection or Statement again. The menu closes when the text changes, and a choice
/// made for other text is refused, so the repair never selects code the user was not shown.
/// GUI thread only; the menu belongs to `inoutEditor`.
void ShowCodeFormatRepair(CodeEditor& inoutEditor,
                          CodeDocumentController& inoutDocument,
                          const CodeFormatRepair& repair);
} // namespace ludus::editor
