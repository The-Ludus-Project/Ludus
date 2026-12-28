#include "internal/shader_format_result.h"

#include <ludus/foundation/base/core.h>

#include <QtGlobal>

#include <string_view>

namespace ludus::editor
{
using namespace foundation;
namespace language = tooling::shader_language;

QList<language::FormatSpan> MakeFormatSpans(const QList<CodeTextSelection>& selections)
{
    QList<language::FormatSpan> spans;
    spans.reserve(selections.size());
    for (const CodeTextSelection& selection : selections)
    {
        const usize low = qMin(selection.AnchorBytes, selection.CaretBytes);
        const usize high = qMax(selection.AnchorBytes, selection.CaretBytes);
        spans.append(language::FormatSpan{ .Offset = low, .Size = high - low });
    }
    return spans;
}

QString DescribeFormatSubject(const QList<CodeTextSelection>& selections)
{
    for (const CodeTextSelection& selection : selections)
    {
        if (selection.AnchorBytes != selection.CaretBytes)
        {
            return QStringLiteral("Selection");
        }
    }
    return QStringLiteral("Statement");
}

CodeFormatRepair MakeFormatRepair(const CodeTextCapture& capture, const language::FormatRefusal& refusal)
{
    const std::string_view reason = language::DescribeFormatRefusal(refusal.Reason);
    const auto select = [](const language::FormatSpan& span) {
        return CodeTextSelection{ .AnchorBytes = span.Offset, .CaretBytes = span.Offset + span.Size };
    };
    return CodeFormatRepair
    {
        .Capture = capture,
        .Reason = QString::fromUtf8(reason.data(), static_cast<isize>(reason.size())),
        .SelectionIndex = refusal.SelectionIndex,
        .Statement = select(refusal.Statement),
        .Declaration = select(refusal.Declaration),
    };
}

QString DescribeFormatFailure(const QString& formatter, const language::FormatResult& result)
{
    const QString reason = result.Diagnostics.IsEmpty() == true
                               ? QStringLiteral("it does not lex")
                               : QString::fromUtf8(result.Diagnostics[0].Message.GetData(),
                                                   static_cast<isize>(result.Diagnostics[0].Message.GetSize()));
    return QStringLiteral("%1 could not format this source (%2); the source was retained. Fix the error and "
                          "format again.")
        .arg(formatter, reason);
}

QString PublishFormatResult(CodeDocumentController& inoutDocument,
                            const CodeTextCapture& capture,
                            const language::FormatResult& result,
                            const QString& subject,
                            bool& outIsAccepted)
{
    outIsAccepted = result.Edits.IsEmpty();
    if (outIsAccepted == true)
    {
        return QStringLiteral("%1 is already formatted.").arg(subject);
    }
    QList<CodeTextEdit> edits;
    edits.reserve(static_cast<isize>(result.Edits.GetSize()));
    for (const language::FormatEdit& edit : result.Edits)
    {
        edits.append(CodeTextEdit
        {
            .StartBytes = edit.Original.Offset,
            .RemovedBytes = edit.Original.Size,
            .Inserted = {result.Text.GetData() + edit.ReplacementOffset, edit.ReplacementSize},
        });
    }
    const CodeEditStatus status =
        inoutDocument.ApplyWhitespaceEdits(capture.Identity,
                                           {edits.constData(), static_cast<usize>(edits.size())},
                                           true);
    outIsAccepted = status == CodeEditStatus::Ok;
    switch (status)
    {
        case CodeEditStatus::Ok:
            return QStringLiteral("%1 formatted; Save publishes the draft.").arg(subject);
        case CodeEditStatus::Capacity:
            return QStringLiteral("The formatted source would exceed the file limit; the source was retained.");
        case CodeEditStatus::Conflict:
            return QStringLiteral("Formatting was rejected because the source changed; the source was retained.");
        case CodeEditStatus::InvalidText:
            return QStringLiteral("Formatting was rejected because the verified layout could not be mapped; the source "
                                  "was retained. Report this source as a formatter defect.");
        case CodeEditStatus::Unavailable:
            return QStringLiteral("This source is read-only. Open the editable source to format it.");
    }
    LUDUS_UNREACHABLE();
}
} // namespace ludus::editor
