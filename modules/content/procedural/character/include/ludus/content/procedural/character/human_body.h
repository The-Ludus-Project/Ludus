#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/content/content.h>
#include <ludus/content/procedural/character/human_family.h>
#include <ludus/content/procedural/core/generation_executor.h>

namespace ludus::content::procedural
{
/// Input budget for one UTF-8 body shape manifest (`body.json`).
inline constexpr usize MAX_HUMAN_BODY_BYTES = usize{16} * 1024;
/// Input budget for the shape target displacements (`targets.json`).
inline constexpr usize MAX_HUMAN_TARGETS_BYTES = usize{256} * 1024;
/// Input budget for one body recipe.
inline constexpr usize MAX_HUMAN_RECIPE_BYTES = usize{4} * 1024;
/// Most shape controls in one body manifest.
inline constexpr usize MAX_HUMAN_CONTROLS = 16;
/// Most primary targets in one body manifest.
inline constexpr usize MAX_HUMAN_SHAPE_TARGETS = 32;
/// Most correctives in one body manifest.
inline constexpr usize MAX_HUMAN_CORRECTIVES = 32;
/// Most knots in one target's piecewise-linear response curve.
inline constexpr usize MAX_HUMAN_RESPONSE_KNOTS = 8;
/// Most combination rules in one body manifest.
inline constexpr usize MAX_HUMAN_EXCLUSIONS = 16;

/// @brief The document a body cook failure refers to.
enum class HumanBodyDocument : uint8
{
    /// No document: the failure is not tied to one input, or the cook succeeded.
    None,
    /// The family manifest or its neutral mesh, validated as in TryCookHumanFamily.
    Family,
    /// The body shape manifest.
    Body,
    /// The target displacement document.
    Targets,
    /// The recipe naming control values and measurement requests.
    Recipe,
};

/// @brief Why a body cook rejected its inputs.
enum class HumanBodyIssue : uint8
{
    /// Accepted, or the failure is an executor or allocation failure.
    None,
    /// The document is malformed, exceeds a schema limit or names an unknown ID.
    InvalidDocument,
    /// The body or targets were authored for another family revision, topology or target file.
    StaleTargets,
    /// The recipe names a control the body does not declare. FirstControl holds it when it is a valid ID.
    UnknownControl,
    /// A control value lies outside its declared range. RepairValue clamps it into the range.
    ControlOutOfRange,
    /// The recipe requests a measurement that has no calibrated control. Measurement holds it when it is a valid ID.
    UnknownMeasurement,
    /// The recipe sets FirstControl explicitly and also requests Measurement, which the body calibrates by it.
    DuplicateRequest,
    /// Measurement cannot reach Value with the other controls fixed. RepairValue reaches the nearest supported bound.
    UnreachableMeasurement,
    /// FirstControl and SecondControl are individually legal but break a combination rule; Value is their sum and
    /// Limit the rule's maximum. RepairValue is the largest compatible value of RepairControl.
    IncompatibleControls,
    /// A triangle's area fell below the declared minimum ratio of its neutral area.
    CollapsedTriangle,
    /// A triangle's area grew above the declared maximum ratio of its neutral area.
    StretchedTriangle,
    /// A triangle's normal turned further from its neutral normal than the declared alignment allows.
    InvertedTriangle,
    /// A neck seam edge changed length by more than the declared fraction.
    StretchedSeam,
    /// A joint guide moved away from its surface anchor by more than the declared distance.
    DetachedGuide,
    /// A joint guide came closer to its parent than the declared minimum bone length.
    ShortBone,
    /// Two triangles that do not touch in the neutral mesh intersect.
    SelfIntersection,
    /// The achieved measurement differs from the request by more than the declared tolerance.
    MeasurementMismatch,
};

/// @brief Explains a rejected body cook and, where one exists, the edit that repairs it.
///
/// Geometric issues name up to two controls whose displacements contribute most to the failing element, strongest
/// first. Their repair is the largest value of RepairControl, moved toward zero with every other control fixed, that
/// passes every check. Fields an issue does not use stay at their defaults.
struct HumanBodyReport final
{
    /// What failed.
    HumanBodyIssue Issue = HumanBodyIssue::None;
    /// The input the failure was found in.
    HumanBodyDocument Document = HumanBodyDocument::None;
    /// The first control involved, if any.
    ResourceId FirstControl;
    /// The second control involved in a combination or geometric failure, if any.
    ResourceId SecondControl;
    /// The measurement involved, if any.
    ResourceId Measurement;
    /// The control whose value RepairValue replaces; empty when HasRepair is false.
    ResourceId RepairControl;
    /// Whether RepairControl and RepairValue describe a repair that passes the checks.
    bool HasRepair = false;
    /// The repaired value of RepairControl.
    foundation::float64 RepairValue = 0;
    /// The rejected value: a control value, requested or achieved measurement in metres, or a measured ratio.
    foundation::float64 Value = 0;
    /// The declared limit Value broke, in the same unit.
    foundation::float64 Limit = 0;
    /// Lower end of the supported interval for UnreachableMeasurement and ControlOutOfRange.
    foundation::float64 SupportedMinimum = 0;
    /// Upper end of the supported interval for UnreachableMeasurement and ControlOutOfRange.
    foundation::float64 SupportedMaximum = 0;
    /// The failing triangle, seam vertex or guide index in family order.
    uint32 Element = 0;
    /// The second triangle of a SelfIntersection.
    uint32 OtherElement = 0;
};

/// Independent body measurements in family-space metres on the shaped A-pose mesh.
struct HumanBodyMeasurements final
{
    /// Crown height above the sole landmark.
    foundation::float64 Stature = 0;
    /// Distance between the shoulder landmarks.
    foundation::float64 ShoulderBreadth = 0;
    /// Distance between the eye guides.
    foundation::float64 EyeSeparation = 0;
    /// Left shoulder, elbow and wrist guide chain length.
    foundation::float64 LeftArmLength = 0;
    /// Right shoulder, elbow and wrist guide chain length.
    foundation::float64 RightArmLength = 0;
    /// Left hip, knee and ankle guide chain length.
    foundation::float64 LeftLegLength = 0;
    /// Right hip, knee and ankle guide chain length.
    foundation::float64 RightLegLength = 0;
    /// Perimeter of the declared chest edge loop.
    foundation::float64 ChestGirth = 0;
    /// Perimeter of the declared waist edge loop.
    foundation::float64 WaistGirth = 0;
    /// Perimeter of the declared hip edge loop.
    foundation::float64 HipGirth = 0;
    /// Front silhouette width: extent of the orthographic projection along X.
    foundation::float64 SilhouetteWidth = 0;
    /// Side silhouette depth: extent along Z.
    foundation::float64 SilhouetteDepth = 0;
    /// Silhouette height: extent along Y.
    foundation::float64 SilhouetteHeight = 0;
};

/// Worst triangle, seam and guide results of a shaped body, compared with the body's declared tolerances.
struct HumanBodyQuality final
{
    /// Smallest triangle area divided by its neutral area.
    foundation::float64 MinimumAreaRatio = 1;
    /// Largest triangle area divided by its neutral area.
    foundation::float64 MaximumAreaRatio = 1;
    /// Smallest cosine between a shaped triangle normal and its neutral normal.
    foundation::float64 MinimumNormalAlignment = 1;
    /// Largest fractional change in a neck seam edge length.
    foundation::float64 MaximumSeamStretch = 0;
    /// Largest guide displacement relative to its three nearest neutral vertices, in metres.
    foundation::float64 MaximumGuideDrift = 0;
    /// Shortest parent-to-child guide distance, in metres.
    foundation::float64 MinimumBoneLength = 0;
    /// Triangle pairs that intersect in the shaped mesh but not in the neutral mesh.
    uint32 NewIntersections = 0;
};

/// @brief Borrowed inputs of one body cook. Every view must stay alive and unchanged during the call.
struct HumanBodyInputs final
{
    /// Family manifest (`family.json`), at most MAX_HUMAN_MANIFEST_BYTES.
    foundation::BorrowedView<const uint8> Family;
    /// Neutral mesh (`mesh.json`), at most MAX_HUMAN_MESH_BYTES.
    foundation::BorrowedView<const uint8> Mesh;
    /// Body shape manifest (`body.json`), at most MAX_HUMAN_BODY_BYTES.
    foundation::BorrowedView<const uint8> Body;
    /// Target displacements (`targets.json`), at most MAX_HUMAN_TARGETS_BYTES.
    foundation::BorrowedView<const uint8> Targets;
    /// Recipe with explicit control values and measurement requests, at most MAX_HUMAN_RECIPE_BYTES.
    foundation::BorrowedView<const uint8> Recipe;
};

/// The accepted result of a body cook.
struct HumanBody final
{
    /// The six evaluated landmarks and their H0 measurements on the shaped surface.
    HumanInspection Landmarks;
    /// Measurements of the shaped surface and guides.
    HumanBodyMeasurements Measurements;
    /// Triangle, seam and guide checks of the shaped surface.
    HumanBodyQuality Quality;
    /// Resolved control values in the body's control order; entries past ControlCount are zero.
    foundation::StaticArray<foundation::float64, MAX_HUMAN_CONTROLS> Controls{};
    /// Number of controls the body declares.
    usize ControlCount = 0;
    /// The family's triangle SHA-256: the shaped mesh keeps the neutral vertex order and connectivity.
    GenerationDigest Topology;
    /// SHA-256 of the shaped positions encoded like the family's positionsSha256. All-zero controls reproduce it.
    GenerationDigest Positions;
    /// Output digest of the shaped surface stage.
    GenerationDigest Surface;
    /// Output digest of the definition stage binding the surface to the family material.
    GenerationDigest Definition;
};

/// @brief Validate a version-one body, resolve a recipe and publish the shaped person through the coordinator.
///
/// The cook validates the family as TryCookHumanFamily does, then the body manifest and targets against the family
/// revision, topology and target bytes. It applies explicit controls, resolves each measurement request through the
/// body's calibrated control with the others fixed, and checks ranges and combination rules before evaluating.
/// The surface stage evaluates every target and corrective in declared order, measures the result and checks
/// triangles, the neck seam, guides and new self-intersections against the declared tolerances. The definition stage
/// binds the surface to the family material, so a material-only edit reuses the cached surface.
/// Use a dedicated, single-owner coordinator. On Success, outBody holds the accepted person and outReport is reset.
/// On any failure the accepted generation and outBody are unchanged, and outReport explains a domain failure and,
/// where one exists, its repair. The trace may record a failed request.
/// See the H1 body shape section of docs/architecture/human-character-generation.md.
/// @return Success; InvalidInput or ConstraintFailed with outReport set; CapacityExceeded for an oversized input;
///         OutOfMemory; or an executor failure.
[[nodiscard]] GenerationStatus TryCookHumanBody(const HumanBodyInputs& inputs,
                                                GenerationCoordinator& inoutCoordinator,
                                                GenerationTrace& inoutTrace,
                                                HumanBody& outBody,
                                                HumanBodyReport& outReport) noexcept;
} // namespace ludus::content::procedural
