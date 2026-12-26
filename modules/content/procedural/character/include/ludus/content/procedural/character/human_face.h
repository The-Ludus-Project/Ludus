#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/foundation/math/vector.hpp>

#include <ludus/content/content.h>
#include <ludus/content/procedural/character/human_body.h>
#include <ludus/content/procedural/character/human_family.h>
#include <ludus/content/procedural/core/generation_executor.h>

namespace ludus::content::procedural
{
/// Input budget for one UTF-8 face manifest (`face.json`).
inline constexpr usize MAX_HUMAN_FACE_BYTES = usize{16} * 1024;
/// Input budget for the face target displacements (`face-targets.json`).
inline constexpr usize MAX_HUMAN_FACE_TARGETS_BYTES = usize{64} * 1024;
/// Input budget for one face recipe naming identity control values.
inline constexpr usize MAX_HUMAN_FACE_RECIPE_BYTES = usize{4} * 1024;
/// Input budget for one transient pose naming expression weights.
inline constexpr usize MAX_HUMAN_FACE_POSE_BYTES = usize{4} * 1024;
/// Most persistent identity controls in one face manifest.
inline constexpr usize MAX_HUMAN_FACE_CONTROLS = 16;
/// Most transient expressions in one face manifest.
inline constexpr usize MAX_HUMAN_FACE_EXPRESSIONS = 8;
/// Most targets, identity and expression together, in one face manifest.
inline constexpr usize MAX_HUMAN_FACE_TARGETS = 32;
/// Most correctives in one face manifest.
inline constexpr usize MAX_HUMAN_FACE_CORRECTIVES = 32;
/// Most declared pose tests in one face manifest.
inline constexpr usize MAX_HUMAN_FACE_POSE_TESTS = 8;
/// Most surface vertices whose centroid anchors one feature.
inline constexpr usize MAX_HUMAN_FACE_ATTACHMENT_VERTICES = 4;
/// Number of named face features; see HumanFaceFeature.
inline constexpr usize HUMAN_FACE_FEATURE_COUNT = 16;
/// Number of fixed comparison cameras; see HumanFaceCamera.
inline constexpr usize HUMAN_FACE_CAMERA_COUNT = 3;

/// @brief Named face features in `face.json` and HumanFace::Features order. Left and right are the person's.
enum class HumanFaceFeature : uint8
{
    /// Centre of the left eyeball.
    LeftGlobe,
    /// Centre of the right eyeball.
    RightGlobe,
    /// Inner corner of the left eye, on the globe.
    LeftInnerCanthus,
    /// Outer corner of the left eye, on the globe.
    LeftOuterCanthus,
    /// Inner corner of the right eye, on the globe.
    RightInnerCanthus,
    /// Outer corner of the right eye, on the globe.
    RightOuterCanthus,
    /// Midpoint of the left upper eyelid margin.
    LeftUpperLid,
    /// Midpoint of the left lower eyelid margin.
    LeftLowerLid,
    /// Midpoint of the right upper eyelid margin.
    RightUpperLid,
    /// Midpoint of the right lower eyelid margin.
    RightLowerLid,
    /// Midline point of the upper lip margin.
    UpperLip,
    /// Midline point of the lower lip margin.
    LowerLip,
    /// Left mouth corner.
    LeftMouthCorner,
    /// Right mouth corner.
    RightMouthCorner,
    /// Dental anchor of the upper teeth, fixed to the skull.
    UpperTeeth,
    /// Dental anchor of the lower teeth, carried by the jaw.
    LowerTeeth,
};

/// @brief Fixed orthographic comparison cameras, each turned about +Y towards the person's left side.
enum class HumanFaceCamera : uint8
{
    /// Looking at the face along -Z; image right is the person's left (+X).
    Front,
    /// Turned 45 degrees towards the person's left.
    ThreeQuarter,
    /// Looking at the person's left side along -X; image right is the back of the head (-Z).
    Profile,
};

/// @brief The document a face cook or pose failure refers to.
enum class HumanFaceDocument : uint8
{
    /// No document: the failure is not tied to one input, or the call succeeded.
    None,
    /// The family manifest or its neutral mesh, validated as in TryCookHumanFamily.
    Family,
    /// The face manifest.
    Face,
    /// The face target displacement document.
    Targets,
    /// The recipe naming identity control values.
    Recipe,
    /// The transient pose naming expression weights.
    Pose,
    /// Optional body documents. See HumanFaceReport::Body for the specific input.
    Body,
};

/// @brief Why a face cook or transient pose rejected its inputs.
enum class HumanFaceIssue : uint8
{
    /// Accepted, or the failure is an executor or allocation failure.
    None,
    /// The document is malformed, exceeds a schema limit or names an unknown ID.
    InvalidDocument,
    /// The face or targets were authored for another family revision, topology or target file.
    StaleTargets,
    /// The recipe names a control the face does not declare. FirstControl holds it when it is a valid ID.
    UnknownControl,
    /// An identity control lies outside its declared range. RepairValue clamps it into the range.
    ControlOutOfRange,
    /// The recipe names an expression; expressions are transient and never part of the saved identity.
    ExpressionInRecipe,
    /// The pose names an expression the face does not declare. FirstControl holds it when it is a valid ID.
    UnknownExpression,
    /// The pose names an identity control; a pose cannot change the saved identity.
    ControlInPose,
    /// An expression weight lies outside its declared range. RepairValue clamps it into the range.
    ExpressionOutOfRange,
    /// A triangle's normal turned further from its neutral normal than the declared alignment allows.
    InvertedTriangle,
    /// A triangle's area fell below the declared minimum ratio of its neutral area.
    CollapsedTriangle,
    /// A triangle's area grew above the declared maximum ratio of its neutral area.
    StretchedTriangle,
    /// An edge touching the neck transition band changed length by more than the declared fraction.
    StretchedTransition,
    /// An upper eyelid margin fell below its lower margin by more than the lid contact tolerance.
    CrossedEyelid,
    /// The lids of an eye are closed where they must be open, or open where they must be closed.
    UnexpectedLidState,
    /// An eyelid margin entered its globe: clearance below the declared minimum.
    GlobePenetration,
    /// An eyelid margin left its globe: clearance above the declared maximum.
    DetachedEyelid,
    /// The lower lip rose above the upper lip by more than the lip contact tolerance.
    CrossedLips,
    /// The lips are open where they must be sealed, or sealed where they must be open.
    UnexpectedLipState,
    /// A dental anchor came closer than the declared clearance behind its lip, or passed through it.
    TeethThroughLips,
    /// A feature moved away from the centroid of its attachment vertices by more than the declared distance.
    MisplacedAnchor,
    /// Two triangles that do not touch in the neutral mesh intersect.
    SelfIntersection,
    /// The inputs do not reproduce the identity the pose was applied to.
    IdentityMismatch,
    /// Body validation failed. See HumanFaceReport::Body for the cause and repair.
    RejectedBody,
    /// The face region must extend above the neck in both neutral and shaped geometry.
    InvalidHeadHeight,
};

/// @brief Explains a rejected face cook or pose and, where one exists, the edit that repairs it.
///
/// Geometric issues name up to two controls or expressions whose displacements contribute most to the failing
/// element, strongest first. A cook repairs an identity control and a transient pose repairs an expression: the
/// weaker named one that may change, moved toward zero with everything else fixed until every check passes. Fields an
/// issue does not use stay at their defaults.
struct HumanFaceReport final
{
    /// Body diagnosis when Issue is RejectedBody.
    HumanBodyReport Body;
    /// What failed.
    HumanFaceIssue Issue = HumanFaceIssue::None;
    /// The input the failure was found in.
    HumanFaceDocument Document = HumanFaceDocument::None;
    /// The first control or expression involved, if any.
    ResourceId FirstControl;
    /// The second control or expression involved in a geometric failure, if any.
    ResourceId SecondControl;
    /// The feature involved in a feature check, if any.
    ResourceId Feature;
    /// The declared pose test whose evaluation failed; empty for the neutral expression or a transient pose.
    ResourceId PoseTest;
    /// The control or expression whose value RepairValue replaces; empty when HasRepair is false.
    ResourceId RepairControl;
    /// Whether RepairControl and RepairValue describe a repair that passes the checks.
    bool HasRepair = false;
    /// The repaired value of RepairControl.
    foundation::float64 RepairValue = 0;
    /// The rejected value: a control or expression value, a gap or clearance in metres, or a measured ratio.
    foundation::float64 Value = 0;
    /// The declared limit Value broke, in the same unit.
    foundation::float64 Limit = 0;
    /// Lower end of the declared range for ControlOutOfRange and ExpressionOutOfRange.
    foundation::float64 SupportedMinimum = 0;
    /// Upper end of the declared range for ControlOutOfRange and ExpressionOutOfRange.
    foundation::float64 SupportedMaximum = 0;
    /// The failing triangle, edge vertex or feature (HumanFaceFeature order).
    uint32 Element = 0;
    /// The second triangle, edge vertex or feature of the failure.
    uint32 OtherElement = 0;
};

/// The extent of the head silhouette seen by one fixed camera, in metres.
struct HumanFaceView final
{
    /// Extent of the projected head along the camera's image right.
    foundation::float64 Width = 0;
    /// Extent of the projected head along +Y.
    foundation::float64 Height = 0;
};

/// Face measurements in family-space metres, reconstructed from the shaped features and surface.
struct HumanFaceMeasurements final
{
    /// Distance between the globe centres.
    foundation::float64 EyeSeparation = 0;
    /// Left globe radius: mean distance from its centre to the two left canthi.
    foundation::float64 LeftGlobeRadius = 0;
    /// Right globe radius: mean distance from its centre to the two right canthi.
    foundation::float64 RightGlobeRadius = 0;
    /// Left upper lid height above the left lower lid; negative when crossed.
    foundation::float64 LeftLidGap = 0;
    /// Right upper lid height above the right lower lid; negative when crossed.
    foundation::float64 RightLidGap = 0;
    /// Upper lip height above the lower lip; negative when crossed.
    foundation::float64 LipGap = 0;
    /// Distance between the mouth corners.
    foundation::float64 MouthWidth = 0;
    /// Depth of the nose-tip vertex in front of the mean globe centre depth.
    foundation::float64 NoseProjection = 0;
    /// Distance between the left and right jaw vertices.
    foundation::float64 JawWidth = 0;
    /// Head silhouette extents per HumanFaceCamera.
    foundation::StaticArray<HumanFaceView, HUMAN_FACE_CAMERA_COUNT> Views{};
};

/// Worst triangle, transition, eye, mouth and anchor results, compared with the face's declared tolerances.
struct HumanFaceQuality final
{
    /// Smallest triangle area divided by its neutral area.
    foundation::float64 MinimumAreaRatio = 1;
    /// Largest triangle area divided by its neutral area.
    foundation::float64 MaximumAreaRatio = 1;
    /// Smallest cosine between a shaped triangle normal and its neutral normal.
    foundation::float64 MinimumNormalAlignment = 1;
    /// Largest fractional length change of an edge touching the neck transition band.
    foundation::float64 MaximumTransitionStretch = 0;
    /// Largest displacement of a neck seam vertex; face shapes never move the seam, so this is zero.
    foundation::float64 MaximumSeamDisplacement = 0;
    /// Smallest eyelid clearance: lid distance from its globe centre minus the globe radius.
    foundation::float64 MinimumLidClearance = 0;
    /// Largest eyelid clearance.
    foundation::float64 MaximumLidClearance = 0;
    /// Smallest depth of a lip in front of its dental anchor.
    foundation::float64 MinimumTeethClearance = 0;
    /// Largest feature displacement relative to the centroid of its attachment vertices.
    foundation::float64 MaximumAnchorDrift = 0;
    /// Triangle pairs that intersect in the shaped mesh but not in the neutral mesh.
    uint32 NewIntersections = 0;
};

/// The checked result of one declared pose test.
struct HumanFacePoseResult final
{
    /// The pose test ID from `poseTestOrder`.
    ResourceId PoseTest;
    /// Measurements of the identity in the test pose.
    HumanFaceMeasurements Measurements;
    /// Checks of the identity in the test pose.
    HumanFaceQuality Quality;
};

/// @brief Borrowed inputs of one face cook. Every view must stay alive and unchanged during the call.
struct HumanFaceInputs final
{
    /// Family manifest (`family.json`), at most MAX_HUMAN_MANIFEST_BYTES.
    foundation::BorrowedView<const uint8> Family;
    /// Neutral mesh (`mesh.json`), at most MAX_HUMAN_MESH_BYTES.
    foundation::BorrowedView<const uint8> Mesh;
    /// Face manifest (`face.json`), at most MAX_HUMAN_FACE_BYTES.
    foundation::BorrowedView<const uint8> Face;
    /// Face target displacements (`face-targets.json`), at most MAX_HUMAN_FACE_TARGETS_BYTES.
    foundation::BorrowedView<const uint8> Targets;
    /// Recipe with identity control values, at most MAX_HUMAN_FACE_RECIPE_BYTES.
    foundation::BorrowedView<const uint8> Recipe;
    /// Optional H1 manifest (MAX_HUMAN_BODY_BYTES). Supply all three body views or leave all empty for H2 alone.
    foundation::BorrowedView<const uint8> Body{nullptr, 0};
    /// H1 target displacements for the same family and mesh, up to MAX_HUMAN_TARGETS_BYTES.
    foundation::BorrowedView<const uint8> BodyTargets{nullptr, 0};
    /// H1 controls and measurement requests, up to MAX_HUMAN_RECIPE_BYTES.
    foundation::BorrowedView<const uint8> BodyRecipe{nullptr, 0};
};

/// The accepted, persistent facial identity: shaped at the neutral expression and checked in every pose test.
struct HumanFace final
{
    /// Accepted H1 surface before facial offsets, default-initialized for a face-only cook.
    HumanBody Body;
    /// Feature positions in HumanFaceFeature order at the neutral expression.
    foundation::StaticArray<foundation::math::Vector3d, HUMAN_FACE_FEATURE_COUNT> Features{};
    /// Measurements at the neutral expression.
    HumanFaceMeasurements Measurements;
    /// Checks at the neutral expression.
    HumanFaceQuality Quality;
    /// Resolved identity control values in `controlOrder`; entries past ControlCount are zero.
    foundation::StaticArray<foundation::float64, MAX_HUMAN_FACE_CONTROLS> Controls{};
    /// Number of identity controls the face declares.
    usize ControlCount = 0;
    /// Results of the declared pose tests in `poseTestOrder`.
    foundation::StaticArray<HumanFacePoseResult, MAX_HUMAN_FACE_POSE_TESTS> PoseTests{};
    /// Number of declared pose tests.
    usize PoseTestCount = 0;
    /// The family's triangle SHA-256: the face keeps the neutral vertex order and connectivity.
    GenerationDigest Topology;
    /// SHA-256 of the combined positions. Zero face controls preserve the body (or the family without H1).
    GenerationDigest Positions;
    /// Output digest of the identity stage. Expression edits never change it.
    GenerationDigest Identity;
    /// Output digest of the pose test stage.
    GenerationDigest Poses;
    /// Output digest of the definition stage binding the identity to the family material.
    GenerationDigest Definition;
};

/// A transient expression applied to an accepted identity. It is never published and never changes the identity.
struct HumanFacePose final
{
    /// Feature positions in HumanFaceFeature order.
    foundation::StaticArray<foundation::math::Vector3d, HUMAN_FACE_FEATURE_COUNT> Features{};
    /// Measurements in the pose.
    HumanFaceMeasurements Measurements;
    /// Checks in the pose.
    HumanFaceQuality Quality;
    /// Expression weights in `expressionOrder`; entries past ExpressionCount are zero.
    foundation::StaticArray<foundation::float64, MAX_HUMAN_FACE_EXPRESSIONS> Expressions{};
    /// Number of expressions the face declares.
    usize ExpressionCount = 0;
    /// HumanFace::Positions of the identity the pose was applied to.
    GenerationDigest IdentityPositions;
    /// SHA-256 of the posed positions. A pose with every weight zero reproduces IdentityPositions.
    GenerationDigest Positions;
};

/// @brief Project a family-space point with a fixed orthographic comparison camera.
/// @return Image right in X, +Y in Y and the depth towards the camera in Z, all in metres.
[[nodiscard]] foundation::math::Vector3d ProjectHumanFacePoint(foundation::math::Vector3d point,
                                                               HumanFaceCamera camera) noexcept;

/// @brief Validate a version-one face, resolve a recipe and publish the facial identity through the coordinator.
///
/// The cook validates the family as TryCookHumanFamily does, then the face manifest and targets against the family
/// revision, topology and target bytes. With a body recipe the same candidate first builds the H1 surface and
/// definition. Both face stages use that surface as their reference. The neck-to-crown height ratio scales
/// facial offsets and feature distances from their attachments. The identity stage applies the identity targets and
/// correctives with every expression at zero, reconstructs the features and checks them at the neutral expression: lids
/// open, lips sealed. The pose test stage applies each declared test pose to that identity and checks it against the
/// declared lid and lip states. The definition stage binds the identity to the family material. Expression shapes are
/// not inputs of the identity stage, so an expression edit reuses the cached identity. Use a dedicated, single-owner
/// coordinator. On Success, outFace holds the accepted identity and outReport is reset. On any failure the accepted
/// generation and outFace are unchanged, and outReport explains a domain failure and, where one exists, an identity
/// repair. The trace may record a failed request. See the H2 facial identity section of
/// docs/architecture/human-character-generation.md.
/// @return Success; InvalidInput or ConstraintFailed with outReport set; CapacityExceeded for an oversized input;
///         OutOfMemory; or an executor failure.
[[nodiscard]] GenerationStatus TryCookHumanFace(const HumanFaceInputs& inputs,
                                                GenerationCoordinator& inoutCoordinator,
                                                GenerationTrace& inoutTrace,
                                                HumanFace& outFace,
                                                HumanFaceReport& outReport) noexcept;

/// @brief Apply a transient expression pose to an accepted identity without publishing anything.
///
/// The inputs must reproduce identity: the call re-evaluates the recipe and compares its positions with
/// identity.Positions. The pose then adds the expression targets and correctives, measures the result and checks
/// crossing, clearance, anchor, triangle, transition and intersection limits; it declares no expected lid or lip
/// state. A pose of all zero weights reproduces the identity exactly. No coordinator is involved, so the saved
/// identity and every accepted generation stay unchanged. On Success, outPose holds the pose and outReport is reset;
/// on failure outPose is unchanged and outReport names the failure and, where one exists, an expression repair.
/// @param inputs The inputs that produced identity; every view must stay alive and unchanged during the call.
/// @param pose `{"schema": 1, "expressions": {...}}`, at most MAX_HUMAN_FACE_POSE_BYTES.
/// @param identity The accepted face from TryCookHumanFace.
/// @param outPose Receives the posed face on Success.
/// @param outReport Receives the failure explanation.
/// @return Success; InvalidInput or ConstraintFailed with outReport set; CapacityExceeded for an oversized input; or
///         OutOfMemory.
[[nodiscard]] GenerationStatus TryPoseHumanFace(const HumanFaceInputs& inputs,
                                                foundation::BorrowedView<const uint8> pose,
                                                const HumanFace& identity,
                                                HumanFacePose& outPose,
                                                HumanFaceReport& outReport) noexcept;
} // namespace ludus::content::procedural
