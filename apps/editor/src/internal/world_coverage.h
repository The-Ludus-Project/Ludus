#pragma once

#include <ludus/foundation/base/types.h>

#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QVector>

namespace ludus::editor
{
/// Optional field of the built-in renderable component that declares how a render graph covers the object and the
/// per-draw uniform values its techniques read, for example
/// `"coverage": {"mode": "masked", "values": {"Threshold": 0}}`. See docs/development/editor-workspace.md.
[[nodiscard]] QString GetWorldCoverageKey();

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

/// Validate and read a coverage field. Requires an object with a "mode" of "opaque" or "masked" and an optional
/// "values" object whose members are a finite number or an array of one to four finite numbers.
/// @param outCoverage Replaced only on success.
/// @param outError On failure, names the offending member and how to correct it.
[[nodiscard]] bool ParseWorldCoverage(const QJsonValue& value, WorldCoverage& outCoverage, QString& outError);

/// Encode coverage in the form ParseWorldCoverage reads; a single component is written as a number.
[[nodiscard]] QJsonObject EncodeWorldCoverage(const WorldCoverage& coverage);
} // namespace ludus::editor
