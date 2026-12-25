#pragma once

#include "internal/world_terrain_repair.h"

#include <ludus/content/terrain/terrain_fields.h>
#include <ludus/content/terrain/terrain_landforms.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <QJsonObject>
#include <QList>
#include <QString>

// Landform guides of World terrain: the saved ridges, valleys, basins and plateaus, their evaluation through
// Ludus::ContentTerrain, the edits of the Terrain panel and the repair of guides that contradict each other. A guide
// never changes the source heights or the sculpt strokes. See docs/modules/content/terrain.md#landform-guides.

namespace ludus::editor
{
/// Optional recipe payload with the guides; absent without any.
inline constexpr QLatin1StringView TERRAIN_LANDFORMS_FIELD("landforms");

/// One saved guide in terrain-local metres; positions are (X, Z).
struct TerrainLandform final
{
    /// Stable number, unique in its terrain. Messages and lists name a guide by kind and number. Numbers count up while
    /// the terrain has guides, and start again at 1 after the last one is removed.
    foundation::int32 Id = 0;
    content::terrain::TerrainLandformKind Kind = content::terrain::TerrainLandformKind::Ridge;
    QList<foundation::math::Vector2> PointsMesh;
    foundation::float32 WidthMetres = 0;
    foundation::float32 ReliefMetres = 0;
    foundation::float32 FalloffMetres = 0;
    foundation::float32 Variation = 0;
    foundation::int32 Seed = 0;
    /// PositionMetres holds terrain-local coordinates here.
    QList<content::terrain::TerrainLandformLock> LocksMesh;
};

/// The guides of one terrain.
struct TerrainLandformSettings final
{
    QList<TerrainLandform> Guides;
    /// Number the next new guide gets.
    foundation::int32 NextId = 1;
};

/// Kernel views of a settings object, which must outlive this one unchanged.
class TerrainLandformViews final
{
public:
    explicit TerrainLandformViews(const TerrainLandformSettings& settings);
    [[nodiscard]] foundation::BorrowedView<const content::terrain::TerrainLandformGuide> Get() const noexcept;

private:
    QList<content::terrain::TerrainLandformGuide> mGuides;
};

/// Read the recipe's payload. A recipe without one yields no guides and true.
/// @param outError The guide to change and the allowed range on failure, which preserves outSettings.
[[nodiscard]] bool
ReadTerrainLandforms(const QJsonObject& recipe, TerrainLandformSettings& outSettings, QString& outError);

/// Store the guides in the recipe, or remove the payload when there are none, and update the recipe's version.
void WriteTerrainLandforms(const TerrainLandformSettings& settings, QJsonObject& inoutRecipe);

/// Remove guides with a control or lock outside a footprint smaller than previous. Returns the count for commit
/// confirmation. A guide placed outside an unchanged footprint stays, and reading the recipe reports it.
[[nodiscard]] qsizetype RemoveClippedTerrainLandforms(const QJsonObject& previous, QJsonObject& inoutRecipe);

/// The guide's name in lists and messages, such as "Ridge 3".
[[nodiscard]] QString GetTerrainLandformName(const TerrainLandform& guide);

/// Add the guides' relief to a terrain's source heights.
/// @param grid The terrain's sample grid; positions are row-major in the same order.
/// @param inoutPositionsMesh Source positions; only their heights change, and only on success.
/// @param outError The guide and the next step on failure.
[[nodiscard]] bool ApplyTerrainLandforms(const content::terrain::TerrainFieldGrid& grid,
                                         const TerrainLandformSettings& settings,
                                         QList<foundation::math::Vector3>& inoutPositionsMesh,
                                         QString& outError);

/// Whether a readable recipe's guides contradict each other or their locks.
/// @param outConflict The first contradiction; written only when this returns true.
[[nodiscard]] bool FindTerrainLandformConflict(const QJsonObject& recipe,
                                               content::terrain::TerrainLandformConflict& outConflict);

/// Find the change that resolves a conflict in a recipe: untangle the outline, lock a pass, lead the guide back
/// through its lock, or hold two locks at one relief.
/// @return False when no single change does; the conflict's message then names the next step.
[[nodiscard]] bool ProposeTerrainLandformRepair(const QJsonObject& recipe,
                                                const content::terrain::TerrainLandformConflict& conflict,
                                                TerrainRepair& outRepair);

/// The control nearest to a point, over every guide.
struct TerrainLandformControl final
{
    qsizetype Guide = -1;
    qsizetype Point = -1;

