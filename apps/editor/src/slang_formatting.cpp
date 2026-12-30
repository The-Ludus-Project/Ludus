#include "internal/slang_formatting.h"

#include <ludus/foundation/base/core.h>

#include <ludus/tooling/shader_language/format_style.hpp>

#include "internal/code_formatter.h"
#include "internal/lusl_formatting.h"
#include "ludus_editor_formatter_config.h"

#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>

namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace language = tooling::shader_language;

/// Seconds the adapter allows clang-format. It ends before DEFAULT_FORMAT_TIMEOUT_MILLISECONDS, so a stopped
/// tool is reported by the adapter that owns it.
constexpr int32 TOOL_TIMEOUT_SECONDS = 8;

[[nodiscard]] QByteArray ComposeStyleRows(const language::FormatStyle& style)
{
    QByteArray rows = QByteArrayLiteral("Ludus v") + QByteArray::number(language::FORMAT_STYLE_VERSION) + '\n';
    for (const language::StyleProperty& property : style.Properties)
    {
        const language::StyleRowText row = language::DescribeStyleProperty(property);
        rows.append(row.GetData(), static_cast<isize>(row.GetSize()));
        rows += '\n';
    }
    return rows;
}
} // namespace

bool PrepareSlangFormatter(const SlangFormatRequest& request,
                           LuslFormatCache& inoutCache,
                           CodeFormatterTool& outTool,
                           QString& outMessage)
{
    const ShaderStyleResolution resolution =
        ResolveShaderFormatStyle(request.ProjectRoot, request.SourcePath, language::ShaderDialect::Slang, inoutCache);
    if (resolution.IsReady == false)
    {
        outMessage = resolution.Message;
        return false;
    }
    if (PrepareResolvedSlangFormatter(request, *inoutCache.StyleOrNull, outTool, outMessage) == false)
    {
        return false;
    }
    outTool.ShouldReportWarnings = resolution.IsNewRevision;
    return true;
}

bool PrepareResolvedSlangFormatter(const SlangFormatRequest& request,
                                   const language::FormatStyle& style,
                                   CodeFormatterTool& outTool,
                                   QString& outMessage)
{
    if (request.ClangFormat.isEmpty() == true)
    {
        outMessage = QStringLiteral("Formatting Slang needs clang-format %1 or a later release of that major version. "
                                    "Use Choose Formatter in the source menu, or install it and format again.")
                         .arg(QString::fromLatin1(formatter_config::VERSION));
        return false;
    }
    const QString adapter =
        QDir(request.ToolingRoot).filePath(QStringLiteral("scripts/python/ludus_tools/slang_format.py"));
    const QString python = request.PythonPath.isEmpty() == true
                               ? QStandardPaths::findExecutable(QStringLiteral("python3"))
                               : request.PythonPath;
    if (request.ToolingRoot.isEmpty() == true || QFileInfo(adapter).isFile() == false ||
        QFileInfo(python).isExecutable() == false)
    {
        outMessage = QStringLiteral("Formatting Slang needs the editor's Python tooling. Repair project tools, then "
                                    "format again.");
        return false;
    }
    const QByteArray rows = ComposeStyleRows(style);
    outTool =
    {
        .Program = python,
        .Arguments = {QStringLiteral("--root"),
                      request.ProjectRoot,
                      QStringLiteral("--timeout"),
                      QString::number(TOOL_TIMEOUT_SECONDS),
                      QStringLiteral("--style-bytes"),
                      QString::number(rows.size()),
                      QStringLiteral("--assume-filename"),
                      request.SourcePath},
        .MinimumVersion = QString::fromLatin1(formatter_config::VERSION),
        // Isolated and without site packages: only the standard library, and a faster start.
        .PrefixArguments = {QStringLiteral("-I"),
                            QStringLiteral("-S"),
                            QStringLiteral("-B"),
                            adapter,
                            QStringLiteral("--clang-format"),
                            request.ClangFormat},
        .InputHeader = rows,
        .ShouldReportWarnings = true,
        .IsSlangAdapter = true,
        .IsSelection = request.IsSelection,
    };
    if (request.IsSelection == true)
    {
        // The statements are chosen gap by gap, which needs the authored comments between them.
        outTool.Arguments.append(QStringLiteral("--keep-comments"));
    }
    return true;
}
} // namespace ludus::editor
