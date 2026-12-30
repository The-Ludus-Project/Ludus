#pragma once

// Field mapping of World Data (WD6): what a World or an element operation offers, which shader fields need it, and how
// to repair a mapping that a schema or shader edit broke. No widgets; the World Data window and its tests share it.

#include "internal/world_data_declaration.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/runtime/render_script_staging/world_record.hpp>
#include <ludus/runtime/world_data/elements.hpp>
#include <ludus/runtime/world_data/session.hpp>

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QString>

namespace ludus::editor
{
/// A derived direction on an analytic half-plane, independent of the authored Transform X axis.
inline constexpr char WORLD_DATA_COVERED_DIRECTION[] = "coveredDirectionWorld";
inline constexpr char WORLD_DATA_ANALYTIC_COMPONENT[] = "analyticSurface";

/// One reflected member of the shader record.
struct WorldDataField final
{
    QString Name;
    runtime::render_script_staging::ValueType Type = runtime::render_script_staging::ValueType::Float32;
    foundation::int32 Lanes = 1;
    foundation::int64 Offset = 0;

    [[nodiscard]] bool operator==(const WorldDataField&) const = default;
};

/// Shader record that a graph input declares, with the layout the project tools reflected for it.
struct WorldDataLayout final
{
    /// Package-relative .luslh file and struct.
    QString Source;
    QString Type;
    foundation::int32 Capacity = 0;
    foundation::int64 Stride = 0;
    QList<WorldDataField> Fields;
    /// Layout digest for each shader target name, such as `metal`.
    QHash<QString, QByteArray> Keys;
    /// Why the struct cannot be a record, or empty.
    QString Problem;

    [[nodiscard]] bool IsReady() const noexcept
    {
        return Fields.isEmpty() == false && Problem.isEmpty() == true;
    }
    [[nodiscard]] bool operator==(const WorldDataLayout&) const = default;
};

/// Read the `buffer_layout` payload of `ludus graph buffer-layout` into the fields, stride, keys and problem of
/// inoutLayout. Its source, type and capacity are kept.
void ReadWorldDataLayout(const QJsonObject& payload, WorldDataLayout& inoutLayout);
/// Shader spelling of a field type, such as `float32x3`.
[[nodiscard]] QString DescribeWorldDataType(runtime::render_script_staging::ValueType type, foundation::int32 lanes);

/// A value that one record can take from its World source or extracted element.
struct WorldDataSourceField final
{
    /// `<component>.<property>`, `pose.position`, `pose.axis-x` or `element.<field>`.
    QString Id;
    QString Label;
    runtime::world_data::WorldDataColumnKind Kind = runtime::world_data::WorldDataColumnKind::Property;
    QString Component;
    QString Property;
    /// Declared host type. A component number is Float64.
    runtime::render_script_staging::HostType Type = runtime::render_script_staging::HostType::Float64;
    foundation::int32 Lanes = 1;
    QString Unit;
    QString Space;

    [[nodiscard]] bool operator==(const WorldDataSourceField&) const = default;
};

/// Find an operation of a provider by ID, or null when it has none or the provider is null.
[[nodiscard]] const runtime::world_data::WorldElementOperation*
FindWorldDataOperationOrNull(const runtime::world_data::WorldElementProvider* providerOrNull, const QString& id);
/// List the sources of a declaration: the properties of its selected component, the pose and the element fields.
/// @param schema World component schema.
/// @param entry Selection and target space.
/// @param operationOrNull Selected element operation, or null for Read Component.
/// @param hasOtherComponents Also list the properties of components beyond the selected one.
[[nodiscard]] QList<WorldDataSourceField>
ListWorldDataSources(const QJsonObject& schema,
                     const WorldDataEntry& entry,
                     const runtime::world_data::WorldElementOperation* operationOrNull,
                     bool hasOtherComponents = false);
/// Index of a source ID, or -1.
[[nodiscard]] qsizetype FindWorldDataSource(const QList<WorldDataSourceField>& sources, const QString& id);
/// Host type with which a source fills a field, or false when no declared conversion exists.
[[nodiscard]] bool TryGetWorldDataHostType(const WorldDataSourceField& source,
                                           const WorldDataField& field,
                                           runtime::render_script_staging::HostType& outType);
/// Coordinate space that a field name promises with its suffix, or empty.
[[nodiscard]] QString GetWorldDataFieldSpace(const QString& name);

/// Why one mapping cannot be packed.
enum class WorldDataIssueKind : foundation::uint8
{
    Missing,          ///< No source or constant fills the field.
    UnknownField,     ///< The shader struct no longer has the field.
    UnknownSource,    ///< The World or operation no longer offers the source.
    TypeMismatch,     ///< Scalar type or lane count differ.
    UnitChanged,      ///< The source's unit differs from the accepted one.
    SpaceChanged,     ///< The source's space differs from the accepted one.
    SpaceMismatch,    ///< The field name promises another space.
    ConstantMismatch, ///< The constant's lanes or range do not fit the field.
};

/// One problem and its local repair.
struct WorldDataIssue final
{
    WorldDataIssueKind Kind = WorldDataIssueKind::Missing;
    QString Destination;
    /// Cause and next step.
    QString Message;
    /// Button text of the repair, or empty when the author must choose.
    QString Repair;
    /// What the repair changes, for its confirmation.
    QString Change;
    /// Mapping after the repair. An empty Destination removes the mapping.
    WorldDataMapping Replacement;

    [[nodiscard]] bool operator==(const WorldDataIssue&) const = default;
};

/// Check every mapping and unmapped field in shader order. An empty result can be packed.
[[nodiscard]] QList<WorldDataIssue> FindWorldDataIssues(const WorldDataLayout& layout,
                                                        const QList<WorldDataSourceField>& sources,
                                                        const QList<WorldDataMapping>& mappings);
/// Mapping that reads a source with its current unit and space.
[[nodiscard]] WorldDataMapping MakeWorldDataSourceMapping(const QString& destination,
                                                          const WorldDataSourceField& source);
/// Replace, add or (with an empty Destination) remove the mapping of one field.
void SetWorldDataMapping(QList<WorldDataMapping>& inoutMappings,
                         const QString& destination,
                         const WorldDataMapping& mapping);

/// One automatic proposal. Nothing is mapped until the author accepts it.
struct WorldDataSuggestion final
{
    QString Destination;
    /// Proposed source ID, or empty when the author must choose.
    QString Source;
    /// Why it was proposed, or what to choose instead.
    QString Reason;
    /// Whether the names agree. Other proposals start unchecked.
    bool IsMatch = false;

    [[nodiscard]] bool operator==(const WorldDataSuggestion&) const = default;
};

/// Propose a source for each unmapped field: the only compatible one with the same name, else the only compatible one.
[[nodiscard]] QList<WorldDataSuggestion> SuggestWorldDataMappings(const WorldDataLayout& layout,
                                                                  const QList<WorldDataSourceField>& sources,
                                                                  const QList<WorldDataMapping>& mappings);
} // namespace ludus::editor