    [[nodiscard]] bool IsValid() const noexcept
    {
        return Guide >= 0;
    }
};

/// The nearest control within a reach; the preferred guide wins a tie, such as a shared branch point.
[[nodiscard]] TerrainLandformControl FindTerrainLandformControl(const TerrainLandformSettings& settings,
                                                                foundation::float32 reachMetres,
                                                                foundation::math::Vector2 positionMesh,
                                                                qsizetype preferredGuide);

/// Move a control, together with every control of another guide at the same position, so joined branches stay joined.
void MoveTerrainLandformControl(TerrainLandformSettings& inoutSettings,
                                TerrainLandformControl control,
                                foundation::math::Vector2 positionMesh);

/// Insert a control into the nearest segment, or extend a path past its nearer end.
/// @return Index of the new control.
[[nodiscard]] qsizetype InsertTerrainLandformControl(TerrainLandform& inoutGuide,
                                                     foundation::math::Vector2 positionMesh);

/// Outlines of the guides draped over a terrain: each path or outline, a diamond at each control and a circle around
/// each lock.
/// @param positionsMesh Row-major positions of a terrain mesh with columns along +X.
/// @param controlRadiusMetres Half the size of a control's diamond.
[[nodiscard]] QList<QList<foundation::math::Vector3>>
BuildTerrainLandformLines(const QList<foundation::math::Vector3>& positionsMesh,
                          const QList<TerrainLandform>& guides,
                          foundation::float32 controlRadiusMetres);

/// Largest sample count of a cross-section.
inline constexpr qsizetype TERRAIN_SECTION_SAMPLES = 129;

/// The ground across a guide at one point, and what produced it.
struct TerrainLandformSection final
{
    /// Ends of the section in the ground plane.
    foundation::math::Vector2 StartMesh{};
    foundation::math::Vector2 EndMesh{};
    /// Distance from the start of every sample, in metres.
    QList<foundation::float32> DistancesMetres;
    /// Heights below the guides, with the guides, and after rivers, strokes and lakes.
    QList<foundation::float32> SourceMetres;
    QList<foundation::float32> GuidedMetres;
    QList<foundation::float32> FinalMetres;
    /// Distance of the inspected point from the start.
    foundation::float32 PickedMetres = 0;
    /// The guide that decides most of the relief at the point: an index into the recipe's guides, or -1.
    qsizetype ProducingGuide = -1;
    /// What each guide and lock does at the point, and the heights there.
    QString Description;
};

/// Inspect the ground at a point: name the guides that shape it and cut a section across the producing guide, or
/// along X where no guide reaches.
/// @param recipe A recipe that BuildTerrain accepts.
/// @param positionMesh A point inside the terrain; its height is ignored.
[[nodiscard]] bool InspectTerrainLandforms(const QJsonObject& recipe,
                                           foundation::math::Vector3 positionMesh,
                                           TerrainLandformSection& outSection,
                                           QString& outError);

/// Extent of the difference between two height fields.
struct TerrainChange final
{
    /// Changed samples.
    qsizetype Samples = 0;
    /// Corners of the changed samples in the ground plane; meaningful only when Samples is positive.
    foundation::math::Vector2 MinimumMesh{};
    foundation::math::Vector2 MaximumMesh{};
};

/// Compare two terrain meshes sample by sample.
/// @return False when their grids differ, so that every sample changed.
[[nodiscard]] bool MeasureTerrainChange(const QList<foundation::math::Vector3>& previousMesh,
                                        const QList<foundation::math::Vector3>& nextMesh,
                                        TerrainChange& outChange);
} // namespace ludus::editor
