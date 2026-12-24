#pragma once

// World cells (OW2): partitions a World into the spatial cells that streaming loads. This header owns the cook of
// an open or saved built-in World, its publication and its readable report. The rules and the manifest format are in
// docs/architecture/world-partition.md; the partition itself is Ludus::WorldCellCook.

#include <ludus/foundation/base/types.h>

#include <ludus/content/scene_cook/scene_cook.h>

#include <QByteArray>
#include <QJsonObject>
#include <QLatin1StringView>
#include <QList>
#include <QString>
#include <QStringList>

namespace ludus::editor
{
class WorldDocument;

/// File suffix of a cooked cell manifest.
inline constexpr QLatin1StringView WORLD_CELLS_SUFFIX{".luwcm"};

/// How a World cell cook ended.
enum class WorldCellsStatus : foundation::uint8
{
    /// The manifest is ready to publish.
    Cooked,
    /// The caller cancelled the cook.
    Cancelled,
    /// The World or its assets need the repair that Problem names.
    Failed,
    /// Entities that must load together exceed the group limits; Groups and SuggestedPinKeys hold the repair.
    OversizedGroups,
};

/// Entities that require each other, and therefore load together, beyond the accepted size.
struct WorldCellsGroup final
{
    /// Keys of the group's entities (WorldDocument::GetEntityKey), its anchor first.
    QStringList MemberKeys;
    /// Cells the rectangle around the group touches.
    foundation::uint64 Cells = 0;
    /// Stored bytes of the group's distinct assets.
    foundation::uint64 Bytes = 0;
    /// Whether Cells exceeds the limit.
    bool HasTooManyCells = false;
    /// Whether Bytes exceeds the limit.
    bool HasTooManyBytes = false;
};

/// Counts of a cooked manifest.
struct WorldCellsSummary final
{
    foundation::uint32 Cells = 0;
    /// Objects in cells.
    foundation::uint32 CellObjects = 0;
    /// Objects of CellObjects that more than one cell holds.
    foundation::uint32 SpanningObjects = 0;
    /// Objects that stay loaded, whatever the reason.
    foundation::uint32 AlwaysLoadedObjects = 0;
    /// Objects of AlwaysLoadedObjects that an author pinned.
    foundation::uint32 PinnedObjects = 0;
};

/// How a published manifest differs from the one it replaced.
struct WorldCellsChange final
{
    /// False when the destination held no readable manifest; every cell then counts as added.
    bool HasPrevious = false;
    foundation::uint32 AddedCells = 0;
    foundation::uint32 RemovedCells = 0;
    foundation::uint32 ChangedCells = 0;
    foundation::uint32 UnchangedCells = 0;
    bool IsAlwaysLoadedChanged = false;
};

/// Outcome of CookWorldCells.
struct WorldCellsResult final
{
    WorldCellsStatus Status = WorldCellsStatus::Failed;
    /// The cause and its repair for people; empty when cooked.
    QString Problem;
    /// LUWCM bytes when cooked.
    QByteArray Manifest;
    /// Counts of Manifest.
    WorldCellsSummary Summary;
    /// Oversized groups, in anchor order.
    QList<WorldCellsGroup> Groups;
    /// Entities that make every group fit once all of them carry the Always Loaded component.
    QStringList SuggestedPinKeys;
};

/// @brief Partition a built-in World into cells.
///
/// Reads the World's draft, composes its scene as Play does and reads the project's asset catalog; writes nothing.
/// Equal Worlds and assets give equal bytes, whatever the order of the World's entities.
/// @param root Project root.
/// @param relativeWorld World path inside root; identifies a version-1 World without an imported scene.
/// @param world The World; the caller keeps it unchanged during the call.
/// @param cancelOrNull Checked between stages; null cooks to the end.
/// @return The manifest, or why there is none. GUI or worker thread.
[[nodiscard]] WorldCellsResult CookWorldCells(const QString& root,
                                              const QString& relativeWorld,
                                              const WorldDocument& world,
                                              const content::scene_cook::Cancellation* cancelOrNull = nullptr);

/// @brief Replace a published manifest atomically.
/// @param manifest LUWCM bytes of a cooked result.
/// @param destination Native path ending in WORLD_CELLS_SUFFIX; its folder is created when missing.
/// @param reportDestination Native path ending in `.json` for DescribeWorldCells, or empty for no report.
/// @param outChange How manifest differs from the previous one; set only on success.
/// @param outError Why nothing was published; set only on failure, which keeps the previous manifest.
/// @return True once the files are replaced.
[[nodiscard]] bool PublishWorldCells(const QByteArray& manifest,
                                     const QString& destination,
                                     const QString& reportDestination,
                                     WorldCellsChange& outChange,
                                     QString& outError);

/// Path where the Editor publishes the cells of a project World: `.ludus/world-cells/` in root.
[[nodiscard]] QString GetWorldCellsPath(const QString& root, const QString& relativeWorld);

/// @brief Describe a manifest as JSON for people and scripts: partition, cells, objects, references and dependencies.
/// @return An empty object when manifest is not a valid LUWCM file.
[[nodiscard]] QJsonObject DescribeWorldCells(const QByteArray& manifest);

/// Stored bytes as people read them, such as "340 KiB" or "1.5 MiB".
[[nodiscard]] QString FormatWorldCellsBytes(foundation::uint64 bytes);

/// One or two sentences for the cook dialog and the console, such as "12 cells hold 340 objects; …".
[[nodiscard]] QString DescribeWorldCellsSummary(const WorldCellsSummary& summary, const WorldCellsChange& change);

/// @brief Cook and publish a saved World without a window: `--cook-world-cells`.
/// @param arguments PROJECT_ROOT RELATIVE_WORLD OUTPUT.luwcm [REPORT.json]
/// @return Process exit code: 0 when published, 1 when the cook or publication failed, 2 for wrong arguments.
[[nodiscard]] foundation::int32 RunWorldCellsCook(const QStringList& arguments);
} // namespace ludus::editor
