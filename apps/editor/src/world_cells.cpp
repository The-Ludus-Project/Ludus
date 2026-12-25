#include "internal/world_cells.h"

#include "internal/playable_world.h"
#include "internal/world_cell_sources.h"
#include "internal/world_document.h"

#include <ludus/foundation/base/core.h>

#include <ludus/content/world_budget/world_budget.h>
#include <ludus/content/world_cell_cook/world_cell_cook.h>
#include <ludus/content/world_cell_cook/world_cell_partition.h>
#include <ludus/content/world_cells/world_cells.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QTextStream>

namespace ludus::editor
{
namespace
{
using namespace foundation;
using namespace Qt::StringLiterals;
namespace cells = content::world_cells;
namespace cook = content::world_cell_cook;
namespace budget = content::world_budget;

/// Version of the DescribeWorldCells document.
constexpr int32 REPORT_VERSION = 1;
/// Group members one console message names; the rest are counted.
constexpr qsizetype MAX_LISTED_MEMBERS = 8;
/// Arguments of --cook-world-cells without and with a report.
constexpr qsizetype COOK_ARGUMENTS = 3;
constexpr qsizetype DESTINATION_ARGUMENT = 2;
constexpr qsizetype REPORT_ARGUMENT = 3;
constexpr int32 EXIT_USAGE = 2;

BorrowedView<const uint8> GetView(const QByteArray& bytes)
{
    return {reinterpret_cast<const uint8*>(bytes.constData()), static_cast<usize>(bytes.size())};
}

bool TryRead(const QByteArray& manifest, cells::WorldCellManifestView& outView)
{
    cells::WorldCellDiagnostic diagnostic;
    return cells::ReadWorldCellManifest(GetView(manifest),
                                        content::world_cell_format::MAX_MANIFEST_BYTES,
                                        outView,
                                        diagnostic) == cells::WorldCellStatus::Ok;
}

bool IsCancelled(const content::scene_cook::Cancellation* cancelOrNull)
{
    return cancelOrNull != nullptr && cancelOrNull->Requested != nullptr &&
           cancelOrNull->Requested(cancelOrNull->ContextOrNull) == true;
}

QString GetText(const cells::WorldCellManifestView& view, uint32 index)
{
    const std::string_view text = view.GetString(index);
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

QString EncodeDigest(const content::Digest& digest)
{
    return QString::fromLatin1(
        QByteArray(reinterpret_cast<const char*>(digest.Data), static_cast<qsizetype>(sizeof(digest.Data))).toHex());
}

QJsonArray EncodeVector(const math::Vector3d& value)
{
    return {value.X, value.Y, value.Z};
}

QJsonValue EncodeBytes(uint64 bytes)
{
    return static_cast<qint64>(bytes);
}

QLatin1StringView GetResidencyName(cells::WorldCellResidency residency)
{
    switch (residency)
    {
        case cells::WorldCellResidency::Cell:
            return "cell"_L1;
        case cells::WorldCellResidency::WorldWide:
            return "world-wide"_L1;
        case cells::WorldCellResidency::Pinned:
            return "pinned"_L1;
        case cells::WorldCellResidency::RequiredByAlwaysLoaded:
            return "required-by-always-loaded"_L1;
    }
    return {};
}

QLatin1StringView GetReferenceName(cells::WorldCellReferenceKind kind)
{
    switch (kind)
    {
        case cells::WorldCellReferenceKind::Required:
            return "required"_L1;
        case cells::WorldCellReferenceKind::Symbolic:
            return "symbolic"_L1;
        case cells::WorldCellReferenceKind::External:
            return "external"_L1;
    }
    return {};
}

QLatin1StringView GetLevelName(cells::WorldCellDependencyLevel level)
{
    return level == cells::WorldCellDependencyLevel::Required ? "required"_L1 : "optional"_L1;
}

QString GetObjectId(const cells::WorldCellManifestView& view, uint32 index)
{
    cells::WorldCellObject object;
    return view.TryGetObject(index, object) == cells::WorldCellStatus::Ok ? GetText(view, object.Id) : QString();
}

QJsonArray EncodeAddress(const cells::WorldCellAddress& address)
{
    return {address.X, address.Z};
}

QJsonObject DescribeCell(const cells::WorldCellManifestView& view, const cells::WorldCell& cell)
{
    QJsonArray objects;
    for (uint32 i = 0; i < cell.EntryCount; ++i)
    {
        cells::WorldCellEntry entry;
        static_cast<void>(view.TryGetEntry(cell.FirstEntry + i, entry));
        objects.append(QJsonObject{{"id"_L1, GetObjectId(view, entry.Object)},
                                   {"owned"_L1, (entry.Flags & content::world_cell_format::ENTRY_OWNED) != 0},
                                   {"intersects"_L1, (entry.Flags & content::world_cell_format::ENTRY_INTERSECTS) != 0},
                                   {"required"_L1, (entry.Flags & content::world_cell_format::ENTRY_REQUIRED) != 0}});
    }
    return {{"address"_L1, EncodeAddress(cell.Address)},
            {"minimum"_L1, QJsonArray{cell.Bounds.MinimumX, cell.Bounds.MinimumZ}},
            {"maximum"_L1, QJsonArray{cell.Bounds.MaximumX, cell.Bounds.MaximumZ}},
            {"identity"_L1, EncodeDigest(cell.Identity)},
            {"requiredBytes"_L1, EncodeBytes(cell.RequiredBytes)},
            {"optionalBytes"_L1, EncodeBytes(cell.OptionalBytes)},
            {"objects"_L1, objects}};
}

QJsonObject DescribeObject(const cells::WorldCellManifestView& view, const cells::WorldCellObject& object)
{
    QJsonArray references;
    for (uint32 i = 0; i < object.ReferenceCount; ++i)
    {
        cells::WorldCellReference reference;
        static_cast<void>(view.TryGetReference(object.FirstReference + i, reference));
        references.append(QJsonObject{{"relation"_L1, GetText(view, reference.Relation)},
                                      {"target"_L1, GetText(view, reference.Target)},
                                      {"kind"_L1, GetReferenceName(reference.Kind)}});
    }
    QJsonArray dependencies;
    for (uint32 i = 0; i < object.UseCount; ++i)
    {
        cells::WorldCellDependencyUse use;
        cells::WorldCellDependency dependency;
        static_cast<void>(view.TryGetObjectUse(object.FirstUse + i, use));
        static_cast<void>(view.TryGetDependency(use.Dependency, dependency));
        dependencies.append(
            QJsonObject{{"id"_L1, GetText(view, dependency.Id)}, {"level"_L1, GetLevelName(use.Level)}});
    }
    QJsonObject record{{"id"_L1, GetText(view, object.Id)},
                       {"residency"_L1, GetResidencyName(object.Residency)},
                       {"anchor"_L1, GetObjectId(view, object.Anchor)},
                       {"pivot"_L1, EncodeVector(object.Pivot)},
                       {"minimum"_L1, EncodeVector(object.Minimum)},
                       {"maximum"_L1, EncodeVector(object.Maximum)},
                       {"references"_L1, references},
                       {"dependencies"_L1, dependencies}};
    cells::WorldCell owner;
    if (view.TryGetCell(object.OwnerCell, owner) == cells::WorldCellStatus::Ok)
    {
        record.insert("owner"_L1, EncodeAddress(owner.Address));
    }
    return record;
}

WorldCellsSummary Summarize(const cells::WorldCellManifestView& view)
{
    WorldCellsSummary summary;
    summary.Cells = view.GetCellCount();
    QList<uint32> holders(static_cast<qsizetype>(view.GetObjectCount()), 0);
    for (uint32 i = 0; i < view.GetEntryCount(); ++i)
    {
        cells::WorldCellEntry entry;
        static_cast<void>(view.TryGetEntry(i, entry));
        ++holders[static_cast<qsizetype>(entry.Object)];
    }
    for (uint32 i = 0; i < view.GetObjectCount(); ++i)
    {
        cells::WorldCellObject object;
        static_cast<void>(view.TryGetObject(i, object));
        if (object.Residency == cells::WorldCellResidency::Cell)
        {
            ++summary.CellObjects;
            summary.SpanningObjects += holders[static_cast<qsizetype>(i)] > 1 ? 1U : 0U;
            continue;
        }
        ++summary.AlwaysLoadedObjects;
        summary.PinnedObjects += object.Residency == cells::WorldCellResidency::Pinned ? 1U : 0U;
    }
    return summary;
}

QString DescribeGroups(const WorldDocument& world, const WorldCellsResult& result)
{
    const auto join = [&world](const QStringList& keys) {
        QStringList names;
        for (const QString& key : keys.first(qMin(keys.size(), MAX_LISTED_MEMBERS)))
        {
            names.append(QStringLiteral("“%1” (%2)").arg(world.Entity(key).value("name"_L1).toString(), key));
        }
        if (keys.size() > names.size())
        {
            names.append(QStringLiteral("%1 more").arg(keys.size() - names.size()));
        }
        return names.join(QStringLiteral(", "));
    };
    QStringList lines;
    for (const WorldCellsGroup& group : result.Groups)
    {
        lines.append(QStringLiteral("These entities require each other and must load together, but span %1 cells and "
                                    "%2 of assets: %3.")
                         .arg(group.Cells)
                         .arg(FormatWorldCellsBytes(group.Bytes), join(group.MemberKeys)));
    }
    lines.append(QStringLiteral("Move them closer together, clear the reference between distant ones, or add the "
                                "Always Loaded component to %1.")
                     .arg(join(result.SuggestedPinKeys)));
    return lines.join(u'\n');
}
} // namespace

QString FormatWorldCellsBytes(uint64 bytes)
{
    constexpr uint64 BYTES_PER_KIBIBYTE = 1024;
    constexpr uint64 BYTES_PER_MEBIBYTE = BYTES_PER_KIBIBYTE * 1024;
    if (bytes < BYTES_PER_MEBIBYTE)
    {
        return QStringLiteral("%1 KiB").arg((bytes + BYTES_PER_KIBIBYTE - 1) / BYTES_PER_KIBIBYTE);
    }
    return QStringLiteral("%1 MiB").arg(static_cast<float64>(bytes) / static_cast<float64>(BYTES_PER_MEBIBYTE),
                                        0,
                                        'f',
                                        1);
}

WorldCellsResult CookWorldCells(const QString& root,
                                const QString& relativeWorld,
                                const WorldDocument& world,
                                const content::scene_cook::Cancellation* cancelOrNull)
{
    WorldCellsResult result;
    WorldCellSources sources;
    const bool isCollected = sources.TryCollect(root, relativeWorld, world, cancelOrNull, result.Problem);
    if (IsCancelled(cancelOrNull) == true)
    {
        result.Status = WorldCellsStatus::Cancelled;
        result.Problem = QStringLiteral("The World cell cook was cancelled.");
        return result;
    }
    if (isCollected == false)
    {
        return result;
    }
    const budget::WorldBudget& limits = budget::GetNativeDesktopWorldBudget(budget::WorldScale::Traversal);
    cook::WorldCellCookSettings settings;
    settings.MaximumGroupBytes =
        static_cast<uint64>(limits.Limits[static_cast<usize>(budget::WorldMetric::ReadBytesBeforeControl)]);
    Array<uint8> manifest;
    cook::WorldCellCookReport report;
    const cook::WorldCellCookStatus status =
        cook::CookWorldCells(sources.GetInput(), cook::RegularGridPartition(), settings, manifest, report);
    switch (status)
    {
        case cook::WorldCellCookStatus::Ok: {
            result.Manifest = QByteArray(reinterpret_cast<const char*>(manifest.GetData()),
                                         static_cast<qsizetype>(manifest.GetSize()));
            cells::WorldCellManifestView view;
            if (TryRead(result.Manifest, view) == true)
            {
                result.Status = WorldCellsStatus::Cooked;
                result.Summary = Summarize(view);
            }
            break;
        }
        case cook::WorldCellCookStatus::InvalidWorld:
            result.Problem = sources.DescribeProblems(report, world);
            break;
        case cook::WorldCellCookStatus::OversizedGroup:
            result.Status = WorldCellsStatus::OversizedGroups;
            for (const cook::WorldCellOversizedGroup& group : report.Groups)
            {
                WorldCellsGroup described;
                described.MemberKeys.append(sources.GetObjectKey(static_cast<qsizetype>(group.Anchor)));
                for (usize i = 0; i < group.MemberCount; ++i)
                {
                    const usize member = report.Members[group.FirstMember + i];
                    if (member != group.Anchor)
                    {
                        described.MemberKeys.append(sources.GetObjectKey(static_cast<qsizetype>(member)));
                    }
                }
                described.Cells = group.Cells;
                described.Bytes = group.Bytes;
                described.HasTooManyCells = group.HasTooManyCells;
                described.HasTooManyBytes = group.HasTooManyBytes;
                result.Groups.append(Move(described));
            }
            for (const usize pin : report.SuggestedPins)
            {
                result.SuggestedPinKeys.append(sources.GetObjectKey(static_cast<qsizetype>(pin)));
            }
            result.Problem = DescribeGroups(world, result);
            break;
        case cook::WorldCellCookStatus::LimitExceeded:
            result.Problem = QStringLiteral("The World exceeds the size of one cell manifest. Split it into several "
                                            "Worlds.");
            break;
        case cook::WorldCellCookStatus::OutOfMemory:
            result.Problem = QStringLiteral("There is not enough memory to cook the World cells. Close other programs "
                                            "and cook again.");
            break;
        case cook::WorldCellCookStatus::InvalidArgument:
            break;
    }
    if (result.Status == WorldCellsStatus::Failed && result.Problem.isEmpty() == true)
    {
        result.Problem = QStringLiteral("The World cells could not be cooked because of an editor defect. Report it "
                                        "with this World.");
    }
    return result;
}

bool PublishWorldCells(const QByteArray& manifest,
                       const QString& destination,
                       const QString& reportDestination,
                       WorldCellsChange& outChange,
                       QString& outError)
{
    cells::WorldCellManifestView view;
    if (TryRead(manifest, view) == false)
    {
        outError = QStringLiteral("The cooked cells are not a valid manifest. Cook the World cells again.");
        return false;
    }
    if (destination.endsWith(WORLD_CELLS_SUFFIX) == false ||
        (reportDestination.isEmpty() == false && reportDestination.endsWith(".json"_L1) == false))
    {
        outError = QStringLiteral("Write the cells to a .luwcm file and the report to a .json file.");
        return false;
    }
    QByteArray previousBytes;
    cells::WorldCellManifestView previous;
    QFile previousFile(destination);
    if (previousFile.open(QIODevice::ReadOnly) == true &&
        previousFile.size() <= static_cast<qint64>(content::world_cell_format::MAX_MANIFEST_BYTES))
    {
        previousBytes = previousFile.readAll();
        static_cast<void>(TryRead(previousBytes, previous));
    }
    previousFile.close();
    cells::WorldCellComparison comparison;
    if (cells::CompareWorldCellManifests(previous, view, comparison) != cells::WorldCellStatus::Ok)
    {
        outError = QStringLiteral("There is not enough memory to compare the World cells. Close other programs and "
                                  "cook again.");
        return false;
    }

    const auto prepare = [&outError](QSaveFile& inoutFile, const QByteArray& bytes) {
        const QString folder = QFileInfo(inoutFile.fileName()).absolutePath();
        if (QDir().mkpath(folder) == true && inoutFile.open(QIODevice::WriteOnly) == true &&
            inoutFile.write(bytes) == bytes.size())
        {
            return true;
        }
        outError = QStringLiteral("Could not write %1. Check that its folder is writable and has free space.")
                       .arg(inoutFile.fileName());
        return false;
    };
    QSaveFile file(destination);
    QSaveFile report(reportDestination);
    if (prepare(file, manifest) == false ||
        (reportDestination.isEmpty() == false &&
         prepare(report, QJsonDocument(DescribeWorldCells(manifest)).toJson(QJsonDocument::Indented)) == false))
    {
        return false;
    }
    // The manifest is replaced last, so a failure at any step keeps the previous one.
    if ((reportDestination.isEmpty() == false && report.commit() == false) || file.commit() == false)
    {
        outError = QStringLiteral("Could not replace %1. Close programs that use it and cook again.").arg(destination);
        return false;
    }
    WorldCellsChange change;
    change.HasPrevious = previous.IsValid();
    change.UnchangedCells = comparison.UnchangedCells;
    change.IsAlwaysLoadedChanged = comparison.IsAlwaysLoadedChanged;
    for (const cells::WorldCellChange& cell : comparison.Changes)
    {
        change.AddedCells += cell.Kind == cells::WorldCellChangeKind::Added ? 1U : 0U;
        change.RemovedCells += cell.Kind == cells::WorldCellChangeKind::Removed ? 1U : 0U;
        change.ChangedCells += cell.Kind == cells::WorldCellChangeKind::Changed ? 1U : 0U;
    }
    outChange = change;
    return true;
}

QString GetWorldCellsPath(const QString& root, const QString& relativeWorld)
{
    return QDir(root).filePath(QStringLiteral(".ludus/world-cells/") + relativeWorld + WORLD_CELLS_SUFFIX);
}

QJsonObject DescribeWorldCells(const QByteArray& manifest)
{
    cells::WorldCellManifestView view;
    if (TryRead(manifest, view) == false)
    {
        return {};
    }
    const cells::WorldCellManifestHeader header = view.GetHeader();
    QJsonArray parameters;
    for (const float64 parameter : header.Partition.Parameters)
    {
        parameters.append(parameter);
    }
    QJsonArray cellRecords;
    for (uint32 i = 0; i < view.GetCellCount(); ++i)
    {
        cells::WorldCell cell;
        static_cast<void>(view.TryGetCell(i, cell));
        cellRecords.append(DescribeCell(view, cell));
    }
    QJsonArray objectRecords;
    for (uint32 i = 0; i < view.GetObjectCount(); ++i)
    {
        cells::WorldCellObject object;
        static_cast<void>(view.TryGetObject(i, object));
        objectRecords.append(DescribeObject(view, object));
    }
    QJsonArray dependencyRecords;
    for (uint32 i = 0; i < view.GetDependencyCount(); ++i)
    {
        cells::WorldCellDependency dependency;
        static_cast<void>(view.TryGetDependency(i, dependency));
        dependencyRecords.append(QJsonObject{{"id"_L1, GetText(view, dependency.Id)},
                                             {"kind"_L1, GetText(view, dependency.Kind)},
                                             {"key"_L1, EncodeDigest(dependency.Key)},
                                             {"bytes"_L1, EncodeBytes(dependency.Bytes)}});
    }
    return {{"version"_L1, REPORT_VERSION},
            {"world"_L1, GetText(view, header.WorldId)},
            {"generatorVersion"_L1, static_cast<qint64>(header.GeneratorVersion)},
            {"partition"_L1,
             QJsonObject{{"kind"_L1, static_cast<qint64>(header.Partition.Kind)},
                         {"version"_L1, static_cast<qint64>(header.Partition.Version)},
                         {"parameters"_L1, parameters}}},
            {"sourceDigest"_L1, EncodeDigest(header.SourceDigest)},
            {"contentDigest"_L1, EncodeDigest(header.ContentDigest)},
            {"alwaysLoaded"_L1,
             QJsonObject{{"identity"_L1, EncodeDigest(header.AlwaysLoadedIdentity)},
                         {"requiredBytes"_L1, EncodeBytes(header.AlwaysLoadedRequiredBytes)},
                         {"optionalBytes"_L1, EncodeBytes(header.AlwaysLoadedOptionalBytes)}}},
            {"cells"_L1, cellRecords},
            {"objects"_L1, objectRecords},
            {"dependencies"_L1, dependencyRecords}};
}

QString DescribeWorldCellsSummary(const WorldCellsSummary& summary, const WorldCellsChange& change)
{
    QString text = QStringLiteral("Cells: %1. Objects in cells: %2, of which %3 span several cells. "
                                  "Always loaded: %4, of which %5 are pinned.")
                       .arg(summary.Cells)
                       .arg(summary.CellObjects)
                       .arg(summary.SpanningObjects)
                       .arg(summary.AlwaysLoadedObjects)
                       .arg(summary.PinnedObjects);
    if (change.HasPrevious == false)
    {
        return text;
    }
    if (change.AddedCells + change.RemovedCells + change.ChangedCells == 0 && change.IsAlwaysLoadedChanged == false)
    {
        return text + QStringLiteral(" No cell changed since the previous cook.");
    }
    text += QStringLiteral(" Since the previous cook: %1 cells added, %2 removed, %3 changed, %4 unchanged.")
                .arg(change.AddedCells)
                .arg(change.RemovedCells)
                .arg(change.ChangedCells)
                .arg(change.UnchangedCells);
    if (change.IsAlwaysLoadedChanged == true)
    {
        text += QStringLiteral(" The always-loaded objects changed.");
    }
    return text;
}

int32 RunWorldCellsCook(const QStringList& arguments)
{
    QTextStream errors(stderr);
    if (arguments.size() != COOK_ARGUMENTS && arguments.size() != COOK_ARGUMENTS + 1)
    {
        errors << "Usage: --cook-world-cells PROJECT_ROOT RELATIVE_WORLD OUTPUT.luwcm [REPORT.json]\n";
        return EXIT_USAGE;
    }
    const QString& relativeWorld = arguments[1];
    const QString root = QFileInfo(arguments[0]).canonicalFilePath();
    WorldDocument world;
    QString error;
    if (root.isEmpty() == true)
    {
        errors << arguments[0] << ": this project folder does not exist. Pass the folder that holds the World.\n";
        return 1;
    }
    if (LoadSavedProjectWorld(root, relativeWorld, world, error) == false)
    {
        errors << relativeWorld << ": " << error << Qt::endl;
        return 1;
    }
    const WorldCellsResult result = CookWorldCells(root, relativeWorld, world);
    WorldCellsChange change;
    if (result.Status != WorldCellsStatus::Cooked)
    {
        errors << relativeWorld << ": " << result.Problem << Qt::endl;
        return 1;
    }
    if (PublishWorldCells(result.Manifest,
                          arguments[DESTINATION_ARGUMENT],
                          arguments.value(REPORT_ARGUMENT),
                          change,
                          error) == false)
    {
        errors << relativeWorld << ": " << error << Qt::endl;
        return 1;
    }
    QTextStream(stdout) << relativeWorld << ": " << DescribeWorldCellsSummary(result.Summary, change) << Qt::endl;
    return 0;
}
} // namespace ludus::editor
