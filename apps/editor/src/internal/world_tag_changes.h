#pragma once

#include <ludus/foundation/base/types.h>

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

// Renaming or deleting a project tag changes its definition and every saved World that uses it, or nothing.
// This file owns the scan, the plan and the file protocol; WorldWorkspace decides when a change may start.
//
// Thanks to Pencil & Paper, "Technical Knowledge and Concepts for Designers", "Create, read, update, delete
// (CRUD)", 7 December 2022: check a design against all four operations. Project tags had only the first two.
// https://www.pencilandpaper.io/articles/technical-concepts-for-ux-designers
// Thanks to C. Mohan et al., "ARIES: A Transaction Recovery Method ...", ACM TODS 17(1), 1992, for writing the
// recovery record before the data it protects; world_grid_save.h applies the same order to a World and its grid.
// https://doi.org/10.1145/128765.128770
// See docs/development/editor-workspace.md, "Rename, delete or restore a project tag".

namespace ludus::editor
{
class SaveFileWriter;
class WorldDocument;

/// Project-relative path of the project's tag definitions.
inline constexpr QLatin1StringView PROJECT_TAG_FILE{"authoring/world.tags.json"};

/// Encode project tag definitions the way authoring/world.tags.json stores them.
[[nodiscard]] QByteArray EncodeProjectTags(const QStringList& tags);

/// How many entities of one saved World carry each project tag. Tags that no entity carries are left out.
struct WorldTagMembership final
{
    /// Project-relative World path.
    QString World;
    QHash<QString, foundation::int32> EntityCounts;
};

/// Tag use across the saved Worlds of a project.
struct WorldTagScan final
{
    /// Worlds that use at least one of the tags, in path order.
    QList<WorldTagMembership> Worlds;
    /// Project-relative paths of every readable World, in path order.
    QStringList ReadWorlds;
    /// Why the counts are incomplete, naming the World or folder and the next step. Empty when they are complete.
    QString Problem;
};

/// Count the entities that carry each of `tags` in the saved Worlds below `projectRoot`: every `*.world.json` file, and
/// other JSON files whose content is a World.
[[nodiscard]] WorldTagScan ScanWorldTags(const QString& projectRoot, const QStringList& tags);

/// One file of a tag change.
struct WorldTagFile final
{
    /// Project-relative path.
    QString Path;
    QByteArray Before;
    /// Empty in a change read from a record, which keeps AfterDigest instead.
    QByteArray After;
    /// ComputeSaveDigest of the changed file.
    QByteArray AfterDigest;
    /// Entities that carry the tag; 0 for the definitions.
    foundation::int32 EntityCount = 0;
};

/// A planned or recorded rename or deletion.
struct WorldTagChange final
{
    QString Tag;
    /// Empty for a deletion.
    QString Replacement;
    /// The definitions first, then each World that uses the tag.
    QList<WorldTagFile> Files;

    [[nodiscard]] foundation::int32 CountWorlds() const;
    [[nodiscard]] foundation::int32 CountEntities() const;
};

/// World bytes with `tag` renamed to `replacement`, or removed from every entity when that is empty.
/// Keeps indented files indented and compact files compact.
[[nodiscard]] QByteArray ReplaceWorldTag(const QByteArray& world, const QString& tag, const QString& replacement);

enum class WorldTagChangeStatus : foundation::uint8
{
    /// Every file holds its new revision.
    Applied,
    /// A file is locked or is not the planned revision. Nothing was written.
    Refused,
    /// A write failed. Every file holds the revision from before the change.
    NotSaved,
    /// A write failed and the previous files could not all be put back. The record remains, and the next World
    /// open or tag command puts them back.
    Interrupted,
};

struct WorldTagChangeResult final
{
    WorldTagChangeStatus Status = WorldTagChangeStatus::NotSaved;
    /// What stopped the change, naming the file; empty on Applied.
    QString Problem;
};

/// Write every file of `change`, or put all of them back. A record under .ludus-trash holds the previous files
/// before the first write; after success it stays there for RestorePreviousWorldTags.
[[nodiscard]] WorldTagChangeResult
ApplyWorldTagChange(const QString& projectRoot, const WorldTagChange& change, SaveFileWriter& inoutWriter);

/// Read the last applied change.
/// @param outChange Preserved unless this returns true.
/// @return False without a readable record.
[[nodiscard]] bool ReadPreviousWorldTags(const QString& projectRoot, WorldTagChange& outChange);

/// Put back every file of the last applied change, then forget it. Refuses, naming the file, when one changed since.
[[nodiscard]] WorldTagChangeResult RestorePreviousWorldTags(const QString& projectRoot, SaveFileWriter& inoutWriter);

/// Put back what a change that stopped partway left, or complete its record when every file was written.
/// A file edited after the stop keeps its edits.
/// @param outNote What was repaired; empty when nothing was needed.
/// @param outError Why the repair could not finish, naming the file.
[[nodiscard]] bool SettleInterruptedWorldTags(const QString& projectRoot,
                                              SaveFileWriter& inoutWriter,
                                              QString& outNote,
                                              QString& outError);

/// IDs in World JSON `world` that were probably project tags: components without values that `definition`'s schema
/// does not declare. Sorted, without repeats. AddProjectTag still decides whether each ID can be a tag.
[[nodiscard]] QStringList FindMissingProjectTags(const QJsonObject& world, const WorldDocument& definition);

/// Files that name a tag and that a rename or deletion leaves alone.
struct WorldTagReferences final
{
    /// "path:line" of each place, in path order.
    QStringList Places;
    /// False when the search reached a limit or could not read a file.
    bool IsComplete = true;
};

/// Find scripts, shaders, World Data and other project sources that name `tag`. Shaders match the whole identifier;
/// other files match it in quotes. `*.world.json` files, the definitions and `changedFiles` (project-relative paths
/// that the tag change itself rewrites) are left out.
[[nodiscard]] WorldTagReferences
FindWorldTagReferences(const QString& projectRoot, const QString& tag, const QStringList& changedFiles);
} // namespace ludus::editor
