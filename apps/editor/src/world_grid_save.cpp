#include "internal/world_grid_save.h"

#include "internal/editor_file_write.h"
#include "internal/world_document.h"

#include <ludus/content/voxel_format/luvox.h>
#include <ludus/foundation/base/core.h>

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>

// The record is a redo log for the pair with an undo image for the World. Thanks to C. Mohan, Don Haderle, Bruce
// Lindsay, Hamid Pirahesh and Peter Schwarz, "ARIES: A Transaction Recovery Method Supporting Fine-Granularity
// Locking and Partial Rollbacks Using Write-Ahead Logging", ACM TODS 17(1), 1992, pp. 94-162,
// https://doi.org/10.1145/128765.128770: log before the data changes, and repeat recovery safely after another stop.
// One save has one record and whole-file images, so page numbers and compensation records are not needed.

namespace ludus::editor
{
namespace
{
using namespace foundation;

constexpr QByteArrayView RECORD_MAGIC{"LUDUS-WORLD-SAVE-1\n"};
constexpr qsizetype DIGEST_HEX_BYTES = 64;
/// The JSON line holds one path, one digest and three byte counts.
constexpr qsizetype MAX_RECORD_HEADER_BYTES = 65536;
constexpr int64 MAX_GRID_BYTES = static_cast<int64>(content::voxel_format::MAX_ASSET_BYTES);
constexpr int64 MAX_RECORD_BYTES = MAX_RECORD_HEADER_BYTES + 2 * WorldDocument::MAX_BYTES + MAX_GRID_BYTES;
constexpr QLatin1StringView GRID_PATH_KEY{"grid"};
constexpr QLatin1StringView PREVIOUS_GRID_KEY{"previous_grid_sha256"};
constexpr QLatin1StringView PREVIOUS_WORLD_BYTES_KEY{"previous_world_bytes"};
constexpr QLatin1StringView WORLD_BYTES_KEY{"world_bytes"};
constexpr QLatin1StringView GRID_BYTES_KEY{"grid_bytes"};

enum class FileState : uint8
{
    Missing,
    Regular,
    Unsafe,
};

[[nodiscard]] FileState GetFileState(const QString& path)
{
    const QFileInfo info(path);
    if (info.isSymLink() == true)
    {
        return FileState::Unsafe;
    }
    if (info.exists() == false)
    {
        return FileState::Missing;
    }
    return info.isFile() == true && info.canonicalFilePath() == info.absoluteFilePath() ? FileState::Regular
                                                                                        : FileState::Unsafe;
}

/// The digest of a regular file at most `maximumBytes` long, or empty when it cannot be read.
[[nodiscard]] QByteArray ComputeFileDigest(const QString& path, int64 maximumBytes)
{
    QFile file(path);
    if (GetFileState(path) != FileState::Regular || file.open(QIODevice::ReadOnly) == false ||
        file.size() > maximumBytes)
    {
        return {};
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (hash.addData(&file) == false || file.error() != QFileDevice::NoError)
    {
        return {};
    }
    return hash.result().toHex();
}

/// Whether `path` holds exactly `bytes`; empty `bytes` stand for a file that does not exist.
[[nodiscard]] bool IsHolding(const QString& path, const QByteArray& bytes, int64 maximumBytes)
{
    return bytes.isEmpty() == true ? GetFileState(path) == FileState::Missing
                                   : ComputeFileDigest(path, maximumBytes) == ComputeSaveDigest(bytes);
}

/// Serializes editors that save one grid from different Worlds.
class GridLock final
{
public:
    explicit GridLock(const QString& gridPath) : mFile(gridPath + QStringLiteral(".ludus-editor-lock"))
    {
        mIsLocked = QFileInfo(mFile.fileName()).isSymLink() == false && mFile.tryLock(0) == true;
    }
    [[nodiscard]] bool IsLocked() const noexcept
    {
        return mIsLocked;
    }

private:
    QLockFile mFile;
    bool mIsLocked = false;
};

[[nodiscard]] QByteArray EncodeRecord(const WorldGridSave& save)
{
    QJsonObject header;
    header.insert(GRID_PATH_KEY, save.GridRelativePath);
    header.insert(PREVIOUS_GRID_KEY, QString::fromLatin1(save.PreviousGridDigest));
    header.insert(PREVIOUS_WORLD_BYTES_KEY, static_cast<qint64>(save.PreviousWorld.size()));
    header.insert(WORLD_BYTES_KEY, static_cast<qint64>(save.World.size()));
    header.insert(GRID_BYTES_KEY, static_cast<qint64>(save.Grid.size()));
    const QByteArray body =
        QJsonDocument(header).toJson(QJsonDocument::Compact) + '\n' + save.PreviousWorld + save.World + save.Grid;
    return RECORD_MAGIC.toByteArray() + ComputeSaveDigest(body) + '\n' + body;
}

/// Read one byte count of the header; false unless it lies in [minimum, maximum].
[[nodiscard]] bool
ReadByteCount(const QJsonObject& header, QLatin1StringView key, int64 minimum, int64 maximum, qsizetype& outCount)
{
    const qint64 count = header.value(key).toInteger(-1);
    if (count < minimum || count > maximum)
    {
        return false;
    }
    outCount = static_cast<qsizetype>(count);
    return true;
}

[[nodiscard]] bool DecodeRecord(const QByteArray& bytes, InterruptedWorldSave& outSave)
{
    const qsizetype bodyStart = RECORD_MAGIC.size() + DIGEST_HEX_BYTES + 1;
    if (bytes.startsWith(RECORD_MAGIC) == false || bytes.size() <= bodyStart || bytes.at(bodyStart - 1) != '\n')
    {
        return false;
    }
    const QByteArray body = bytes.sliced(bodyStart);
    const qsizetype headerBytes = body.indexOf('\n');
    if (bytes.sliced(RECORD_MAGIC.size(), DIGEST_HEX_BYTES) != ComputeSaveDigest(body) || headerBytes < 0 ||
        headerBytes >= MAX_RECORD_HEADER_BYTES)
    {
        return false;
    }
    const QJsonObject header = QJsonDocument::fromJson(body.first(headerBytes)).object();
    InterruptedWorldSave save;
    save.GridRelativePath = header.value(GRID_PATH_KEY).toString();
    save.PreviousGridDigest = header.value(PREVIOUS_GRID_KEY).toString().toLatin1();
    qsizetype previousWorldBytes = 0;
    qsizetype worldBytes = 0;
    qsizetype gridBytes = 0;
    if (save.GridRelativePath.isEmpty() == true || save.PreviousGridDigest.size() != DIGEST_HEX_BYTES ||
        ReadByteCount(header, PREVIOUS_WORLD_BYTES_KEY, 0, WorldDocument::MAX_BYTES, previousWorldBytes) == false ||
        ReadByteCount(header, WORLD_BYTES_KEY, 1, WorldDocument::MAX_BYTES, worldBytes) == false ||
        ReadByteCount(header, GRID_BYTES_KEY, 1, MAX_GRID_BYTES, gridBytes) == false ||
        body.size() != headerBytes + 1 + previousWorldBytes + worldBytes + gridBytes)
    {
        return false;
    }
    save.PreviousWorld = body.sliced(headerBytes + 1, previousWorldBytes);
    save.World = body.sliced(headerBytes + 1 + previousWorldBytes, worldBytes);
    save.Grid = body.last(gridBytes);
    outSave = foundation::Move(save);
    return true;
}

[[nodiscard]] WorldGridSaveResult MakeFailure(WorldGridSaveStatus status, const QString& path, const QString& detail)
{
    return { .Status = status, .FailedPath = path, .Detail = detail };
}

[[nodiscard]] WorldGridSaveResult MakeSaved()
{
    return { .Status = WorldGridSaveStatus::Saved, .FailedPath = {}, .Detail = {} };
}

/// Put the bytes from before a save back into one file; empty `previous` removes a file the save created. The file
/// is read again because a browser folder can hold the new bytes in the session although its disk write failed.
/// @return True once the file holds `previous`.
[[nodiscard]] bool RestoreFile(const QString& path,
                               const QByteArray& previous,
                               const QByteArray& saved,
                               int64 maximumBytes,
                               SaveFileWriter& inoutWriter)
{
    if (IsHolding(path, previous, maximumBytes) == true)
    {
        return true;
    }
    // Bytes that this save did not write belong to another writer.
    if (IsHolding(path, saved, maximumBytes) == false)
    {
        return false;
    }
    QString ignored;
    const bool hasRestored =
        previous.isEmpty() == true ? inoutWriter.Remove(path) : inoutWriter.Write(path, previous, ignored);
    return hasRestored == true || IsHolding(path, previous, maximumBytes) == true;
}

/// Read the grid when it still holds the revision `expectedDigest` identifies.
[[nodiscard]] WorldGridSaveStatus
ReadGridRevision(const QString& path, const QByteArray& expectedDigest, QByteArray& outGrid)
{
    if (GetFileState(path) != FileState::Regular)
    {
        return WorldGridSaveStatus::GridMissing;
    }
    QFile file(path);
    if (file.open(QIODevice::ReadOnly) == false)
    {
        return WorldGridSaveStatus::GridUnavailable;
    }
    if (file.size() > MAX_GRID_BYTES)
    {
        return WorldGridSaveStatus::GridChanged;
    }
    const QByteArray bytes = file.readAll();
    if (file.error() != QFileDevice::NoError)
    {
        return WorldGridSaveStatus::GridUnavailable;
    }
    if (ComputeSaveDigest(bytes) != expectedDigest)
    {
        return WorldGridSaveStatus::GridChanged;
    }
    outGrid = bytes;
    return WorldGridSaveStatus::Saved;
}

[[nodiscard]] QString GetGridPath(const QString& projectRoot, const InterruptedWorldSave& save)
{
    return QDir(projectRoot).filePath(save.GridRelativePath);
}
} // namespace

bool SaveFileWriter::Write(const QString& path, const QByteArray& bytes, QString& outError)
{
    if (QFileInfo(path).isSymLink() == true)
    {
        outError = QStringLiteral("the destination is a symbolic link");
        return false;
    }
    return WriteEditorFileAtomically(path, bytes, outError);
}

bool SaveFileWriter::Remove(const QString& path)
{
    return QFile::remove(path) == true || GetFileState(path) == FileState::Missing;
}

SaveFileWriter& GetDefaultSaveWriter()
{
    static SaveFileWriter writer;
    return writer;
}

QByteArray ComputeSaveDigest(const QByteArray& bytes)
{
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
}

WorldGridSaveStatus CheckGridRevision(const QString& path, const QByteArray& expectedDigest)
{
    QByteArray ignored;
    return ReadGridRevision(path, expectedDigest, ignored);
}

WorldGridSaveResult SaveGridRevision(const QString& path,
                                     const QByteArray& expectedDigest,
                                     const QByteArray& grid,
                                     SaveFileWriter& inoutWriter)
{
    const GridLock lock(path);
    if (lock.IsLocked() == false)
    {
        return MakeFailure(WorldGridSaveStatus::GridUnavailable, path, QStringLiteral("another editor is saving it"));
    }
    QByteArray previous;
    const WorldGridSaveStatus revision = ReadGridRevision(path, expectedDigest, previous);
    if (revision != WorldGridSaveStatus::Saved)
    {
        return MakeFailure(revision, path, {});
    }
    QString detail;
    if (inoutWriter.Write(path, grid, detail) == false)
    {
        const bool hasRestored = RestoreFile(path, previous, grid, MAX_GRID_BYTES, inoutWriter);
        return MakeFailure(hasRestored == true ? WorldGridSaveStatus::NotSaved : WorldGridSaveStatus::Interrupted,
                           path,
                           detail);
    }
    return MakeSaved();
}

WorldGridSaveResult CreateGridFile(const QString& path, const QByteArray& grid, SaveFileWriter& inoutWriter)
{
    const GridLock lock(path);
    if (lock.IsLocked() == false || GetFileState(path) != FileState::Missing)
    {
        return MakeFailure(WorldGridSaveStatus::NotSaved, path, QStringLiteral("the file already exists"));
    }
    QString detail;
    if (inoutWriter.Write(path, grid, detail) == false)
    {
        static_cast<void>(RestoreFile(path, {}, grid, MAX_GRID_BYTES, inoutWriter));
        return MakeFailure(WorldGridSaveStatus::NotSaved, path, detail);
    }
    return MakeSaved();
}

QString DescribeGridSaveFailure(const QString& gridName, const WorldGridSaveResult& result)
{
    const QString detail = result.Detail.isEmpty() == true ? QString() : QStringLiteral(" (%1)").arg(result.Detail);
    switch (result.Status)
    {
        case WorldGridSaveStatus::Saved:
            return {};
        case WorldGridSaveStatus::GridChanged:
            return QStringLiteral("%1 changed on disk since you opened it, so nothing was written. Your cells remain "
                                  "open. Choose Private Copy to keep both versions.")
                .arg(gridName);
        case WorldGridSaveStatus::GridMissing:
            return QStringLiteral("%1 was removed or replaced since you opened it, so nothing was written. Your cells "
                                  "remain open. Choose Private Copy to save them as a new asset.")
                .arg(gridName);
        case WorldGridSaveStatus::GridUnavailable:
            return QStringLiteral("%1 cannot be read%2, so nothing was written. Your edits remain open. Close the "
                                  "other writer or restore read access, then save again.")
                .arg(gridName, detail);
        case WorldGridSaveStatus::Interrupted:
            return QStringLiteral("Could not confirm the save of %1%2. Your edits remain open. Check write access and "
                                  "available space, then save again.")
                .arg(gridName, detail);
        case WorldGridSaveStatus::NotSaved:
            break;
    }
    return QStringLiteral("Could not write %1%2. It keeps its previous version on disk and your edits remain open. "
                          "Check write access and available space, then save again.")
        .arg(gridName, detail);
}

QString DescribeWorldAndGridSaveFailure(const QString& gridName, const WorldGridSaveResult& result)
{
    if (result.Status != WorldGridSaveStatus::NotSaved && result.Status != WorldGridSaveStatus::Interrupted)
    {
        return DescribeGridSaveFailure(gridName, result);
    }
    const QString cause =
        QStringLiteral("Could not write %1%2.")
            .arg(QFileInfo(result.FailedPath).fileName(),
                 result.Detail.isEmpty() == true ? QString() : QStringLiteral(" (%1)").arg(result.Detail));
    return cause + (result.Status == WorldGridSaveStatus::NotSaved
                        ? QStringLiteral(" Nothing was saved: the World and %1 keep their previous versions on disk. "
                                         "Your edits remain open. Check write access and available space, then save "
                                         "again.")
                              .arg(gridName)
                        : QStringLiteral(" The World and %1 on disk can be different versions, because the previous "
                                         "files could not all be put back. Your edits remain open. Restore write "
                                         "access and save again, or reopen the World to finish or restore this save.")
                              .arg(gridName));
}

QString GetWorldSaveRecordPath(const QString& worldPath)
{
    return worldPath + QStringLiteral(".ludus-save");
}

WorldGridSaveResult SaveWorldAndGrid(const WorldGridSave& save, SaveFileWriter& inoutWriter)
{
    const GridLock lock(save.GridPath);
    if (lock.IsLocked() == false)
    {
        return MakeFailure(WorldGridSaveStatus::GridUnavailable,
                           save.GridPath,
                           QStringLiteral("another editor is saving it"));
    }
    QByteArray previousGrid;
    const WorldGridSaveStatus revision = ReadGridRevision(save.GridPath, save.PreviousGridDigest, previousGrid);
    if (revision != WorldGridSaveStatus::Saved)
    {
        return MakeFailure(revision, save.GridPath, {});
    }
    const QString record = GetWorldSaveRecordPath(save.WorldPath);
    QString detail;
    QString failedPath;
    if (inoutWriter.Write(record, EncodeRecord(save), detail) == false)
    {
        failedPath = record;
    }
    else if (inoutWriter.Write(save.WorldPath, save.World, detail) == false)
    {
        failedPath = save.WorldPath;
    }
    else if (inoutWriter.Write(save.GridPath, save.Grid, detail) == false)
    {
        failedPath = save.GridPath;
    }
    else
    {
        // Both files are saved. A record that outlives them reads as Complete and is removed later.
        static_cast<void>(inoutWriter.Remove(record));
        return MakeSaved();
    }
    // Restore in reverse order and keep the record until both files are back.
    const bool hasRestored =
        RestoreFile(save.GridPath, previousGrid, save.Grid, MAX_GRID_BYTES, inoutWriter) == true &&
        RestoreFile(save.WorldPath, save.PreviousWorld, save.World, WorldDocument::MAX_BYTES, inoutWriter) == true &&
        inoutWriter.Remove(record) == true;
    return MakeFailure(hasRestored == true ? WorldGridSaveStatus::NotSaved : WorldGridSaveStatus::Interrupted,
                       failedPath,
                       detail);
}

InterruptedWorldSaveState
InspectInterruptedWorldSave(const QString& projectRoot, const QString& worldPath, InterruptedWorldSave& outSave)
{
    const QString record = GetWorldSaveRecordPath(worldPath);
    const FileState recordState = GetFileState(record);
    if (recordState == FileState::Missing)
    {
        return InterruptedWorldSaveState::None;
    }
    QFile file(record);
    if (recordState != FileState::Regular || file.open(QIODevice::ReadOnly) == false || file.size() > MAX_RECORD_BYTES)
    {
        return InterruptedWorldSaveState::Damaged;
    }
    InterruptedWorldSave save;
    if (DecodeRecord(file.readAll(), save) == false)
    {
        return InterruptedWorldSaveState::Damaged;
    }
    const QString gridPath = GetGridPath(projectRoot, save);
    if (QDir::isAbsolutePath(save.GridRelativePath) == true || QDir::cleanPath(gridPath) != gridPath ||
        gridPath.startsWith(projectRoot + QLatin1Char('/')) == false)
    {
        return InterruptedWorldSaveState::Damaged;
    }
    const bool hasPreviousWorld = IsHolding(worldPath, save.PreviousWorld, WorldDocument::MAX_BYTES);
    const bool hasNewWorld = IsHolding(worldPath, save.World, WorldDocument::MAX_BYTES);
    const QByteArray gridDigest = ComputeFileDigest(gridPath, MAX_GRID_BYTES);
    const bool hasPreviousGrid = gridDigest == save.PreviousGridDigest;
    const bool hasNewGrid = gridDigest == ComputeSaveDigest(save.Grid);
    outSave = foundation::Move(save);
    if (hasNewWorld == true && hasNewGrid == true)
    {
        return InterruptedWorldSaveState::Complete;
    }
    if (hasPreviousGrid == true && (hasPreviousWorld == true || hasNewWorld == true))
    {
        return hasNewWorld == true ? InterruptedWorldSaveState::WorldWritten
                                   : InterruptedWorldSaveState::NothingWritten;
    }
    // The World is always written first, so a new grid beside an older World was not left by this save.
    return InterruptedWorldSaveState::Changed;
}

WorldGridSaveResult
FinishInterruptedWorldSave(const QString& projectRoot, const QString& worldPath, SaveFileWriter& inoutWriter)
{
    const QString record = GetWorldSaveRecordPath(worldPath);
    InterruptedWorldSave save;
    InterruptedWorldSaveState state = InspectInterruptedWorldSave(projectRoot, worldPath, save);
    QString detail;
    if (state == InterruptedWorldSaveState::NothingWritten || state == InterruptedWorldSaveState::WorldWritten)
    {
        const QString gridPath = GetGridPath(projectRoot, save);
        const GridLock lock(gridPath);
        if (lock.IsLocked() == false)
        {
            return MakeFailure(WorldGridSaveStatus::GridUnavailable,
                               gridPath,
                               QStringLiteral("another editor is saving it"));
        }
        // Another editor can have saved the grid before this one took its lock.
        state = InspectInterruptedWorldSave(projectRoot, worldPath, save);
        if (state == InterruptedWorldSaveState::NothingWritten)
        {
            if (inoutWriter.Write(worldPath, save.World, detail) == false)
            {
                return MakeFailure(WorldGridSaveStatus::Interrupted, worldPath, detail);
            }
            state = InterruptedWorldSaveState::WorldWritten;
        }
        if (state == InterruptedWorldSaveState::WorldWritten)
        {
            if (inoutWriter.Write(gridPath, save.Grid, detail) == false)
            {
                return MakeFailure(WorldGridSaveStatus::Interrupted, gridPath, detail);
            }
            state = InterruptedWorldSaveState::Complete;
        }
    }
    if (state == InterruptedWorldSaveState::None)
    {
        return MakeSaved();
    }
    if (state != InterruptedWorldSaveState::Complete)
    {
        return MakeFailure(WorldGridSaveStatus::Interrupted,
                           record,
                           QStringLiteral("the files changed after the save stopped"));
    }
    if (inoutWriter.Remove(record) == false)
    {
        return MakeFailure(WorldGridSaveStatus::Interrupted, record, QStringLiteral("the record cannot be removed"));
    }
    return MakeSaved();
}

WorldGridSaveResult
RestoreInterruptedWorldSave(const QString& projectRoot, const QString& worldPath, SaveFileWriter& inoutWriter)
{
    InterruptedWorldSave save;
    const InterruptedWorldSaveState state = InspectInterruptedWorldSave(projectRoot, worldPath, save);
    if (state == InterruptedWorldSaveState::None)
    {
        return { .Status = WorldGridSaveStatus::NotSaved, .FailedPath = {}, .Detail = {} };
    }
    if (state != InterruptedWorldSaveState::NothingWritten && state != InterruptedWorldSaveState::WorldWritten)
    {
        return MakeFailure(WorldGridSaveStatus::Interrupted,
                           GetWorldSaveRecordPath(worldPath),
                           QStringLiteral("the files changed after the save stopped"));
    }
    if (RestoreFile(worldPath, save.PreviousWorld, save.World, WorldDocument::MAX_BYTES, inoutWriter) == false ||
        inoutWriter.Remove(GetWorldSaveRecordPath(worldPath)) == false)
    {
        return MakeFailure(WorldGridSaveStatus::Interrupted, worldPath, {});
    }
    return { .Status = WorldGridSaveStatus::NotSaved, .FailedPath = {}, .Detail = {} };
}
} // namespace ludus::editor
