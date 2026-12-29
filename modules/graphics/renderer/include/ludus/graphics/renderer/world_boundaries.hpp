#pragma once

/// @file
/// Diffraction boundaries of evaluated planar screens as World Data elements: the "Enumerate Boundaries" operation.
/// One evaluation supplies the visibility mask and the boundary list, so they cannot disagree.
/// docs/development/render-graph-authoring.md, "Enumerate the boundaries of a screen", owns the host guide.

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/geometry/planar_csg.hpp>
#include <ludus/foundation/math/transform.hpp>

#include <ludus/content/content.h>
#include <ludus/content/scene_format/planar_mask.h>
#include <ludus/graphics/renderer/analytic_surface.hpp>
#include <ludus/runtime/world_data/elements.hpp>
#include <ludus/runtime/world_data/session.hpp>

#include <string_view>

namespace ludus::graphics::renderer
{
/// ID of the operation that lists the boundaries of one evaluated screen, by ascending local X.
inline constexpr std::string_view ENUMERATE_BOUNDARIES_OPERATION = "Enumerate Boundaries";
/// Input domain of ENUMERATE_BOUNDARIES_OPERATION.
inline constexpr std::string_view EVALUATED_GEOMETRY_DOMAIN = "Evaluated Geometry";
/// Element type of ENUMERATE_BOUNDARIES_OPERATION.
inline constexpr std::string_view BOUNDARY_ELEMENT = "Boundary";
/// Point field in metres: the boundary at local y = 0.
inline constexpr std::string_view BOUNDARY_ORIGIN_FIELD = "Origin";
/// Unit direction field along the boundary, local +Y.
inline constexpr std::string_view BOUNDARY_DIRECTION_FIELD = "Direction";
/// Unit direction field in the screen, from the boundary into its opaque side.
inline constexpr std::string_view BOUNDARY_COVERED_DIRECTION_FIELD = "CoveredDirection";
/// One UInt32 lane with a WorldBoundaryDomain.
inline constexpr std::string_view BOUNDARY_DOMAIN_FIELD = "Domain";
/// Two UInt32 lanes, low word first: AnalyticSurface::SourceId of the surface that has the boundary.
inline constexpr std::string_view BOUNDARY_SURFACE_FIELD = "Surface";
/// One UInt32 lane: AnalyticEdge::BoundaryId in that surface. An edit can renumber it, so never save it.
inline constexpr std::string_view BOUNDARY_INDEX_FIELD = "BoundaryId";

/// Most boundaries of one screen: both ends of every opaque interval that a scene can hold.
inline constexpr foundation::uint32 MAX_WORLD_SCREEN_BOUNDARIES =
    MAX_ANALYTIC_SURFACES * content::scene_format::PLANAR_MASK_OPENING_ENDS;

/// Extent of a boundary, as BOUNDARY_DOMAIN_FIELD stores it.
// NOLINTNEXTLINE(performance-enum-size): 32-bit record value.
enum class WorldBoundaryDomain : foundation::uint32
{
    InfiniteLine = 1, ///< A straight line without ends.
};

/// Which geometry an entity has for boundary extraction.
enum class WorldScreenKind : foundation::uint8
{
    Unsupported,  ///< A sphere, mesh or other geometry without an evaluated planar region.
    Absent,       ///< Geometry that is switched off. It has no boundary and no surface.
    Plane,        ///< An unbounded plane. It has no boundary.
    HalfPlane,    ///< The half x >= 0 of the plane z = 0.
    PlanarMask,   ///< Openings authored directly in WorldScreen::Mask.
    Construction, ///< The expression in WorldScreen::Nodes.
};

/// Authored screen of one entity, in the local space of the screen.
struct WorldScreen final
{
    /// Selects the fields that are read.
    WorldScreenKind Kind = WorldScreenKind::Unsupported;
    /// AnalyticSurface::SourceId that the scene uses for this entity.
    foundation::uint64 SourceId = 0;
    /// Rigid pose of the screen in its entity, such as the common angle of its lines.
    foundation::math::Affine3 ScreenToEntity{};
    /// Whether the host mirrors local X, so that a HalfPlane covers x <= 0. Ignored for every other kind.
    bool IsCoveredSideFlipped = false;
    /// Openings of a PlanarMask.
    PlanarMask Mask{};
    /// Table of a Construction.
    foundation::Array<foundation::geometry::PlanarNode> Nodes;
    /// Index of the evaluated root in Nodes.
    foundation::usize Root = 0;
    /// PlanarConstruction::IsStrictSlitScreen.
    bool IsStrictSlitScreen = false;
    /// Work budget, PlanarConstruction::MaxInstances.
    foundation::usize MaxInstances = foundation::geometry::MAX_PLANAR_INSTANCES;
    /// Memory budget, PlanarConstruction::MaxBytes. Set it for a Construction.
    foundation::usize MaxBytes = 0;
    /// AnalyticSurface::SourceId of each opaque interval, by ascending local x, for a Construction that needs more
    /// openings than one mask holds. Every interval is then a surface of its own. Such a construction is refused with
    /// CapacityExceeded when the list is shorter than its intervals.
    foundation::Array<foundation::uint64> IntervalSourceIds;
};

/// Copy of an array that a boundary came through.
struct WorldBoundaryCopy final
{
    foundation::uint64 ArrayId = 0; ///< PlanarNode::Id of the array.
    foundation::usize Copy = 0;     ///< Zero-based copy.
};

/// Operand side that generated a boundary of a construction.
struct WorldBoundarySource final
{
    /// Key that the boundary has while this side alone generates it. It hashes the operand, its side and the enclosing
    /// array copies, so another root or an added Boolean operation keeps it.
    content::Digest Key{};
    /// PlanarNode::Id of the leaf.
    foundation::uint64 OperandId = 0;
    /// Interior direction of the leaf before Boolean operations. Positive is its lower side.
    foundation::geometry::PlanarSide Side = foundation::geometry::PlanarSide::Positive;
    /// First enclosing copy in EvaluatedWorldScreen::Copies.
    foundation::usize FirstCopy = 0;
    /// Number of enclosing copies, innermost array first.
    foundation::usize CopyCount = 0;
};

/// One surviving boundary of an evaluated screen.
struct WorldBoundary final
{
    /// Persistent identity within the entity. Coincident operand sides share one boundary with a combined key.
    content::Digest Key{};
    /// AnalyticSurface::SourceId of the surface that has this boundary.
    foundation::uint64 SourceId = 0;
    /// Identity in that surface for visibility queries, as AnalyticEdge::BoundaryId.
    foundation::uint32 BoundaryId = 0;
    /// Local x, the exact value that visibility compares with.
    foundation::float32 BoundaryLocal = 0;
    /// Whether the opaque side is local +X.
    bool IsOpaqueAbove = false;
    /// First entry in EvaluatedWorldScreen::Sources.
    foundation::usize FirstSource = 0;
    /// Number of generating sides. Zero for a half-plane or an authored mask, whose key names the edge itself.
    foundation::usize SourceCount = 0;
};

/// How much of its plane an evaluated screen covers.
enum class WorldScreenCoverage : foundation::uint8
{
    Empty,   ///< Nothing is opaque. The scene needs no surface.
    Full,    ///< The whole plane is opaque.
    Partial, ///< At least one boundary remains.
};

/// Visibility and boundaries of one evaluation, in local space.
struct EvaluatedWorldScreen final
{
    /// Covered part of the plane.
    WorldScreenCoverage Coverage = WorldScreenCoverage::Empty;
    /// Openings of a PlanarMask or Construction that one mask holds, otherwise empty.
    PlanarMask Mask{};
    /// One mask per opaque interval, by ascending local x, when one mask cannot hold the openings. Otherwise empty.
    foundation::Array<PlanarMask> IntervalMasks;
    /// Boundaries by ascending local x. Seams inside the opaque part or inside an opening are absent.
    foundation::Array<WorldBoundary> Boundaries;
    /// Generating sides, grouped by boundary.
    foundation::Array<WorldBoundarySource> Sources;
    /// Array copies, grouped by generating side.
    foundation::Array<WorldBoundaryCopy> Copies;

