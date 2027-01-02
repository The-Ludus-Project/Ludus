#include "internal/world_tag_changes.h"

#include "internal/project_file_list.h"
#include "internal/project_files.h"
#include "internal/world_document.h"
#include "internal/world_grid_save.h"

#include <ludus/foundation/base/core.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QLockFile>
#include <QSharedPointer>

namespace ludus::editor
{
namespace
{
using namespace foundation;

constexpr QLatin1StringView WORLD_EXTENSION{".world.json"};
/// World > Open and New also accept plain JSON names, which other project data shares.
constexpr QLatin1StringView JSON_EXTENSION{".json"};
constexpr QLatin1StringView LOCK_EXTENSION{".ludus-editor-lock"};
/// Recovery files live with the project's removed files, which project templates keep out of version control.
constexpr QLatin1StringView RECORD_FOLDER{".ludus-trash"};
/// Present only while a change is being written, or after it stopped partway.
constexpr QLatin1StringView PENDING_RECORD{".ludus-trash/world-tags.pending"};
/// The last applied change, for RestorePreviousWorldTags.
constexpr QLatin1StringView PREVIOUS_RECORD{".ludus-trash/world-tags.previous"};
constexpr QByteArrayView RECORD_MAGIC{"LUDUS-TAG-CHANGE-1\n"};
/// Hexadecimal SHA-256 digest and its line end.
constexpr qsizetype RECORD_DIGEST_BYTES = 65;
constexpr int64 MEBIBYTE = int64{1024} * 1024;
/// Entries and bytes one scan reads on the GUI thread before it reports an incomplete result.
constexpr int32 MAX_SCAN_ENTRIES = 65536;
constexpr int64 MAX_SCAN_BYTES = 128 * MEBIBYTE; // ludus-style: magic-number scan budget in mebibytes
/// A record stores the previous files as Base64 inside JSON: 4/3 of their size and a small header.
constexpr int64 MAX_RECORD_BYTES = 2 * MAX_SCAN_BYTES;
/// Longest source file searched for a tag.
constexpr int64 MAX_REFERENCE_BYTES = 4 * MEBIBYTE; // ludus-style: magic-number file budget in mebibytes
/// Places listed before the search stops.
constexpr int32 MAX_REFERENCES = 200;

const QString ENTITIES = QStringLiteral("entities");
const QString COMPONENTS = QStringLiteral("components");

[[nodiscard]] QString GetPath(const QString& projectRoot, const QString& relative)
{
    return QDir(projectRoot).filePath(relative);
}

[[nodiscard]] WorldTagChangeResult MakeResult(WorldTagChangeStatus status, const QString& problem = {})
{
    return { .Status = status, .Problem = problem };
}

/// Holds the editor lock of every file in a change, so another editor cannot save one of them meanwhile.
class ChangeLocks final
{
public:
    /// @return False with outProblem when a file is locked; the locks taken so far release on destruction.
    [[nodiscard]] bool Lock(const QString& projectRoot, const QList<WorldTagFile>& files, QString& outProblem)
    {
        for (const WorldTagFile& file : files)
        {
            const QString path = GetPath(projectRoot, file.Path) + QString(LOCK_EXTENSION);
            QSharedPointer<QLockFile> lock = QSharedPointer<QLockFile>::create(path);
            if (QFileInfo(path).isSymLink() == true || lock->tryLock(0) == false)
            {
                outProblem = QStringLiteral("%1 is locked or its folder is read-only. Close the other editor that is "
                                            "saving it, or allow writing, then retry.")
                                 .arg(file.Path);
                return false;
            }
            mLocks.append(lock);
        }
        return true;
    }

private:
    QList<QSharedPointer<QLockFile>> mLocks;
};

[[nodiscard]] QByteArray EncodeRecord(const WorldTagChange& change)
{
    QJsonArray files;
    for (const WorldTagFile& file : change.Files)
    {
        files.append(QJsonObject{{QStringLiteral("path"), file.Path},
                                 {QStringLiteral("before"), QString::fromLatin1(file.Before.toBase64())},
                                 {QStringLiteral("after"), QString::fromLatin1(file.AfterDigest)},
                                 {ENTITIES, file.EntityCount}});
    }
    const QByteArray body = QJsonDocument(QJsonObject{{QStringLiteral("tag"), change.Tag},
                                                      {QStringLiteral("replacement"), change.Replacement},
                                                      {QStringLiteral("files"), files}})
                                .toJson(QJsonDocument::Compact);
    return RECORD_MAGIC.toByteArray() + ComputeSaveDigest(body) + '\n' + body;
}

/// A record is a local file, so its paths are checked like any other input before they are read or written.
[[nodiscard]] bool IsRecordPath(const QString& path)
{
    return QDir::isRelativePath(path) == true && QDir::cleanPath(path) == path &&
           path.startsWith(QStringLiteral("../")) == false &&
           (path == PROJECT_TAG_FILE || path.endsWith(WORLD_EXTENSION, Qt::CaseInsensitive) == true);
}

[[nodiscard]] bool ReadRecord(const QString& projectRoot, const QString& relative, WorldTagChange& outChange)
{
    QByteArray bytes;
    QString ignored;
    if (ProjectFiles::Read(projectRoot, GetPath(projectRoot, relative), MAX_RECORD_BYTES, bytes, ignored) == false ||
        bytes.startsWith(RECORD_MAGIC) == false)
    {
        return false;
    }
    const QByteArray digest = bytes.mid(RECORD_MAGIC.size(), RECORD_DIGEST_BYTES);
    const QByteArray body = bytes.mid(RECORD_MAGIC.size() + RECORD_DIGEST_BYTES);
    if (digest != ComputeSaveDigest(body) + '\n')
    {
        return false;
    }
    const QJsonObject record = QJsonDocument::fromJson(body).object();
    WorldTagChange change
    {
        .Tag = record.value(QStringLiteral("tag")).toString(),
        .Replacement = record.value(QStringLiteral("replacement")).toString(),
        .Files = {},
    };
    for (const QJsonValue value : record.value(QStringLiteral("files")).toArray())
    {
        const QJsonObject file = value.toObject();
        const QString path = file.value(QStringLiteral("path")).toString();
        if (IsRecordPath(path) == false)
        {
            return false;
        }
        change.Files.append(
        {
            .Path = path,
            .Before = QByteArray::fromBase64(file.value(QStringLiteral("before")).toString().toLatin1()),
            .After = {},
            .AfterDigest = file.value(QStringLiteral("after")).toString().toLatin1(),
            .EntityCount = file.value(ENTITIES).toInt(),
        });
    }
    if (change.Tag.isEmpty() == true || change.Files.isEmpty() == true)
    {
        return false;
    }
    outChange = foundation::Move(change);
    return true;
}

/// Write each file's After, or put every Before back when one write fails.
[[nodiscard]] WorldTagChangeResult
ReplaceFiles(const QString& projectRoot, const QList<WorldTagFile>& files, SaveFileWriter& inoutWriter)
{
    for (qsizetype index = 0; index < files.size(); ++index)
    {
        QString detail;
        if (inoutWriter.Write(GetPath(projectRoot, files.at(index).Path), files.at(index).After, detail) == true)
        {
            continue;
        }
        QString problem = QStringLiteral("Could not write %1 (%2).").arg(files.at(index).Path, detail);
        bool isRestored = true;
        // The failed write can still have landed, so that file is checked too.
        for (qsizetype written = index; written >= 0; --written)
        {
            const WorldTagFile& file = files.at(written);
            const QString path = GetPath(projectRoot, file.Path);
            QByteArray current;
            QString ignored;
            const bool isUnchanged =
                ProjectFiles::Read(projectRoot, path, WorldDocument::MAX_BYTES, current, ignored) == true &&
                current == file.Before;
            if (isUnchanged == false && inoutWriter.Write(path, file.Before, detail) == false)
            {
                isRestored = false;
                problem += QStringLiteral(" %1 could not be put back (%2).").arg(file.Path, detail);
            }
        }
        if (isRestored == true)
        {
            return MakeResult(WorldTagChangeStatus::NotSaved,
                              problem + QStringLiteral(" Every file is as it was. Check free space and permissions, "
                                                       "then retry."));
        }
        return MakeResult(WorldTagChangeStatus::Interrupted,
                          problem + QStringLiteral(" Check free space and permissions, then open a World or Project "
                                                   "Tags to put the remaining files back."));
    }
    return MakeResult(WorldTagChangeStatus::Applied);
}

/// Write the pending record, then the files. The pending record remains only when the files need repair.
[[nodiscard]] WorldTagChangeResult WriteChange(const QString& projectRoot,
                                               const WorldTagChange& record,
                                               const QList<WorldTagFile>& files,
                                               SaveFileWriter& inoutWriter)
{
    const QDir root(projectRoot);
    QString detail;
    if (QFileInfo(root.filePath(RECORD_FOLDER)).isSymLink() == true || root.mkpath(RECORD_FOLDER) == false ||
        inoutWriter.Write(GetPath(projectRoot, PENDING_RECORD), EncodeRecord(record), detail) == false)
    {
        static_cast<void>(inoutWriter.Remove(GetPath(projectRoot, PENDING_RECORD)));
        return MakeResult(
            WorldTagChangeStatus::NotSaved,
            QStringLiteral("Could not write the recovery record in %1 (%2). Every file is as it was. Make "
                           "that folder writable, then retry.")
                .arg(QString(RECORD_FOLDER), detail));
    }
    WorldTagChangeResult result = ReplaceFiles(projectRoot, files, inoutWriter);
    if (result.Status == WorldTagChangeStatus::NotSaved)
    {
        static_cast<void>(inoutWriter.Remove(GetPath(projectRoot, PENDING_RECORD)));
    }
    return result;
}

/// Keep the completed change for a later restore. The pending record stands in for it when this fails.
void KeepRecord(const QString& projectRoot, const WorldTagChange& change, SaveFileWriter& inoutWriter)
{
    QString ignored;
    if (inoutWriter.Write(GetPath(projectRoot, PREVIOUS_RECORD), EncodeRecord(change), ignored) == true)
    {
        static_cast<void>(inoutWriter.Remove(GetPath(projectRoot, PENDING_RECORD)));
    }
}

enum class FileRevision : uint8
{
    Before,
    After,
    Other,
};

/// Compare a file with a recorded change. inoutFile.After receives the bytes on disk for FileRevision::After.
[[nodiscard]] FileRevision ReadRevision(const QString& projectRoot, WorldTagFile& inoutFile)
{
    QByteArray current;
    QString ignored;
    if (ProjectFiles::Read(projectRoot,
                           GetPath(projectRoot, inoutFile.Path),
                           WorldDocument::MAX_BYTES,
                           current,
                           ignored) == false)
    {
        return FileRevision::Other;
    }
    if (current == inoutFile.Before)
    {
        return FileRevision::Before;
    }
    if (ComputeSaveDigest(current) != inoutFile.AfterDigest)
    {
        return FileRevision::Other;
    }
    inoutFile.After = foundation::Move(current);
    return FileRevision::After;
}

/// The replacement that puts a changed file back.
[[nodiscard]] WorldTagFile MakeReverse(const WorldTagFile& file)
{
    return
    {
        .Path = file.Path,
        .Before = file.After,
        .After = file.Before,
        .AfterDigest = ComputeSaveDigest(file.Before),
        .EntityCount = file.EntityCount,
    };
}

/// Whether JSON without the World extension is a World: it names a schema and lists entities.
[[nodiscard]] bool IsWorldContent(const QByteArray& bytes)
{
    if (bytes.contains(QByteArrayLiteral("\"entities\"")) == false)
    {
        return false;
    }
    const QJsonObject document = QJsonDocument::fromJson(bytes).object();
    return document.value(QStringLiteral("schema")).isString() == true && document.value(ENTITIES).isArray() == true;
}

[[nodiscard]] bool IsIdentifierCharacter(char value)
{
    return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') || (value >= '0' && value <= '9') ||
           value == '_' || value == '-' || value == '.';
}

[[nodiscard]] bool IsQuote(char value)
{
    return value == '"' || value == '\'' || value == '`';
}

/// Whether the tag at `start` is named there rather than being part of a longer word.
[[nodiscard]] bool IsTagAt(const QByteArray& bytes, qsizetype start, qsizetype size, bool shouldRequireQuotes)
{
    const char before = start > 0 ? bytes.at(start - 1) : '\0';
    const char after = start + size < bytes.size() ? bytes.at(start + size) : '\0';
    if (shouldRequireQuotes == true)
    {
        return IsQuote(before) == true && IsQuote(after) == true;
    }
    return IsIdentifierCharacter(before) == false && IsIdentifierCharacter(after) == false;
}
} // namespace

int32 WorldTagChange::CountWorlds() const
{
    int32 count = 0;
    for (const WorldTagFile& file : Files)
    {
        count += file.EntityCount > 0 ? 1 : 0;
    }
    return count;
}

int32 WorldTagChange::CountEntities() const
{
    int32 count = 0;
    for (const WorldTagFile& file : Files)
    {
        count += file.EntityCount;
    }
    return count;
}

QByteArray EncodeProjectTags(const QStringList& tags)
{
    return QJsonDocument(
               QJsonObject{{QStringLiteral("version"), 1}, {QStringLiteral("tags"), QJsonArray::fromStringList(tags)}})
        .toJson();
}

WorldTagScan ScanWorldTags(const QString& projectRoot, const QStringList& tags)
{
    WorldTagScan scan;
    const QDir root(projectRoot);
    const ProjectFileList worlds = ListProjectFiles(projectRoot, {QString(JSON_EXTENSION)}, MAX_SCAN_ENTRIES);
    if (worlds.IsComplete == false)
    {
        scan.Problem =
            worlds.UnreadableFolder.isEmpty() == false
                ? QStringLiteral("The folder %1 could not be read, so its Worlds were not counted. Allow reading it, "
                                 "then retry.")
                      .arg(worlds.UnreadableFolder)
                : QStringLiteral("The project has more than %1 files and folders, so some Worlds were not counted. "
                                 "Move generated files into out or build, then retry.")
                      .arg(MAX_SCAN_ENTRIES);
    }
    int64 readBytes = 0;
    for (const QString& relative : worlds.Paths)
    {
        const QFileInfo entry(root.filePath(relative));
        const bool isNamedWorld = relative.endsWith(WORLD_EXTENSION, Qt::CaseInsensitive);
        QByteArray bytes;
        QString ignored;
        if (isNamedWorld == false)
        {
            // Other JSON data is not a World, and a file past the World limit could not have opened as one.
            const bool isRead =
                ProjectFiles::Read(projectRoot, entry.filePath(), WorldDocument::MAX_BYTES, bytes, ignored);
            if (isRead == true ? IsWorldContent(bytes) == false : entry.size() > WorldDocument::MAX_BYTES)
            {
                continue;
            }
        }
        if (entry.size() > MAX_SCAN_BYTES - readBytes)
        {
            scan.Problem =
                QStringLiteral("The project's Worlds are larger than %1 MiB together, so %2 was not counted. "
                               "Rename the tag in a smaller copy of the project.")
                    .arg(MAX_SCAN_BYTES / MEBIBYTE)
                    .arg(relative);
            break;
        }
        QJsonDocument document;
        if (bytes.isEmpty() == false ||
            ProjectFiles::Read(projectRoot, entry.filePath(), WorldDocument::MAX_BYTES, bytes, ignored) == true)
        {
            document = QJsonDocument::fromJson(bytes);
        }
        readBytes += bytes.size();
        if (document.object().value(ENTITIES).isArray() == false)
        {
            if (scan.Problem.isEmpty() == true)
            {
                scan.Problem = QStringLiteral("%1 could not be read as a World, so its tags are unknown. Repair it, "
                                              "restore a working copy or remove it from the project, then retry.")
                                   .arg(relative);
            }
            continue;
        }
        scan.ReadWorlds.append(relative);
        WorldTagMembership membership{ .World = relative, .EntityCounts = {} };
        for (const QJsonValue entity : document.object().value(ENTITIES).toArray())
        {
            const QJsonObject components = entity.toObject().value(COMPONENTS).toObject();
            for (const QString& tag : tags)
            {
                if (components.contains(tag) == true)
                {
                    ++membership.EntityCounts[tag];
                }
            }
        }
        if (membership.EntityCounts.isEmpty() == false)
        {
            scan.Worlds.append(membership);
        }
    }
    return scan;
}

QByteArray ReplaceWorldTag(const QByteArray& world, const QString& tag, const QString& replacement)
{
    QJsonObject document = QJsonDocument::fromJson(world).object();
    const bool isIndented = world.trimmed() == QJsonDocument(document).toJson(QJsonDocument::Indented).trimmed();
    QJsonArray entities = document.value(ENTITIES).toArray();
    for (qsizetype index = 0; index < entities.size(); ++index)
    {
        QJsonObject entity = entities.at(index).toObject();
        QJsonObject components = entity.value(COMPONENTS).toObject();
        if (components.contains(tag) == false)
        {
            continue;
        }
        const QJsonValue value = components.take(tag);
        if (replacement.isEmpty() == false)
        {
            components.insert(replacement, value);
        }
        entity.insert(COMPONENTS, components);
        entities.replace(index, entity);
    }
    document.insert(ENTITIES, entities);
    return isIndented == true ? QJsonDocument(document).toJson(QJsonDocument::Indented)
                              : QJsonDocument(document).toJson(QJsonDocument::Compact) + '\n';
}

WorldTagChangeResult
ApplyWorldTagChange(const QString& projectRoot, const WorldTagChange& change, SaveFileWriter& inoutWriter)
{
    ChangeLocks locks;
    QString problem;
    if (locks.Lock(projectRoot, change.Files, problem) == false)
    {
        return MakeResult(WorldTagChangeStatus::Refused, problem);
    }
    for (const WorldTagFile& file : change.Files)
    {
        QByteArray current;
        QString ignored;
        if (ProjectFiles::Read(projectRoot,
                               GetPath(projectRoot, file.Path),
                               WorldDocument::MAX_BYTES,
                               current,
                               ignored) == false ||
            current != file.Before)
        {
            return MakeResult(
                WorldTagChangeStatus::Refused,
                QStringLiteral("%1 changed while this was being prepared. Nothing was written. Retry.").arg(file.Path));
        }
    }
    const WorldTagChangeResult result = WriteChange(projectRoot, change, change.Files, inoutWriter);
    if (result.Status == WorldTagChangeStatus::Applied)
    {
        KeepRecord(projectRoot, change, inoutWriter);
    }
    return result;
}

bool ReadPreviousWorldTags(const QString& projectRoot, WorldTagChange& outChange)
{
    return ReadRecord(projectRoot, PREVIOUS_RECORD, outChange);
}

WorldTagChangeResult RestorePreviousWorldTags(const QString& projectRoot, SaveFileWriter& inoutWriter)
{
    WorldTagChange change;
    if (ReadPreviousWorldTags(projectRoot, change) == false)
    {
        return MakeResult(WorldTagChangeStatus::Refused,
                          QStringLiteral("There is no earlier tag change to restore in this project."));
    }
    ChangeLocks locks;
    QString problem;
    for (const WorldTagFile& file : change.Files)
    {
        if (QFileInfo::exists(GetPath(projectRoot, file.Path)) == false)
        {
            return MakeResult(WorldTagChangeStatus::Refused,
                              QStringLiteral("%1 no longer exists. Nothing was written. Restore that file, then retry.")
                                  .arg(file.Path));
        }
    }
    if (locks.Lock(projectRoot, change.Files, problem) == false)
    {
        return MakeResult(WorldTagChangeStatus::Refused, problem);
    }
    QList<WorldTagFile> files;
    for (WorldTagFile& file : change.Files)
    {
        const FileRevision revision = ReadRevision(projectRoot, file);
        if (revision == FileRevision::Other)
        {
            const QString repair =
                change.Replacement.isEmpty() == true
                    ? QStringLiteral("Create “%1” again and add it to the entities that need it.").arg(change.Tag)
                    : QStringLiteral("Rename “%1” to “%2” instead.").arg(change.Replacement, change.Tag);
            return MakeResult(
                WorldTagChangeStatus::Refused,
                QStringLiteral("%1 was edited after the tag change, and restoring would lose those edits. "
                               "Nothing was written. %2")
                    .arg(file.Path, repair));
        }
        if (revision == FileRevision::After)
        {
            files.append(MakeReverse(file));
        }
    }
    const WorldTagChangeResult result = WriteChange(projectRoot, change, files, inoutWriter);
    if (result.Status == WorldTagChangeStatus::Applied)
    {
        static_cast<void>(inoutWriter.Remove(GetPath(projectRoot, PREVIOUS_RECORD)));
        static_cast<void>(inoutWriter.Remove(GetPath(projectRoot, PENDING_RECORD)));
    }
    return result;
}

bool SettleInterruptedWorldTags(const QString& projectRoot,
                                SaveFileWriter& inoutWriter,
                                QString& outNote,
                                QString& outError)
{
    outNote.clear();
    outError.clear();
    const QString pending = GetPath(projectRoot, PENDING_RECORD);
    if (projectRoot.isEmpty() == true || QFileInfo::exists(pending) == false)
    {
        return true;
    }
    WorldTagChange change;
    if (ReadRecord(projectRoot, PENDING_RECORD, change) == false)
    {
        outError =
            QStringLiteral("The record of an unfinished tag change, %1, cannot be read. Check the project's tags "
                           "and Worlds against version control, then delete that file.")
                .arg(QString(PENDING_RECORD));
        return false;
    }
    QList<WorldTagFile> present;
    for (const WorldTagFile& file : change.Files)
    {
        if (QFileInfo::exists(GetPath(projectRoot, file.Path)) == true)
        {
            present.append(file);
        }
    }
    ChangeLocks locks;
    if (locks.Lock(projectRoot, present, outError) == false)
    {
        return false;
    }
    QList<WorldTagFile> changed;
    bool hasPrevious = false;
    for (WorldTagFile& file : present)
    {
        const FileRevision revision = ReadRevision(projectRoot, file);
        hasPrevious = hasPrevious == true || revision == FileRevision::Before;
        if (revision == FileRevision::After)
        {
            changed.append(MakeReverse(file));
        }
    }
    if (hasPrevious == false)
    {
        // Every file was written and only the bookkeeping is left.
        KeepRecord(projectRoot, change, inoutWriter);
        return true;
    }
    for (const WorldTagFile& file : changed)
    {
        QString detail;
        if (inoutWriter.Write(GetPath(projectRoot, file.Path), file.After, detail) == false)
        {
            outError =
                QStringLiteral("A tag change stopped partway and %1 could not be put back (%2). Check free space "
                               "and permissions, then retry.")
                    .arg(file.Path, detail);
            return false;
        }
    }
    static_cast<void>(inoutWriter.Remove(pending));
    if (changed.isEmpty() == false)
    {
        outNote = QStringLiteral("A change to the tag “%1” stopped partway, so its previous files were put back.")
                      .arg(change.Tag);
    }
    return true;
}

QStringList FindMissingProjectTags(const QJsonObject& world, const WorldDocument& definition)
{
    QStringList missing;
    for (const QJsonValue entity : world.value(ENTITIES).toArray())
    {
        const QJsonObject components = entity.toObject().value(COMPONENTS).toObject();
        for (QJsonObject::const_iterator component = components.constBegin(); component != components.constEnd();
             ++component)
        {
            if (component.value().isObject() == true && component.value().toObject().isEmpty() == true &&
                missing.contains(component.key()) == false && definition.Component(component.key()).isEmpty() == true)
            {
                missing.append(component.key());
            }
        }
    }
    missing.sort();
    return missing;
}

WorldTagReferences
FindWorldTagReferences(const QString& projectRoot, const QString& tag, const QStringList& changedFiles)
{
    const QStringList shaderSuffixes{QStringLiteral(".lusl"),
                                     QStringLiteral(".luslh"),
                                     QStringLiteral(".slang"),
                                     QStringLiteral(".slangh")};
    const QStringList sourceSuffixes{QStringLiteral(".luau"),
                                     QStringLiteral(".lua"),
                                     QStringLiteral(".json"),
                                     QStringLiteral(".h"),
                                     QStringLiteral(".hpp"),
                                     QStringLiteral(".cpp")};
    WorldTagReferences references;
    const QDir root(projectRoot);
    const ProjectFileList sources = ListProjectFiles(projectRoot, shaderSuffixes + sourceSuffixes, MAX_SCAN_ENTRIES);
    references.IsComplete = sources.IsComplete;
    const QByteArray name = tag.toUtf8();
    int64 readBytes = 0;
    for (const QString& relative : sources.Paths)
    {
        if (relative == PROJECT_TAG_FILE || changedFiles.contains(relative) == true ||
            relative.endsWith(WORLD_EXTENSION, Qt::CaseInsensitive) == true)
        {
            continue;
        }
        QFile file(root.filePath(relative));
        if (file.size() > MAX_REFERENCE_BYTES || file.size() > MAX_SCAN_BYTES - readBytes ||
            file.open(QIODevice::ReadOnly) == false)
        {
            references.IsComplete = false;
            continue;
        }
        const QByteArray bytes = file.readAll();
        readBytes += bytes.size();
        bool isShader = false;
        for (const QString& suffix : shaderSuffixes)
        {
            isShader = isShader == true || relative.endsWith(suffix, Qt::CaseInsensitive) == true;
        }
        int32 line = 1;
        qsizetype counted = 0;
        for (qsizetype start = bytes.indexOf(name); start >= 0; start = bytes.indexOf(name, start + name.size()))
        {
            if (IsTagAt(bytes, start, name.size(), isShader == false) == false)
            {
                continue;
            }
            line += static_cast<int32>(QByteArrayView(bytes).sliced(counted, start - counted).count('\n'));
            counted = start;
            const QString place = QStringLiteral("%1:%2").arg(relative).arg(line);
            if (references.Places.isEmpty() == false && references.Places.last() == place)
            {
                continue;
            }
            if (references.Places.size() >= MAX_REFERENCES)
            {
                references.IsComplete = false;
                return references;
            }
            references.Places.append(place);
        }
    }
    return references;
}
} // namespace ludus::editor
