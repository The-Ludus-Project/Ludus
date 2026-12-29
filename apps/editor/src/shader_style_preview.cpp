#include "internal/shader_style_preview.h"

#include <ludus/foundation/base/core.h>

#include "internal/code_formatter.h"

#include <QDir>
#if !defined(Q_OS_WASM)
#    include <QProcess>
#endif

namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace language = tooling::shader_language;

BorrowedView<const char> GetBytes(const QByteArray& text)
{
    return {text.constData(), static_cast<usize>(text.size())};
}

QString Describe(const language::StyleProperty& property)
{
    const language::StyleRowText row = language::DescribeStyleProperty(property);
    return QString::fromUtf8(row.GetData());
}

// Emit nested mappings in key order. Only resolved leaves enter a standalone export.
QByteArray Expand(const QMap<QString, ShaderStyleOption>& options)
{
    QByteArray result = QByteArrayLiteral("BasedOnStyle: Ludus\n");
    QStringList previous;
    for (const QString& name : options.keys())
    {
        const QString value = options.value(name).Value;
        if (value.isEmpty() == true)
        {
            continue;
        }
        QStringList path = name.split(QLatin1Char('.'));
        const QString leaf = path.takeLast();
        isize depth = 0;
        while (depth < previous.size() && depth < path.size() && previous.at(depth) == path.at(depth))
        {
            ++depth;
        }
        for (; depth < path.size(); ++depth)
        {
            result += QByteArray(depth * 2, ' ') + path.at(depth).toUtf8() + ":\n";
        }
        QByteArray scalar = value.toUtf8();
        if (name.startsWith(QStringLiteral("Ludus.Overrides.")) == true)
        {
            // Markers can contain YAML punctuation. The reader permits either quote around a scalar.
            const char quote = scalar.contains('\'') == true ? '"' : '\'';
            scalar = quote + scalar + quote;
        }
        result += QByteArray(depth * 2, ' ') + leaf.toUtf8() + ": " + scalar + '\n';
        previous = path;
    }
    return result;
}

void DescribeLayers(const language::FormatStyle& style, ShaderStylePreview& outPreview)
{
    for (const language::StyleProperty& property : style.Properties)
    {
        const QString name = QString::fromUtf8(property.Key.GetData());
        ShaderStyleOption& option = outPreview.Options[name];
        option.History.prepend(Describe(property));
        if (property.Disposition == language::StyleDisposition::Compatible ||
            property.Disposition == language::StyleDisposition::Translated)
        {
            option.Value = QString::fromUtf8(property.Value.GetData());
            option.Origin =
                property.Line == 0
                    ? QStringLiteral("Ludus preset")
                    : QStringLiteral("%1:%2").arg(QString::fromUtf8(property.Path.GetData())).arg(property.Line);
        }
        else if (option.Value.isEmpty() == true)
        {
            option.Origin = QStringLiteral("Ignored");
        }
    }
    outPreview.Expanded = Expand(outPreview.Options);
    outPreview.Revision = style.Revision;
    outPreview.IsResolved = true;
}

bool FormatSlang(const ShaderStyleInput& input,
                 const language::FormatStyle& style,
                 QByteArray& outLayout,
                 ShaderStylePreview& inoutPreview)
{
#if defined(Q_OS_WASM)
    static_cast<void>(input);
    static_cast<void>(style);
    static_cast<void>(outLayout);
    inoutPreview.Error = QStringLiteral("Open the desktop editor to preview Slang.");
    return false;
#else
    CodeFormatterTool tool;
    if (PrepareResolvedSlangFormatter(input.Paths, style, tool, inoutPreview.Error) == false)
    {
        return false;
    }
    QProcess process;
    process.start(tool.Program,
                  tool.PrefixArguments + tool.Arguments + QStringList{QStringLiteral("--verified-layout")});
    const QByteArray payload = tool.InputHeader + input.Source;
    if (process.waitForStarted(tool.TimeoutMilliseconds) == false || process.write(payload) != payload.size())
    {
        inoutPreview.Error = QStringLiteral("Repair the editor's Python tools and retry the preview.");
        return false;
    }
    process.closeWriteChannel();
    if (process.waitForFinished(tool.TimeoutMilliseconds) == false)
    {
        process.kill();
        inoutPreview.Error = QStringLiteral("Slang preview timed out. Check the formatter and try a smaller example.");
        return false;
    }
    const QString message = QString::fromUtf8(process.readAllStandardError()).trimmed();
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0)
    {
        inoutPreview.Error = message.isEmpty() == true ? QStringLiteral("Check clang-format and retry.") : message;
        return false;
    }
    if (message.isEmpty() == false)
    {
        inoutPreview.Warning = message;
    }
    outLayout = process.readAllStandardOutput();
    return true;
#endif
}