    /// Number of surfaces that TryMakeWorldScreenSurface can make. Zero for an empty screen.
    [[nodiscard]] LUDUS_INLINE foundation::usize GetSurfaceCount() const noexcept
    {
        if (Coverage == WorldScreenCoverage::Empty)
        {
            return 0;
        }
        return IntervalMasks.IsEmpty() == true ? 1 : IntervalMasks.GetSize();
    }
};

/// Evaluate an authored screen once.
/// @param screen Authored geometry, read only during the call.
/// @param outEvaluation Replaced only on success.
/// @param diagnosticOrNull Optional reason and construction node of a failure.
/// @return Success, also for a screen without boundaries. UnsupportedRepresentation for geometry that has no infinite
/// line boundaries, such as a finite or curved operand. Otherwise the failure of TryEvaluatePlanarScreen.
[[nodiscard]] foundation::geometry::GeometryStatus
TryEvaluateWorldScreen(const WorldScreen& screen,
                       EvaluatedWorldScreen& outEvaluation,
                       foundation::geometry::GeometryDiagnostic* diagnosticOrNull = nullptr) noexcept;

/// Make one visibility surface of an evaluated screen. Pass all of them to the scene together.
/// @param screen Screen that was evaluated.
/// @param evaluation Its evaluation.
/// @param entityToWorld Presented pose of the entity.
/// @param outSurface Receives identity, kind, pose and mask. Its material index stays the default. Unchanged on
/// failure.
/// @param index Surface below EvaluatedWorldScreen::GetSurfaceCount.
/// @return False when there is no such surface, or when the pose is not finite and invertible.
[[nodiscard]] bool TryMakeWorldScreenSurface(const WorldScreen& screen,
                                             const EvaluatedWorldScreen& evaluation,
                                             const foundation::math::Affine3& entityToWorld,
                                             AnalyticSurface& outSurface,
                                             foundation::usize index = 0) noexcept;

/// Host adapter that supplies authored screens.
class WorldScreenSource
{
public:
    /// Read the screen of one entity from the World state that the WorldDataSource of the session presents.
    /// @param entity Stable key.
    /// @param outScreen Default-initialized. Ignored on failure.
    /// @return Ready, Unresolved when the entity is missing, InvalidValue when the authored record cannot be read, or
    /// OutOfMemory. Use Kind Unsupported for other geometry and Absent for a disabled screen.
    [[nodiscard]] virtual runtime::world_data::WorldDataStatus ReadScreen(std::string_view entity,
                                                                          WorldScreen& outScreen) noexcept = 0;

protected:
    /// Owned and destroyed by the host.
    ~WorldScreenSource() = default;
};

/// Result of looking up a boundary.
enum class WorldBoundaryLookup : foundation::uint8
{
    Found,     ///< The boundary exists.
    Stale,     ///< Its screen was evaluated again since the owner was read. Look it up again by its key.
    Lost,      ///< The screen no longer has it. Rebind the selection.
    Ambiguous, ///< It now coincides with another boundary. Rebind the selection to the combined one or separate them.
};

/// Owner of one packed row or saved boundary, valid for one evaluation of its screen.
struct WorldBoundaryOwner final
{
    /// Stable key of the screen entity.
    content::ResourceId Entity{};
    /// WorldBoundary::Key. Save it with Entity as the persistent identity.
    content::Digest Key{};
    /// Evaluation that the remaining fields describe. Never zero after a successful lookup.
    foundation::uint64 Generation = 0;
    /// AnalyticSurface::SourceId of the surface that has the boundary.
    foundation::uint64 SourceId = 0;
    /// AnalyticEdge::BoundaryId in that surface.
    foundation::uint32 BoundaryId = 0;
    /// Index in EvaluatedWorldScreen::Boundaries.
    foundation::usize Boundary = 0;
};

/// Implements ENUMERATE_BOUNDARIES_OPERATION for World Data sessions.
///
/// It keeps the last evaluation of each screen, so motion, filtering and several sessions reuse it. Extraction only
/// reads the screens. A filter that discards a boundary therefore never changes what visibility blocks.
/// Use it on the owner thread of its sessions.
class WorldBoundaryProvider final : public runtime::world_data::WorldElementProvider
{
public:
    /// Create a provider without evaluating anything.
    /// @param inoutSource Host adapter. Keep it alive as long as the provider.
    /// @param components One to MAX_ELEMENT_COMPONENTS component IDs whose edits can change a screen. Keep the text
    /// alive as long as the provider. Further components are ignored.
    explicit WorldBoundaryProvider(WorldScreenSource& inoutSource,
                                   foundation::BorrowedView<const std::string_view> components) noexcept;
    /// Operations refer to storage of the provider.
    WorldBoundaryProvider(const WorldBoundaryProvider&) = delete;
    /// Operations refer to storage of the provider.
    WorldBoundaryProvider& operator=(const WorldBoundaryProvider&) = delete;
    /// Release the evaluations. End or replace the sessions that use the provider first.
    ~WorldBoundaryProvider() = default;

