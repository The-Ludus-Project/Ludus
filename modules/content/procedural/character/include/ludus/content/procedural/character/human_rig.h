#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <ludus/animation/skeleton.hpp>
#include <ludus/animation/skin_binding.hpp>
#include <ludus/animation/status.hpp>
#include <ludus/content/content.h>
#include <ludus/content/procedural/character/human_body.h>
#include <ludus/content/procedural/core/generation_executor.h>

namespace ludus::content::procedural
{
/// Input budget for one UTF-8 rig manifest (`rig.json`).
inline constexpr usize MAX_HUMAN_RIG_BYTES = usize{16} * 1024;
/// Input budget for the canonical influences and simplified levels (`rig-skin.json`).
inline constexpr usize MAX_HUMAN_SKIN_BYTES = usize{128} * 1024;
/// Most joints influencing one vertex.
inline constexpr usize MAX_HUMAN_INFLUENCES = 4;
/// Largest accepted difference between an authored influence sum and one.
inline constexpr foundation::float64 HUMAN_INFLUENCE_TOLERANCE = 1e-6;
/// Most mesh levels in one rig, including the canonical mesh.
inline constexpr usize MAX_HUMAN_LEVELS = 4;
/// Most sockets in one rig.
inline constexpr usize MAX_HUMAN_SOCKETS = 16;
/// Most surface vertices anchoring one socket.
inline constexpr usize MAX_HUMAN_SOCKET_VERTICES = 4;
/// Most regional weight corrections in one rig.
inline constexpr usize MAX_HUMAN_WEIGHT_CORRECTIONS = 16;
/// Most measured joint loops in one rig.
inline constexpr usize MAX_HUMAN_JOINT_LOOPS = 16;

/// @brief The document a rig cook failure refers to.
enum class HumanRigDocument : uint8
{
    /// No document: the failure is not tied to one input, or the cook succeeded.
    None,
    /// A body input; HumanRigReport::Body explains the failure.
    Body,
    /// The rig manifest.
    Rig,
    /// The canonical influences and simplified levels.
    Skin,
};

/// @brief Why a rig cook rejected its inputs. HumanRigReport::Subject names the joint, socket, correction or level.
enum class HumanRigIssue : uint8
{
    /// Accepted, or the failure is an executor or allocation failure.
    None,
    /// The document is malformed, exceeds a schema limit or names an unknown ID.
    InvalidDocument,
    /// The body cook rejected the shape; Body holds its report and repair.
    RejectedBody,
    /// The rig was authored for another family revision, topology or skin file.
    StaleRig,
    /// Subject repeats a persistent joint or socket ID, or its ID is zero. Element is the ID.
    InvalidPersistentId,
    /// The bone of joint Subject has no length, or its pole is parallel to the bone.
    DegenerateFrame,
    /// Animation rejected the adapted skeleton; Animation holds its status.
    InvalidSkeleton,
    /// Vertex Element has no influence, more than MAX_HUMAN_INFLUENCES, a repeated or unknown joint, or a weight
    /// outside (0, 1]. Value is the offending weight or count.
    InvalidInfluence,
    /// The influences of vertex Element sum to Value instead of one.
    UnnormalizedInfluence,
    /// Correction Subject moves weight from a joint that does not influence vertex Element, or exceeds the limit.
    InvalidCorrection,
    /// Triangle Element of level Subject collapsed or turned over on the shaped surface. Value is its normal
    /// alignment with the neutral triangle and Limit the smallest accepted one.
    CollapsedLevel,
    /// Vertex Element of level Subject moves by Value metres when skinned in the bind pose; Limit is the tolerance.
    BindMismatch,
    /// Animation rejected the skin binding of level Subject; Animation holds its status.
    InvalidBinding,
};

/// @brief Explains a rejected rig cook. Fields an issue does not use stay at their defaults.
struct HumanRigReport final
{
    /// What failed.
    HumanRigIssue Issue = HumanRigIssue::None;
    /// The input the failure was found in.
    HumanRigDocument Document = HumanRigDocument::None;
    /// The joint, socket, correction, loop or level involved, if any.
    ResourceId Subject;
    /// The vertex, triangle or persistent ID involved.
    uint64 Element = 0;
    /// The rejected value.
    foundation::float64 Value = 0;
    /// The declared limit Value broke, in the same unit.
    foundation::float64 Limit = 0;
    /// Animation's reason for InvalidSkeleton and InvalidBinding.
    animation::AnimationStatus Animation = animation::AnimationStatus::Success;
    /// The body cook's report for RejectedBody.
    HumanBodyReport Body;
};

/// @brief Declared limits of the rig and of motion on it. See the H5 section of the human character design.
struct HumanRigTolerances final
{
    /// Largest movement of a vertex skinned in its bind pose, in metres.
    foundation::float64 BindReconstruction = 0;
    /// Largest movement of a socket during an authored contact, in metres.
    foundation::float64 ContactSlip = 0;
    /// Largest height of a grounded contact above or below the sole plane, in metres.
    foundation::float64 GroundGap = 0;
    /// Largest distance between a socket's anchor and the skinned surface it was placed on, in metres.
    foundation::float64 SocketDrift = 0;
    /// Smallest perimeter of a joint loop divided by its bind perimeter.
    foundation::float64 MinimumLoopRatio = 0;
    /// Largest perimeter of a joint loop divided by its bind perimeter.
    foundation::float64 MaximumLoopRatio = 0;
    /// Largest distance from a removed vertex to the surface of a simplified level, in metres.
    foundation::float64 LevelDistance = 0;
};

/// @brief The influences of one skinned vertex. Unused entries have zero weight and palette index zero.
struct HumanSkinVertex final
{
    /// Entries of the level's palette, in skeleton joint order.
    foundation::StaticArray<uint16, MAX_HUMAN_INFLUENCES> Palette{};
    /// Nonnegative weights summing to one within float32 rounding.
    foundation::StaticArray<foundation::float32, MAX_HUMAN_INFLUENCES> Weights{};
};

/// @brief A joint-space box around every vertex one palette entry influences.
///
/// A skinned vertex is a convex combination of its position in each influencing joint, so the union of the posed
/// boxes contains the skinned level.
struct HumanJointBounds final
{
    /// Smallest corner in the joint's space, in metres.
    foundation::math::Vector3 Minimum;
    /// Largest corner in the joint's space, in metres.
    foundation::math::Vector3 Maximum;
};

/// @brief One mesh level bound to the adapted skeleton.
struct HumanSkinLevel final
{
    /// The level's ID; the canonical mesh is "full".
    ResourceId Level;
    /// The canonical mesh vertex each vertex was copied from, strictly increasing.
    foundation::Array<uint32> SourceVertices;
    /// Bind positions in family space, in metres.
    foundation::Array<foundation::math::Vector3> Positions;
    /// Triangle list over this level's vertices.
    foundation::Array<uint32> Indices;
    /// Influences, one per vertex.
    foundation::Array<HumanSkinVertex> Vertices;
    /// Animation's validated palette and inverse bind transforms for this mesh.
    animation::SkinBinding Binding;
    /// Joint-space bounds, one per palette entry.
    foundation::Array<HumanJointBounds> Bounds;
    /// Largest movement of a vertex skinned in the bind pose, in metres.
    foundation::float64 BindError = 0;
};

/// @brief A named attachment frame on a joint.
struct HumanSocket final
{
    /// The socket's name in the rig.
    ResourceId Socket;
    /// Persistent nonzero socket ID, unique within the rig and the same for every build.
    uint64 SocketId = 0;
    /// Skeleton index of the joint that carries it.
    uint32 Joint = 0;
    /// Placement in the joint's space, in metres. Its rotation is the identity.
    foundation::math::TransformTRS Local;
    /// Centroid of the anchor vertices in the joint's space at bind time, before the authored offset.
    foundation::math::Vector3 Anchor;
    /// Canonical mesh vertices the socket was placed on.
    foundation::StaticArray<uint32, MAX_HUMAN_SOCKET_VERTICES> Vertices{};
    /// Number of anchor vertices.
    usize VertexCount = 0;
};

/// @brief A closed vertex loop around a joint whose perimeter measures its deformation.
struct HumanJointLoop final
{
    /// The loop's name in the rig.
    ResourceId Loop;
    /// Skeleton index of the measured joint.
    uint32 Joint = 0;
    /// Canonical mesh vertices in loop order.
    foundation::Array<uint32> Vertices;
};

/// @brief Borrowed inputs of one rig cook. Every view must stay alive and unchanged during the call.
struct HumanRigInputs final
{
    /// The body documents and recipe, as in TryCookHumanBody.
    HumanBodyInputs Body;
    /// Rig manifest (`rig.json`), at most MAX_HUMAN_RIG_BYTES.
    foundation::BorrowedView<const uint8> Rig;
    /// Canonical influences and simplified levels (`rig-skin.json`), at most MAX_HUMAN_SKIN_BYTES.
    foundation::BorrowedView<const uint8> Skin;
};

/// @brief An accepted body with its adapted skeleton and skin. Move-only.
struct HumanRig final
{
    /// The shaped body the rig was adapted to.
    HumanBody Body;
    /// The rig's ID.
    ResourceId Rig;
    /// The rig's revision.
    uint64 Revision = 0;
    /// Animation's validated skeleton. Its compatibility identity changes with the build's rest transforms.
    animation::Skeleton Skeleton;
    /// Joint names in skeleton order.
    foundation::Array<ResourceId> Joints;
    /// Mesh levels, the canonical mesh first.
    foundation::Array<HumanSkinLevel> Levels;
    /// Sockets in the rig's socket order.
    foundation::Array<HumanSocket> Sockets;
    /// Measured joint loops in the rig's loop order.
    foundation::Array<HumanJointLoop> Loops;
    /// Declared limits.
    HumanRigTolerances Tolerances;
    /// Mean hip, knee and ankle chain length of the skeleton, in metres. Motions scale by it.
    foundation::float64 LegLength = 0;
    /// Output digest of the weight-transfer stage; the same for every build.
    GenerationDigest Weights;
    /// Output digest of the skeleton stage.
    GenerationDigest Frames;
    /// Output digest of the binding stage.
    GenerationDigest Bindings;
    /// Output digest of the stage binding every product to the rig revision and the body definition.
    GenerationDigest Definition;
};

/// @brief Shape a body, adapt the rig's skeleton to it and bind every mesh level.
///
/// Each joint sits at its shaped guide plus the authored offset. Its Y axis follows the bone and its Z axis is the
/// authored pole made perpendicular to it. Every level copies the canonical influences by vertex correspondence
/// after the authored regional corrections. Inverse bind transforms are computed per level in family space, and
/// Animation validates the skeleton and every binding. The cook skins each level in its bind pose and rejects a
/// vertex that moves further than the declared tolerance.
/// Weight transfer reads no shape, so a proportion edit reuses it. Use a dedicated, single-owner coordinator.
/// On Success, outRig holds the accepted rig and outReport is reset. On any failure the accepted generation and
/// outRig are unchanged, and outReport explains a domain failure. The trace may record a failed request.
/// See the H5 section of docs/architecture/human-character-generation.md.
/// @return Success; InvalidInput or ConstraintFailed with outReport set; CapacityExceeded for an oversized input;
///         OutOfMemory; or an executor failure.
[[nodiscard]] GenerationStatus TryCookHumanRig(const HumanRigInputs& inputs,
                                               GenerationCoordinator& inoutCoordinator,
                                               GenerationTrace& inoutTrace,
                                               HumanRig& outRig,
                                               HumanRigReport& outReport) noexcept;

/// @brief Scalar linear blend skinning of one level.
/// @param level A level of an accepted rig.
/// @param palette Exactly one transform per palette entry, from animation::TryComputeSkinningPalette.
/// @param outPositions Exactly one component-space position per level vertex; unchanged on failure.
/// @return False when a view has the wrong size.
[[nodiscard]] bool TrySkinHumanLevel(const HumanSkinLevel& level,
                                     foundation::BorrowedView<const foundation::math::Affine3> palette,
                                     foundation::BorrowedView<foundation::math::Vector3> outPositions) noexcept;
} // namespace ludus::content::procedural
