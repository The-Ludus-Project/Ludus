#include "internal/biome_files.h"

#include <ludus/content/procedural/biome/biome_source.h>

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>

namespace ludus::editor
{
namespace
{
namespace procedural = content::procedural;
using foundation::uint8;
using foundation::usize;

/// Hidden folders and build output never hold authored biome sources.
[[nodiscard]] bool IsScannedPath(const QString& relativePath)
{
    const QStringList parts = relativePath.split(QLatin1Char('/'));
    for (qsizetype i = 0; i + 1 < parts.size(); ++i)
    {
        if (parts[i].startsWith(QLatin1Char('.')) == true ||
            (i == 0 && (parts[i] == QStringLiteral("out") || parts[i] == QStringLiteral("build"))))
        {
            return false;
        }
    }
    return true;
}
} // namespace

QString ToQString(std::string_view text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

QByteArray ToByteArray(const foundation::Array<uint8>& bytes)
{
    return QByteArray(reinterpret_cast<const char*>(bytes.GetData()), static_cast<qsizetype>(bytes.GetSize()));
}

std::string_view ToView(const QByteArray& bytes)
{
    return std::string_view(bytes.constData(), static_cast<usize>(bytes.size()));
}

bool TryReadFileBytes(const QString& path, qint64 cap, QByteArray& outBytes)
{
    QFile file(path);
    if (file.open(QIODevice::ReadOnly) == false || file.size() > cap)
    {
        return false;
    }
    outBytes = file.readAll();
    return true;
}

QStringList ListProjectSources(const QString& projectRoot, std::string_view suffix)
{
    QStringList paths;
    const QDir root(projectRoot);
    QDirIterator iterator(projectRoot,
                          {QStringLiteral("*") + ToQString(suffix)},
                          QDir::Files,
                          QDirIterator::Subdirectories);
    while (iterator.hasNext() == true)
    {
        const QString path = iterator.next();
        if (IsScannedPath(root.relativeFilePath(path)) == true)
        {
            paths.append(path);
        }
    }
    paths.sort();
    return paths;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the loaded bytes, then their replacement.
bool TrySaveSource(const QString& path, const QByteArray& savedBytes, const QByteArray& canonical, QString& outError)
{
    const QString file = QFileInfo(path).fileName();
    QByteArray onDisk;
    if (TryReadFileBytes(path, static_cast<qint64>(procedural::MAX_BIOME_SOURCE_BYTES), onDisk) == false ||
        onDisk != savedBytes)
    {
        outError = QStringLiteral("%1 changed on disk since it was loaded and was not saved. Copy your edits, reopen "
                                  "this dialog to load the file, and apply them again.")
                       .arg(file);
        return false;
    }
    QSaveFile output(path);
    if (output.open(QIODevice::WriteOnly) == false || output.write(canonical) != canonical.size() ||
        output.commit() == false)
    {
        outError = QStringLiteral("%1 could not be written: %2").arg(file, output.errorString());
        return false;
    }
    return true;
}
} // namespace ludus::editor