QByteArray Format(const ShaderStyleInput& input, const language::FormatStyle& style, ShaderStylePreview& inoutPreview)
{
    language::FormatRefusal refusal;
    language::FormatResult result;
    language::Status status;
    const BorrowedView<const language::FormatSpan> selections(input.Selections.constData(),
                                                              static_cast<usize>(input.Selections.size()));
    if (input.IsSlang == true)
    {
        QByteArray layout;
        if (FormatSlang(input, style, layout, inoutPreview) == false || input.Paths.IsSelection == false)
        {
            return layout;
        }
        status = language::FormatSlangSelections(GetBytes(input.Source), GetBytes(layout), selections, refusal, result);
    }
    else if (input.Paths.IsSelection == true)
    {
        status = language::FormatSelections(GetBytes(input.Source), style, selections, refusal, result);
    }
    else
    {
        status = language::FormatSource(GetBytes(input.Source), style, result);
    }
    if (status != language::Status::Ready)
    {
        if (refusal.Reason != language::FormatRefusalReason::None)
        {
            const std::string_view reason = language::DescribeFormatRefusal(refusal.Reason);
            inoutPreview.Error = QString::fromUtf8(reason.data(), static_cast<isize>(reason.size()));
        }
        else
        {
            inoutPreview.Error = result.Diagnostics.IsEmpty() == true
                                     ? QStringLiteral("Check the shader or select a smaller example.")
                                     : QStringLiteral("%1 Fix the shader and reopen the inspector.")
                                           .arg(QString::fromUtf8(result.Diagnostics[0].Message.GetData()));
        }
        return {};
    }
    return {result.Text.GetData(), static_cast<isize>(result.Text.GetSize())};
}

// A single replacement hunk keeps memory linear even for a fully reformatted draft.
QString Compare(const QString& before, const QString& after)
{
    if (before == after)
    {
        return QStringLiteral("Unchanged");
    }
    isize start = 0;
    isize line = 1;
    for (isize i = 0; i < before.size() && i < after.size() && before.at(i) == after.at(i); ++i)
    {
        if (before.at(i) == QLatin1Char('\n'))
        {
            ++line;
            start = i + 1;
        }
    }
    isize suffix = 0;
    for (isize i = 1; i <= before.size() - start && i <= after.size() - start &&
                      before.at(before.size() - i) == after.at(after.size() - i);
         ++i)
    {
        if (before.at(before.size() - i) == QLatin1Char('\n'))
        {
            suffix = i - 1;
        }
    }
    const auto block = [start, suffix](const QString& text, const QString& prefix) {
        QString part = text.mid(start, text.size() - start - suffix);
        if (part.isEmpty() == true)
        {
            return QString();
        }
        const bool hasNewline = part.endsWith(QLatin1Char('\n'));
        if (hasNewline == true)
        {
            part.chop(1);
        }
        return prefix + part.replace(QStringLiteral("\n"), QStringLiteral("\n") + prefix) +
               (hasNewline == true ? QStringLiteral("\n") : QStringLiteral("  [no final newline]\n"));
    };
    return QStringLiteral("Line %1   − Before   + After\n").arg(line) + block(before, QStringLiteral("- ")) +
           block(after, QStringLiteral("+ "));
}
} // namespace

ShaderStylePreview PreviewShaderStyle(const ShaderStyleInput& input)
{
    ShaderStylePreview preview;
    filesystem::Directory root;
    QByteArray path;
    if (input.Paths.SourcePath.isEmpty() == false)
    {
        const QByteArray native = input.Paths.ProjectRoot.toUtf8();
        if (root.Open({native.constData(), static_cast<usize>(native.size())}).Succeeded() == false)
        {
            preview.Error = QStringLiteral("Reopen the project folder and inspect the style again.");
            return preview;
        }
        path = QDir(input.Paths.ProjectRoot).relativeFilePath(input.Paths.SourcePath).toUtf8();
    }
    language::FormatStyle style;
    Array<language::StyleBinding> bindings;
    const language::Status status = language::PreviewFormatStyle(root,
                                                                 GetBytes(path),
                                                                 input.IsSlang == true ? language::ShaderDialect::Slang
                                                                                       : language::ShaderDialect::Lusl,
                                                                 GetBytes(input.Draft),
                                                                 bindings,
                                                                 style);
    if (status != language::Status::Ready)
    {
        preview.Error = style.Diagnostics.IsEmpty() == true ? QStringLiteral("Free memory and try again.")
                                                            : Describe(style.Diagnostics[0]);
        return preview;
    }
    for (const language::StyleBinding& binding : bindings)
    {
        preview.Bindings.insert(QString::fromUtf8(binding.Key.GetData()), binding);
    }
    preview.Base = QStringLiteral("Ludus");
    const QString baseKey = QStringLiteral("BasedOnStyle");
    if (preview.Bindings.contains(baseKey) == true)
    {
        const language::StyleBinding base = preview.Bindings.value(baseKey);
        preview.Base = QString::fromUtf8(
                           input.Draft.mid(static_cast<isize>(base.Value), static_cast<isize>(base.End - base.Value)))
                           .remove(QLatin1Char('"'))
                           .remove(QLatin1Char('\''));
    }
    DescribeLayers(style, preview);
    if (style.Diagnostics.IsEmpty() == false)
    {
        preview.Warning = Describe(style.Diagnostics[0]);
    }
    if (input.Paths.IsSelection == true && input.Selections.isEmpty() == true)
    {
        preview.Error = QStringLiteral("Select complete shader statements and reopen the inspector.");
        return preview;
    }
    preview.Before = QString::fromUtf8(input.Source);
    preview.After = QString::fromUtf8(Format(input, style, preview));
    preview.Difference = Compare(preview.Before, preview.After);
    return preview;
}
} // namespace ludus::editor
