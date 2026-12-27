#include "internal/lusl_formatting.h"

#include <ludus/foundation/base/core.h>

#include <ludus/tooling/shader_language/format_style.hpp>
#include <ludus/tooling/shader_language/formatter.hpp>

#include "internal/code_document_controller.h"
#include "internal/code_editor.h"
#include "internal/code_format_repair.h"

#include <QByteArray>
#include <QDir>
#include <QList>

#include <new>
#include <string_view>

namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace language = tooling::shader_language;

/// Resolve the project style for the authored path. Returns a repair message on failure, or an
/// empty string; `outNotice` receives a style warning to show once per style revision.
QString
ResolveStyle(const QString& projectRoot, const QString& sourcePath, LuslFormatCache& inoutCache, QString& outNotice)
{
    if (inoutCache.StyleOrNull.Get() == nullptr)
    {
        inoutCache.StyleOrNull.Reset(new (std::nothrow) language::FormatStyle);
        if (inoutCache.StyleOrNull.Get() == nullptr)
        {
            return QStringLiteral("Shader formatting needs more memory. Free memory and retry.");
        }
    }
    language::FormatStyle& style = *inoutCache.StyleOrNull;
    filesystem::Directory root;
    QByteArray path;
    if (sourcePath.isEmpty() == false)
    {
        const QByteArray native = projectRoot.toUtf8();
        if (native.isEmpty() == true ||
            root.Open({native.constData(), static_cast<usize>(native.size())}).Succeeded() == false)
        {
            return QStringLiteral("Reopen the project folder to resolve shader formatting. The source was retained.");
        }
        path = QDir(projectRoot).relativeFilePath(sourcePath).toUtf8();
    }
    const Sha256Digest previous = style.Revision;
    const language::Status status = language::ResolveFormatStyle(root,
                                                                 {path.constData(), static_cast<usize>(path.size())},
                                                                 language::ShaderDialect::Lusl,
                                                                 style);
    QString diagnostic;
    if (style.Diagnostics.IsEmpty() == false)
    {
        const language::StyleProperty& first = style.Diagnostics[0];
        diagnostic = QStringLiteral("%1:%2 %3. %4")
                         .arg(QString::fromUtf8(first.Path.GetData()))
                         .arg(first.Line)
                         .arg(QString::fromUtf8(first.Key.GetData()), QString::fromUtf8(first.Repair.GetData()));
    }
    if (status != language::Status::Ready)
    {
        if (diagnostic.isEmpty() == true)
        {
            diagnostic = QStringLiteral("Free memory and retry.");
        }
        return QStringLiteral("Shader formatting failed. The source was retained. %1").arg(diagnostic);
    }
    outNotice = previous == style.Revision ? QString() : diagnostic;
    return {};
}

QString DescribeFailure(const language::FormatResult& result)
{
    const QString reason = result.Diagnostics.IsEmpty() == true
                               ? QStringLiteral("it does not lex")
                               : QString::fromUtf8(result.Diagnostics[0].Message.GetData(),
                                                   static_cast<isize>(result.Diagnostics[0].Message.GetSize()));
    return QStringLiteral("LUSL could not format this source (%1); the source was retained. Fix the error and "
                          "format again.")
        .arg(reason);
}

/// Publish the formatter's edits as one undo step and describe the outcome.
QString Publish(CodeDocumentController& inoutDocument,
                const CodeTextCapture& capture,
                const language::FormatResult& result,
                const QString& subject)
{
    if (result.Edits.IsEmpty() == true)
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
    switch (inoutDocument.ApplyWhitespaceEdits(capture.Identity, {edits.constData(), static_cast<usize>(edits.size())}))
    {
        case CodeEditStatus::Ok:
            return QStringLiteral("%1 formatted; Save publishes the draft.").arg(subject);
        case CodeEditStatus::Capacity:
            return QStringLiteral("The formatted source would exceed the file limit; the source was retained.");
        case CodeEditStatus::Conflict:
            return QStringLiteral("Formatting was rejected because the source changed; the source was retained.");
        case CodeEditStatus::InvalidText:
            return QStringLiteral("Formatting was rejected because it would change more than whitespace; the source "
                                  "was retained. Report this source as a formatter defect.");
        case CodeEditStatus::Unavailable:
            return QStringLiteral("This source is read-only. Open the editable source to format it.");
    }
    LUDUS_UNREACHABLE();
}

