#include "internal/render_graph_script_storage.h"

#include "internal/editor_file_write.h"
#include "internal/render_graph_scripts.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

namespace ludus::editor
{
using namespace foundation;
namespace
{
/// Shared with ludus_tools/render_graph_scripts.py.
constexpr qsizetype MAX_SIDECAR_BYTES = qsizetype{256} * 1024;

bool ReadFile(const QString& path, QByteArray& outBytes)
{
    QFile file(path);
    if (QFileInfo(path).isSymLink() == true || file.open(QIODevice::ReadOnly) == false)
    {
        return false;
    }
    const QByteArray bytes = file.read(MAX_SIDECAR_BYTES + 1);
    if (bytes.size() > MAX_SIDECAR_BYTES || file.error() != QFileDevice::NoError)
    {
        return false;
    }
    outBytes = bytes;
    return true;
}

/// New callbacks that an attachment still names. Undone or removed additions never reach the project.
QStringList GetReferencedSources(const RenderGraphScriptFiles& files)
{
    QStringList sources;
    for (const QJsonValueConstRef value :
         QJsonDocument::fromJson(files.Metadata).object().value(QStringLiteral("attachments")).toArray())
    {
        const QString source = value.toObject().value(QStringLiteral("source")).toString();
        if (files.NewSources.contains(source) == true && sources.contains(source) == false)
        {
            sources.append(source);
        }
    }
    return sources;
}

/// Reject absolute paths, traversal and linked folders, so a callback never leaves the project.
bool IsInsideProject(const QString& projectRoot, const QString& source)
{
    if (source.isEmpty() == true || QDir::isAbsolutePath(source) == true || QDir::cleanPath(source) != source ||
        source.startsWith(QStringLiteral("../")) == true)
    {
        return false;
    }
    QString folder = projectRoot;
    const QStringList components = source.split(QLatin1Char('/'));
    for (qsizetype index = 0; index + 1 < components.size(); ++index)
    {
        folder += QLatin1Char('/') + components.at(index);
        const QFileInfo information(folder);
        if (information.isSymLink() == true || (information.exists() == true && information.isDir() == false))
        {
            return false;
        }
    }
    return true;
}
} // namespace

RenderGraphDocumentStatus ReadRenderGraphScriptFiles(const QString& projectRoot, RenderGraphScriptFiles& outFiles)
{
    RenderGraphScriptFiles files;
    const QString path = QDir(projectRoot).filePath(GetRenderScriptsFileName());
    const QFileInfo information(path);
    if (projectRoot.isEmpty() == false && (information.exists() == true || information.isSymLink() == true))
    {
        files.IsPresent = true;
        if (ReadFile(path, files.Metadata) == false)
        {
            return RenderGraphDocumentStatus::Capacity;
        }
    }
    outFiles = files;
    return RenderGraphDocumentStatus::Ok;
}

RenderGraphDocumentStatus CheckRenderGraphScriptFiles(const QString& projectRoot,
                                                      const RenderGraphScriptFiles& saved,
                                                      const RenderGraphScriptFiles& draft,
                                                      const QSet<QString>& created,
                                                      QString& outError)
{
    if (draft == saved)
    {
        return RenderGraphDocumentStatus::Ok;
    }
    RenderGraphScriptFiles disk;
    if (projectRoot.isEmpty() == true ||
        ReadRenderGraphScriptFiles(projectRoot, disk) != RenderGraphDocumentStatus::Ok || (disk == saved) == false)
    {
        outError = QStringLiteral("%1 changed outside this graph, so nothing was written. Undo the script edits, or "
                                  "reload the graph and repeat them.")
                       .arg(GetRenderScriptsFileName());
        return RenderGraphDocumentStatus::Conflict;
    }
    for (const QString& source : GetReferencedSources(draft))
    {
        const QString path = QDir(projectRoot).filePath(source);
        if (IsInsideProject(projectRoot, source) == false)
        {
            outError = QStringLiteral("The script file %1 must be in an ordinary folder of this project. Nothing was "
                                      "written.")
                           .arg(source);
            return RenderGraphDocumentStatus::Conflict;
        }
        const bool hasFile = QFileInfo::exists(path) == true || QFileInfo(path).isSymLink() == true;
        QByteArray existing;
        if (hasFile == true && created.contains(source) == false &&
            (ReadFile(path, existing) == false || existing != draft.NewSources.value(source)))
        {
            outError = QStringLiteral("%1 already exists with other content, so nothing was written. Undo the added "
                                      "script and add it with Existing script, or choose another name.")
                           .arg(source);
            return RenderGraphDocumentStatus::Conflict;
        }
    }
    return RenderGraphDocumentStatus::Ok;
}

RenderGraphDocumentStatus WriteRenderGraphScriptFiles(const QString& projectRoot,
                                                      const RenderGraphScriptFiles& saved,
                                                      const RenderGraphScriptFiles& draft,
                                                      QSet<QString>& inoutCreated,
                                                      QString& outError)
{
    if (draft == saved)
    {
        return RenderGraphDocumentStatus::Ok;
    }
    // Callbacks first: a saved sidecar never names a file that does not exist yet.
    for (const QString& source : GetReferencedSources(draft))
    {
        const QString path = QDir(projectRoot).filePath(source);
        if (QFileInfo::exists(path) == true)
        {
            continue;
        }
        const QByteArray bytes = draft.NewSources.value(source);
        QFile output(path);
        if (QDir().mkpath(QFileInfo(path).absolutePath()) == false ||
            output.open(QIODevice::WriteOnly | QIODevice::NewOnly) == false)
        {
            outError = QStringLiteral("Could not create %1. Check the folder's permissions, then save again. Unsaved "
                                      "changes were kept.")
                           .arg(source);
            return RenderGraphDocumentStatus::WriteFailed;
        }
        if (output.write(bytes) != bytes.size() || output.flush() == false)
        {
            static_cast<void>(output.remove());
            outError =
                QStringLiteral("Could not write %1. Free disk space, then save again. Unsaved changes were kept.")
                    .arg(source);
            return RenderGraphDocumentStatus::WriteFailed;
        }
        inoutCreated.insert(source);
    }
    const QString path = QDir(projectRoot).filePath(GetRenderScriptsFileName());
    QString error;
    const bool isWritten =
        draft.IsPresent == true ? WriteEditorFileAtomically(path, draft.Metadata, error) : QFile::remove(path);
    if (isWritten == false)
    {
        outError =
            QStringLiteral("Could not replace %1%2. Close other programs using the file or check its "
                           "permissions, then save again. Unsaved changes were kept.")
                .arg(GetRenderScriptsFileName(), error.isEmpty() == true ? QString() : QStringLiteral(": ") + error);
        return RenderGraphDocumentStatus::WriteFailed;
    }
    return RenderGraphDocumentStatus::Ok;
}
} // namespace ludus::editor
