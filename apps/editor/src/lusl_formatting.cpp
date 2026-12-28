#include "internal/lusl_formatting.h"

#include <ludus/foundation/base/core.h>

#include <ludus/tooling/shader_language/format_style.hpp>
#include <ludus/tooling/shader_language/formatter.hpp>

#include "internal/code_document_controller.h"
#include "internal/code_editor.h"
#include "internal/code_format_repair.h"
#include "internal/code_formatter.h"
#include "internal/shader_format_result.h"

#include <QByteArray>
#include <QDir>
#include <QList>

#include <new>

namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace language = tooling::shader_language;

QString FormatWhole(CodeDocumentController& inoutDocument, const language::FormatStyle& style)
{
    const CodeTextCapture capture = inoutDocument.Capture();
    language::FormatResult result;
    if (language::FormatSource({capture.Text.constData(), static_cast<usize>(capture.Text.size())}, style, result) !=
        language::Status::Ready)
    {
        return DescribeFormatFailure(QStringLiteral("LUSL"), result);
    }
    bool isAccepted = false;
    return PublishFormatResult(inoutDocument, capture, result, QStringLiteral("Source"), isAccepted);
}

QString
FormatSelected(CodeEditor& inoutEditor, CodeDocumentController& inoutDocument, const language::FormatStyle& style)
{
    const CodeTextCapture capture = inoutDocument.Capture();
    const QList<CodeTextSelection> selections = inoutDocument.CaptureSelectionSet();
    const QList<language::FormatSpan> spans = MakeFormatSpans(selections);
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
        const CodeFormatRepair repair = MakeFormatRepair(capture, refusal);
        ShowCodeFormatRepair(inoutEditor, inoutDocument, repair);
        return repair.Reason;
    }
    if (status != language::Status::Ready)
    {
        return DescribeFormatFailure(QStringLiteral("LUSL"), result);
    }
    bool isAccepted = false;
    return PublishFormatResult(inoutDocument, capture, result, DescribeFormatSubject(selections), isAccepted);
}
} // namespace

QString DescribeRangeFormatting(CodeLanguage language)
{
    if (language == CodeLanguage::Slang && CodeFormatter::IsAvailable() == false)
    {
        return QStringLiteral(
            "Slang is formatted by clang-format, which a browser cannot run. Format this source in the "
            "desktop editor.");
    }
    return language == CodeLanguage::Lusl || language == CodeLanguage::Slang
               ? QString()
               : QStringLiteral("It formats LUSL and Slang shaders. Use Format Document for this source.");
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
