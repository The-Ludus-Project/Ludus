#pragma once

#include "human_body_cook.h"

#include <ludus/content/procedural/character/human_rig.h>

// Private H5 rig model shared by the parser, the stage kernels and the cook. The weight-transfer stage reads the
// canonical influences, corrections and levels; the skeleton stage reads the joint and socket definitions and the
// shaped guides; the binding stage joins them. Contract:
// docs/architecture/human-character-generation.md#h5-skeleton-and-skinning.

namespace ludus::content::procedural::human
{
using foundation::float32;
using foundation::math::Affine3;
using foundation::math::Vector3;

/// Level ID of the canonical mesh.
inline constexpr std::string_view FULL_LEVEL = "full";
/// Index of the canonical mesh in every level list.
inline constexpr usize FULL_LEVEL_INDEX = 0;

/// A rig joint in skeleton order.
struct RigJoint final
{
    ResourceId Id;
    /// Persistent nonzero joint ID.
    uint64 JointId = 0;
    /// The family guide with the joint's name.
    uint32 Guide = 0;
    /// Skeleton index of the parent; NO_PARENT for the root.
    uint32 Parent = NO_PARENT;
    /// Skeleton index the bone points at; NO_INDEX continues the parent's bone.
    uint32 Aim = NO_INDEX;
    /// Family-space direction the Z axis stays closest to.
    Vector3d Pole;
    /// Offset from the guide in the joint's frame, in metres.
    Vector3d Offset;
};

/// A rig socket placed on the centroid of its anchor vertices.
struct RigSocket final
{
    ResourceId Id;
    uint64 SocketId = 0;
    uint32 Joint = 0;
    StaticArray<uint32, MAX_HUMAN_SOCKET_VERTICES> Vertices{};
    usize VertexCount = 0;
    /// Offset from the anchor in the joint's frame, in metres.
    Vector3d Offset;
};

/// Moves a fraction of one joint's weight to another over a region.
struct RigCorrection final
{
    ResourceId Id;
    uint32 From = 0;
    uint32 To = 0;
    float64 Fraction = 0;
    foundation::Array<uint32> Vertices;
};

/// The influences of one vertex in rig joint indices, sorted by joint.
struct RigInfluences final
{
    StaticArray<uint32, MAX_HUMAN_INFLUENCES> Joints{};
    StaticArray<float64, MAX_HUMAN_INFLUENCES> Weights{};
    usize Count = 0;
};

/// A mesh level as triangles over canonical vertices.
struct RigLevel final
{
    ResourceId Id;
    foundation::Array<Triangle> Faces;
};

/// A joint loop as canonical vertices.
struct RigLoop final
{
    ResourceId Id;
    uint32 Joint = 0;
    foundation::Array<uint32> Vertices;
};

/// A validated rig manifest and skin document.
struct RigModel final
{
    ResourceId Rig;
    uint64 Revision = 0;
    uint64 SkeletonId = 0;
    foundation::Array<RigJoint> Joints;
    foundation::Array<RigSocket> Sockets;
    foundation::Array<RigCorrection> Corrections;
    foundation::Array<RigLoop> Loops;
    foundation::Array<RigInfluences> Influences;
    /// The canonical mesh, then each simplified level.
    foundation::Array<RigLevel> Levels;
    HumanRigTolerances Tolerances;
    /// Skeleton indices of the left then right hip, knee and ankle.
    StaticArray<uint32, LIMB_CHAIN_GUIDES * 2> LegJoints{};
    /// SHA-256 of the attribution and license text.
    GenerationDigest Provenance;
};

/// One level after weight transfer, in level vertex order.
struct SkinTransfer final
{
    ResourceId Id;
    foundation::Array<uint32> SourceVertices;
    foundation::Array<uint32> Indices;
    /// Skeleton joint of each palette entry, strictly increasing.
    foundation::Array<uint32> Palette;
    foundation::Array<HumanSkinVertex> Vertices;
};

/// A joint's rest frame in family space: unit axes and an origin in metres.
struct JointFrame final
{
    Vector3d X;
    Vector3d Y;
    Vector3d Z;
    Vector3d Origin;
};

/// A socket's placement in its joint's space.
struct SocketPlacement final
{
    Vector3 Anchor;
    Vector3 Offset;
};

/// The skeleton stage's product.
struct SkeletonFrames final
{
    foundation::Array<JointFrame> Frames;
    foundation::Array<animation::SkeletonJointRecord> Joints;
    foundation::Array<SocketPlacement> Sockets;
    foundation::Fingerprint128 Compatibility{};
};

/// The binding stage's product for one level.
struct LevelBinding final
{
    foundation::Array<animation::SkinBindingJointRecord> Palette;
    foundation::Array<HumanJointBounds> Bounds;
    float64 BindError = 0;
};

/// A rejected value and the limit it broke.
struct BrokenLimit final
{
    float64 Value = 0;
    float64 Limit = 0;
};

/// Name the subject of a failure and return its status.
GenerationStatus
RejectRig(HumanRigDocument document, HumanRigIssue issue, GenerationStatus status, HumanRigReport& outReport) noexcept;

/// Parse rig.json and rig-skin.json against a validated family. Fills outReport on a domain failure.
GenerationStatus TryReadRig(Input rig,
                            Input skin,
                            const FamilyModel& family,
                            const BodyModel& body,
                            RigModel& outModel,
                            HumanRigReport& outReport) noexcept;

// Stage parameters and products (human_rig_bytes.cpp). Decoders reject malformed or inconsistent bytes.

/// Write the influences, corrections and level triangles.
void WriteTransferParameters(const RigModel& model, GenerationByteWriter& outWriter) noexcept;
/// Decode WriteTransferParameters into the same fields of outModel.
bool TryDecodeTransferParameters(Input parameters, RigModel& outModel) noexcept;
/// Write the skeleton identity and the joint and socket definitions.
void WriteSkeletonParameters(const RigModel& model, GenerationByteWriter& outWriter) noexcept;
/// Decode WriteSkeletonParameters into the same fields of outModel.
bool TryDecodeSkeletonParameters(Input parameters, RigModel& outModel) noexcept;

/// Write every transferred level.
void WriteTransfer(const foundation::Array<SkinTransfer>& levels, GenerationByteWriter& outWriter) noexcept;
/// Read every transferred level.
bool TryReadTransfer(Input product, foundation::Array<SkinTransfer>& outLevels) noexcept;
/// Write the adapted frames, records, sockets and compatibility identity.
void WriteFrames(const SkeletonFrames& frames, GenerationByteWriter& outWriter) noexcept;
/// Read the adapted frames, records, sockets and compatibility identity.
bool TryReadFrames(Input product, SkeletonFrames& outFrames) noexcept;
/// Write every level's palette, bounds and bind error with the skeleton's compatibility identity.
void WriteBindings(foundation::Fingerprint128 compatibility,
                   const foundation::Array<LevelBinding>& levels,
                   GenerationByteWriter& outWriter) noexcept;
/// Read every level's palette, bounds and bind error with the skeleton's compatibility identity.
bool TryReadBindings(Input product,
                     foundation::Fingerprint128& outCompatibility,
                     foundation::Array<LevelBinding>& outLevels) noexcept;

// Evaluation (human_rig_evaluation.cpp). Each fills outReport on a domain failure.

/// Copy the corrected canonical influences onto every level by vertex correspondence.
GenerationStatus
TryTransferSkin(const RigModel& model, foundation::Array<SkinTransfer>& outLevels, HumanRigReport& outReport) noexcept;
/// Place every joint and socket on the shaped body and validate the skeleton through Animation.
GenerationStatus TryAdaptSkeleton(const RigModel& model,
                                  const BodySurface& surface,
                                  SkeletonFrames& outFrames,
                                  HumanRigReport& outReport) noexcept;
/// Prepare the skeleton of adapted frames.
animation::AnimationStatus TryPrepareRigSkeleton(uint64 skeletonId,
                                                 uint64 revision,
                                                 const SkeletonFrames& frames,
                                                 animation::Skeleton& outSkeleton) noexcept;
/// Compute a level's inverse binds and bounds and check its bind reconstruction.
GenerationStatus TryBindLevel(const SkinTransfer& level,
                              const BodySurface& surface,
                              const SkeletonFrames& frames,
                              const animation::Skeleton& skeleton,
                              float64 tolerance,
                              LevelBinding& outBinding,
                              HumanRigReport& outReport) noexcept;
/// Whether no level triangle collapsed or turned over on the shaped surface; otherwise outReport names the first.
bool AreLevelFacesUpright(const SkinTransfer& level,
                          const foundation::Array<Vector3d>& neutral,
                          const foundation::Array<Vector3d>& shaped,
                          float64 minimumAlignment,
                          HumanRigReport& outReport) noexcept;

/// A position in a joint's space, in metres.
Vector3d ToJointSpace(const JointFrame& frame, Vector3d position) noexcept;
/// Linear blend skinning of one bind position; the palette holds one transform per palette entry.
Vector3 SkinPosition(const HumanSkinVertex& vertex, Vector3 position, BorrowedView<const Affine3> palette) noexcept;
/// Convert to single precision.
Vector3 ToSingle(Vector3d value) noexcept;
/// Convert to double precision.
Vector3d ToDouble(Vector3 value) noexcept;
} // namespace ludus::content::procedural::human
