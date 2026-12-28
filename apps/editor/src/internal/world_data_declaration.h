#pragma once

// Editor declarations of World Data inputs (WD6): which World entities or extracted elements become records, and which
// source fills each shader field. The project file keeps stable field paths only; reflected offsets, World snapshots
// and packed bytes are derived. See docs/architecture/render-graph-authoring.md#world-data-inputs.

#include <ludus/content/identity_records/world_query.h>
#include <ludus/foundation/base/types.h>
#include <ludus/runtime/world_data/elements.hpp>

#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>

namespace ludus::editor
{
/// Declarations of one project. One render graph reads at most the session's limit of them.
inline constexpr foundation::int32 MAX_WORLD_DATA_ENTRIES = 64;
/// Explicitly bound entities of one selection.
inline constexpr foundation::int32 MAX_WORLD_DATA_ENTITIES = 256;
/// Largest World Data project file.
inline constexpr foundation::int64 MAX_WORLD_DATA_BYTES = foundation::int64{1024} * 1024;
/// Largest UTF-8 name, path or identifier in the project file.
inline constexpr foundation::int32 MAX_WORLD_DATA_TEXT_BYTES = 512;
/// Records a new declaration selects before the author changes it.
inline constexpr foundation::int32 DEFAULT_WORLD_DATA_CAPACITY = 16;

/// Which entities become sources.
struct WorldDataSelection final
{
    /// Component to match, or Entities for an explicit list. Collections are not saved here.
    content::identity_records::WorldQuerySource Source = content::identity_records::WorldQuerySource::Component;
    QString Component;
    QString Tag;
    QString Kind;
    content::identity_records::WorldQueryEnabled Enabled = content::identity_records::WorldQueryEnabled::Any;
    /// Stable World keys, for an explicit list only.
    QStringList Entities;
    bool IsExactlyOne = false;
    foundation::int32 Capacity = DEFAULT_WORLD_DATA_CAPACITY;

    [[nodiscard]] bool operator==(const WorldDataSelection&) const = default;
};

/// One condition on an extracted element.
struct WorldDataPredicate final
{
    QString Field;
    foundation::int32 Lane = 0;
    runtime::world_data::WorldElementComparison Comparison = runtime::world_data::WorldElementComparison::Equal;
    foundation::float64 Value = 0;

    [[nodiscard]] bool operator==(const WorldDataPredicate&) const = default;
};

/// How a source becomes records. An empty Operation is Read Component: one record for each source.
struct WorldDataExtraction final
{
    QString Provider;
    QString Operation;
    QString InputDomain;
    QString ElementType;
    runtime::world_data::WorldElementSpace Space = runtime::world_data::WorldElementSpace::World;
    runtime::world_data::WorldElementCoverage Coverage = runtime::world_data::WorldElementCoverage::Complete;
    bool IsExactlyOne = false;
    foundation::int32 MaxElements = 0;
    QList<WorldDataPredicate> Predicates;

    [[nodiscard]] bool IsReadComponent() const noexcept
    {
        return Operation.isEmpty();
    }
    [[nodiscard]] bool operator==(const WorldDataExtraction&) const = default;
};

/// Source of one shader field. Unit and Space are what the author accepted, so a later schema edit is reported
/// instead of silently changing the meaning of the field.
struct WorldDataMapping final
{
    QString Destination;
    /// Source ID (see ListWorldDataSources), empty for a constant.
    QString Source;
    /// One value for each lane, empty for a source.
    QList<foundation::float64> Constant;
    QString Unit;
    QString Space;

    [[nodiscard]] bool operator==(const WorldDataMapping&) const = default;
};

/// One World Data input of one render graph. The graph's Buffer node owns the shader struct and capacity.
struct WorldDataEntry final
{
    /// Stable ID. Renaming the declaration keeps it.
    QString Id;
    QString Name;
    /// Project-relative root graph, empty until the declaration is bound.
    QString Graph;
    /// Qualified external input, such as `Main/edges`.
    QString Input;
    WorldDataSelection Selection;
    WorldDataExtraction Extraction;
    QList<WorldDataMapping> Mappings;

    [[nodiscard]] bool IsBound() const noexcept
    {
        return Graph.isEmpty() == false && Input.isEmpty() == false;
    }
    [[nodiscard]] bool operator==(const WorldDataEntry&) const = default;
};

/// Contents of ludus.world-data.json.
struct WorldDataProject final
{
    QList<WorldDataEntry> Entries;

    [[nodiscard]] bool operator==(const WorldDataProject&) const = default;
};

/// Name of the project file, beside ludus.project.json.
[[nodiscard]] QString GetWorldDataFileName();
/// Decode a complete project file. Failure keeps outProject and names the field and its repair.
[[nodiscard]] bool ReadWorldDataProject(const QByteArray& bytes, WorldDataProject& outProject, QString& outError);
/// Encode with a stable order, so an unchanged project writes identical bytes.
[[nodiscard]] QByteArray WriteWorldDataProject(const WorldDataProject& project);
/// Check a project as the reader does. Returns an empty string, or the first field and its repair.
[[nodiscard]] QString FindWorldDataProblem(const WorldDataProject& project);
/// Index of the declaration with this ID, or -1.
[[nodiscard]] qsizetype FindWorldDataEntry(const WorldDataProject& project, const QString& id);
/// Index of the declaration bound to an input, or -1.
[[nodiscard]] qsizetype
FindWorldDataBinding(const WorldDataProject& project, const QString& graph, const QString& input);
/// Unused lowercase ID derived from a display name.
[[nodiscard]] QString MakeWorldDataId(const WorldDataProject& project, const QString& name);
/// Short symbol of a comparison, such as `≥`.
[[nodiscard]] QString DescribeWorldDataComparison(runtime::world_data::WorldElementComparison comparison);
} // namespace ludus::editor
