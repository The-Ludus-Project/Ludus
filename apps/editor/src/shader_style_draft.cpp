#include "internal/shader_style_preview.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/filesystem/persistence.hpp>

#include <QDir>
#include <QFileInfo>

namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace language = tooling::shader_language;

QByteArray GetRelativePath(const SlangFormatRequest& paths)
{
    return QDir(paths.ProjectRoot).relativeFilePath(paths.SourcePath).toUtf8();
}

bool OpenRoot(const SlangFormatRequest& paths, filesystem::Directory& outRoot)
{
    const QByteArray root = paths.ProjectRoot.toUtf8();
    return root.isEmpty() == false && paths.SourcePath.isEmpty() == false &&
           outRoot.Open({root.constData(), static_cast<usize>(root.size())}).Succeeded() == true;
}

QByteArray GetLocalPath(const SlangFormatRequest& paths)
{
    const QByteArray source = GetRelativePath(paths);
    return source.left(source.lastIndexOf('/') + 1) + QByteArrayLiteral(".lusl-format");
}

QByteArray GetPair(QString key, QByteArray pair)
{
    while (key.contains(QLatin1Char('.')) == true)
    {
        const isize last = key.lastIndexOf(QLatin1Char('.'));
        pair = "{" + key.mid(last + 1).toUtf8() + ": " + pair + "}";
        key.truncate(last);
    }
    return key.toUtf8() + ": " + pair;
}
} // namespace

QByteArray EncodeShaderStyleValue(const QString& key, const QString& value)
{
    const QByteArray scalar = value.toUtf8();
    if (key.startsWith(QStringLiteral("Ludus.Overrides.")) == false)
    {
        return scalar;
    }
    // Markers can contain YAML punctuation. The reader permits either quote around a scalar.
    const char quote = scalar.contains('\'') == true ? '"' : '\'';
    return quote + scalar + quote;
}

ShaderStyleFile ReadShaderStyleFile(const SlangFormatRequest& paths)
{
    ShaderStyleFile result;
    filesystem::Directory root;
    if (OpenRoot(paths, root) == false)
    {
        result.Error = QStringLiteral("Open a shader in a project to apply overrides. You can still export a preset.");
        return result;
    }
    const QByteArray local = GetLocalPath(paths);
    filesystem::File file;
    const filesystem::Result opened = root.OpenRead({local.constData(), static_cast<usize>(local.size())}, file);
    if (opened.Code != filesystem::Status::NotFound)
    {
        if (opened.Succeeded() == false || file.Size() > language::MAX_STYLE_BYTES)
        {
            result.Error =
                QStringLiteral("Check the local .lusl-format is a regular file inside the project up to 64 KiB.");
            return result;
        }
        result.IsPresent = true;
        result.Bytes.resize(static_cast<isize>(file.Size()));
        const filesystem::ReadResult read =
            file.ReadAt(0, {reinterpret_cast<uint8*>(result.Bytes.data()), static_cast<usize>(result.Bytes.size())});
        if (read.Outcome.Succeeded() == false || read.BytesRead != file.Size())
        {
            result.Error = QStringLiteral("Could not read .lusl-format. Check permissions and reload.");
            return result;
        }
    }
    result.Path = QDir(paths.ProjectRoot).filePath(QString::fromUtf8(local));
    const QFileInfo target(result.Path);
    result.IsWritable = QFileInfo(target.absolutePath()).isWritable() == true &&
                        (result.IsPresent == false || target.isWritable() == true);
    return result;
}

QString
ApplyShaderStyle(const ShaderStyleInput& input, const ShaderStyleFile& original, const ShaderStylePreview& preview)
{
    const SlangFormatRequest& paths = input.Paths;
    const QByteArray rootPath = paths.ProjectRoot.toUtf8();
    const QByteArray local = GetLocalPath(paths);
    const QByteArray source = GetRelativePath(paths);
    filesystem::Directory root;
    filesystem::WriteDirectory writer;
    filesystem::FileStamp stamp;
    if (original.IsWritable == false || OpenRoot(paths, root) == false ||
        writer.Open({rootPath.constData(), static_cast<usize>(rootPath.size())}).Succeeded() == false)
    {
        return QStringLiteral("This layer is read-only. Export the overrides to a writable project folder.");
    }
    const filesystem::Result observed = root.Observe({local.constData(), static_cast<usize>(local.size())}, stamp);
    const ShaderStyleFile current = ReadShaderStyleFile(paths);
    language::FormatStyle style;
    Array<language::StyleBinding> bindings;
    if (preview.IsResolved == false || current.IsWritable == false || current.Path != original.Path ||
        current.IsPresent != original.IsPresent || current.Bytes != original.Bytes ||
        (original.IsPresent == true ? observed.Succeeded() == false : observed.Code != filesystem::Status::NotFound) ||
        language::PreviewFormatStyle(root,
                                     {source.constData(), static_cast<usize>(source.size())},
                                     input.IsSlang == true ? language::ShaderDialect::Slang
                                                           : language::ShaderDialect::Lusl,
                                     {input.Draft.constData(), static_cast<usize>(input.Draft.size())},
                                     bindings,
                                     style) != language::Status::Ready ||
        style.Revision != preview.Revision)
    {
        return QStringLiteral(
            "Style changed on disk. Export your draft to keep it, then reload and review the new values.");
    }
    const filesystem::WriteOptions options =
    {
        .MaxBytes = language::MAX_STYLE_BYTES,
        .Sync = filesystem::SyncPolicy::File,
        .Condition = original.IsPresent == true ? filesystem::WriteCondition::MatchingStamp
                                                : filesystem::WriteCondition::Missing,
        .Expected = stamp,
    };
    const filesystem::PublicationResult result = writer.Publish(
        {local.constData(), static_cast<usize>(local.size())},
        {reinterpret_cast<const uint8*>(input.Draft.constData()), static_cast<usize>(input.Draft.size())},
        options);
    return result.Published == true ? QString()
                                    : QStringLiteral("Could not apply .lusl-format. Check access or reload and retry.");
}

