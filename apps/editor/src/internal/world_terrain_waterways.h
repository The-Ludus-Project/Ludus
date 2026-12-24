#pragma once

#include "internal/world_terrain_surface.h"

#include <ludus/content/terrain/terrain_fields.h>
#include <ludus/content/terrain/terrain_waterways.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/vector.hpp>

#include <QJsonObject>
#include <QList>
#include <QString>

// Authored water of World terrain: the saved outlets, lakes and crossings, their solve through Ludus::ContentTerrain
// and the explicit repair of a constraint that cannot hold. See
// docs/architecture/environment-generation.md#rivers-and-shores-eg4-implemented.

namespace ludus::editor
{
/// Optional recipe payload with the authored water. "Carve rivers" applies it; without the payload that setting keeps
/// the original carve and its exact output.
inline constexpr QLatin1StringView TERRAIN_WATERWAYS_FIELD("waterways");
/// Largest authored |water level| in local metres.
inline constexpr foundation::float64 MAX_TERRAIN_WATER_LEVEL_METRES = 256;
/// Largest authored bank exclusion and landing radius in metres.
inline constexpr foundation::float64 MAX_TERRAIN_WATER_REACH_METRES = 32;
/// Largest authored cut limit in metres.
inline constexpr foundation::float64 MAX_TERRAIN_WATER_CUT_METRES = 128;

/// Kinds of authored water constraints, in the order the panel lists them.
enum class TerrainWaterConstraint : foundation::uint8
{
    Outlet,
    Lake,
    Crossing,
};

/// Authored water in terrain-local metres; positions are (X, Z).
struct TerrainWaterwaySettings final
{
    /// Water leaves at the border samples nearest to these points; empty opens the whole border.
    QList<foundation::math::Vector2> OutletsMesh;
    /// PositionMetres holds terrain-local coordinates here.
    QList<content::terrain::TerrainLakeLevel> LakesMesh;
    /// FromMetres and ToMetres hold terrain-local coordinates here.
    QList<content::terrain::TerrainCrossing> CrossingsMesh;
    /// Distance from water kept free of placement.
    foundation::float32 BankMetres = content::terrain::DEFAULT_TERRAIN_BANK_EXCLUSION_METRES;
    /// Deepest cut below the sculpted ground.
    foundation::float32 MaximumCutMetres = content::terrain::DEFAULT_TERRAIN_MAXIMUM_CUT_METRES;
};

/// Results of one solve that outlive the mesh.
struct TerrainWaterwayBuild final
{
    /// River centre lines at their water levels, lake shores, then outlet and crossing markers, in local space.
    QList<QList<foundation::math::Vector3>> LinesMesh;
    /// content::terrain::TERRAIN_EXCLUSION_* flags, one per terrain sample; empty without a waterways payload.
    QList<foundation::uint8> Exclusions;
};

/// One change that resolves a conflict.
struct TerrainWaterRepair final
{
    /// Recipe with the repair applied.
    QJsonObject Recipe;
    /// Button text naming the change, for example "Lower lake 1 to 4.25 m".
    QString Action;
    /// What the change does to the authored data, for the confirmation.
    QString Consequence;
};

/// Read the recipe's payload. A recipe without one yields the defaults and true.
/// @param outError The field to change and its range on failure, which preserves outSettings.
[[nodiscard]] bool
ReadTerrainWaterways(const QJsonObject& recipe, TerrainWaterwaySettings& outSettings, QString& outError);

/// Store settings in the recipe and update its version.
void WriteTerrainWaterways(const TerrainWaterwaySettings& settings, QJsonObject& inoutRecipe);

/// Remove outlets, lakes and crossings that a footprint smaller than previous leaves outside. Returns the count for
/// commit confirmation. A constraint placed outside an unchanged footprint stays, and reading the recipe reports it.
[[nodiscard]] qsizetype RemoveClippedTerrainWaterways(const QJsonObject& previous, QJsonObject& inoutRecipe);

/// Solve the authored water on a terrain's sculpted surface.
///
/// @param grid The terrain's sample grid; positions are row-major in the same order.
/// @param sourceShare Share of the terrain's area that must drain to a sample to start a river, 0 to 1.
/// @param settings Validated authored water.
/// @param inoutPositionsMesh Sculpted positions; their heights become the carved surface on success.
/// @param outWater Water levels and wet samples; written only on success.
/// @param outBuild Overlay lines and exclusions; written only on success.
/// @param outConflict Set to the conflict, or to kind None when the solve failed for another reason.
/// @param outError The constraint and the next step on failure, which leaves the terrain outputs unchanged.
[[nodiscard]] bool SolveTerrainWaterways(const content::terrain::TerrainFieldGrid& grid,
                                         foundation::float32 sourceShare,
                                         const TerrainWaterwaySettings& settings,
                                         QList<foundation::math::Vector3>& inoutPositionsMesh,
                                         TerrainWaterLevels& outWater,
                                         TerrainWaterwayBuild& outBuild,
                                         content::terrain::TerrainWaterwayConflict& outConflict,
                                         QString& outError);

/// Find the change that resolves a conflict in a recipe.
/// @return False when no single change does; the conflict's message then names the next step.
[[nodiscard]] bool ProposeTerrainWaterRepair(const QJsonObject& recipe,
                                             const content::terrain::TerrainWaterwayConflict& conflict,
                                             TerrainWaterRepair& outRepair);
} // namespace ludus::editor
