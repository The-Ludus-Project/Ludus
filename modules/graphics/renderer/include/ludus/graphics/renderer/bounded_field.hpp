#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/scene_query_layout.h>

/// @file
/// Bounded signed-distance fields: rounded boxes that scene query interface v2 marches within a finite step budget.
/// docs/development/render-graph-scene-shaders.md, "Trace bounded distance fields", owns their bounds, convergence and
/// failure rules, supported materials and limits.
namespace ludus::graphics::renderer
{
/// Maximum fields of one scene. Every query tests the bounds of each of them.
inline constexpr foundation::uint32 MAX_BOUNDED_FIELDS = 64;
/// Largest step budget a field may author.
inline constexpr foundation::uint32 MAX_BOUNDED_FIELD_STEPS = 256;
/// Step budget of a new field. A tangent ray, the slowest case, converges in about 20 steps.
inline constexpr foundation::uint32 DEFAULT_BOUNDED_FIELD_STEPS = 64;
/// BoundedFieldHit::Index of a miss.
inline constexpr foundation::uint32 INVALID_BOUNDED_FIELD = ~foundation::uint32{0};

/// One bounded field: a box around the local origin whose edges and corners are rounded by a radius. The field is the
/// exact local distance to that solid, negative inside. SceneShaderInputs::Fields borrows a table of these.
struct BoundedField final
{
    /// Stable nonzero identity of the source instance, as RenderGraphItem::SourceId.
    foundation::uint64 SourceId = 0;
    /// Finite, invertible map from field space to world metres. Uneven and mirroring maps are valid: a march measures
    /// its steps along the world ray, so it stays conservative, and the outside of the solid stays the front.
    foundation::math::Affine3 FieldToWorld{};
    /// Half extents of the box before rounding, in field units; finite and nonnegative. The bounds are these extents
    /// plus Radius on each axis, and at least one axis of the bounds must be positive.
    foundation::math::Vector3 HalfExtent{0.5F, 0.5F, 0.5F};
    /// Rounding radius in field units, added outside HalfExtent; finite and nonnegative.
    foundation::float32 Radius = 0;
    /// Field evaluations one query may spend on this field, from 1 to MAX_BOUNDED_FIELD_STEPS. A march that needs more
    /// is an explicit failure, never a miss.
    foundation::uint32 MaximumSteps = DEFAULT_BOUNDED_FIELD_STEPS;
    /// Index into SceneShaderInputs::Materials, or DEFAULT_SCENE_MATERIAL for the neutral material.
    foundation::uint32 MaterialIndex = ~foundation::uint32{0};
    /// The World states that this field supplies no diffracting edges. No feature model of a field exists, so without
    /// this statement its Boundary role is reported Unsupported, unless the Scene declares that role's classes. The
    /// field blocks light either way.
    bool IsBoundaryExcluded = false;
};
/// Why a scene's bounded fields were refused. SceneShaderDiagnostics::ErrorSourceId names the field.
enum class BoundedFieldError : foundation::uint8
{
    None,     ///< Every field was accepted, or the scene has none.
    Capacity, ///< The scene has more than MAX_BOUNDED_FIELDS; no single field is named.
    /// Zero SourceId, extents or radius that are negative, not finite or all zero, a transform that is not finite and
    /// invertible, or a step budget outside its range.
    Shape,
    MissingMaterial,     ///< MaterialIndex is outside the table, or that material is invalid.
    UnsupportedMaterial, ///< The material has a texture, alpha mask or emission, which fields lack.
    /// The graph traces rays but its package does not declare the "Field" scene query provider, so its closest-hit
    /// and visibility queries would pass through the field.
    MissingProvider,
};
/// Outcome of a field query.
enum class BoundedFieldStatus : foundation::uint8
{
    Miss,       ///< The interval is certified clear of every field.
    Hit,        ///< A converged intersection; a closest query also reconstructed its normal.
    StepBudget, ///< A march ran out of steps before it could decide, and no nearer intersection was certified.
    /// The march converged, but the field does not change sign across the hit, so it has no normal there. A sheet
    /// thinner than the convergence tolerance is the example. Visibility queries still see it as a blocker.
    DegenerateNormal,
};
/// Unit world ray over a closed interval in metres.
struct BoundedFieldRay final
{
    foundation::math::Vector3d OriginWorld{};     ///< Finite starting point.
    foundation::math::Vector3d DirectionWorld{};  ///< Unit vector.
    foundation::float64 MinimumDistanceWorld = 0; ///< Finite, nonnegative start of the interval.
    foundation::float64 MaximumDistanceWorld = 0; ///< Inclusive end of the interval; may be infinite.
};
/// The deciding intersection or failure of a closest query, computed on the CPU in binary64.
struct BoundedFieldHit final
{
    foundation::uint32 Index = INVALID_BOUNDED_FIELD; ///< Field table index.
    foundation::uint64 SourceId = 0;                  ///< Identity of that field.
    /// Distance along the unit direction in metres. For StepBudget, the distance up to which the march had certified
    /// the ray clear of this field's surface.
    foundation::float64 DistanceWorld = 0;
    foundation::math::Vector3d PositionWorld{}; ///< Position at DistanceWorld in metres.
    foundation::math::Vector3d NormalWorld{};   ///< Outward unit normal, whichever side was hit; zero for a failure.
    foundation::uint32 Steps = 0;               ///< Field evaluations the march of this field spent.
    bool IsFrontFace = false;                   ///< The ray arrived from outside.
};
/// True when a field has a nonzero identity, admitted extents, radius and step budget, and a finite, invertible
/// transform. The material is not checked.
[[nodiscard]] bool IsBoundedFieldValid(const BoundedField& field) noexcept;
/// Half extents of a field's local bounds, HalfExtent plus Radius on each axis, in field units.
[[nodiscard]] foundation::math::Vector3 GetBoundedFieldExtent(const BoundedField& field) noexcept;
/// Evaluate the field at a local position.
/// @return The signed local distance to the solid in field units, negative inside.
[[nodiscard]] foundation::float64 EvaluateBoundedField(const BoundedField& field,
                                                       foundation::math::Vector3d positionLocal) noexcept;
/// Find the nearest intersection with the conventions and budgets of the shader provider: a ray that starts inside
/// hits the far side, a ray that leaves the surface misses it, and equal distances resolve to the smaller SourceId,
/// then the smaller index. A march that runs out of steps fails the query only when the undecided part of the ray
/// begins no farther than the nearest certified hit. Tools use it to pick fields and to explain failed pixels.
/// @param fields Fields to test; invalid ones are skipped. Borrowed for the call.
/// @param ray Valid ray and interval.
/// @param outHit Receives the hit, or the field and place of the failure; unchanged on a miss.
[[nodiscard]] BoundedFieldStatus TraceBoundedFields(foundation::BorrowedView<const BoundedField> fields,
                                                    const BoundedFieldRay& ray,
                                                    BoundedFieldHit& outHit) noexcept;
/// Test whether any field blocks the interval. One certified blocker decides it, whatever the other marches do.
/// @param fields Fields to test; invalid ones are skipped. Borrowed for the call.
/// @param ray Valid ray and interval.
/// @return Hit for a blocker, Miss for a clear interval, or StepBudget when an undecided march leaves neither proven.
[[nodiscard]] BoundedFieldStatus TestBoundedFieldVisibility(foundation::BorrowedView<const BoundedField> fields,
                                                            const BoundedFieldRay& ray) noexcept;
} // namespace ludus::graphics::renderer