    [[nodiscard]] foundation::BorrowedView<const runtime::world_data::WorldElementOperation>
    GetOperations() const noexcept override;
    [[nodiscard]] runtime::world_data::WorldDataStatus
    Inspect(foundation::usize operation,
            std::string_view entity,
            runtime::world_data::WorldElementInspection& outInspection) noexcept override;
    [[nodiscard]] runtime::world_data::WorldDataStatus
    Extract(foundation::usize operation,
            std::string_view entity,
            runtime::world_data::WorldElementWriter& inoutWriter) noexcept override;

    /// Last evaluation of a screen, or null before its first inspection and after a failed one.
    /// @param entity Stable key.
    /// @note Valid until the next Inspect, Forget or Reset.
    [[nodiscard]] const EvaluatedWorldScreen* GetEvaluationOrNull(std::string_view entity) const noexcept;
    /// Resolve a persistent boundary identity against the last evaluation of its screen.
    /// @param id Entity and boundary key.
    /// @param outOwner Written only when found.
    /// @return Found, Lost or Ambiguous.
    [[nodiscard]] WorldBoundaryLookup FindBoundary(const runtime::world_data::WorldElementId& id,
                                                   WorldBoundaryOwner& outOwner) const noexcept;
    /// Check that an owner still describes the last evaluation of its screen.
    /// @param owner Result of an earlier lookup.
    /// @return Found, or Stale after another evaluation, a failed one, Forget or Reset.
    [[nodiscard]] WorldBoundaryLookup CheckOwner(const WorldBoundaryOwner& owner) const noexcept;
    /// Resolve every packed row to its boundary, for example to accompany a published version.
    /// @param records Expanded version extracted through this provider.
    /// @param outOwners Receives one owner per row in row order. Unchanged on failure.
    /// @return Ready, Unresolved when a row's boundary no longer exists, InvalidPlan for a version without
    /// expansion, or OutOfMemory.
    [[nodiscard]] runtime::world_data::WorldDataStatus
    ResolveRows(const runtime::world_data::WorldDataRecords& records,
                foundation::Array<WorldBoundaryOwner>& outOwners) const noexcept;

