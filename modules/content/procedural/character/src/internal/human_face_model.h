#pragma once

#include "human_body_cook.h"

#include <ludus/foundation/base/core.h>

#include <ludus/content/procedural/character/human_face.h>

// Private H2 face model shared by the parser, the identity and pose test kernels and failure diagnosis. Each stage's
// parameters are the canonical encoding of this model, so a kernel evaluates exactly what the cook validated. The
// identity stage encodes the identity part alone; expression shapes, correctives involving an expression and pose
// tests reach only the pose test stage. Contract: docs/architecture/human-character-generation.md#h2-facial-identity.

namespace ludus::content::procedural::human
{
/// Controls and expressions in one array: identity controls first, then expressions.
inline constexpr usize MAX_FACE_CONTROLS = MAX_HUMAN_FACE_CONTROLS + MAX_HUMAN_FACE_EXPRESSIONS;
/// Named surface vertices measured by the face: nose tip, left jaw, right jaw.
inline constexpr usize FACE_MEASUREMENT_VERTEX_COUNT = 3;
inline constexpr usize NOSE_TIP_VERTEX = 0;
inline constexpr usize LEFT_JAW_VERTEX = 1;
inline constexpr usize RIGHT_JAW_VERTEX = 2;
/// Most features one check names: a lid, its globe and two canthi.
inline constexpr usize MAX_CHECK_FEATURES = 4;

/// Whether a pair of lids or the lips must touch (Closed) or part (Open) in a pose; Any skips the state check.
enum class FaceOpening : uint8
{
    Any,
    Closed,
    Open,
};

/// A named feature: neutral position and the surface vertices whose centroid anchors it.
struct FaceFeature final
{
    Vector3d Position;
    StaticArray<uint32, MAX_HUMAN_FACE_ATTACHMENT_VERTICES> Attachment{};
    usize AttachmentCount = 0;
};

/// Control and expression values in FaceModel::Controls order.
using FaceValues = StaticArray<float64, MAX_FACE_CONTROLS>;

/// A declared test pose with the lid and lip states it must reach.
struct FacePoseTest final
{
    ResourceId Id;
    FaceValues Weights{};
    FaceOpening Lids = FaceOpening::Any;
    FaceOpening Lips = FaceOpening::Any;
};

/// Declared limits of a shaped face.
struct FaceTolerances final
{
    float64 MaximumOffset = 0;
    float64 MaximumTransitionOffset = 0;
    float64 MinimumAreaRatio = 0;
    float64 MaximumAreaRatio = 0;
    float64 MinimumNormalAlignment = 0;
    float64 MaximumTransitionStretch = 0;
    float64 LidContact = 0;
    float64 LipContact = 0;
    float64 MinimumLidClearance = 0;
    float64 MaximumLidClearance = 0;
    float64 MinimumTeethClearance = 0;
    float64 MaximumAnchorDrift = 0;
};

/// A validated family and face manifest. Targets use GuideBegin and GuideEnd for their feature offsets.
struct FaceModel final
{
    foundation::Array<Vector3d> Points;
    foundation::Array<Triangle> Faces;
    foundation::Array<uint32> Neck;
    foundation::Array<uint32> Region;
    foundation::Array<uint32> Transition;
    StaticArray<FaceFeature, HUMAN_FACE_FEATURE_COUNT> Features{};
    StaticArray<uint32, FACE_MEASUREMENT_VERTEX_COUNT> MeasurementVertices{};
    GenerationDigest Topology;
    GenerationDigest Positions;
    /// Identity controls in `controlOrder`, then expressions in `expressionOrder`.
    foundation::Array<BodyControl> Controls;
    usize IdentityCount = 0;
    foundation::Array<BodyShape> Targets;
    foundation::Array<BodyShape> Correctives;
    foundation::Array<ShapeOffset> VertexOffsets;
    foundation::Array<ShapeOffset> FeatureOffsets;
    foundation::Array<FacePoseTest> PoseTests;
    FaceTolerances Tolerances;
    ResourceId Face;
    uint64 Revision = 0;
};

/// A parsed recipe or pose: values in FaceModel::Controls order and which entries the document set.
struct FaceRequest final
{
    FaceValues Values{};
    StaticArray<bool, MAX_FACE_CONTROLS> IsExplicit{};
};

/// The shaped surface, features and the weights that produced them.
struct FaceSurface final
{
    foundation::Array<Vector3d> Points;
    foundation::Array<Vector3d> Features;
    StaticArray<float64, MAX_HUMAN_FACE_TARGETS> TargetWeights{};
    StaticArray<float64, MAX_HUMAN_FACE_CORRECTIVES> CorrectiveWeights{};
};

/// The first check a shaped face failed.
struct FaceFailure final
{
    HumanFaceIssue Issue = HumanFaceIssue::None;
    uint32 Element = 0;
    uint32 OtherElement = 0;
    float64 Value = 0;
    float64 Limit = 0;
};

/// The `face.json` name of a feature in HumanFaceFeature order.
std::string_view GetFeatureName(usize feature) noexcept;
/// Whether a control index names an expression.
LUDUS_INLINE bool IsExpression(const FaceModel& model, usize control) noexcept
{
    return control >= model.IdentityCount;
}

/// Parse face.json and face-targets.json against a validated family. Fills outReport on a domain failure.
GenerationStatus TryReadFace(Input face,
                             Input targets,
                             const FamilyModel& family,
                             FaceModel& outModel,
                             HumanFaceReport& outReport) noexcept;
/// Parse a recipe (`controls`) or a pose (`expressions`) against the face. Fills outReport on a domain failure.
GenerationStatus TryReadFaceRequest(Input request,
                                    HumanFaceDocument document,
                                    const FaceModel& model,
                                    FaceRequest& outRequest,
                                    HumanFaceReport& outReport) noexcept;
/// Copy the identity part of a model: identity controls and targets, correctives between identity targets, no pose
/// tests. False on allocation failure.
bool TryCopyIdentity(const FaceModel& model, FaceModel& outIdentity) noexcept;

/// Write stage parameters: the geometry, every control with its value, shapes, pose tests and tolerances.
void WriteFaceParameters(const FaceModel& model, const FaceValues& values, GenerationByteWriter& outWriter) noexcept;
/// Decode WriteFaceParameters; false for malformed or inconsistent bytes.
bool TryDecodeFaceParameters(Input parameters, FaceModel& outModel, FaceValues& outValues) noexcept;

/// Apply every target and corrective in declared order; false on allocation failure.
bool TryEvaluateFace(const FaceModel& model, const FaceValues& values, FaceSurface& outSurface) noexcept;
/// Measurements reconstructed from a shaped face.
HumanFaceMeasurements MeasureFace(const FaceModel& model, const FaceSurface& surface) noexcept;
/// Check a shaped face against the declared tolerances and the expected lid and lip states, reporting the first
/// failure. neutralPairs are the intersecting triangle pairs of the neutral mesh. False on allocation failure.
/// Optional turned points have the same vertex order and size as the local surface.
bool TryCheckFace(const FaceModel& model,
                  const FaceSurface& surface,
                  const foundation::Array<uint64>& neutralPairs,
                  FaceOpening lids,
                  FaceOpening lips,
                  HumanFaceQuality& outQuality,
                  FaceFailure& outFailure,
                  const foundation::Array<Vector3d>* turnedPointsOrNull = nullptr) noexcept;
/// The two controls or expressions whose weighted displacements contribute most to a failed element, or NO_INDEX.
void RankFaceContributions(const FaceModel& model,
                           const FaceSurface& surface,
                           const FaceFailure& failure,
                           uint32& outFirst,
                           uint32& outSecond) noexcept;

/// Parsed inputs shared by the face cook, transient poses and the H3 appearance cook.
struct FaceInputs final
{
    BodyRequest Body;
    bool HasBody = false;
    FaceModel Model;
    FaceValues Identity{};
};

/// Read both recipes against one family without evaluating the surface before the cache lookup.
GenerationStatus
TryReadFacePlan(const HumanFaceInputs& inputs, FaceInputs& outInputs, HumanFaceReport& outReport) noexcept;
/// Bind facial features and offsets to the H1 geometry, taking ownership of its points.
GenerationStatus TryBindFace(BodySurface&& surface, FaceModel& inoutModel) noexcept;
/// Validate and reconstruct the model for a transient pose or a downstream consumer of an accepted identity.
GenerationStatus
TryReadFaceInputs(const HumanFaceInputs& inputs, FaceInputs& outInputs, HumanFaceReport& outReport) noexcept;
/// SHA-256 of positions encoded like the family's positionsSha256; zero on allocation failure.
GenerationDigest DigestPositions(const foundation::Array<Vector3d>& points) noexcept;
/// The identity values with the expression slots of expressions. Both are full control arrays in controlOrder then
/// expressionOrder; only the slot ranges differ.
FaceValues WithExpressions(const FaceModel& model, const FaceValues& identity, const FaceValues& expressions) noexcept;
} // namespace ludus::content::procedural::human
