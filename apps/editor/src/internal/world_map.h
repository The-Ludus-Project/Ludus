#pragma once

// World Map (WB01): a scaled plan view of the open World document. This header owns the map's data, which needs no
// widget: the features read from the World, the authored named areas, picking, the metric scale and the bounded
// ground summary computed off the GUI thread. The widget is internal/world_map_view.h; the workspace binds both to
// the shared selection, history and 3D viewport. See docs/architecture/world-building.md#map-and-landforms.

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <QAtomicInt>
#include <QHash>
#include <QJsonObject>
#include <QJsonValue>
#include <QLatin1StringView>
#include <QList>
#include <QPointF>
#include <QRectF>
#include <QSharedPointer>
#include <QString>
#include <QVector>

namespace ludus::editor
{
class WorldDocument;
struct RenderScene;

/// Root member of a default World that saves its named map areas, in authored order.
inline constexpr QLatin1StringView WORLD_MAP_AREAS{"mapAreas"};
/// Most named areas one World saves.
inline constexpr qsizetype MAX_WORLD_MAP_AREAS = 256;
/// Largest UTF-8 area name, in bytes; the same limit as an entity name.
inline constexpr qsizetype MAX_WORLD_MAP_AREA_NAME_BYTES = 128;
/// Farthest an area edge may lie from the World origin on X or Z, in metres: room for a 64 × 64 km World with a
/// margin, and far inside the precision of the saved numbers.
inline constexpr foundation::float64 MAX_WORLD_MAP_COORDINATE_METRES = 1.0e6;
/// Narrowest area side, in metres; a smaller outline is a click, not an area.
inline constexpr foundation::float64 MIN_WORLD_MAP_AREA_SIDE_METRES = 0.1;

/// Kinds of map content a viewer shows or hides together. Visibility is a view setting: it never changes the World,
/// what Play cooks or what generation reads.
enum class WorldMapLayer : foundation::uint8
{
    /// The ground summary: terrain heights sampled over the visible extent.
    Ground,
    /// Terrain entities, drawn as their footprints.
    Terrain,
    /// Meshes: authored Renderables and imported scene objects.
    Objects,
    /// Lights and luminaires.
    Lights,
    /// First Person Player spawns.
    Players,
    /// Other placed entities, such as cameras, probe volumes and media.
    Other,
    /// The World's named areas.
    Areas,
};
/// Number of WorldMapLayer values.
inline constexpr foundation::usize WORLD_MAP_LAYER_COUNT = 7;
/// Visibility per WorldMapLayer, indexed by its value.
using WorldMapLayerVisibility = foundation::StaticArray<bool, WORLD_MAP_LAYER_COUNT>;
/// Every layer shown.
[[nodiscard]] WorldMapLayerVisibility MakeAllWorldMapLayersVisible() noexcept;
/// The layer's name as the map's legend and layer menu show it, such as "Lights".
[[nodiscard]] QString GetWorldMapLayerName(WorldMapLayer layer);
/// Stable lowercase identifier saved with the editor session, such as "lights".
[[nodiscard]] QString GetWorldMapLayerKey(WorldMapLayer layer);

/// Plan bounds accumulated from points and rectangles. Unlike QRectF::united it keeps zero-size members, such as a
/// lone point or a wall seen edge-on.
struct WorldMapBounds final
{
    bool HasContent = false;
    QRectF BoundsPlan;
    void Include(QPointF pointPlan) noexcept;
    void Include(const QRectF& boundsPlan) noexcept;
};

/// One placed World entity as the map draws it. Map coordinates are plan coordinates in metres: x is World X (east)
/// and y is World Z, which grows to the south, so north (-Z) is up on the map.
struct WorldMapFeature final
{
    /// Entity key (WorldDocument::GetEntityKey).
    QString Key;
    /// Display name.
    QString Name;
    WorldMapLayer Layer = WorldMapLayer::Other;
    /// Authored position on the plan, in metres.
    QPointF PositionPlan;
    /// Plan footprint in metres: the terrain's extent or the presented mesh bounds; empty for a point feature.
    QRectF FootprintPlan;
    /// Landform guides of a terrain as plan polylines in metres; an outline ends at its first point.
    QList<QList<QPointF>> GuidesPlan;
    /// Unit plan direction a First Person Player looks in when Play starts, from ReadWorldFirstPersonPlayer; null for
    /// every other feature.
    QPointF FacingPlan;
    /// Whether the entity's own or a parent's Hide setting leaves it out of the World.
    bool IsHidden = false;
};

/// @brief Plan bounds of every presented scene object by object ID (the World entity key), in one pass.
///
/// Each mesh's local box is measured once and its corners transformed per instance, so the cost is the scene's
/// vertex count plus its instance count. Objects with invalid geometry are left out.
[[nodiscard]] QHash<QString, QRectF> CollectWorldMapSceneFootprints(const RenderScene& scene);

/// @brief Read the placed entities of a World for the map.
///
/// Positions come from the canonical draft: a terrain's or player's Transform, the transform binding of an authored
/// entity, or an imported mesh's placement when it has no scene parent. A parented mesh is placed from the
/// presented scene's bounds and is left out when the scene has none for it. Footprints come from a terrain recipe's
/// extent or the presented scene's bounds; the scene may lag the draft until the viewport publishes it again.
/// @param world The open World.
/// @param transformBinding The World's transform binding ({component, properties}, RenderScene::TransformBinding);
/// empty selects the built-in Transform component of a default World.
/// @param sceneOrNull The presented viewport scene, for its light and Renderable bindings; null when none is
/// presented.
/// @param sceneFootprints CollectWorldMapSceneFootprints of that scene, for footprints and parented meshes.
[[nodiscard]] QList<WorldMapFeature> CollectWorldMapFeatures(const WorldDocument& world,
                                                             const QJsonObject& transformBinding,
                                                             const RenderScene* sceneOrNull,
                                                             const QHash<QString, QRectF>& sceneFootprints);

/// One named area of a World: an axis-aligned plan rectangle with a stable identity. Areas are authored data shared
/// by the map and the 3D viewport's outlines; layer visibility never changes them.
struct WorldMapArea final
{
    /// Canonical lowercase UUID text; stable across rename and resize.
    QString Id;
    QString Name;
    /// Plan bounds in metres (see WorldMapFeature): left is minimum X, top is minimum Z.
    QRectF BoundsPlan;
};

/// @brief Read and validate the WORLD_MAP_AREAS member.
/// @param member The member's value; undefined reads as no areas.
/// @param outAreas The areas in saved order; set only on success.
/// @param outError Which record is invalid and how to repair it; set only on failure.
[[nodiscard]] bool ReadWorldMapAreas(const QJsonValue& member, QList<WorldMapArea>& outAreas, QString& outError);
/// The WORLD_MAP_AREAS member for areas, or an undefined value for none, so a World without areas keeps its bytes.
[[nodiscard]] QJsonValue WriteWorldMapAreas(const QList<WorldMapArea>& areas);
/// A name for a new area that no area of `areas` uses: "Area 1", "Area 2", ...
[[nodiscard]] QString MakeWorldMapAreaName(const QList<WorldMapArea>& areas);

/// A map content under a pointer.
struct WorldMapHit final
{
    enum class Kind : foundation::uint8
    {
        Feature,
        Area,
    };
    Kind HitKind = Kind::Feature;
    /// Entity key or area ID.
    QString Key;
    QString Name;
    WorldMapLayer Layer = WorldMapLayer::Other;
};
/// @brief Everything under a plan point, most specific first.
///
/// A feature is hit when its marker lies within `radiusMetres` or its footprint contains the point; an area when its
/// bounds contain the point. Point features come first by distance, then footprints and areas from the smallest.
/// Hidden layers are skipped; authored-hidden entities are still hit, as the hierarchy lists them.
[[nodiscard]] QList<WorldMapHit> PickWorldMap(const QList<WorldMapFeature>& features,
                                              const QList<WorldMapArea>& areas,
                                              const WorldMapLayerVisibility& layers,
                                              QPointF pointPlan,
                                              foundation::float64 radiusMetres);

/// A scale bar of a round length: 1, 2 or 5 times a power of ten metres.
struct WorldMapScaleBar final
{
    foundation::float64 LengthMetres = 0;
    foundation::float64 LengthPixels = 0;
};
/// The longest round scale bar no longer than maximumPixels at metresPerPixel.
[[nodiscard]] WorldMapScaleBar ChooseWorldMapScaleBar(foundation::float64 metresPerPixel,
                                                      foundation::float64 maximumPixels) noexcept;
/// A length as the map labels it: "50 cm", "20 m", "2 km", "1.5 km".
[[nodiscard]] QString FormatWorldMapLength(foundation::float64 metres);

/// One terrain whose heights the ground summary samples.
struct WorldMapGroundSource final
{
    /// Entity key of the terrain.
    QString Key;
    /// The terrain recipe; read on the worker.
    QJsonObject Recipe;
    /// The terrain's built-in Transform component values (x, y, z, rx, ry, rz, sx, sy, sz).
    QJsonObject Transform;
    /// Plan footprint of the terrain, which decides whether it is sampled at all.
    QRectF FootprintPlan;
};
/// Terrain entities of a default World with their footprints; empty for other Worlds.
[[nodiscard]] QList<WorldMapGroundSource> CollectWorldMapGroundSources(const WorldDocument& world);

/// Largest ground summary on either axis, in samples, whatever the map's size: the map's own work stays bounded by
/// what it can show, not by the World's extent or resolution.
inline constexpr foundation::int32 MAX_WORLD_MAP_SUMMARY_SAMPLES = 256;
/// Map pixels per summary sample.
inline constexpr foundation::int32 WORLD_MAP_SUMMARY_PIXELS_PER_SAMPLE = 3;

/// A request for heights over one visible extent.
struct WorldMapSummaryRequest final
{
    /// Increases with every request; a result for an older one is stale.
    foundation::uint64 Sequence = 0;
    /// World history revision (DocumentHistory::Revision) of the sources.
    foundation::uint64 Revision = 0;
    /// Document generation; a new open or create starts a new revision sequence.
    foundation::uint64 DocumentGeneration = 0;
    /// Plan extent sampled; at least the visible extent.
    QRectF BoundsPlan;
    /// Samples along X and Z, each in [1, MAX_WORLD_MAP_SUMMARY_SAMPLES].
    foundation::int32 Columns = 0;
    foundation::int32 Rows = 0;
    QList<WorldMapGroundSource> Sources;
};
/// Ground heights over a plan extent, tagged with the revision they describe.
struct WorldMapSummary final
{
    foundation::uint64 Sequence = 0;
    foundation::uint64 Revision = 0;
    foundation::uint64 DocumentGeneration = 0;
    QRectF BoundsPlan;
    foundation::int32 Columns = 0;
    foundation::int32 Rows = 0;
    /// Highest surface Y in metres per sample, row-major with rows along +Z; NaN where no terrain covers the sample,
    /// which is distinct from a surface at height zero.
    QVector<foundation::float32> HeightsMetres;
    /// Range of the covered samples; both zero when none is covered.
    foundation::float32 MinimumMetres = 0;
    foundation::float32 MaximumMetres = 0;
    /// Number of samples a terrain covers.
    foundation::int32 CoveredSamples = 0;
    /// Terrains whose recipe could not be sampled, with the reason; their samples count as missing.
    QStringList Failures;
    [[nodiscard]] bool IsEmpty() const noexcept
    {
        return Columns == 0 || Rows == 0;
    }
};
/// Outcome of ComputeWorldMapSummary.
enum class WorldMapSummaryStatus : foundation::uint8
{
    Ready,
    /// The cancellation flag was raised; the output is unchanged.
    Cancelled,
    /// The request's extent or sample counts are out of range; the output is unchanged.
    InvalidRequest,
};
/// @brief Sample the request's terrains over its extent: rasterize each terrain mesh from above and keep the
/// highest surface per sample.
///
/// Thread-safe: reads only the request. Polls cancelOrNull between terrains and rows of work; a raised flag returns
/// Cancelled. Terrains outside the extent are not built.
/// @param cancelOrNull Nonzero cancels; null computes to the end.
[[nodiscard]] WorldMapSummaryStatus ComputeWorldMapSummary(const WorldMapSummaryRequest& request,
                                                           const QAtomicInt* cancelOrNull,
                                                           WorldMapSummary& outSummary);
} // namespace ludus::editor