QString FormatWhole(CodeDocumentController& inoutDocument, const language::FormatStyle& style)
{
    const CodeTextCapture capture = inoutDocument.Capture();
    language::FormatResult result;
    if (language::FormatSource({capture.Text.constData(), static_cast<usize>(capture.Text.size())}, style, result) !=
        language::Status::Ready)
    {
        return DescribeFailure(result);
    }
    return Publish(inoutDocument, capture, result, QStringLiteral("Source"));
}

QString
FormatSelected(CodeEditor& inoutEditor, CodeDocumentController& inoutDocument, const language::FormatStyle& style)
{
    const CodeTextCapture capture = inoutDocument.Capture();
    const QList<CodeTextSelection> selections = inoutDocument.CaptureSelectionSet();
    QList<language::FormatSpan> spans;
    spans.reserve(selections.size());
    bool hasSelection = false;
    for (const CodeTextSelection& selection : selections)
    {
        const usize low = qMin(selection.AnchorBytes, selection.CaretBytes);
        const usize high = qMax(selection.AnchorBytes, selection.CaretBytes);
        spans.append(language::FormatSpan{ .Offset = low, .Size = high - low });
        hasSelection = hasSelection == true || low != high;
    }
    language::FormatRefusal refusal;
    language::FormatResult result;
    const language::Status status =
        language::FormatSelections({capture.Text.constData(), static_cast<usize>(capture.Text.size())},
                                   style,
                                   {spans.constData(), static_cast<usize>(spans.size())},
                                   refusal,
                                   result);
    if (refusal.Reason != language::FormatRefusalReason::None)
    {
        const std::string_view reason = language::DescribeFormatRefusal(refusal.Reason);
        const auto select = [](const language::FormatSpan& span) {
            return CodeTextSelection{ .AnchorBytes = span.Offset, .CaretBytes = span.Offset + span.Size };
        };
        const CodeFormatRepair repair
        {
            .Capture = capture,
            .Reason = QString::fromUtf8(reason.data(), static_cast<isize>(reason.size())),
            .SelectionIndex = refusal.SelectionIndex,
            .Statement = select(refusal.Statement),
            .Declaration = select(refusal.Declaration),
        };
        ShowCodeFormatRepair(inoutEditor, inoutDocument, repair);
        return repair.Reason;
    }
    if (status != language::Status::Ready)
    {
        return DescribeFailure(result);
    }
    return Publish(inoutDocument,
                   capture,
                   result,
                   hasSelection == true ? QStringLiteral("Selection") : QStringLiteral("Statement"));
}
} // namespace

QString DescribeRangeFormatting(CodeLanguage language)
{
    return language == CodeLanguage::Lusl
               ? QString()
               : QStringLiteral("It formats LUSL shaders. Use Format Document for this source.");
}

LuslFormatCache::LuslFormatCache() noexcept = default;
LuslFormatCache::~LuslFormatCache() = default;

QString FormatLuslDocument(CodeDocumentController& inoutDocument)
{
    LuslFormatCache cache;
    return FormatLuslDocument(inoutDocument, {}, {}, cache);
}

QString FormatLuslDocument(CodeDocumentController& inoutDocument,
                           const QString& projectRoot,
                           const QString& sourcePath,
                           LuslFormatCache& inoutCache)
{
    if (inoutDocument.IsBound() == false)
    {
        return QStringLiteral("Open a LUSL source to format it.");
    }
    QString notice;
    const QString failure = ResolveStyle(projectRoot, sourcePath, inoutCache, notice);
    if (failure.isEmpty() == false)
    {
        return failure;
    }
    const QString outcome = FormatWhole(inoutDocument, *inoutCache.StyleOrNull);
    return notice.isEmpty() == true ? outcome : outcome + QLatin1Char(' ') + notice;
}

QString FormatLuslSelection(CodeEditor& inoutEditor,
                            CodeDocumentController& inoutDocument,
                            const QString& projectRoot,
                            const QString& sourcePath,
                            LuslFormatCache& inoutCache)
{
    if (inoutDocument.IsBound() == false)
    {
        return QStringLiteral("Open a LUSL source to format it.");
    }
    QString notice;
    const QString failure = ResolveStyle(projectRoot, sourcePath, inoutCache, notice);
    if (failure.isEmpty() == false)
    {
        return failure;
    }
    const QString outcome = FormatSelected(inoutEditor, inoutDocument, *inoutCache.StyleOrNull);
    return notice.isEmpty() == true ? outcome : outcome + QLatin1Char(' ') + notice;
}
} // namespace ludus::editor
