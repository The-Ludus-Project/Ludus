#include <ludus/content/procedural/character/aquatic_family.h>

#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>

#include <ludus/animation/pose.hpp>

#include <bit>

namespace ludus::content::procedural
{
namespace
{
namespace math = ludus::foundation::math;
using foundation::float32;
using foundation::float64;

constexpr uint64 AQUATIC_SKELETON_AUTHORING_ID = 0xA9A71C0001ULL;
constexpr uint64 AQUATIC_SKELETON_REVISION = 1;
constexpr uint64 AQUATIC_SWIM_CLIP_AUTHORING_ID = 0xA9A71C0002ULL;
constexpr uint64 AQUATIC_SWIM_CLIP_REVISION = 1;
constexpr uint32 AQUATIC_SWIM_SAMPLE_COUNT = 24;
constexpr usize AQUATIC_TRACK_COUNT = 6;
constexpr usize AQUATIC_BODY_RINGS = 5;
constexpr usize AQUATIC_BODY_SEGMENTS = 6;
constexpr usize AQUATIC_FIN_VERTS_PER_FIN = 4;

constexpr float32 SPINE_MID_Z = -0.22F;
constexpr float32 PEDUNCLE_Z = -0.24F;
constexpr float32 CAUDAL_TIP_Z = -0.20F;
constexpr float32 DORSAL_BASE_Y = 0.08F;
constexpr float32 DORSAL_BASE_Z = -0.04F;
constexpr float32 PECTORAL_BASE_X = 0.07F;
constexpr float32 PECTORAL_BASE_Y = -0.02F;
constexpr float32 PECTORAL_BASE_Z = 0.08F;

constexpr float64 SPINE_YAW_AMPLITUDE_RAD = 0.14;
constexpr float64 PEDUNCLE_YAW_AMPLITUDE_RAD = 0.24;
constexpr float64 CAUDAL_YAW_AMPLITUDE_RAD = 0.30;
constexpr float64 DORSAL_ROLL_AMPLITUDE_RAD = 0.06;
constexpr float64 PECTORAL_FLAP_AMPLITUDE_RAD = 0.22;
constexpr float64 BODY_SURFACE_OFFSET_FRACTION = 0.5;
constexpr float64 DORSAL_TIP_Z_OFFSET = -0.08;
constexpr float64 PECTORAL_TIP_Z_OFFSET = -0.07;
constexpr float64 TAIL_LOBE_Z_OFFSET = -0.18;

constexpr float32 DORSAL_TIP_WEIGHT_ROOT = 0.25F;
constexpr float32 DORSAL_TIP_WEIGHT_DORSAL = 0.75F;
constexpr float32 PECTORAL_WEIGHT_ROOT = 0.20F;
constexpr float32 PECTORAL_WEIGHT_FIN = 0.80F;
constexpr float32 TAIL_WEIGHT_PEDUNCLE = 0.30F;
constexpr float32 TAIL_WEIGHT_CAUDAL = 0.70F;

constexpr usize RING_INDEX_SHOULDER = 1;
constexpr usize RING_INDEX_MID = 2;
constexpr usize RING_INDEX_REAR = 3;

constexpr float64 RING_Z_FRONT = 0.38;
constexpr float64 RING_Z_SHOULDER = 0.18;
constexpr float64 RING_Z_REAR = -0.22;
constexpr float64 RING_Z_TAIL = -0.44;
constexpr float64 RING_DEPTH_FRONT = 0.42;
constexpr float64 RING_DEPTH_SHOULDER = 0.92;
constexpr float64 RING_DEPTH_REAR = 0.78;
constexpr float64 RING_DEPTH_TAIL = 0.36;
constexpr float64 RING_WIDTH_FRONT = 0.40;
constexpr float64 RING_WIDTH_SHOULDER = 0.95;
constexpr float64 RING_WIDTH_REAR = 0.72;
constexpr float64 RING_WIDTH_TAIL = 0.32;

constexpr float64 RING_LONGITUDINAL_POSITIONS[AQUATIC_BODY_RINGS]{
    RING_Z_FRONT,
    RING_Z_SHOULDER,
    0.0,
    RING_Z_REAR,
    RING_Z_TAIL,
};
constexpr float64 RING_DEPTH_SCALES[AQUATIC_BODY_RINGS]{
    RING_DEPTH_FRONT,
    RING_DEPTH_SHOULDER,
    1.0,
    RING_DEPTH_REAR,
    RING_DEPTH_TAIL,
};
constexpr float64 RING_WIDTH_SCALES[AQUATIC_BODY_RINGS]{
    RING_WIDTH_FRONT,
    RING_WIDTH_SHOULDER,
    1.0,
    RING_WIDTH_REAR,
    RING_WIDTH_TAIL,
};

constexpr usize JOINT_ROOT = 0;
constexpr usize JOINT_SPINE = 1;
constexpr usize JOINT_PEDUNCLE = 2;
constexpr usize JOINT_CAUDAL = 3;
constexpr usize JOINT_DORSAL = 4;
constexpr usize JOINT_PECTORAL_LEFT = 5;
constexpr usize JOINT_PECTORAL_RIGHT = 6;

constexpr usize LANDMARK_DORSAL_BASE = 1;
constexpr usize LANDMARK_DORSAL_TIP = 2;
constexpr usize LANDMARK_PECTORAL_LEFT_BASE = 3;
constexpr usize LANDMARK_PECTORAL_LEFT_TIP = 4;
constexpr usize LANDMARK_PECTORAL_RIGHT_BASE = 5;
constexpr usize LANDMARK_PECTORAL_RIGHT_TIP = 6;
constexpr usize LANDMARK_TAIL_BASE = 7;
constexpr usize LANDMARK_TAIL_UPPER_TIP = 8;
constexpr usize LANDMARK_TAIL_LOWER_TIP = 9;

constexpr float64 PEDUNCLE_PHASE_LAG_RAD = 0.6;
constexpr float64 CAUDAL_PHASE_LAG_RAD = 1.2;
constexpr float32 FIN_INTERP_ONE_THIRD = 0.35F;
constexpr float32 FIN_INTERP_TWO_THIRDS = 0.70F;

void WriteFloat32(GenerationByteWriter& inoutWriter, float32 value) noexcept
{
    inoutWriter.WriteUInt32(std::bit_cast<uint32>(value));
}

void WriteFloat64(GenerationByteWriter& inoutWriter, float64 value) noexcept
{
    inoutWriter.WriteUInt64(std::bit_cast<uint64>(value));
}

[[nodiscard]] float64 ReadFloat64(GenerationByteReader& inoutReader) noexcept
{
    return std::bit_cast<float64>(inoutReader.ReadUInt64());
}

void SetText(MessageText& outMessage, std::string_view text) noexcept
{
    const usize clamped = text.size() < MAX_MESSAGE_BYTES ? text.size() : MAX_MESSAGE_BYTES;
    (void)outMessage.Set(text.substr(0, clamped));
}

[[nodiscard]] bool CheckRange(float64 value,
                              float64 minimumLimit,
                              float64 maximumLimit,
                              AquaticShapeIssue issue,
                              std::string_view label,
                              AquaticDiagnostic& outDiagnostic) noexcept
{
    if (math::IsFinite(value) == false)
    {
        outDiagnostic.Issue = AquaticShapeIssue::NonFiniteParameter;
        outDiagnostic.Value = value;
        SetText(outDiagnostic.Message, label);
        return false;
    }
    if (value < minimumLimit || value > maximumLimit)
    {
        outDiagnostic.Issue = issue;
        outDiagnostic.Value = value;
        outDiagnostic.MinimumLimit = minimumLimit;
        outDiagnostic.MaximumLimit = maximumLimit;
        SetText(outDiagnostic.Message, label);
        return false;
    }
    return true;
}

[[nodiscard]] bool ValidateShapeParameters(const AquaticShapeParameters& parameters,
                                           AquaticDiagnostic& outDiagnostic) noexcept
{
    return CheckRange(parameters.BodyLengthMetres,
                      AQUATIC_MIN_BODY_LENGTH_METRES,
                      AQUATIC_MAX_BODY_LENGTH_METRES,
                      AquaticShapeIssue::BodyLengthOutOfRange,
                      "BodyLengthMetres outside admissible range [0.55, 1.15] m.",
                      outDiagnostic) &&
           CheckRange(parameters.BodyDepthMetres,
                      AQUATIC_MIN_BODY_DEPTH_METRES,
                      AQUATIC_MAX_BODY_DEPTH_METRES,
                      AquaticShapeIssue::BodyDepthOutOfRange,
                      "BodyDepthMetres outside admissible range [0.14, 0.42] m.",
                      outDiagnostic) &&
           CheckRange(parameters.BodyWidthMetres,
                      AQUATIC_MIN_BODY_WIDTH_METRES,
                      AQUATIC_MAX_BODY_WIDTH_METRES,
                      AquaticShapeIssue::BodyWidthOutOfRange,
                      "BodyWidthMetres outside admissible range [0.09, 0.26] m.",
                      outDiagnostic) &&
           CheckRange(parameters.DorsalFinHeightMetres,
                      AQUATIC_MIN_DORSAL_FIN_HEIGHT_METRES,
                      AQUATIC_MAX_DORSAL_FIN_HEIGHT_METRES,
                      AquaticShapeIssue::DorsalFinOutOfRange,
                      "DorsalFinHeightMetres outside admissible range [0.07, 0.26] m.",
                      outDiagnostic) &&
           CheckRange(parameters.PectoralFinSpanMetres,
                      AQUATIC_MIN_PECTORAL_SPAN_METRES,
                      AQUATIC_MAX_PECTORAL_SPAN_METRES,
                      AquaticShapeIssue::PectoralFinOutOfRange,
                      "PectoralFinSpanMetres outside admissible range [0.09, 0.30] m.",
                      outDiagnostic) &&
           CheckRange(parameters.TailFinHeightMetres,
                      AQUATIC_MIN_TAIL_HEIGHT_METRES,
                      AQUATIC_MAX_TAIL_HEIGHT_METRES,
                      AquaticShapeIssue::TailFinOutOfRange,
                      "TailFinHeightMetres outside admissible range [0.14, 0.46] m.",
                      outDiagnostic);
}

[[nodiscard]] bool TryBuildSharedSkeleton(animation::Skeleton& outSkeleton, AquaticDiagnostic& outDiagnostic) noexcept
{
    // Fixed depth-first, parent-before-child rest hierarchy shared by every variant.
    constexpr uint32 SUBTREE_SPINE_END = 4;
    constexpr uint32 SUBTREE_DORSAL_END = 5;
    constexpr uint32 SUBTREE_PECTORAL_LEFT_END = 6;
    constexpr uint32 SUBTREE_ROOT_END = 7;
    foundation::StaticArray<animation::SkeletonJointRecord, AQUATIC_BONE_COUNT> joints{};
    joints[0] = {AQUATIC_BONE_IDS[0], animation::NO_PARENT_JOINT, SUBTREE_ROOT_END, {}};
    joints[JOINT_SPINE] = {AQUATIC_BONE_IDS[JOINT_SPINE],
                           0,
                           SUBTREE_SPINE_END,
                           {{0.0F, 0.0F, SPINE_MID_Z}, math::QuaternionIdentity(), {1.0F, 1.0F, 1.0F}}};
    joints[JOINT_PEDUNCLE] = {AQUATIC_BONE_IDS[JOINT_PEDUNCLE],
                              static_cast<uint32>(JOINT_SPINE),
                              SUBTREE_SPINE_END,
                              {{0.0F, 0.0F, PEDUNCLE_Z}, math::QuaternionIdentity(), {1.0F, 1.0F, 1.0F}}};
    joints[JOINT_CAUDAL] = {AQUATIC_BONE_IDS[JOINT_CAUDAL],
                            static_cast<uint32>(JOINT_PEDUNCLE),
                            SUBTREE_SPINE_END,
                            {{0.0F, 0.0F, CAUDAL_TIP_Z}, math::QuaternionIdentity(), {1.0F, 1.0F, 1.0F}}};
    joints[JOINT_DORSAL] = {AQUATIC_BONE_IDS[JOINT_DORSAL],
                            0,
                            SUBTREE_DORSAL_END,
                            {{0.0F, DORSAL_BASE_Y, DORSAL_BASE_Z}, math::QuaternionIdentity(), {1.0F, 1.0F, 1.0F}}};
    joints[JOINT_PECTORAL_LEFT] = {
        AQUATIC_BONE_IDS[JOINT_PECTORAL_LEFT],
        0,
        SUBTREE_PECTORAL_LEFT_END,
        {{PECTORAL_BASE_X, PECTORAL_BASE_Y, PECTORAL_BASE_Z}, math::QuaternionIdentity(), {1.0F, 1.0F, 1.0F}}};
    joints[JOINT_PECTORAL_RIGHT] = {
        AQUATIC_BONE_IDS[JOINT_PECTORAL_RIGHT],
        0,
        SUBTREE_ROOT_END,
        {{-PECTORAL_BASE_X, PECTORAL_BASE_Y, PECTORAL_BASE_Z}, math::QuaternionIdentity(), {1.0F, 1.0F, 1.0F}}};

    animation::SkeletonPackage package;
    package.Identity = {AQUATIC_SKELETON_AUTHORING_ID, AQUATIC_SKELETON_REVISION};
    package.MetersPerUnit = 1.0F;
    package.Joints = {joints.GetData(), joints.GetSize()};
    const animation::AnimationStatus status =
        animation::TryPrepareSkeleton(package, animation::SkeletonLimits{}, outSkeleton);
    if (status != animation::AnimationStatus::Success)
    {
        outDiagnostic.Issue = AquaticShapeIssue::SkeletonRejected;
        outDiagnostic.Animation = status;
        SetText(outDiagnostic.Message, "Animation rejected the shared aquatic skeleton.");
        return false;
    }
    return true;
}

[[nodiscard]] bool TryBuildIdentitySkinBinding(const animation::Skeleton& skeleton,
                                               animation::SkinBinding& outBinding,
                                               AquaticDiagnostic& outDiagnostic) noexcept
{
    animation::LocalPose restLocal;
    animation::ComponentPose restComponent;
    if (animation::TryPrepareLocalPose(skeleton, restLocal) != animation::AnimationStatus::Success ||
        animation::TryPrepareComponentPose(skeleton, restComponent) != animation::AnimationStatus::Success ||
        animation::TryEvaluateComponentPose(skeleton, restLocal, restComponent) != animation::AnimationStatus::Success)
    {
        outDiagnostic.Issue = AquaticShapeIssue::BindingRejected;
        SetText(outDiagnostic.Message, "Failed to evaluate aquatic rest pose for skin binding.");
        return false;
    }
    const foundation::BorrowedView<const math::Affine3> componentJoints = restComponent.GetJoints();
    foundation::StaticArray<animation::SkinBindingJointRecord, AQUATIC_BONE_COUNT> palette{};
    for (usize i = 0; i < AQUATIC_BONE_COUNT; ++i)
    {
        palette[i].JointId = AQUATIC_BONE_IDS[i];
        // Rest joints are pure translations, so inverse bind is negated translation with identity linear block.
        palette[i].InverseBindComponent = math::Affine3::Identity();
        palette[i].InverseBindComponent.Translation = -componentJoints[i].Translation;
    }
    animation::SkinBindingPackage package;
    package.SkeletonCompatibility = skeleton.GetCompatibility();
    package.Palette = {palette.GetData(), palette.GetSize()};
    const animation::AnimationStatus status =
        animation::TryPrepareSkinBinding(skeleton, package, animation::SkinBindingLimits{}, outBinding);
    if (status != animation::AnimationStatus::Success)
    {
        outDiagnostic.Issue = AquaticShapeIssue::BindingRejected;
        outDiagnostic.Animation = status;
        SetText(outDiagnostic.Message, "Animation rejected aquatic skin binding.");
        return false;
    }
    return true;
}

void BuildLandmarks(const AquaticShapeParameters& parameters,
                    foundation::StaticArray<AquaticLandmark, AQUATIC_LANDMARK_COUNT>& outLandmarks) noexcept
{
    const float32 halfLength = static_cast<float32>(0.5 * parameters.BodyLengthMetres);
    const float32 halfDepth = static_cast<float32>(0.5 * parameters.BodyDepthMetres);
    const float32 halfWidth = static_cast<float32>(0.5 * parameters.BodyWidthMetres);
    const float32 dorsalHeight = static_cast<float32>(parameters.DorsalFinHeightMetres);
    const float32 pectoralSpan = static_cast<float32>(parameters.PectoralFinSpanMetres);
    const float32 halfTailHeight = static_cast<float32>(0.5 * parameters.TailFinHeightMetres);

    constexpr usize LANDMARK_BELLY = 10;
    outLandmarks[0] = {AquaticLandmarkKind::Snout, {0.0F, 0.0F, halfLength}};
    outLandmarks[LANDMARK_DORSAL_BASE] = {AquaticLandmarkKind::DorsalBase, {0.0F, halfDepth, DORSAL_BASE_Z}};
    outLandmarks[LANDMARK_DORSAL_TIP] = {
        AquaticLandmarkKind::DorsalTip,
        {0.0F, halfDepth + dorsalHeight, DORSAL_BASE_Z + static_cast<float32>(DORSAL_TIP_Z_OFFSET)}};
    outLandmarks[LANDMARK_PECTORAL_LEFT_BASE] = {AquaticLandmarkKind::PectoralLeftBase,
                                                 {halfWidth, PECTORAL_BASE_Y, PECTORAL_BASE_Z}};
    outLandmarks[LANDMARK_PECTORAL_LEFT_TIP] = {
        AquaticLandmarkKind::PectoralLeftTip,
        {halfWidth + pectoralSpan, PECTORAL_BASE_Y, PECTORAL_BASE_Z + static_cast<float32>(PECTORAL_TIP_Z_OFFSET)}};
    outLandmarks[LANDMARK_PECTORAL_RIGHT_BASE] = {AquaticLandmarkKind::PectoralRightBase,
                                                  {-halfWidth, PECTORAL_BASE_Y, PECTORAL_BASE_Z}};
    outLandmarks[LANDMARK_PECTORAL_RIGHT_TIP] = {
        AquaticLandmarkKind::PectoralRightTip,
        {-(halfWidth + pectoralSpan), PECTORAL_BASE_Y, PECTORAL_BASE_Z + static_cast<float32>(PECTORAL_TIP_Z_OFFSET)}};
    outLandmarks[LANDMARK_TAIL_BASE] = {AquaticLandmarkKind::TailBase, {0.0F, 0.0F, -halfLength}};
    outLandmarks[LANDMARK_TAIL_UPPER_TIP] = {
        AquaticLandmarkKind::TailUpperTip,
        {0.0F, halfTailHeight, -halfLength + static_cast<float32>(TAIL_LOBE_Z_OFFSET)}};
    outLandmarks[LANDMARK_TAIL_LOWER_TIP] = {
        AquaticLandmarkKind::TailLowerTip,
        {0.0F, -halfTailHeight, -halfLength + static_cast<float32>(TAIL_LOBE_Z_OFFSET)}};
    outLandmarks[LANDMARK_BELLY] = {AquaticLandmarkKind::Belly, {0.0F, -halfDepth, 0.0F}};
}

[[nodiscard]] bool BuildVertices(const AquaticShapeParameters& parameters,
                                 const foundation::StaticArray<AquaticLandmark, AQUATIC_LANDMARK_COUNT>& landmarks,
                                 foundation::Array<AquaticSkinVertex>& outVertices) noexcept
{
    const usize totalVertices =
        AQUATIC_BODY_RINGS * AQUATIC_BODY_SEGMENTS + AQUATIC_SOCKET_COUNT * AQUATIC_FIN_VERTS_PER_FIN;
    outVertices.Clear();
    if (outVertices.TryEnsureCapacity(totalVertices) == false)
    {
        return false;
    }
    const float64 halfDepth = BODY_SURFACE_OFFSET_FRACTION * parameters.BodyDepthMetres;
    const float64 halfWidth = BODY_SURFACE_OFFSET_FRACTION * parameters.BodyWidthMetres;
    const float64 lengthRatio = parameters.BodyLengthMetres / AQUATIC_DEFAULT_BODY_LENGTH_METRES;
    for (usize ring = 0; ring < AQUATIC_BODY_RINGS; ++ring)
    {
        const float64 zPosition = RING_LONGITUDINAL_POSITIONS[ring] * lengthRatio;
        const float64 radiusY = halfDepth * RING_DEPTH_SCALES[ring];
        const float64 radiusX = halfWidth * RING_WIDTH_SCALES[ring];
        for (usize segment = 0; segment < AQUATIC_BODY_SEGMENTS; ++segment)
        {
            const float64 angle = math::kTau * (static_cast<float64>(segment) / AQUATIC_BODY_SEGMENTS);
            AquaticSkinVertex vertex;
            vertex.PositionBind = {static_cast<float32>(radiusX * math::Cos(angle)),
                                   static_cast<float32>(radiusY * math::Sin(angle)),
                                   static_cast<float32>(zPosition)};
            vertex.Region = AquaticSkinRegion::Body;
            if (ring <= RING_INDEX_SHOULDER)
            {
                vertex.InfluenceCount = 1;
                vertex.JointIndices[0] = 0;
                vertex.Weights[0] = 1.0F;
            }
            else if (ring == RING_INDEX_MID)
            {
                vertex.InfluenceCount = 2;
                vertex.JointIndices[0] = 0;
                vertex.JointIndices[1] = 1;
                vertex.Weights[0] = 0.5F;
                vertex.Weights[1] = 0.5F;
            }
            else if (ring == RING_INDEX_REAR)
            {
                vertex.InfluenceCount = 2;
                vertex.JointIndices[0] = 1;
                vertex.JointIndices[1] = 2;
                vertex.Weights[0] = 0.5F;
                vertex.Weights[1] = 0.5F;
            }
            else
            {
                vertex.InfluenceCount = 1;
                vertex.JointIndices[0] = 2;
                vertex.Weights[0] = 1.0F;
            }
            if (outVertices.TryAdd(vertex) == false)
            {
                return false;
            }
        }
    }

    struct FinQuadSpec final
    {
        math::Vector3 Base;
        math::Vector3 Tip;
        AquaticSkinRegion Region = AquaticSkinRegion::DorsalFin;
        uint32 ParentJoint = 0;
        uint32 FinJoint = 0;
        float32 ParentTipWeight = 0;
        float32 FinTipWeight = 0;
    };
    const auto addFinQuad = [&outVertices](const FinQuadSpec& spec) noexcept -> bool {
        const foundation::StaticArray<float32, AQUATIC_FIN_VERTS_PER_FIN> factors{
            {0.0F, FIN_INTERP_ONE_THIRD, FIN_INTERP_TWO_THIRDS, 1.0F}};
        for (usize i = 0; i < AQUATIC_FIN_VERTS_PER_FIN; ++i)
        {
            const float32 t = factors[i];
            AquaticSkinVertex vertex;
            vertex.PositionBind = spec.Base + (spec.Tip - spec.Base) * t;
            vertex.Region = spec.Region;
            vertex.InfluenceCount = 2;
            vertex.JointIndices[0] = spec.ParentJoint;
            vertex.JointIndices[1] = spec.FinJoint;
            vertex.Weights[0] = (1.0F - t) * 1.0F + t * spec.ParentTipWeight;
            vertex.Weights[1] = t * spec.FinTipWeight;
            if (outVertices.TryAdd(vertex) == false)
            {
                return false;
            }
        }
        return true;
    };

    return addFinQuad({landmarks[LANDMARK_DORSAL_BASE].PositionBind,
                       landmarks[LANDMARK_DORSAL_TIP].PositionBind,
                       AquaticSkinRegion::DorsalFin,
                       static_cast<uint32>(JOINT_ROOT),
                       static_cast<uint32>(JOINT_DORSAL),
                       DORSAL_TIP_WEIGHT_ROOT,
                       DORSAL_TIP_WEIGHT_DORSAL}) &&
           addFinQuad({landmarks[LANDMARK_PECTORAL_LEFT_BASE].PositionBind,
                       landmarks[LANDMARK_PECTORAL_LEFT_TIP].PositionBind,
                       AquaticSkinRegion::PectoralLeft,
                       static_cast<uint32>(JOINT_ROOT),
                       static_cast<uint32>(JOINT_PECTORAL_LEFT),
                       PECTORAL_WEIGHT_ROOT,
                       PECTORAL_WEIGHT_FIN}) &&
           addFinQuad({landmarks[LANDMARK_PECTORAL_RIGHT_BASE].PositionBind,
                       landmarks[LANDMARK_PECTORAL_RIGHT_TIP].PositionBind,
                       AquaticSkinRegion::PectoralRight,
                       static_cast<uint32>(JOINT_ROOT),
                       static_cast<uint32>(JOINT_PECTORAL_RIGHT),
                       PECTORAL_WEIGHT_ROOT,
                       PECTORAL_WEIGHT_FIN}) &&
           addFinQuad({landmarks[LANDMARK_TAIL_BASE].PositionBind,
                       landmarks[LANDMARK_TAIL_UPPER_TIP].PositionBind,
                       AquaticSkinRegion::CaudalFin,
                       static_cast<uint32>(JOINT_PEDUNCLE),
                       static_cast<uint32>(JOINT_CAUDAL),
                       TAIL_WEIGHT_PEDUNCLE,
                       TAIL_WEIGHT_CAUDAL});
}

[[nodiscard]] bool ValidateSkinWeights(const foundation::Array<AquaticSkinVertex>& vertices,
                                       AquaticDiagnostic& outDiagnostic) noexcept
{
    for (usize i = 0; i < vertices.GetSize(); ++i)
    {
        const AquaticSkinVertex& vertex = vertices[i];
        if (vertex.InfluenceCount == 0 || vertex.InfluenceCount > AQUATIC_MAX_INFLUENCES)
        {
            outDiagnostic.Issue = AquaticShapeIssue::SkinWeightInvalid;
            outDiagnostic.Value = static_cast<float64>(vertex.InfluenceCount);
            SetText(outDiagnostic.Message, "Vertex influence count outside [1, 4].");
            return false;
        }
        float64 sum = 0.0;
        for (uint8 j = 0; j < vertex.InfluenceCount; ++j)
        {
            if (vertex.JointIndices[j] >= AQUATIC_BONE_COUNT || math::IsFinite(vertex.Weights[j]) == false ||
                vertex.Weights[j] < 0.0F || vertex.Weights[j] > 1.0F)
            {
                outDiagnostic.Issue = AquaticShapeIssue::SkinWeightInvalid;
                SetText(outDiagnostic.Message, "Vertex has invalid joint index or skin weight.");
                return false;
            }
            sum += static_cast<float64>(vertex.Weights[j]);
        }
        if (math::Abs(sum - 1.0) > AQUATIC_WEIGHT_TOLERANCE)
        {
            outDiagnostic.Issue = AquaticShapeIssue::SkinWeightInvalid;
            outDiagnostic.Value = sum;
            SetText(outDiagnostic.Message, "Vertex skin weights do not sum to one.");
            return false;
        }
    }
    return true;
}

[[nodiscard]] float64 DistancePoint(const math::Vector3& first, const math::Vector3& second) noexcept
{
    const float64 dx = static_cast<float64>(first.X) - static_cast<float64>(second.X);
    const float64 dy = static_cast<float64>(first.Y) - static_cast<float64>(second.Y);
    const float64 dz = static_cast<float64>(first.Z) - static_cast<float64>(second.Z);
    return math::Sqrt(dx * dx + dy * dy + dz * dz);
}

struct BodyRingHull final
{
    float64 CenterX = 0;
    float64 CenterY = 0;
    float64 CenterZ = 0;
    float64 RadiusX = 0;
    float64 RadiusY = 0;
};

struct FinTipSet final
{
    math::Vector3 DorsalTip;
    math::Vector3 PectoralLeftTip;
    math::Vector3 PectoralRightTip;
    math::Vector3 TailUpperTip;
    math::Vector3 TailLowerTip;
};

[[nodiscard]] math::Vector3
SkinVertexPosition(const AquaticSkinVertex& vertex,
                   const foundation::BorrowedView<const math::Affine3>* paletteOrNull) noexcept
{
    if (paletteOrNull == nullptr)
    {
        return vertex.PositionBind;
    }
    math::Vector3 skinned{0.0F, 0.0F, 0.0F};
    for (uint8 i = 0; i < vertex.InfluenceCount; ++i)
    {
        const math::Vector3 transformed =
            math::TransformPoint((*paletteOrNull)[vertex.JointIndices[i]], vertex.PositionBind);
        skinned = skinned + transformed * vertex.Weights[i];
    }
    return skinned;
}

[[nodiscard]] float64
ComputeSignedClearanceToBodyHull(const math::Vector3& tip,
                                 const foundation::StaticArray<BodyRingHull, AQUATIC_BODY_RINGS>& rings) noexcept
{
    constexpr float64 MIN_RADIUS_METRES = 1e-6;
    const float64 tipX = static_cast<float64>(tip.X);
    const float64 tipY = static_cast<float64>(tip.Y);
    const float64 tipZ = static_cast<float64>(tip.Z);
    const float64 frontZ = rings[0].CenterZ;
    const float64 tailZ = rings[AQUATIC_BODY_RINGS - 1].CenterZ;
    if (tipZ > frontZ || tipZ < tailZ)
    {
        const BodyRingHull& endRing = tipZ > frontZ ? rings[0] : rings[AQUATIC_BODY_RINGS - 1];
        const float64 dx = tipX - endRing.CenterX;
        const float64 dy = tipY - endRing.CenterY;
        const float64 dz = tipZ - endRing.CenterZ;
        const float64 radial = math::Sqrt(dx * dx + dy * dy);
        const float64 rX = math::Max(endRing.RadiusX, MIN_RADIUS_METRES);
        const float64 rY = math::Max(endRing.RadiusY, MIN_RADIUS_METRES);
        const float64 ellipse = math::Sqrt((dx / rX) * (dx / rX) + (dy / rY) * (dy / rY));
        const float64 radialClearance = ellipse > 1.0 ? (1.0 - 1.0 / ellipse) * radial : 0.0;
        return math::Sqrt(dz * dz + radialClearance * radialClearance);
    }

    float64 bestClearance = 0.0;
    bool hasBest = false;
    for (usize r = 0; r + 1 < AQUATIC_BODY_RINGS; ++r)
    {
        const BodyRingHull& start = rings[r];
        const BodyRingHull& end = rings[r + 1];
        const float64 spanZ = end.CenterZ - start.CenterZ;
        float64 t = 0.0;
        if (math::Abs(spanZ) > MIN_RADIUS_METRES)
        {
            t = math::Clamp((tipZ - start.CenterZ) / spanZ, 0.0, 1.0);
        }
        const float64 centerX = start.CenterX + (end.CenterX - start.CenterX) * t;
        const float64 centerY = start.CenterY + (end.CenterY - start.CenterY) * t;
        const float64 centerZ = start.CenterZ + (end.CenterZ - start.CenterZ) * t;
        const float64 rX = math::Max(start.RadiusX + (end.RadiusX - start.RadiusX) * t, MIN_RADIUS_METRES);
        const float64 rY = math::Max(start.RadiusY + (end.RadiusY - start.RadiusY) * t, MIN_RADIUS_METRES);
        const float64 dx = tipX - centerX;
        const float64 dy = tipY - centerY;
        const float64 dz = tipZ - centerZ;
        const float64 ellipse = math::Sqrt((dx / rX) * (dx / rX) + (dy / rY) * (dy / rY));
        const float64 radial = math::Sqrt(dx * dx + dy * dy);
        float64 signedCrossSection = 0.0;
        if (ellipse >= 1.0)
        {
            const float64 outside = (1.0 - 1.0 / ellipse) * radial;
            signedCrossSection = math::Sqrt(outside * outside + dz * dz);
        }
        else
        {
            signedCrossSection = (ellipse - 1.0) * math::Min(rX, rY);
        }
        if (hasBest == false || signedCrossSection < bestClearance)
        {
            bestClearance = signedCrossSection;
            hasBest = true;
        }
    }
    return bestClearance;
}

[[nodiscard]] float64 ComputeMinFinClearance(const foundation::Array<AquaticSkinVertex>& vertices,
                                             const foundation::BorrowedView<const math::Affine3>* paletteOrNull,
                                             const FinTipSet& tips) noexcept
{
    foundation::StaticArray<BodyRingHull, AQUATIC_BODY_RINGS> rings{};
    const float64 invSegments = 1.0 / static_cast<float64>(AQUATIC_BODY_SEGMENTS);
    for (usize ring = 0; ring < AQUATIC_BODY_RINGS; ++ring)
    {
        float64 sumX = 0.0;
        float64 sumY = 0.0;
        float64 sumZ = 0.0;
        foundation::StaticArray<math::Vector3, AQUATIC_BODY_SEGMENTS> ringPoints{};
        for (usize segment = 0; segment < AQUATIC_BODY_SEGMENTS; ++segment)
        {
            const usize vertexIndex = ring * AQUATIC_BODY_SEGMENTS + segment;
            if (vertexIndex >= vertices.GetSize())
            {
                return -1.0;
            }
            const math::Vector3 point = SkinVertexPosition(vertices[vertexIndex], paletteOrNull);
            ringPoints[segment] = point;
            sumX += static_cast<float64>(point.X);
            sumY += static_cast<float64>(point.Y);
            sumZ += static_cast<float64>(point.Z);
        }
        BodyRingHull hull;
        hull.CenterX = sumX * invSegments;
        hull.CenterY = sumY * invSegments;
        hull.CenterZ = sumZ * invSegments;
        for (usize segment = 0; segment < AQUATIC_BODY_SEGMENTS; ++segment)
        {
            const float64 dx = math::Abs(static_cast<float64>(ringPoints[segment].X) - hull.CenterX);
            const float64 dy = math::Abs(static_cast<float64>(ringPoints[segment].Y) - hull.CenterY);
            if (dx > hull.RadiusX)
            {
                hull.RadiusX = dx;
            }
            if (dy > hull.RadiusY)
            {
                hull.RadiusY = dy;
            }
        }
        rings[ring] = hull;
    }

    constexpr usize FIN_TIP_COUNT = 5;
    const foundation::StaticArray<math::Vector3, FIN_TIP_COUNT> tipList{{
        tips.DorsalTip,
        tips.PectoralLeftTip,
        tips.PectoralRightTip,
        tips.TailUpperTip,
        tips.TailLowerTip,
    }};
    float64 minimum = ComputeSignedClearanceToBodyHull(tipList[0], rings);
    for (usize i = 1; i < tipList.GetSize(); ++i)
    {
        const float64 clearance = ComputeSignedClearanceToBodyHull(tipList[i], rings);
        if (clearance < minimum)
        {
            minimum = clearance;
        }
    }
    return minimum;
}

[[nodiscard]] GenerationDigest ComputeVariantDigest(const AquaticVariantCook& variant) noexcept
{
    GenerationByteWriter writer;
    writer.WriteUInt32(AQUATIC_BINARY_MAGIC);
    writer.WriteUInt32(AQUATIC_BINARY_VERSION);
    writer.WriteUInt32(variant.VariantId);
    WriteFloat64(writer, variant.Parameters.BodyLengthMetres);
    WriteFloat64(writer, variant.Parameters.BodyDepthMetres);
    WriteFloat64(writer, variant.Parameters.BodyWidthMetres);
    WriteFloat64(writer, variant.Parameters.DorsalFinHeightMetres);
    WriteFloat64(writer, variant.Parameters.PectoralFinSpanMetres);
    WriteFloat64(writer, variant.Parameters.TailFinHeightMetres);
    for (usize i = 0; i < AQUATIC_BONE_COUNT; ++i)
    {
        writer.WriteUInt64(variant.BoneIds[i]);
    }
    for (usize i = 0; i < AQUATIC_SOCKET_COUNT; ++i)
    {
        writer.WriteUInt64(variant.SocketIds[i]);
    }
    for (usize i = 0; i < AQUATIC_LANDMARK_COUNT; ++i)
    {
        writer.WriteUInt8(static_cast<uint8>(variant.Landmarks[i].Kind));
        WriteFloat32(writer, variant.Landmarks[i].PositionBind.X);
        WriteFloat32(writer, variant.Landmarks[i].PositionBind.Y);
        WriteFloat32(writer, variant.Landmarks[i].PositionBind.Z);
    }
    writer.WriteUInt32(static_cast<uint32>(variant.Vertices.GetSize()));
    for (usize i = 0; i < variant.Vertices.GetSize(); ++i)
    {
        const AquaticSkinVertex& vertex = variant.Vertices[i];
        WriteFloat32(writer, vertex.PositionBind.X);
        WriteFloat32(writer, vertex.PositionBind.Y);
        WriteFloat32(writer, vertex.PositionBind.Z);
        writer.WriteUInt8(vertex.InfluenceCount);
        writer.WriteUInt8(static_cast<uint8>(vertex.Region));
        for (usize j = 0; j < AQUATIC_MAX_INFLUENCES; ++j)
        {
            writer.WriteUInt32(vertex.JointIndices[j]);
            WriteFloat32(writer, vertex.Weights[j]);
        }
    }
    return writer.ComputeDigest();
}

struct LandmarkSkinWeights final
{
    uint32 PrimaryJoint = 0;
    uint32 SecondaryJoint = 0;
    float32 PrimaryWeight = 0;
    float32 SecondaryWeight = 0;
};

[[nodiscard]] math::Vector3 SkinLandmarkPoint(const math::Vector3& bindPoint,
                                              foundation::BorrowedView<const math::Affine3> palette,
                                              const LandmarkSkinWeights& skin) noexcept
{
    const math::Vector3 p0 = math::TransformPoint(palette[skin.PrimaryJoint], bindPoint);
    const math::Vector3 p1 = math::TransformPoint(palette[skin.SecondaryJoint], bindPoint);
    return p0 * skin.PrimaryWeight + p1 * skin.SecondaryWeight;
}

[[nodiscard]] float64 QuaternionAngleDelta(const math::Quaternion& first, const math::Quaternion& second) noexcept
{
    const float64 dotAbs = math::Abs(static_cast<float64>(math::Dot(first, second)));
    const float64 clamped = math::Clamp(dotAbs, 0.0, 1.0);
    return 2.0 * math::Atan2(math::Sqrt(math::Max(0.0, 1.0 - clamped * clamped)), clamped);
}
} // namespace

GenerationStatus TryCookAquaticVariant(uint32 variantId,
                                       std::string_view name,
                                       const AquaticShapeParameters& parameters,
                                       AquaticVariantCook& outVariant,
                                       AquaticDiagnostic& outDiagnostic) noexcept
{
    outDiagnostic = {};
    if (variantId == 0)
    {
        outDiagnostic.Issue = AquaticShapeIssue::NonFiniteParameter;
        SetText(outDiagnostic.Message, "Aquatic variant ID must be nonzero.");
        return GenerationStatus::InvalidInput;
    }
    if (ValidateShapeParameters(parameters, outDiagnostic) == false)
    {
        return GenerationStatus::ConstraintFailed;
    }
    AquaticVariantCook candidate;
    candidate.VariantId = variantId;
    if (candidate.Name.Set(name) == false)
    {
        outDiagnostic.Issue = AquaticShapeIssue::NonFiniteParameter;
        SetText(outDiagnostic.Message, "Aquatic variant name exceeds ResourceId capacity.");
        return GenerationStatus::InvalidInput;
    }
    candidate.Parameters = parameters;
    candidate.BoneIds = AQUATIC_BONE_IDS;
    candidate.SocketIds = AQUATIC_SOCKET_IDS;
    BuildLandmarks(parameters, candidate.Landmarks);
    if (BuildVertices(parameters, candidate.Landmarks, candidate.Vertices) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    candidate.RestFinClearanceMetres =
        ComputeMinFinClearance(candidate.Vertices,
                               nullptr,
                               {
                                   candidate.Landmarks[LANDMARK_DORSAL_TIP].PositionBind,
                                   candidate.Landmarks[LANDMARK_PECTORAL_LEFT_TIP].PositionBind,
                                   candidate.Landmarks[LANDMARK_PECTORAL_RIGHT_TIP].PositionBind,
                                   candidate.Landmarks[LANDMARK_TAIL_UPPER_TIP].PositionBind,
                                   candidate.Landmarks[LANDMARK_TAIL_LOWER_TIP].PositionBind,
                               });
    if (candidate.RestFinClearanceMetres < AQUATIC_MIN_FIN_CLEARANCE_METRES)
    {
        outDiagnostic.Issue = AquaticShapeIssue::FinBodyClearanceFailed;
        outDiagnostic.Value = candidate.RestFinClearanceMetres;
        outDiagnostic.MinimumLimit = AQUATIC_MIN_FIN_CLEARANCE_METRES;
        SetText(outDiagnostic.Message, "Fin tip clearance dropped below minimum 0.02 m.");
        return GenerationStatus::ConstraintFailed;
    }
    if (ValidateSkinWeights(candidate.Vertices, outDiagnostic) == false)
    {
        return GenerationStatus::ConstraintFailed;
    }
    if (TryBuildSharedSkeleton(candidate.Skeleton, outDiagnostic) == false)
    {
        return GenerationStatus::ConstraintFailed;
    }
    if (TryBuildIdentitySkinBinding(candidate.Skeleton, candidate.SkinBinding, outDiagnostic) == false)
    {
        return GenerationStatus::ConstraintFailed;
    }
    candidate.Digest = ComputeVariantDigest(candidate);
    outVariant = static_cast<AquaticVariantCook&&>(candidate);
    return GenerationStatus::Success;
}

GenerationStatus TryCookAquaticSwimClip(const animation::Skeleton& sharedSkeleton,
                                        animation::Clip& outClip,
                                        AquaticDiagnostic& outDiagnostic) noexcept
{
    outDiagnostic = {};
    if (sharedSkeleton.IsPrepared() == false)
    {
        outDiagnostic.Issue = AquaticShapeIssue::SkeletonRejected;
        SetText(outDiagnostic.Message, "Cannot cook swim clip for an unprepared skeleton.");
        return GenerationStatus::InvalidInput;
    }
    const foundation::StaticArray<uint64, AQUATIC_TRACK_COUNT> trackIds{{
        AQUATIC_BONE_IDS[JOINT_SPINE],
        AQUATIC_BONE_IDS[JOINT_PEDUNCLE],
        AQUATIC_BONE_IDS[JOINT_CAUDAL],
        AQUATIC_BONE_IDS[JOINT_DORSAL],
        AQUATIC_BONE_IDS[JOINT_PECTORAL_LEFT],
        AQUATIC_BONE_IDS[JOINT_PECTORAL_RIGHT],
    }};
    const foundation::BorrowedView<const animation::SkeletonJointRecord> joints = sharedSkeleton.GetJoints();
    foundation::Array<math::TransformTRS> samples;
    if (samples.TryEnsureCapacity(AQUATIC_SWIM_SAMPLE_COUNT * AQUATIC_TRACK_COUNT) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    for (uint32 sampleIndex = 0; sampleIndex < AQUATIC_SWIM_SAMPLE_COUNT; ++sampleIndex)
    {
        const float64 phase = math::kTau * (static_cast<float64>(sampleIndex) / AQUATIC_SWIM_SAMPLE_COUNT);
        const float64 angles[AQUATIC_TRACK_COUNT]{
            SPINE_YAW_AMPLITUDE_RAD * math::Sin(phase),
            PEDUNCLE_YAW_AMPLITUDE_RAD * math::Sin(phase - PEDUNCLE_PHASE_LAG_RAD),
            CAUDAL_YAW_AMPLITUDE_RAD * math::Sin(phase - CAUDAL_PHASE_LAG_RAD),
            DORSAL_ROLL_AMPLITUDE_RAD * math::Sin(phase),
            PECTORAL_FLAP_AMPLITUDE_RAD * math::Sin(phase),
            -PECTORAL_FLAP_AMPLITUDE_RAD * math::Sin(phase),
        };
        const math::Vector3 axes[AQUATIC_TRACK_COUNT]{
            {0.0F, 1.0F, 0.0F},
            {0.0F, 1.0F, 0.0F},
            {0.0F, 1.0F, 0.0F},
            {0.0F, 0.0F, 1.0F},
            {0.0F, 1.0F, 0.0F},
            {0.0F, 1.0F, 0.0F},
        };
        for (usize track = 0; track < AQUATIC_TRACK_COUNT; ++track)
        {
            math::TransformTRS local = joints[track + 1].RestLocal;
            math::Quaternion rotation;
            if (math::TryFromAxisAngle(axes[track], static_cast<float32>(angles[track]), rotation) !=
                math::MathStatus::Success)
            {
                outDiagnostic.Issue = AquaticShapeIssue::ClipRejected;
                SetText(outDiagnostic.Message, "Failed to build swim keyframe rotation.");
                return GenerationStatus::InvalidInput;
            }
            local.Rotation = rotation;
            if (samples.TryAdd(local) == false)
            {
                return GenerationStatus::OutOfMemory;
            }
        }
    }

    animation::ClipPackage package;
    package.Identity = {AQUATIC_SWIM_CLIP_AUTHORING_ID, AQUATIC_SWIM_CLIP_REVISION};
    package.DurationSeconds = AQUATIC_SWIM_DURATION_SECONDS;
    package.SampleRateHertz = AQUATIC_SWIM_SAMPLE_RATE_HZ;
    package.SampleCount = AQUATIC_SWIM_SAMPLE_COUNT;
    package.WrapMode = animation::ClipWrapMode::Loop;
    package.TrackJointIds = {trackIds.GetData(), trackIds.GetSize()};
    package.Samples = {samples.GetData(), samples.GetSize()};
    package.RootMode = animation::RootMotionMode::None;

    const animation::AnimationStatus status =
        animation::TryPrepareClip(package, sharedSkeleton, animation::ClipLimits{}, outClip);
    if (status != animation::AnimationStatus::Success)
    {
        outDiagnostic.Issue = AquaticShapeIssue::ClipRejected;
        outDiagnostic.Animation = status;
        SetText(outDiagnostic.Message, "Animation rejected the cooked aquatic swim clip.");
        return GenerationStatus::ConstraintFailed;
    }
    return GenerationStatus::Success;
}

GenerationStatus TryEvaluateAquaticSwimLoop(const AquaticVariantCook& variant,
                                            const animation::Clip& swimClip,
                                            uint32 sampleCount,
                                            AquaticSwimEvaluation& outEvaluation,
                                            AquaticDiagnostic& outDiagnostic) noexcept
{
    outDiagnostic = {};
    if (sampleCount == 0 || variant.Skeleton.IsPrepared() == false || variant.SkinBinding.IsPrepared() == false ||
        swimClip.IsPrepared() == false)
    {
        outDiagnostic.Issue = AquaticShapeIssue::ClipRejected;
        SetText(outDiagnostic.Message,
                "Aquatic swim evaluation requires prepared rig, binding, clip and sampleCount > 0.");
        return GenerationStatus::InvalidInput;
    }
    animation::LocalPose localPose;
    animation::ComponentPose componentPose;
    if (animation::TryPrepareLocalPose(variant.Skeleton, localPose) != animation::AnimationStatus::Success ||
        animation::TryPrepareComponentPose(variant.Skeleton, componentPose) != animation::AnimationStatus::Success)
    {
        outDiagnostic.Issue = AquaticShapeIssue::ClipRejected;
        return GenerationStatus::OutOfMemory;
    }
    AquaticSwimEvaluation evaluation;
    if (evaluation.Samples.TryEnsureCapacity(sampleCount) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    foundation::StaticArray<math::Affine3, AQUATIC_BONE_COUNT> palette{};
    foundation::StaticArray<math::Quaternion, AQUATIC_BONE_COUNT> previousRotations{};
    float64 minTailX = 0.0;
    float64 maxTailX = 0.0;
    float64 minFinX = 0.0;
    float64 maxFinX = 0.0;
    bool hasPrevious = false;
    bool isFirst = true;
    const float64 duration = swimClip.GetDurationSeconds();
    for (uint32 i = 0; i < sampleCount; ++i)
    {
        const float64 timeSeconds = duration * (static_cast<float64>(i) / static_cast<float64>(sampleCount));
        animation::AnimationStatus status = animation::TrySampleClip(swimClip, timeSeconds, localPose);
        if (status == animation::AnimationStatus::Success)
        {
            status = animation::TryEvaluateComponentPose(variant.Skeleton, localPose, componentPose);
        }
        if (status == animation::AnimationStatus::Success)
        {
            status = animation::TryComputeSkinningPalette(variant.SkinBinding,
                                                          componentPose,
                                                          {palette.GetData(), palette.GetSize()});
        }
        if (status != animation::AnimationStatus::Success)
        {
            outDiagnostic.Issue = AquaticShapeIssue::ClipRejected;
            outDiagnostic.Animation = status;
            SetText(outDiagnostic.Message, "Failed to evaluate aquatic swim clip pose.");
            return GenerationStatus::ConstraintFailed;
        }
        const foundation::BorrowedView<const math::Affine3> paletteView(palette.GetData(), palette.GetSize());
        const foundation::BorrowedView<const math::TransformTRS> localJoints = localPose.GetJoints();
        float64 maxDelta = 0.0;
        if (hasPrevious == true)
        {
            for (usize bone = 0; bone < AQUATIC_BONE_COUNT; ++bone)
            {
                const float64 delta = QuaternionAngleDelta(previousRotations[bone], localJoints[bone].Rotation);
                if (delta > maxDelta)
                {
                    maxDelta = delta;
                }
            }
        }
        for (usize bone = 0; bone < AQUATIC_BONE_COUNT; ++bone)
        {
            previousRotations[bone] = localJoints[bone].Rotation;
        }
        hasPrevious = true;

        AquaticSwimSample sample;
        sample.TimeSeconds = timeSeconds;
        sample.DorsalTip = SkinLandmarkPoint(variant.Landmarks[LANDMARK_DORSAL_TIP].PositionBind,
                                             paletteView,
                                             {static_cast<uint32>(JOINT_ROOT),
                                              static_cast<uint32>(JOINT_DORSAL),
                                              DORSAL_TIP_WEIGHT_ROOT,
                                              DORSAL_TIP_WEIGHT_DORSAL});
        sample.PectoralLeftTip = SkinLandmarkPoint(variant.Landmarks[LANDMARK_PECTORAL_LEFT_TIP].PositionBind,
                                                   paletteView,
                                                   {static_cast<uint32>(JOINT_ROOT),
                                                    static_cast<uint32>(JOINT_PECTORAL_LEFT),
                                                    PECTORAL_WEIGHT_ROOT,
                                                    PECTORAL_WEIGHT_FIN});
        sample.PectoralRightTip = SkinLandmarkPoint(variant.Landmarks[LANDMARK_PECTORAL_RIGHT_TIP].PositionBind,
                                                    paletteView,
                                                    {static_cast<uint32>(JOINT_ROOT),
                                                     static_cast<uint32>(JOINT_PECTORAL_RIGHT),
                                                     PECTORAL_WEIGHT_ROOT,
                                                     PECTORAL_WEIGHT_FIN});
        sample.TailUpperTip = SkinLandmarkPoint(variant.Landmarks[LANDMARK_TAIL_UPPER_TIP].PositionBind,
                                                paletteView,
                                                {static_cast<uint32>(JOINT_PEDUNCLE),
                                                 static_cast<uint32>(JOINT_CAUDAL),
                                                 TAIL_WEIGHT_PEDUNCLE,
                                                 TAIL_WEIGHT_CAUDAL});
        sample.TailLowerTip = SkinLandmarkPoint(variant.Landmarks[LANDMARK_TAIL_LOWER_TIP].PositionBind,
                                                paletteView,
                                                {static_cast<uint32>(JOINT_PEDUNCLE),
                                                 static_cast<uint32>(JOINT_CAUDAL),
                                                 TAIL_WEIGHT_PEDUNCLE,
                                                 TAIL_WEIGHT_CAUDAL});

        sample.LocalTwistDeltaRadians = maxDelta;
        sample.BodyToFinClearanceMetres = ComputeMinFinClearance(variant.Vertices,
                                                                 &paletteView,
                                                                 {sample.DorsalTip,
                                                                  sample.PectoralLeftTip,
                                                                  sample.PectoralRightTip,
                                                                  sample.TailUpperTip,
                                                                  sample.TailLowerTip});
        if (maxDelta > AQUATIC_MAX_TWIST_STEP_RADIANS)
        {
            outDiagnostic.Issue = AquaticShapeIssue::TwistDiscontinuity;
            outDiagnostic.Value = maxDelta;
            outDiagnostic.MaximumLimit = AQUATIC_MAX_TWIST_STEP_RADIANS;
            SetText(outDiagnostic.Message, "Local bone twist step exceeded continuity limit.");
            return GenerationStatus::ConstraintFailed;
        }
        if (sample.BodyToFinClearanceMetres < AQUATIC_MIN_FIN_CLEARANCE_METRES)
        {
            outDiagnostic.Issue = AquaticShapeIssue::FinBodyClearanceFailed;
            outDiagnostic.Value = sample.BodyToFinClearanceMetres;
            outDiagnostic.MinimumLimit = AQUATIC_MIN_FIN_CLEARANCE_METRES;
            SetText(outDiagnostic.Message, "Animated body-to-fin clearance fell below 0.02 m.");
            return GenerationStatus::ConstraintFailed;
        }
        if (isFirst == true)
        {
            evaluation.MinBodyToFinClearanceMetres = sample.BodyToFinClearanceMetres;
            minTailX = static_cast<float64>(sample.TailUpperTip.X);
            maxTailX = static_cast<float64>(sample.TailUpperTip.X);
            minFinX = static_cast<float64>(sample.PectoralLeftTip.X);
            maxFinX = static_cast<float64>(sample.PectoralLeftTip.X);
            isFirst = false;
        }
        else
        {
            if (sample.BodyToFinClearanceMetres < evaluation.MinBodyToFinClearanceMetres)
            {
                evaluation.MinBodyToFinClearanceMetres = sample.BodyToFinClearanceMetres;
            }
            const float64 tailX = static_cast<float64>(sample.TailUpperTip.X);
            const float64 finX = static_cast<float64>(sample.PectoralLeftTip.X);
            if (tailX < minTailX)
            {
                minTailX = tailX;
            }
            if (tailX > maxTailX)
            {
                maxTailX = tailX;
            }
            if (finX < minFinX)
            {
                minFinX = finX;
            }
            if (finX > maxFinX)
            {
                maxFinX = finX;
            }
        }
        if (sample.LocalTwistDeltaRadians > evaluation.MaxTwistDeltaRadians)
        {
            evaluation.MaxTwistDeltaRadians = sample.LocalTwistDeltaRadians;
        }
        if (evaluation.Samples.TryAdd(sample) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
    }
    evaluation.TailSweepMetres = maxTailX - minTailX;
    evaluation.FinSweepMetres = maxFinX - minFinX;
    outEvaluation = static_cast<AquaticSwimEvaluation&&>(evaluation);
    return GenerationStatus::Success;
}

GenerationStatus TryCompareAquaticVariants(const AquaticVariantCook& first,
                                           const AquaticVariantCook& second,
                                           const animation::Clip& swimClip,
                                           uint32 sampleCount,
                                           AquaticVariantComparison& outComparison,
                                           AquaticDiagnostic& outDiagnostic) noexcept
{
    AquaticSwimEvaluation firstEvaluation;
    AquaticSwimEvaluation secondEvaluation;
    GenerationStatus status = TryEvaluateAquaticSwimLoop(first, swimClip, sampleCount, firstEvaluation, outDiagnostic);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    status = TryEvaluateAquaticSwimLoop(second, swimClip, sampleCount, secondEvaluation, outDiagnostic);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    bool hasMatchingContract = first.Skeleton.GetCompatibility() == second.Skeleton.GetCompatibility();
    for (usize i = 0; i < AQUATIC_BONE_COUNT; ++i)
    {
        if (first.BoneIds[i] != second.BoneIds[i])
        {
            hasMatchingContract = false;
        }
    }
    for (usize i = 0; i < AQUATIC_SOCKET_COUNT; ++i)
    {
        if (first.SocketIds[i] != second.SocketIds[i])
        {
            hasMatchingContract = false;
        }
    }
    AquaticVariantComparison comparison;
    comparison.HasMatchingRigContract = hasMatchingContract;
    comparison.PeakTwistDeltaRadians = firstEvaluation.MaxTwistDeltaRadians > secondEvaluation.MaxTwistDeltaRadians
                                           ? firstEvaluation.MaxTwistDeltaRadians
                                           : secondEvaluation.MaxTwistDeltaRadians;
    comparison.MinBodyToFinClearanceMetres =
        firstEvaluation.MinBodyToFinClearanceMetres < secondEvaluation.MinBodyToFinClearanceMetres
            ? firstEvaluation.MinBodyToFinClearanceMetres
            : secondEvaluation.MinBodyToFinClearanceMetres;
    for (usize i = 0; i < firstEvaluation.Samples.GetSize(); ++i)
    {
        const float64 tailDiff =
            DistancePoint(firstEvaluation.Samples[i].TailUpperTip, secondEvaluation.Samples[i].TailUpperTip);
        const float64 finDiff =
            DistancePoint(firstEvaluation.Samples[i].PectoralLeftTip, secondEvaluation.Samples[i].PectoralLeftTip);
        if (tailDiff > comparison.MaxTailTrajectoryDifferenceMetres)
        {
            comparison.MaxTailTrajectoryDifferenceMetres = tailDiff;
        }
        if (finDiff > comparison.MaxFinTrajectoryDifferenceMetres)
        {
            comparison.MaxFinTrajectoryDifferenceMetres = finDiff;
        }
    }
    outComparison = comparison;
    return GenerationStatus::Success;
}

GenerationStatus TryWriteAquaticVariantBinary(const AquaticVariantCook& variant,
                                              GenerationByteWriter& outWriter) noexcept
{
    outWriter.Clear();
    outWriter.WriteUInt32(AQUATIC_BINARY_MAGIC);
    outWriter.WriteUInt32(AQUATIC_BINARY_VERSION);
    outWriter.WriteUInt32(variant.VariantId);
    outWriter.WriteUInt16(static_cast<uint16>(variant.Name.Length));
    for (usize i = 0; i < variant.Name.Length; ++i)
    {
        outWriter.WriteUInt8(static_cast<uint8>(variant.Name.Data[i]));
    }
    WriteFloat64(outWriter, variant.Parameters.BodyLengthMetres);
    WriteFloat64(outWriter, variant.Parameters.BodyDepthMetres);
    WriteFloat64(outWriter, variant.Parameters.BodyWidthMetres);
    WriteFloat64(outWriter, variant.Parameters.DorsalFinHeightMetres);
    WriteFloat64(outWriter, variant.Parameters.PectoralFinSpanMetres);
    WriteFloat64(outWriter, variant.Parameters.TailFinHeightMetres);
    outWriter.WriteDigest(variant.Digest);
    return outWriter.HasFailed() ? GenerationStatus::OutOfMemory : GenerationStatus::Success;
}

GenerationStatus TryReadAquaticVariantBinary(foundation::BorrowedView<const uint8> bytes,
                                             AquaticVariantCook& outVariant,
                                             AquaticDiagnostic& outDiagnostic) noexcept
{
    outDiagnostic = {};
    GenerationByteReader reader(bytes);
    const uint32 magic = reader.ReadUInt32();
    const uint32 version = reader.ReadUInt32();
    if (reader.HasFailed() || magic != AQUATIC_BINARY_MAGIC || version != AQUATIC_BINARY_VERSION)
    {
        outDiagnostic.Issue = AquaticShapeIssue::NonFiniteParameter;
        SetText(outDiagnostic.Message, "Invalid aquatic variant binary header.");
        return GenerationStatus::InvalidInput;
    }
    const uint32 variantId = reader.ReadUInt32();
    const uint16 nameLength = reader.ReadUInt16();
    if (reader.HasFailed() || nameLength > MAX_RESOURCE_ID_BYTES)
    {
        outDiagnostic.Issue = AquaticShapeIssue::NonFiniteParameter;
        SetText(outDiagnostic.Message, "Invalid aquatic variant name length.");
        return GenerationStatus::InvalidInput;
    }
    char nameBuffer[MAX_RESOURCE_ID_BYTES + 1]{};
    for (uint16 i = 0; i < nameLength; ++i)
    {
        nameBuffer[i] = static_cast<char>(reader.ReadUInt8());
    }
    AquaticShapeParameters parameters;
    parameters.BodyLengthMetres = ReadFloat64(reader);
    parameters.BodyDepthMetres = ReadFloat64(reader);
    parameters.BodyWidthMetres = ReadFloat64(reader);
    parameters.DorsalFinHeightMetres = ReadFloat64(reader);
    parameters.PectoralFinSpanMetres = ReadFloat64(reader);
    parameters.TailFinHeightMetres = ReadFloat64(reader);
    const GenerationDigest expectedDigest = reader.ReadDigest();
    if (reader.HasFailed() || reader.IsAtEnd() == false)
    {
        outDiagnostic.Issue = AquaticShapeIssue::NonFiniteParameter;
        SetText(outDiagnostic.Message, "Truncated or trailing bytes in aquatic variant record.");
        return GenerationStatus::InvalidInput;
    }
    AquaticVariantCook rebuilt;
    const GenerationStatus status =
        TryCookAquaticVariant(variantId, std::string_view(nameBuffer, nameLength), parameters, rebuilt, outDiagnostic);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    if (rebuilt.Digest != expectedDigest)
    {
        outDiagnostic.Issue = AquaticShapeIssue::SkinWeightInvalid;
        SetText(outDiagnostic.Message, "Aquatic variant digest mismatch after deterministic recook.");
        return GenerationStatus::InvalidInput;
    }
    outVariant = static_cast<AquaticVariantCook&&>(rebuilt);
    return GenerationStatus::Success;
}
} // namespace ludus::content::procedural
