#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QStringList>
#include <QVector>

namespace ludus::editor
{
class WorldDocument;

/// Optional field of the built-in renderable component that declares how a render graph covers the object and the
/// per-draw uniform values its techniques read, for example
/// `"coverage": {"mode": "masked", "values": {"Threshold": 0}}`. See docs/development/editor-workspace.md.
[[nodiscard]] QString GetWorldCoverageKey();

/// World schema property type of an optional renderable coverage, which a project schema declares to opt in, for
/// example `{"id": "coverage", "label": "Coverage", "help": "", "unit": "", "type": "coverage",
/// "default": {"mode": "opaque"}}`. Its value is what ParseWorldCoverage reads; an absent value is opaque.
[[nodiscard]] QString GetWorldCoveragePropertyType();

/// Values a coverage field may name; a render graph rarely declares more per-draw fields.
inline constexpr qsizetype MAX_WORLD_COVERAGE_VALUES = 16;
/// Components of one value: a Float32 field takes one, a Float4 field four.
inline constexpr qsizetype MAX_WORLD_COVERAGE_COMPONENTS = 4;
/// Characters of a value name: a uniform field ID, or a schema ID and field ID joined by a period.
inline constexpr qsizetype MAX_WORLD_COVERAGE_NAME_CHARACTERS = 128;

/// Coverage contract an object asks the render graph for.
enum class WorldCoverageMode : foundation::uint8
{
    Opaque, ///< The default: drawn by DefaultStaticOpaque (or transparent techniques when its tint is translucent).
    Masked, ///< Drawn only by authored DefaultStaticMasked techniques, which discard uncovered fragments.
};

/// One authored per-draw value, matched by name against a generation's uniform fields.
struct WorldCoverageValue final
{
    /// A field ID ("Threshold") that is unique across the graph's uniform schemas, or "Schema.Field".
    QString Name;
    /// One to MAX_WORLD_COVERAGE_COMPONENTS finite values, in field component order.
    QVector<foundation::float32> Components;

    [[nodiscard]] bool operator==(const WorldCoverageValue&) const = default;
};

/// Parsed renderable coverage. A renderable without the field is Opaque with no values.
struct WorldCoverage final
{
    WorldCoverageMode Mode = WorldCoverageMode::Opaque;
    /// Values in authored name order; names are unique.
    QVector<WorldCoverageValue> Values;

    [[nodiscard]] bool operator==(const WorldCoverage&) const = default;
};

/// One per-draw uniform field of a generation, in the names sidecar's logical value order.
struct RenderGraphUniformField final
{
    QString Schema;                     ///< Uniform schema ID, for example "Mask".
    QString Id;                         ///< Field ID within its schema, for example "Threshold".
    foundation::uint32 ValueOffset = 0; ///< First logical float32 value of the field in RenderGraphItem::Uniforms.
    foundation::uint32 Components = 0;  ///< Values the field occupies: 1 (Float32) to 4 (Float4).
};

/// Validate and read a coverage field. Requires an object with a "mode" of "opaque" or "masked" and an optional
/// "values" object whose members are a finite number or an array of one to four finite numbers.
/// @param outCoverage Replaced only on success.
/// @param outError On failure, names the offending member and how to correct it.
[[nodiscard]] bool ParseWorldCoverage(const QJsonValue& value, WorldCoverage& outCoverage, QString& outError);

/// Encode coverage in the form ParseWorldCoverage reads; a single component is written as a number.
[[nodiscard]] QJsonObject EncodeWorldCoverage(const WorldCoverage& coverage);

/// Values CompleteRenderGraphUniforms wrote into one coverage.
struct RenderGraphUniformCompletion final
{
    qsizetype Added = 0;    ///< Fields that received zero values, including replacements.
    qsizetype Replaced = 0; ///< Authored values removed because they had the wrong number of components.
};

/// "Schema.Field", the name that matches a uniform field however many schemas share its ID.
[[nodiscard]] QString GetRenderGraphUniformName(const RenderGraphUniformField& field);

/// Index in coverage.Values of the value that names field, or -1; its component count is not checked. A bare field
/// ID names the field only when no other entry of fields shares the ID.
[[nodiscard]] qsizetype FindWorldCoverageValue(const QVector<RenderGraphUniformField>& fields,
                                               const RenderGraphUniformField& field,
                                               const WorldCoverage& coverage);

/// Give coverage a value for every field PackRenderGraphUniforms would report missing: each becomes "Schema.Field"
/// with zero components. An authored value with the wrong number of components is replaced. Values that already fit
/// and values for other fields are kept, so packing then succeeds for these fields.
[[nodiscard]] RenderGraphUniformCompletion CompleteRenderGraphUniforms(const QVector<RenderGraphUniformField>& fields,
                                                                       WorldCoverage& inoutCoverage);

/// World objects that lack per-draw values a generation reads, for the viewport's Add values repair: apply
/// CompleteRenderGraphUniforms with Fields to each listed entity's renderable coverage.
struct RenderGraphUniformRepair final
{
    QStringList EntityIds;                   ///< World entity keys (WorldDocument::GetEntityKey), in scene order.
    QStringList EntityNames;                 ///< Display names, for the confirmation.
    QStringList FieldNames;                  ///< "Schema.Field" of each field some object lacks.
    QVector<RenderGraphUniformField> Fields; ///< Every field the generation reads.
    QString Problem;                         ///< Text naming the objects, fields and repair.
    /// The generation failed as a replacement and was discarded, so stage it again after the edit.
    bool ShouldRestage = false;

    [[nodiscard]] LUDUS_INLINE bool IsAvailable() const noexcept
    {
        return EntityIds.isEmpty() == false;
    }
};

/// Apply a repair to a World as one undoable edit named "Add Per-Draw Values": complete the renderable coverage of
/// every listed entity that still has a renderable, adding "coverage" with mode "opaque" where it has none.
/// @param outTotals Values written and replaced across the entities; zero when nothing needed completing.
/// @return False, leaving the World and its history unchanged, when no listed entity needs values or the edited
/// World does not validate; outError then says why.
[[nodiscard]] bool ApplyWorldUniformRepair(WorldDocument& inoutWorld,
                                           const RenderGraphUniformRepair& repair,
                                           RenderGraphUniformCompletion& outTotals,
                                           QString& outError);

/// What ApplyWorldUniformRepair would write, without editing the World, for its confirmation.
[[nodiscard]] RenderGraphUniformCompletion PlanWorldUniformRepair(const WorldDocument& world,
                                                                  const RenderGraphUniformRepair& repair);
} // namespace ludus::editor
