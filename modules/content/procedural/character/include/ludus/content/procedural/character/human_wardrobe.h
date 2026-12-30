#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <ludus/animation/pose.hpp>
#include <ludus/content/procedural/character/human_rig.h>
#include <ludus/content/procedural/spatial/wardrobe_assembly.h>

namespace ludus::content::procedural
{
/// Largest number of sampled poses per offline fit.
inline constexpr usize MAX_HUMAN_FIT_POSES = 32;
/// Largest number of separately bound panels per garment.
inline constexpr usize MAX_HUMAN_PANELS = 16;
/// A size fits through the inclusive shoulder breadth limit. IDs survive catalog sorting.
struct HumanGarmentSize final
{
    /// Nonzero within the part.
    uint32 SizeId = 0;
    /// Largest supported shoulder breadth in metres.
    foundation::float64 MaximumBreadth = 0;
    /// Outward offset along the shaped body normal in metres.
    foundation::float64 Ease = 0;
};

/// A shell panel follows full-level triangles. Panels sharing an anchor meet at a seam.
struct HumanGarmentPanel final
{
    /// Canonical triangle indices in draw order, unique across the part.
    foundation::Array<uint32> Faces;
    /// Additional fitted offset in family space, in metres.
    foundation::math::Vector3d Offset;
};

/// Sizing and coverage for a P3 garment, bound to the full H5 palette.
struct HumanGarment final
{
    /// Stable wardrobe part ID.
    uint32 PartId = 0;
    /// Positive inside-to-outside order. Two selected parts cannot occupy one layer.
    uint32 Layer = 0;
    /// At most MAX_WARDROBE_REPAIR_OPTIONS entries.
    foundation::Array<HumanGarmentSize> Sizes;
    /// Nonempty panels. The covered body faces are hidden after qualification.
    foundation::Array<HumanGarmentPanel> Panels;
};

/// One authored library for a rig revision. All distances are metres.
struct HumanWardrobeLibrary final
{
    /// Nonzero revision of the garment definitions and tolerances.
    uint64 Revision = 0;
    /// Required rig name.
    ResourceId Rig;
    /// Required rig revision.
    uint64 RigRevision = 0;
    /// Canonical family triangle digest on which the panels were authored.
    GenerationDigest Topology;
    /// Shared outfit, socket, part and material definitions. Use TryGetHumanSocketFrame for socket placement.
    WardrobeCatalog Catalog;
    /// One pattern per garment part. The accessory has no pattern.
    foundation::Array<HumanGarment> Garments;
    /// The single rigid accessory slot required in every outfit.
    uint32 AccessorySlot = 0;
    /// Required H5 socket name for this slot, in addition to the P3 socket ID.
    ResourceId AccessorySocket;
    /// Minimum sampled gap to the body and between layers, strictly positive.
    foundation::float64 MinimumGap = 0;
    /// Maximum separation between independently skinned seam vertices.
    foundation::float64 MaximumSeam = 0;
};

/// Persistent size choice for one slot.
struct HumanSizeLock final
{
    /// Selected garment slot.
    uint32 SlotId = 0;
    /// Explicit requested size. Omit the lock to choose the smallest fitting size.
    uint32 SizeId = 0;
};

/// Inputs borrowed for one fit. Pose order identifies the samples in the report.
struct HumanWardrobeRequest final
{
    /// P3 outfit identity.
    uint32 ChoiceId = 0;
    /// Optional material choices, by slot.
    foundation::BorrowedView<const WardrobeOverride> Dyes;
    /// Optional size choices, at most one per garment slot.
    foundation::BorrowedView<const HumanSizeLock> Locks;
    /// One or more evaluated poses from the accepted skeleton.
    foundation::BorrowedView<const animation::ComponentPose> Poses;
};

/// Geometry in family space. Each anchor provides its full-level skin influences and inverse bind palette.
struct HumanFittedGarment final
{
    /// Resolved slot and size, even for automatic choices.
    HumanSizeLock Selection;
    /// Rest positions, in metres.
    foundation::Array<foundation::math::Vector3> Positions;
    /// Full-level source vertex per rest position.
    foundation::Array<uint32> Anchors;
    /// Triangle list in panel order.
    foundation::Array<uint32> Indices;
};

/// Extremes across the garments of one supplied pose, in metres.
struct HumanFitSample final
{
    /// Smallest signed gap over vertices, edge midpoints and face centres.
    foundation::float64 BodyGap = 0;
    /// Largest sampled depth below the unmasked body, zero for an accepted fit.
    foundation::float64 Penetration = 0;
    /// Smallest outward gap at shared layer anchors, zero without overlap.
    foundation::float64 LayerGap = 0;
    /// Largest separation of two panel vertices bound to the same body vertex.
    foundation::float64 Seam = 0;
    /// Distance from the attached socket anchor to its skinned surface centroid.
    foundation::float64 Drift = 0;
    /// Accessory origin in component space after the socket and part offsets.
    foundation::math::Vector3 AccessoryPosition;
};

/// Single-owner accepted fit. Keep its geometry and key unchanged between calls.
struct HumanWardrobe final
{
    /// Shared stable part, mesh, material and socket IDs, serializable with TryWriteWardrobeBinary.
    ResolvedWardrobe Assembly;
    /// Rig, selected geometry, sizing, pattern, tolerance and pose identity, independent of dyes.
    GenerationDigest FitKey;
    /// Bound shells in layer order.
    foundation::Array<HumanFittedGarment> Garments;
    /// Full-level triangle IDs to hide, in ascending order.
    foundation::Array<uint32> HiddenFaces;
    /// Joint carrying the rigid part.
    uint32 AccessoryJoint = 0;
    /// Composed socket and part placement in joint space.
    SocketFrame AccessoryLocal;
    /// One record per supplied pose.
    foundation::Array<HumanFitSample> Samples;
};

/// Domain failure at the human fitting boundary.
enum class HumanFitIssue : uint8
{
    /// Success or allocation/executor failure.
    None,
    /// P3 rejected a selection. Inspect Assembly.
    Assembly,
    /// Rebind the library or pose to the indicated rig and topology.
    StaleRig,
    /// Repair the part, panel, layer, lock or socket metadata.
    InvalidPattern,
    /// Unlock the indicated slot or choose a supported size.
    IncompatibleSize,
    /// Increase ease or separate the layers.
    Clearance,
    /// Correct the offsets of adjoining panels.
    Seam,
    /// Rebind the accessory anchor to its carrying joint.
    Drift,
};

/// Details of a rejected fit or successful reuse.
struct HumanFitReport final
{
    /// Domain result.
    HumanFitIssue Issue = HumanFitIssue::None;
    /// P3 diagnostic, including material repairs.
    WardrobeDiagnostic Assembly;
    /// P3 cache telemetry.
    WardrobeCookStats Stages;
    /// True when the accepted fitted buffers survived a binding edit.
    bool HasReusedFit = false;
    /// Failing slot and requested size when applicable.
    HumanSizeLock Requested;
    /// Part name from the catalog.
    ResourceId Part;
    /// Compatible size IDs for the slot in increasing breadth order.
    foundation::Array<uint32> Alternatives;
    /// Index of the offending pose.
    usize Pose = 0;
    /// Measured breadth, gap, seam or drift in metres.
    foundation::float64 Value = 0;
    /// Corresponding limit in metres.
    foundation::float64 Limit = 0;
    /// Measurements up to the rejected check.
    HumanFitSample Sample;
};

/// Resolve a P3 socket ID on an accepted rig into its rest frame in family space.
/// Returns false for an unknown socket or invalid frame and leaves outFrame unchanged.
[[nodiscard]] bool TryGetHumanSocketFrame(const HumanRig& rig, uint32 socketId, SocketFrame& outFrame) noexcept;

/// Resolve and qualify a static outfit against the accepted H5 rig and every supplied pose.
/// Borrows inputs for the call. Success publishes the complete outfit. A matching fit key retains the
/// same buffers. Failure preserves inoutWardrobe and reports a repair in outReport. Cache entries may
/// survive a rejected fit. Returns InvalidInput for malformed data, ConstraintFailed for fit failures,
/// or the P3 executor or allocation status. The caller owns undo history and the accepted rig.
[[nodiscard]] GenerationStatus TryFitHumanWardrobe(const HumanRig& rig,
                                                   const HumanWardrobeLibrary& library,
                                                   const HumanWardrobeRequest& request,
                                                   GenerationCacheStore& inoutCache,
                                                   HumanWardrobe& inoutWardrobe,
                                                   HumanFitReport& outReport) noexcept;
} // namespace ludus::content::procedural
