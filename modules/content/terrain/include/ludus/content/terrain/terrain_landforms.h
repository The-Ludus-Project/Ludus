#pragma once

// Landform guides of regional terrain (WB02): ridge and valley paths and closed basin or plateau outlines that add a
// bounded relief to a complete height field. A guide never replaces the ground under it, so an imported or generated
// base stays the author's, and samples outside every footprint keep their exact heights. Locks hold one relief at a
// place, such as a saddle, whatever the guides around it do. Guides that contradict each other or their locks are
// reported by index and leave every output unchanged. Contract: docs/modules/content/terrain.md#landform-guides.
//
// Thanks to Jean-David Génevaux, Éric Galin, Eric Guérin, Adrien Peytavie and Bedřich Beneš, "Terrain Generation Using
// Procedural Models Based on Hydrology", ACM Transactions on Graphics 32(4), article 143, 2013
// (https://doi.org/10.1145/2461912.2461996), for combining analytic landform primitives with a distance falloff
// around their skeletons. Ludus adds a relief to an existing raster by the larger-relief rule below and does not
// implement their construction tree, blending operators or river classification.

#include <ludus/foundation/base/core.h>

#include <ludus/content/terrain/terrain_fields.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::content::terrain
{
/// Version of the profile, variation, combination and lock rules; store it with recipes and cooked data.
inline constexpr uint32 TERRAIN_LANDFORMS_LAYOUT_VERSION = 1;
/// Most guides of one terrain.
inline constexpr usize MAX_TERRAIN_LANDFORM_GUIDES = 32;
/// Most control points of one guide.
inline constexpr usize MAX_TERRAIN_LANDFORM_POINTS = 32;
/// Most locks of one guide.
inline constexpr usize MAX_TERRAIN_LANDFORM_LOCKS = 8;
/// Fewest control points of a ridge or valley path.
inline constexpr usize MIN_TERRAIN_LANDFORM_PATH_POINTS = 2;
/// Fewest control points of a basin or plateau outline.
inline constexpr usize MIN_TERRAIN_LANDFORM_OUTLINE_POINTS = 3;
/// Largest relief of a guide and largest |relief| of a lock, in metres.
inline constexpr float32 MAX_TERRAIN_LANDFORM_RELIEF_METRES = 128;
/// Largest width, falloff and lock radius, in metres.
inline constexpr float32 MAX_TERRAIN_LANDFORM_REACH_METRES = 128;
/// Index meaning "no guide", "no lock" or "no point".
inline constexpr uint32 TERRAIN_LANDFORM_NONE = 0xffffffffU;

/// @brief What a guide shapes.
enum class TerrainLandformKind : uint8
{
    /// An open path that raises the ground.
    Ridge,
    /// An open path that lowers the ground.
    Valley,
    /// A closed outline that lowers the ground inside it.
    Basin,
    /// A closed outline that raises the ground inside it.
    Plateau,
};

/// @brief A place whose relief the guides may not change.
///
/// Inside the radius the summed relief of every guide is exactly ReliefMetres; it blends back to the guides over the
/// owning guide's falloff. The ground itself still follows the source and later edits.
struct TerrainLandformLock final
{
    /// Centre in the guides' space, in metres.
    foundation::math::Vector2 PositionMetres{};
    /// Radius that holds the relief exactly; finite, above zero, at most MAX_TERRAIN_LANDFORM_REACH_METRES.
    float32 RadiusMetres = 1;
    /// Relief above the source ground, negative below it; at most MAX_TERRAIN_LANDFORM_RELIEF_METRES in magnitude.
    float32 ReliefMetres = 0;
};

/// @brief One editable landform. Views stay alive for each call.
struct TerrainLandformGuide final
{
    /// What the guide shapes.
    TerrainLandformKind Kind = TerrainLandformKind::Ridge;
    /// Control points in the guides' space, in metres and in order: X along the columns, Y along the rows. An
    /// outline closes from its last point to its first.
    foundation::BorrowedView<const foundation::math::Vector2> PointsMetres;
    /// Width of the band at full relief: across a path, or half of it around the outside of an outline. Finite,
    /// 0 through MAX_TERRAIN_LANDFORM_REACH_METRES.
    float32 WidthMetres = 0;
    /// Height added by a ridge or plateau, or removed by a valley or basin; finite, above zero, at most
    /// MAX_TERRAIN_LANDFORM_RELIEF_METRES.
    float32 ReliefMetres = 1;
    /// Distance over which the relief fades to zero beyond the full band; finite, 0 through
    /// MAX_TERRAIN_LANDFORM_REACH_METRES.
    float32 FalloffMetres = 1;
    /// Share of the relief that the seeded variation may take away, 0 through 1.
    float32 Variation = 0;
    /// Seed of the variation. The pattern is addressed by position, so moving a control never shifts it elsewhere.
    uint32 Seed = 0;
    /// Places this guide passes through at a fixed relief.
    foundation::BorrowedView<const TerrainLandformLock> Locks;
};

/// @brief What the guides do at one position.
struct TerrainLandformSample final
{
    /// Relief after locks, in metres; add it to the source ground.
    float32 ReliefMetres = 0;
    /// Largest relief a ridge or plateau adds here, in metres; nonnegative.
    float32 RaisedMetres = 0;
    /// Largest relief a valley or basin removes here, in metres; nonnegative.
    float32 LoweredMetres = 0;
    /// Share of the relief that locks decide, 0 through 1.
    float32 LockWeight = 0;
    /// Guide of RaisedMetres, or TERRAIN_LANDFORM_NONE. Equal reliefs go to the lower index.
    uint32 RaisingGuide = TERRAIN_LANDFORM_NONE;
    /// Guide of LoweredMetres, or TERRAIN_LANDFORM_NONE. Equal reliefs go to the lower index.
    uint32 LoweringGuide = TERRAIN_LANDFORM_NONE;
    /// Guide that owns the strongest lock here, or TERRAIN_LANDFORM_NONE.
    uint32 LockGuide = TERRAIN_LANDFORM_NONE;
    /// Index of that lock in its guide, or TERRAIN_LANDFORM_NONE.
    uint32 Lock = TERRAIN_LANDFORM_NONE;
    /// Guide that decides most of the relief: the lock's owner from half its weight, otherwise the guide with the
    /// larger of the two reliefs, a raising one on a tie. TERRAIN_LANDFORM_NONE outside every footprint.
    uint32 ProducingGuide = TERRAIN_LANDFORM_NONE;
};

/// @brief The point of a guide nearest to a position.
struct TerrainLandformNearest final
{
    /// Nearest point on the path or outline.
    foundation::math::Vector2 PointMetres{};
    /// Distance to that point in metres, also inside an outline.
    float32 DistanceMetres = 0;
    /// Index of the control the nearest segment starts at; ties go to the lowest index.
    uint32 Segment = 0;
};

/// @brief Outcome of applying guides. Only Success writes the result.
enum class TerrainLandformStatus : uint8
{
    /// Every guide and lock holds.
    Success,
    /// The grid fails IsTerrainFieldGridValid.
    InvalidGrid,
    /// A view is invalid, or the elevation does not hold one value per sample.
    InvalidStorage,
    /// A guide or lock violates its documented range or count, or the origin is not finite.
    InvalidArgument,
    /// An elevation is NaN or infinite, or a result would be.
    NonFiniteInput,
    /// Storage could not be allocated.
    AllocationFailed,
    /// Guides contradict each other or their locks; the conflict names what to change.
    Conflict,
};

/// @brief Why guides cannot all hold.
enum class TerrainLandformConflictKind : uint8
{
    /// No conflict.
    None,
    /// The outline crosses itself: the segments that start at Item and OtherItem meet. Reverse the controls from
    /// Item + 1 through OtherItem to undo the crossing.
    OutlineCrossesItself,
    /// Guide is a ridge and OtherGuide a valley; both run through PositionMetres. Lock a pass there or move one.
    /// Paths that only end at each other, such as a valley that starts on a crest, are no conflict.
    RidgeCrossesValley,
    /// Lock Item of Guide lies ValueMetres from the guide, farther than its radius LimitMetres.
    LockOffGuide,
    /// Lock Item of Guide and lock OtherItem of OtherGuide overlap and hold LimitMetres and ValueMetres.
    LocksDisagree,
};

/// @brief The first conflict found, with the values a caller needs to offer a repair.
struct TerrainLandformConflict final
{
    /// What failed.
    TerrainLandformConflictKind Kind = TerrainLandformConflictKind::None;
    /// Guide to change.
    uint32 Guide = TERRAIN_LANDFORM_NONE;
    /// The other guide of RidgeCrossesValley and LocksDisagree.
    uint32 OtherGuide = TERRAIN_LANDFORM_NONE;
    /// Segment or lock of Guide, as the kind documents.
    uint32 Item = TERRAIN_LANDFORM_NONE;
    /// The second segment or lock.
    uint32 OtherItem = TERRAIN_LANDFORM_NONE;
    /// Where the conflict shows, in the guides' space.
    foundation::math::Vector2 PositionMetres{};
    /// The value that failed, in metres.
    float32 ValueMetres = 0;
    /// The value it was compared with, in metres.
    float32 LimitMetres = 0;
};

/// @brief Owned result of applying guides. Every array is row-major over the grid.
struct TerrainLandforms final
{
    /// Source ground plus relief. A sample outside every footprint keeps the exact source value.
    foundation::Array<float32> ElevationMetres;
    /// TerrainLandformSample::ProducingGuide of each sample.
    foundation::Array<uint32> ProducingGuides;
};

/// @brief Whether a kind is a closed outline.
[[nodiscard]] bool IsTerrainLandformOutline(TerrainLandformKind kind) noexcept;

/// @brief Whether every guide and lock lies in its documented range and count.
[[nodiscard]] bool AreTerrainLandformGuidesValid(foundation::BorrowedView<const TerrainLandformGuide> guides) noexcept;

/// @brief Find the first contradiction between guides and locks.
///
/// The check depends only on the guides, not on a grid. It reports outlines that cross themselves, then locks off
/// their guide, then disagreeing locks, then ridges through valleys; each in ascending guide order.
/// @param guides Guides that pass AreTerrainLandformGuidesValid.
/// @param outConflict Written only when this returns true.
[[nodiscard]] bool FindTerrainLandformConflict(foundation::BorrowedView<const TerrainLandformGuide> guides,
                                               TerrainLandformConflict& outConflict) noexcept;

/// @brief Evaluate the guides at one position.
///
/// A guide has full relief within half its width of its path, or inside and within half its width of its outline, and
/// fades with 1 - SmoothStep01 over its falloff. Variation then scales it by a seeded, position-addressed factor from
/// 1 - Variation through 1, so ReliefMetres is an upper bound. Overlapping guides of one direction do not add up: the
/// larger relief wins, which joins branches at one height. Raising and lowering guides add. Locks then hold their
/// relief. The order of the guides changes only ties.
/// @param guides Guides that pass AreTerrainLandformGuidesValid.
/// @param positionMetres Finite position in the guides' space.
[[nodiscard]] TerrainLandformSample
EvaluateTerrainLandforms(foundation::BorrowedView<const TerrainLandformGuide> guides,
                         foundation::math::Vector2 positionMetres) noexcept;

/// @brief Find the point of a path or outline nearest to a position.
/// @param guide A guide that passes AreTerrainLandformGuidesValid.
/// @param positionMetres Finite position in the guides' space.
[[nodiscard]] TerrainLandformNearest FindNearestTerrainLandformPoint(const TerrainLandformGuide& guide,
                                                                     foundation::math::Vector2 positionMetres) noexcept;

/// @brief Add the guides' relief to a height field.
///
/// Each sample depends only on its own position, its source height and the guides. Tiles that place their shared
/// samples at equal positions therefore agree on them, and a moved guide changes only the samples of its old and new
/// footprints. Drainage is a
/// whole-domain property: solve it again on the result.
/// @param grid The field's sample grid.
/// @param originMetres Position of the grid's first sample in the guides' space.
/// @param elevationMetres The source ground, one finite value per sample; it is not changed.
/// @param guides Guides to apply; none copies the source.
/// @param outLandforms Replaced only on Success.
/// @param outConflict Written only on Conflict.
[[nodiscard]] TerrainLandformStatus
TryApplyTerrainLandforms(const TerrainFieldGrid& grid,
                         foundation::math::Vector2 originMetres,
                         foundation::BorrowedView<const float32> elevationMetres,
                         foundation::BorrowedView<const TerrainLandformGuide> guides,
                         TerrainLandforms& outLandforms,
                         TerrainLandformConflict& outConflict) noexcept;
} // namespace ludus::content::terrain
