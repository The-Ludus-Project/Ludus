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
    switch (inoutDocument.ApplyWhitespaceEdits(capture.Identity,
                                               {edits.constData(), static_cast<usize>(edits.size())},
                                               true))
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

ShaderStyleResolution ResolveShaderFormatStyle(const QString& projectRoot,
                                               const QString& sourcePath,
                                               language::ShaderDialect dialect,
                                               LuslFormatCache& inoutCache)
{
    ShaderStyleResolution resolution;
    if (inoutCache.StyleOrNull.Get() == nullptr)
    {
        inoutCache.StyleOrNull.Reset(new (std::nothrow) language::FormatStyle);
        if (inoutCache.StyleOrNull.Get() == nullptr)
        {
            resolution.Message = QStringLiteral("Shader formatting needs more memory. Free memory and retry.");
            return resolution;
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
            resolution.Message =
                QStringLiteral("Reopen the project folder to resolve shader formatting. The source was retained.");
            return resolution;
        }
        path = QDir(projectRoot).relativeFilePath(sourcePath).toUtf8();
    }
    const Sha256Digest previous = style.Revision;
    const language::Status status =
        language::ResolveFormatStyle(root, {path.constData(), static_cast<usize>(path.size())}, dialect, style);
    resolution.IsReady = status == language::Status::Ready;
    resolution.IsNewRevision = previous != style.Revision;
    if (style.Diagnostics.IsEmpty() == false)
    {
        const language::StyleProperty& first = style.Diagnostics[0];
        resolution.Message =
            QStringLiteral("%1:%2 %3. %4")
                .arg(QString::fromUtf8(first.Path.GetData()))
                .arg(first.Line)
                .arg(QString::fromUtf8(first.Key.GetData()), QString::fromUtf8(first.Repair.GetData()));
    }
    if (resolution.IsReady == false)
    {
        resolution.Message = QStringLiteral("Shader formatting failed. The source was retained. %1")
                                 .arg(resolution.Message.isEmpty() == true ? QStringLiteral("Free memory and retry.")
                                                                           : resolution.Message);
    }
    return resolution;
}

namespace
{
/// Resolve the project style, run `format` with it and add a style warning once per revision.
template <typename Format>
QString FormatResolved(const CodeDocumentController& document,
                       const QString& projectRoot,
                       const QString& sourcePath,
                       LuslFormatCache& inoutCache,
                       const Format& format)
{
    if (document.IsBound() == false)
    {
        return QStringLiteral("Open a LUSL source to format it.");
    }
    const ShaderStyleResolution resolution =
        ResolveShaderFormatStyle(projectRoot, sourcePath, language::ShaderDialect::Lusl, inoutCache);
    if (resolution.IsReady == false)
    {
        return resolution.Message;
    }
    const QString outcome = format(*inoutCache.StyleOrNull);
    return resolution.Message.isEmpty() == true || resolution.IsNewRevision == false
               ? outcome
               : outcome + QLatin1Char(' ') + resolution.Message;
}
} // namespace

QString FormatLuslDocument(CodeDocumentController& inoutDocument,
                           const QString& projectRoot,
                           const QString& sourcePath,
                           LuslFormatCache& inoutCache)
{
    return FormatResolved(
        inoutDocument,
        projectRoot,
        sourcePath,
        inoutCache,
        [&inoutDocument](const language::FormatStyle& style) { return FormatWhole(inoutDocument, style); });
}

QString FormatLuslSelection(CodeEditor& inoutEditor,
                            CodeDocumentController& inoutDocument,
                            const QString& projectRoot,
                            const QString& sourcePath,
                            LuslFormatCache& inoutCache)
{
    return FormatResolved(inoutDocument,
                          projectRoot,
                          sourcePath,
                          inoutCache,
                          [&inoutEditor, &inoutDocument](const language::FormatStyle& style) {
                              return FormatSelected(inoutEditor, inoutDocument, style);
                          });
}
} // namespace ludus::editor
