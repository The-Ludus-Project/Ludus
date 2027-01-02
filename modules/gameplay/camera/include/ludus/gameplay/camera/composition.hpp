#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::gameplay::camera
{
/// Maximum number of target spheres submitted to one framing solve.
inline constexpr foundation::usize MAX_CAMERA_FRAMING_TARGETS = 8;

/// Safe rectangle in normalized framebuffer coordinates, with origin at the top left.
struct CameraFramingRectangle final
{
    /// Inclusive left and top edges.
    foundation::math::Vector2 Minimum{};
    /// Inclusive right and bottom edges.
    foundation::math::Vector2 Maximum{1, 1};
    /// Exact memberwise comparison.
    [[nodiscard]] friend constexpr bool operator==(const CameraFramingRectangle&,
                                                   const CameraFramingRectangle&) = default;
};

/// Keep the nominal orientation while fitting the frame's resolved target spheres.
struct CameraFramingParameters final
{
    /// Whether to solve composition from CameraFrameInput::FramingTargets.
    bool IsEnabled = false;
    /// Normalized image coordinate for the weighted mean of the target centers. Strictly inside SafeRectangle. Targets
    /// with a priority above zero may move the view off this point to stay inside the rectangle.
    foundation::math::Vector2 Composition{0.5F, 0.5F};
    /// Ordered rectangle with edges in [0, 1].
    CameraFramingRectangle SafeRectangle{};
    /// Maximum retreat along the nominal camera's backward axis, in world units. Used before the lens widens.
    foundation::float32 MaximumDolly = 0;
    /// Maximum vertical radians for perspective or vertical world span for orthographic. Zero locks the lens.
    foundation::float32 MaximumVerticalExtent = 0;
    /// Exact memberwise comparison.
    [[nodiscard]] friend constexpr bool operator==(const CameraFramingParameters&,
                                                   const CameraFramingParameters&) = default;
};

/// One game-resolved framing sphere from the same presentation extraction as the followed target.
struct CameraFramingTarget final
{
    /// Center in world units.
    foundation::math::Vector3d CenterWorld{};
    /// Finite nonnegative radius in world units. Zero identifies a point target.
    foundation::float32 Radius = 0;
    /// Importance; higher values win. When the whole group cannot fit, the view gives up lower priorities first and
    /// keeps the highest one inside the safe rectangle whenever its targets fit within the dolly and lens limits.
    /// Zero, the default, asks only for the composition point: the view never leaves that point to keep a zero.
    /// A change takes effect at once, so change the priority of a visible target at a cut or at weight zero.
    foundation::uint32 Priority = 0;
    /// Activation in [0, 1], eased by the game on its presentation clock. Zero equals leaving the target out. Values
    /// between move and resize the framed sphere from the highest-priority target's to this one, and relax how firmly
    /// the priority holds it. Equal priorities rank by submission order.
    /// @note Ease a target from zero after adding it and to zero before removing it. The framed view then changes
    /// without a jump. The camera keeps no framing history of its own. At least one weight must be positive.
    foundation::float32 Weight = 1;
    /// Exact memberwise comparison.
    [[nodiscard]] friend constexpr bool operator==(const CameraFramingTarget&, const CameraFramingTarget&) = default;
};

/// Result of projecting the input group from the accepted stable camera.
enum class CameraFramingStatus : foundation::uint8
{
    /// Framing was disabled.
    Disabled,
    /// Every conservative projected bound is inside the safe rectangle and clipping planes.
    Fits,
    /// An authored limit, clipping plane or collision correction prevented the desired fit.
    FramingLimited,
};

/// What kept a FramingLimited view from fitting, so a caller can name the value to change.
enum class CameraFramingLimit : foundation::uint8
{
    /// Framing was disabled or the view fits.
    None,
    /// The authored maximum dolly and lens limit together leave no fitting view.
    AuthoredLimits,
    /// The finite far plane ended the retreat before the authored maximum dolly.
    FarPlane,
    /// The composed view fitted, and the collision correction moved the eye away from it.
    Collision,
};

/// Image-space evidence measured after base collision and before presentation effects. Targets with a partial weight
/// are measured at the sphere the fit used, between the highest-priority target and their own.
struct CameraFramingTrace final
{
    /// Whether the accepted stable view fits the target group.
    CameraFramingStatus Status = CameraFramingStatus::Disabled;
    /// Cause of FramingLimited; None for every other status.
    CameraFramingLimit Limit = CameraFramingLimit::None;
    /// The authored safe rectangle used to evaluate the accepted view.
    CameraFramingRectangle SafeRectangle{};
    /// Whether bounds and residual could be projected (all target bounds are in front of the eye).
    bool HasProjection = false;
    /// Conservative projected target bounds in normalized framebuffer coordinates; may extend outside [0, 1].
    CameraFramingRectangle ProjectedBounds{};
    /// Projected weighted group center minus the authored composition point, in normalized framebuffer coordinates.
    foundation::math::Vector2 CompositionResidual{};
    /// Number of leading TargetBounds entries that are valid: the submitted count, or zero without a projection.
    foundation::usize TargetCount = 0;
    /// Conservative projected bounds of each target, in submission order. Their union is ProjectedBounds.
    foundation::StaticArray<CameraFramingRectangle, MAX_CAMERA_FRAMING_TARGETS> TargetBounds{};
    /// Whether the TargetBounds entry of each target holds its projection. Stays set for the targets in front of the
    /// eye when another one is not and HasProjection is therefore false.
    foundation::StaticArray<bool, MAX_CAMERA_FRAMING_TARGETS> HasTargetBounds{};
    /// Whether a target is outside the safe rectangle or the clipping planes, or has no projection.
    bool HasLostPriority = false;
    /// Highest priority with such a target; meaningful only when HasLostPriority. Every higher priority is framed.
    /// Targets of weight zero are never lost.
    foundation::uint32 LostPriority = 0;
};

/// Number of simultaneously stored camera-only impulses per director.
inline constexpr foundation::usize MAX_CAMERA_IMPULSES = 16;

/// Per-component multipliers in [0, 1]; zero suppresses the component.
struct CameraComfortSettings final
{
    /// Camera-local translation multiplier.
    foundation::float32 Translation = 1;
    /// Pitch and yaw multiplier.
    foundation::float32 AimRotation = 1;
    /// Roll multiplier.
    foundation::float32 Roll = 1;
};

/// An impulse sampled by absolute age on the accepted presentation clock.
struct CameraImpulse final
{
    /// Nonzero sequence in the game's presentation outbox, increasing within each director world revision.
    foundation::uint64 EventId = 0;
    /// World revision of the successful simulation tick that emitted this impulse.
    foundation::uint64 WorldRevision = 0;
    /// Cosmetic-only random seed.
    foundation::uint64 Seed = 0;
    /// Finite positive lifetime in presentation seconds.
    foundation::float32 DurationSeconds = 0;
    /// Signed peak translation in camera-local world units.
    foundation::math::Vector3 TranslationLocal{};
    /// Signed peak angular components in camera-local radians (X pitch, Y yaw, Z roll).
    foundation::math::Vector3 RotationLocal{};
};

/// Field group that prevented a transactional live definition edit.
enum class CameraEditField : foundation::uint8
{
    /// The edit was accepted.
    None,
    /// No base rig exists.
    BaseRig,
    /// A newer revision of the existing recipe is required.
    RecipeOrRevision,
    /// A lens field is invalid or changes projection or clipping planes.
    Lens,
    /// Composition, safe rectangle or limits are invalid for the proposed lens.
    Framing,
    /// A pose, placement, damping or collision value is invalid.
    Definition,
};
} // namespace ludus::gameplay::camera
