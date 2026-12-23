#include "internal/render_graph_shader_move.h"

#include "internal/render_graph_shader_includes.h"
#include "internal/render_graph_shader_language.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

namespace ludus::editor
{
namespace
{
/// One file or folder name of a package shader path, as CreateSharedShaderSource accepts it.
bool IsPathName(const QString& name)
{
    static const QRegularExpression NAME(QStringLiteral("\\A[A-Za-z0-9_][A-Za-z0-9_.-]*\\z"));
    return NAME.match(name).hasMatch() == true && name != QStringLiteral("out");
}

/// The shader suffix of path (".lusl", ".luslh" or ".slang"), or empty for another file.
QString GetShaderSuffix(const QString& path)
{
    for (const QString& suffix : {QStringLiteral(".luslh"), QStringLiteral(".lusl"), QStringLiteral(".slang")})
    {
        if (path.endsWith(suffix) == true)
        {
            return suffix;
        }
    }
    return {};
}

/// The include name that reaches `target` from a file at `includer`, or empty when it would climb with "..".
QString MakeIncludeName(const QString& includer, const QString& target)
{
    const QString name =
        QDir(QFileInfo(QLatin1Char('/') + includer).path()).relativeFilePath(QLatin1Char('/') + target);
    return name.startsWith(QStringLiteral("../")) == true || name == QStringLiteral("..") ? QString() : name;
}

QString MapMovedPath(const QString& path, const QString& source, const QString& destination)
{
    return path == source ? destination : path;
}

/// Replace JSON field `key` equal to source with destination in every object of value; true when one changed.
bool ReplaceSourceField(QJsonValue& inoutValue, const QString& key, const QString& source, const QString& destination)
{
    bool hasChanged = false;
    if (inoutValue.isArray() == true)
    {
        QJsonArray array = inoutValue.toArray();
        for (qsizetype index = 0; index < array.size(); ++index)
        {
            QJsonValue item = array.at(index);
            if (ReplaceSourceField(item, key, source, destination) == true)
            {
                array.replace(index, item);
                hasChanged = true;
            }
        }
        inoutValue = array;
    }
    else if (inoutValue.isObject() == true)
    {
        QJsonObject object = inoutValue.toObject();
        for (QJsonObject::iterator field = object.begin(); field != object.end(); ++field)
        {
            if (field.key() == key && field.value().toString() == source)
            {
                field.value() = destination;
                hasChanged = true;
                continue;
            }
            QJsonValue child = field.value();
            if (ReplaceSourceField(child, key, source, destination) == true)
            {
                field.value() = child;
                hasChanged = true;
            }
        }
        inoutValue = object;
    }
    return hasChanged;
}
} // namespace

RenderGraphDocumentStatus
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the package root, then a folder inside it
CheckRenderGraphShaderFolder(const QString& packageRoot, const QString& folder, QString& outError)
{
    outError.clear();
    if (folder.isEmpty() == true)
    {
        return RenderGraphDocumentStatus::Ok;
    }
    const QStringList names = folder.split(QLatin1Char('/'));
    for (const QString& name : names)
    {
        if (IsPathName(name) == false)
        {
            outError = QStringLiteral("Folder '%1' is not a package folder. Use letters, digits, underscores, dots "
                                      "and hyphens in names, with '/' between folders, and no leading dot, '..' or "
                                      "'out' folder. Leave it empty for the package root.")
                           .arg(folder);
            return RenderGraphDocumentStatus::InvalidEdit;
        }
    }
    const QDir package(packageRoot);
    QString relative;
    for (const QString& name : names)
    {
        relative = relative.isEmpty() == true ? name : relative + QLatin1Char('/') + name;
        const QFileInfo entry(package.filePath(relative));
        if (entry.isSymLink() == true || (entry.exists() == true && entry.isDir() == false))
        {
            outError = QStringLiteral("'%1' is already a file or link in the package, so it cannot be a folder. "
                                      "Choose another folder name.")
                           .arg(relative);
            return RenderGraphDocumentStatus::Conflict;
        }
    }
    return RenderGraphDocumentStatus::Ok;
}

RenderGraphDocumentStatus CheckRenderGraphShaderPath(const QMap<QString, QByteArray>& files,
                                                     const QStringList& savedFiles,
                                                     const QString& packageRoot,
                                                     const QString& path,
                                                     const QString& movedFile,
                                                     QString& outError)
{
    outError.clear();
    const QString suffix = GetShaderSuffix(path);
    const qsizetype separator = path.lastIndexOf(QLatin1Char('/'));
    const QString folder = separator < 0 ? QString() : path.left(separator);
    const QString name = path.mid(separator + 1);
    if (suffix.isEmpty() == true || IsPathName(name.chopped(suffix.size())) == false ||
        IsRecoverySourcePath(path) == false)
    {
        outError = QStringLiteral("Enter a package-relative path ending with .lusl, .luslh or .slang, such as "
                                  "shaders/lighting.lusl. Use letters, digits, underscores, dots and hyphens in names, "
                                  "with '/' between folders and no leading dot or '..'.");
        return RenderGraphDocumentStatus::InvalidEdit;
    }
    if (path == QStringLiteral("wrapper.slang"))
    {
        outError = QStringLiteral("wrapper.slang is reserved for the shader builder. Choose another file name.");
        return RenderGraphDocumentStatus::InvalidEdit;
    }
    const RenderGraphDocumentStatus folderStatus = CheckRenderGraphShaderFolder(packageRoot, folder, outError);
    if (folderStatus != RenderGraphDocumentStatus::Ok)
    {
        return folderStatus;
    }
    if (movedFile.isEmpty() == false && path != movedFile && path.compare(movedFile, Qt::CaseInsensitive) == 0)
    {
        outError = QStringLiteral("'%1' differs from '%2' only in letter case, which some file systems treat as the "
                                  "same file. Rename it to another name first, then to '%1'.")
                       .arg(path, movedFile);
        return RenderGraphDocumentStatus::Conflict;
    }
    QStringList existing = files.keys();
    existing.append(savedFiles);
    for (const QString& file : existing)
    {
        if (file != movedFile && file.compare(path, Qt::CaseInsensitive) == 0)
        {
            outError = QStringLiteral("'%1' already exists in the package. Choose another name, or move that file "
                                      "first.")
                           .arg(file);
            return RenderGraphDocumentStatus::Conflict;
        }
    }
    const QFileInfo entry(QDir(packageRoot).filePath(path));
    if (entry.exists() == true || entry.isSymLink() == true)
    {
        outError =
            QStringLiteral("'%1' is already in use on disk. Choose another name, or remove that file first.").arg(path);
        return RenderGraphDocumentStatus::Conflict;
    }
    return RenderGraphDocumentStatus::Ok;
}

RenderGraphDocumentStatus MoveRenderGraphShaderSource(RenderGraphSnapshot& inoutSnapshot,
                                                      const QString& source,
                                                      const QString& destination,
                                                      QString& outError)
{
    outError.clear();
    if (inoutSnapshot.Files.contains(source) == false || IsRenderGraphShaderSource(source) == false)
    {
        outError =
            QStringLiteral("'%1' is not a shader file of this package. Reopen the graph and try again.").arg(source);
        return RenderGraphDocumentStatus::NotFound;
    }
    if (GetShaderSuffix(destination) != GetShaderSuffix(source))
    {
        outError = QStringLiteral("Keep the %1 suffix: moving a file cannot change its shader language. Create a new "
                                  "shader for another language.")
                       .arg(GetShaderSuffix(source));
        return RenderGraphDocumentStatus::InvalidEdit;
    }
    if (inoutSnapshot.Files.contains(destination) == true)
    {
        outError = QStringLiteral("'%1' already exists in the package. Choose another name.").arg(destination);
        return RenderGraphDocumentStatus::Conflict;
    }
    if (destination == source)
    {
        return RenderGraphDocumentStatus::Ok;
    }
    const QMap<QString, QByteArray>& before = inoutSnapshot.Files;
    QMap<QString, QByteArray> after = before;
    after.insert(destination, after.take(source));
    QMap<QString, QList<RenderGraphShaderInclude>> previousIncludes;
    for (QMap<QString, QByteArray>::const_iterator file = before.constBegin(); file != before.constEnd(); ++file)
    {
        if (IsRenderGraphShaderSource(file.key()) == false)
        {
            continue;
        }
        const QList<RenderGraphShaderInclude> includes = ListRenderGraphShaderIncludes(before, file.key());
        previousIncludes.insert(file.key(), includes);
        const QString moved = MapMovedPath(file.key(), source, destination);
        QStringList names;
        bool hasRename = false;
        for (const RenderGraphShaderInclude& include : includes)
        {
            if (include.Kind != RenderGraphShaderIncludeKind::Package ||
                (file.key() != source && include.File != source))
            {
                names.append(QString());
                continue;
            }
            const QString target = MapMovedPath(include.File, source, destination);
            const QString name = MakeIncludeName(moved, target);
            if (name.isEmpty() == true)
            {
                outError =
                    file.key() == source
                        ? QStringLiteral("'%1' includes '%2', which is outside the folder '%3' would move to. "
                                         "Includes may only reach the same folder or below. Choose a folder that "
                                         "contains '%2', or move '%2' first.")
                              .arg(source, target, QFileInfo(destination).path())
                        : QStringLiteral("'%1' includes '%2', and '%3' is outside the folder of '%1'. Includes may "
                                         "only reach the same folder or below. Choose a destination in or below "
                                         "'%4', or move '%1' first.")
                              .arg(file.key(), source, destination, QFileInfo(file.key()).path());
                return RenderGraphDocumentStatus::InvalidEdit;
            }
            names.append(name);
            hasRename = true;
        }
        if (hasRename == true)
        {
            after.insert(moved, ReplaceRenderGraphShaderIncludeNames(after.value(moved), moved, names));
        }
    }
    // Every directive must still reach the same file; a new name could otherwise be shadowed.
    for (QMap<QString, QList<RenderGraphShaderInclude>>::const_iterator file = previousIncludes.constBegin();
         file != previousIncludes.constEnd();
         ++file)
    {
        const QString moved = MapMovedPath(file.key(), source, destination);
        const QList<RenderGraphShaderInclude> includes = ListRenderGraphShaderIncludes(after, moved);
        bool isSame = includes.size() == file.value().size();
        for (qsizetype index = 0; isSame == true && index < includes.size(); ++index)
        {
            const RenderGraphShaderInclude& previous = file.value().at(index);
            const RenderGraphShaderInclude& current = includes.at(index);
            const bool isRepaired = previous.Kind == RenderGraphShaderIncludeKind::Unavailable &&
                                    current.Kind == RenderGraphShaderIncludeKind::Package &&
                                    current.File == destination;
            isSame = isRepaired == true || (current.Kind == previous.Kind &&
                                            current.File == MapMovedPath(previous.File, source, destination));
            if (isSame == false)
            {
                outError = QStringLiteral("After the move, include \"%1\" in '%2' would reach a different file. "
                                          "Choose another name for '%3', or rename the file it would shadow.")
                               .arg(current.Name, moved, destination);
                return RenderGraphDocumentStatus::Conflict;
            }
        }
        if (isSame == false)
        {
            outError = QStringLiteral("Could not rewrite the includes of '%1'. Edit them in Source, then move the "
                                      "file again.")
                           .arg(moved);
            return RenderGraphDocumentStatus::InvalidEdit;
        }
    }
    // Manifests name program and query provider sources, and graphs name Buffer struct sources, by package-relative
    // path.
    const QByteArray sourceName = QFileInfo(source).fileName().toUtf8();
    for (QMap<QString, QByteArray>::iterator file = after.begin(); file != after.end(); ++file)
    {
        const bool isManifest = file.key().endsWith(QStringLiteral(".lushader.json"));
        const bool isGraph = file.key().endsWith(QStringLiteral(".lurender.json"));
        if ((isManifest == false && isGraph == false) || file.value().contains(sourceName) == false)
        {
            continue;
        }
        const QJsonDocument parsed = QJsonDocument::fromJson(file.value());
        if (parsed.isObject() == false)
        {
            outError = QStringLiteral("'%1' mentions '%2' but is not valid JSON, so its reference cannot be updated. "
                                      "Repair it in Source, then move the file again.")
                           .arg(file.key(), source);
            return RenderGraphDocumentStatus::Malformed;
        }
        QJsonValue value = parsed.object();
        bool hasChanged = false;
        if (isManifest == true)
        {
            QJsonObject manifest = value.toObject();
            QJsonValue programs = manifest.value(QStringLiteral("programs"));
            if (ReplaceSourceField(programs, QStringLiteral("source"), source, destination) == true)
            {
                manifest.insert(QStringLiteral("programs"), programs);
                value = manifest;
                hasChanged = true;
            }
            QJsonValue slots = manifest.value(QStringLiteral("query_slots"));
            const bool hasProvider = ReplaceSourceField(slots, QStringLiteral("source"), source, destination);
            const bool hasInterface =
                ReplaceSourceField(slots, QStringLiteral("interface_source"), source, destination);
            if (hasProvider == true || hasInterface == true)
            {
                manifest.insert(QStringLiteral("query_slots"), slots);
                value = manifest;
                hasChanged = true;
            }
        }
        else
        {
            QJsonObject graph = value.toObject();
            QJsonArray configurations = graph.value(QStringLiteral("configurations")).toArray();
            for (qsizetype index = 0; index < configurations.size(); ++index)
            {
                QJsonObject configuration = configurations.at(index).toObject();
                QJsonArray nodes = configuration.value(QStringLiteral("nodes")).toArray();
                for (qsizetype nodeIndex = 0; nodeIndex < nodes.size(); ++nodeIndex)
                {
                    QJsonObject node = nodes.at(nodeIndex).toObject();
                    QJsonObject record = node.value(QStringLiteral("shader_struct")).toObject();
                    if (record.value(QStringLiteral("source")).toString() != source)
                    {
                        continue;
                    }
                    record.insert(QStringLiteral("source"), destination);
                    node.insert(QStringLiteral("shader_struct"), record);
                    nodes.replace(nodeIndex, node);
                    configuration.insert(QStringLiteral("nodes"), nodes);
                    configurations.replace(index, configuration);
                    hasChanged = true;
                }
            }
            if (hasChanged == true)
            {
                graph.insert(QStringLiteral("configurations"), configurations);
                value = graph;
            }
        }
        if (hasChanged == true)
        {
            file.value() = EncodeCanonicalJson(value.toObject());
        }
    }
    inoutSnapshot.Files = foundation::Move(after);
    return RenderGraphDocumentStatus::Ok;
}
} // namespace ludus::editor
