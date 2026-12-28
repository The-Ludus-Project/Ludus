#include "internal/lusl_formatting.h"

#include <ludus/foundation/base/core.h>

#include <ludus/tooling/shader_language/format_style.hpp>
#include <ludus/tooling/shader_language/formatter.hpp>

#include "internal/code_document_controller.h"

#include <QDir>

#include <new>
#include <string_view>

namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace language = tooling::shader_language;

[[nodiscard]] CodeTextSelection ClampSelection(CodeTextSelection selection, usize size) noexcept
{
    selection.AnchorBytes = selection.AnchorBytes < size ? selection.AnchorBytes : size;
    selection.CaretBytes = selection.CaretBytes < size ? selection.CaretBytes : size;
    return selection;
}
QString ApplyFormatting(CodeDocumentController& inoutDocument, const language::FormatStyle& style)
{
    if (inoutDocument.IsBound() == false)
    {
        return QStringLiteral("Open a LUSL source to format it.");
    }
    const CodeTextCapture capture = inoutDocument.Capture();
    const std::string_view text(capture.Text.constData(), static_cast<usize>(capture.Text.size()));
    language::FormatResult result;
    if (language::FormatSource({text.data(), text.size()}, style, result) != language::Status::Ready)
    {
        const QString reason = result.Diagnostics.IsEmpty() == true
                                   ? QStringLiteral("it does not lex")
                                   : QString::fromUtf8(result.Diagnostics[0].Message.GetData(),
                                                       static_cast<isize>(result.Diagnostics[0].Message.GetSize()));
        return QStringLiteral("LUSL could not format this source (%1); the source was retained. Fix the error and "
                              "format again.")
            .arg(reason);
    }
    const std::string_view formatted(result.Text.GetData(), result.Text.GetSize());
    if (formatted == text)
    {
        return QStringLiteral("Source is already formatted.");
    }
    if (formatted.size() > capture.LimitBytes)
    {
        return QStringLiteral("The formatted source would exceed the file limit; the source was retained.");
    }
    const CodeTextSelection before = inoutDocument.CaptureSelection();
    const CodeTextSelection after = ClampSelection(before, formatted.size());
    const CodeTextEdit edit =
    {
        .StartBytes = 0,
        .RemovedBytes = text.size(),
        .Inserted = {formatted.data(), formatted.size()},
    };
    const CodeTextSelection beforeSelections[] = {before};
    const CodeTextSelection afterSelections[] = {after};
    const CodeEditSet set =
    {
        .Edits = {&edit, 1},
        .Before = {{beforeSelections, 1}},
        .After = {{afterSelections, 1}},
        .Transaction = {},
    };
    return inoutDocument.ApplyEditSet(capture.Identity, set) == CodeEditStatus::Ok
               ? QStringLiteral("Source formatted; Save publishes the draft.")
               : QStringLiteral("Formatting was rejected because the source changed; the source was retained.");
}
} // namespace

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

QString FormatLuslDocument(CodeDocumentController& inoutDocument,
                           const QString& projectRoot,
                           const QString& sourcePath,
                           LuslFormatCache& inoutCache)
{
    const ShaderStyleResolution resolution =
        ResolveShaderFormatStyle(projectRoot, sourcePath, language::ShaderDialect::Lusl, inoutCache);
    if (resolution.IsReady == false)
    {
        return resolution.Message;
    }
    const QString result = ApplyFormatting(inoutDocument, *inoutCache.StyleOrNull);
    return resolution.Message.isEmpty() == true || resolution.IsNewRevision == false
               ? result
               : result + QLatin1Char(' ') + resolution.Message;
}
} // namespace ludus::editor