    /// Drop the evaluation of a removed entity.
    /// @param entity Stable key.
    void Forget(std::string_view entity) noexcept;
    /// Drop every evaluation, for another World. Owners of earlier evaluations stay stale.
    void Reset() noexcept;
    /// Screens evaluated since construction. Reused evaluations do not count.
    [[nodiscard]] foundation::uint64 GetEvaluationCount() const noexcept;

private:
    /// One reused evaluation. It stays valid while Revision equals the revision that the source reports.
    struct Entry final
    {
        content::ResourceId Entity{};               ///< World entity that owns the screen.
        content::Digest Revision{};                 ///< Shape revision that Evaluation was made from.
        foundation::uint64 Generation = 0;          ///< Changes with every evaluation of this entity.
        EvaluatedWorldScreen Evaluation;            ///< Boundaries in the screen's local frame.
        foundation::math::Affine3 ScreenToEntity{}; ///< Pose of that frame in the entity.
        bool IsCoveredSideFlipped = false;          ///< Whether a half-plane covers its negative side.
    };

    [[nodiscard]] foundation::usize findEntry(std::string_view entity) const noexcept;

    WorldScreenSource& mSource;
    runtime::world_data::WorldElementOperation mOperation{};
    foundation::Array<Entry> mEntries;
    foundation::uint64 mGeneration = 0;
};
} // namespace ludus::graphics::renderer