QByteArray
EditShaderStyle(const QByteArray& draft, const ShaderStylePreview& preview, const QString& key, const QString& value)
{
    QByteArray edited = draft;
    const QByteArray scalar = EncodeShaderStyleValue(key, value);
    const QMap<QString, language::StyleBinding>& bindings = preview.Bindings;
    const QByteArray newline = draft.contains("\r\n") == true ? QByteArrayLiteral("\r\n") : QByteArrayLiteral("\n");
    if (bindings.contains(key) == true)
    {
        language::StyleBinding binding = bindings.value(key);
        if (value.isEmpty() == false)
        {
            const isize location = static_cast<isize>(binding.Value);
            const isize length = static_cast<isize>(binding.End - binding.Value);
            const bool isBlockList = draft.mid(location, length).contains('\n');
            return edited.replace(location,
                                  length,
                                  (isBlockList == true ? QByteArrayLiteral(" ") : QByteArray()) + scalar);
        }
        // Remove empty parent mappings too. For a flow pair take exactly one adjacent comma.
        isize end = static_cast<isize>(binding.End);
        QString parent = key;
        while (parent.contains(QLatin1Char('.')) == true)
        {
            parent.truncate(parent.lastIndexOf(QLatin1Char('.')));
            const QString prefix = parent + QLatin1Char('.');
            bool hasSibling = false;
            for (const QString& other : bindings.keys())
            {
                if (other.startsWith(prefix) == true && key.startsWith(other + QLatin1Char('.')) == false &&
                    other != key)
                {
                    hasSibling = true;
                }
            }
            if (hasSibling == true)
            {
                break;
            }
            binding = bindings.value(parent);
            end = qMax(end, static_cast<isize>(binding.End));
        }
        isize start = static_cast<isize>(binding.Start);
        if (binding.IsFlow == true)
        {
            while (start > 0 && draft.at(start - 1) == ' ')
            {
                --start;
            }
            if (start > 0 && draft.at(start - 1) == ',')
            {
                --start;
            }
            else
            {
                while (end < draft.size() && draft.at(end) == ' ')
                {
                    ++end;
                }
                if (end < draft.size() && draft.at(end) == ',')
                {
                    ++end;
                }
            }
        }
        if (bindings.size() == key.count(QLatin1Char('.')) + 1)
        {
            return edited.replace(start, end - start, QByteArrayLiteral("BasedOnStyle: Ludus"));
        }
        if (binding.IsFlow == false)
        {
            // Keep comments and document markers. Remove a whole line only if the leaf owns it.
            const isize line = start == 0 ? 0 : draft.lastIndexOf('\n', start - 1) + 1;
            const isize next = draft.indexOf('\n', end);
            const isize limit = next < 0 ? draft.size() : next + 1;
            if (draft.mid(line, start - line).trimmed().isEmpty() == true &&
                draft.mid(end, limit - end).trimmed().isEmpty() == true)
            {
                start = line;
                end = limit;
            }
        }
        return edited.remove(start, end - start);
    }
    if (value.isEmpty() == true)
    {
        return draft;
    }
    QString parent = key;
    while (parent.contains(QLatin1Char('.')) == true)
    {
        parent.truncate(parent.lastIndexOf(QLatin1Char('.')));
        if (bindings.contains(parent) == false)
        {
            continue;
        }
        const language::StyleBinding container = bindings.value(parent);
        const QByteArray pair = GetPair(key.mid(parent.size() + 1), scalar);
        if (container.Value < container.End)
        {
            const isize position = static_cast<isize>(container.Value) + 1;
            return edited.insert(
                position,
                pair +
                    (draft.mid(position, static_cast<isize>(container.End) - position - 1).trimmed().isEmpty() == true
                         ? QByteArray()
                         : QByteArrayLiteral(", ")));
        }
        isize position = draft.size();
        for (const QString& other : bindings.keys())
        {
            if (other.startsWith(parent + QLatin1Char('.')) == true)
            {
                position = qMin(position, static_cast<isize>(bindings.value(other).Start));
            }
        }
        if (position < draft.size())
        {
            const isize indent = position - draft.lastIndexOf('\n', position) - 1;
            return edited.insert(position, pair + newline + QByteArray(indent, ' '));
        }
    }
    const QByteArray pair = GetPair(key, scalar);
    if (bindings.contains(QString()) == true)
    {
        return edited.insert(static_cast<isize>(bindings.value(QString()).Value), pair);
    }
    if (bindings.isEmpty() == false)
    {
        language::StyleBinding earliest = bindings.first();
        for (const language::StyleBinding& other : bindings)
        {
            if (other.Start < earliest.Start)
            {
                earliest = other;
            }
        }
        return edited.insert(static_cast<isize>(earliest.Start),
                             pair + (earliest.IsFlow == true ? QByteArrayLiteral(", ") : newline));
    }
    return edited + newline + pair + newline;
}
} // namespace ludus::editor
