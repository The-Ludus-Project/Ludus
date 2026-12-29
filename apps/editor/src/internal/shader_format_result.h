#pragma once

#include "internal/code_document_controller.h"
#include "internal/code_format_repair.h"

#include <ludus/tooling/shader_language/formatter.hpp>

#include <QList>
#include <QString>

namespace ludus::editor
{
/// What LUSL and Slang formatting share once the shader library has a result: the selections it takes,
/// the repair it offers and the edit it publishes.

/// The byte ranges of `selections`, in the same order and whichever way each one was made.
[[nodiscard]] QList<tooling::shader_language::FormatSpan> MakeFormatSpans(const QList<CodeTextSelection>& selections);

/// The repair menu's contents for a refused selection of `capture`.
[[nodiscard]] CodeFormatRepair MakeFormatRepair(const CodeTextCapture& capture,
                                                const tooling::shader_language::FormatRefusal& refusal);

/// Why `formatter` could not format, in the words of its first diagnostic.
[[nodiscard]] QString DescribeFormatFailure(const QString& formatter,
                                            const tooling::shader_language::FormatResult& result);

/// Publish a Ready result as one undo step in which every cursor keeps its token.
/// @param subject What was formatted, as the first word of the message.
/// @param outIsAccepted Whether the draft now holds the result, changed or not.
/// @return The status message.
[[nodiscard]] QString PublishFormatResult(CodeDocumentController& inoutDocument,
                                          const CodeTextCapture& capture,
                                          const tooling::shader_language::FormatResult& result,
                                          const QString& subject,
                                          bool& outIsAccepted);

/// "Selection" when any of `selections` holds text, otherwise "Statement".
[[nodiscard]] QString DescribeFormatSubject(const QList<CodeTextSelection>& selections);
} // namespace ludus::editor
