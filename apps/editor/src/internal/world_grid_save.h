#pragma once

#include <ludus/foundation/base/types.h>

#include <QByteArray>
#include <QString>

namespace ludus::editor
{
/// The file operations one World and grid save performs, replaced by tests to fail or observe a chosen write.
class SaveFileWriter
{
public:
    SaveFileWriter() = default;
    SaveFileWriter(const SaveFileWriter&) = delete;
    SaveFileWriter& operator=(const SaveFileWriter&) = delete;
    virtual ~SaveFileWriter() = default;
    /// Atomically replace or create `path`. On failure outError names the cause.
    [[nodiscard]] virtual bool Write(const QString& path, const QByteArray& bytes, QString& outError);
    /// Remove `path`; true when it no longer exists.
    [[nodiscard]] virtual bool Remove(const QString& path);
};

/// The writer that saves through WriteEditorFileAtomically, shared by every editor.
[[nodiscard]] SaveFileWriter& GetDefaultSaveWriter();

enum class WorldGridSaveStatus : foundation::uint8
{
    /// Every file holds the new revision.
    Saved,
    /// The grid on disk is not the revision the editor opened. Nothing was written.
    GridChanged,
    /// The grid was removed or replaced by something other than a regular file. Nothing was written.
    GridMissing,
    /// The grid cannot be read, or another editor is saving it. Nothing was written.
    GridUnavailable,
    /// A write failed. Every file holds the revision from before the save.
    NotSaved,
    /// A write failed and the previous files could not all be put back. The save record remains when both files were
    /// part of the save.
    Interrupted,
};

struct WorldGridSaveResult final
{
    WorldGridSaveStatus Status = WorldGridSaveStatus::NotSaved;
    /// The file whose check or write failed; empty on Saved.
    QString FailedPath;
    /// The operating system's reason, when there is one.
    QString Detail;
};

/// One World and the grid edited with it. The caller holds the World's editor lock, has checked the World on
/// disk and keeps every buffer alive for the call.
struct WorldGridSave final
{
    QString WorldPath;
    /// The World on disk that the caller accepted as its baseline; empty when this save creates the World.
    QByteArray PreviousWorld;
    QByteArray World;
    QString GridPath;
    /// Project-relative grid path, as the World stores it.
    QString GridRelativePath;
    /// ComputeSaveDigest of the grid revision the editor opened or last saved.
    QByteArray PreviousGridDigest;
    QByteArray Grid;
};

/// Digest that identifies a saved revision.
[[nodiscard]] QByteArray ComputeSaveDigest(const QByteArray& bytes);

/// Compare the grid at `path` with the revision `expectedDigest` identifies, reading it in blocks.
/// @return Saved when they match, else GridChanged, GridMissing or GridUnavailable.
[[nodiscard]] WorldGridSaveStatus CheckGridRevision(const QString& path, const QByteArray& expectedDigest);

/// Replace the grid at `path` only while it still holds the revision `expectedDigest` identifies.
/// Editors saving the same grid from different Worlds take turns through its lock file.
/// @return Saved, NotSaved, or a status from CheckGridRevision.
[[nodiscard]] WorldGridSaveResult SaveGridRevision(const QString& path,
                                                   const QByteArray& expectedDigest,
                                                   const QByteArray& grid,
                                                   SaveFileWriter& inoutWriter);

/// Write a grid to a path that must not exist yet. A failed write leaves no file there.
/// @return Saved or NotSaved.
[[nodiscard]] WorldGridSaveResult
CreateGridFile(const QString& path, const QByteArray& grid, SaveFileWriter& inoutWriter);

/// Explain a grid save that did not complete, naming `gridName` and the next step for the open draft.
[[nodiscard]] QString DescribeGridSaveFailure(const QString& gridName, const WorldGridSaveResult& result);

/// Explain a failed SaveWorldAndGrid, naming the file that stopped it and what the files on disk hold now.
[[nodiscard]] QString DescribeWorldAndGridSaveFailure(const QString& gridName, const WorldGridSaveResult& result);

/// Save a World and its grid as one pair. A record beside the World holds both new files and the previous World
/// before either file changes; writing that record is the durable commit point. The World is written next, then
/// the grid, and removing the record completes the save. A failed write puts the previous files back.
[[nodiscard]] WorldGridSaveResult SaveWorldAndGrid(const WorldGridSave& save, SaveFileWriter& inoutWriter);

/// A save that stopped before completing, read from the record beside its World.
struct InterruptedWorldSave final
{
    /// Empty when the save was creating the World.
    QByteArray PreviousWorld;
    QByteArray World;
    QString GridRelativePath;
    QByteArray PreviousGridDigest;
    QByteArray Grid;

    [[nodiscard]] bool operator==(const InterruptedWorldSave&) const = default;
};

enum class InterruptedWorldSaveState : foundation::uint8
{
    /// There is no record.
    None,
    /// Both files hold the new revision; only the record's removal is left.
    Complete,
    /// Neither file was written. Finishing writes both.
    NothingWritten,
    /// The World holds the new revision and the grid the previous one.
    WorldWritten,
    /// A file changed after the save stopped. Neither finishing nor restoring may overwrite it.
    Changed,
    /// The record is damaged, from another version, or names a file outside the project.
    Damaged,
};

/// The record SaveWorldAndGrid keeps beside `worldPath` until the save completes.
[[nodiscard]] QString GetWorldSaveRecordPath(const QString& worldPath);

/// Read the record beside `worldPath` and compare both files with it. Writes nothing.
/// @param projectRoot Canonical project folder, which the grid must lie in.
/// @param outSave The save's files; preserved for None and Damaged.
[[nodiscard]] InterruptedWorldSaveState
InspectInterruptedWorldSave(const QString& projectRoot, const QString& worldPath, InterruptedWorldSave& outSave);

/// Write the files an interrupted save had left, then remove its record. Repeating it after a failure is safe.
/// The caller holds the World's editor lock. Refuses a state that InspectInterruptedWorldSave reports as Changed.
[[nodiscard]] WorldGridSaveResult
FinishInterruptedWorldSave(const QString& projectRoot, const QString& worldPath, SaveFileWriter& inoutWriter);

/// Put the previous World back, or remove a World the save created, then remove the record. The caller holds the
/// World's editor lock.
/// @return NotSaved once the files hold their previous revisions and the record is gone, else Interrupted.
[[nodiscard]] WorldGridSaveResult
RestoreInterruptedWorldSave(const QString& projectRoot, const QString& worldPath, SaveFileWriter& inoutWriter);
} // namespace ludus::editor
