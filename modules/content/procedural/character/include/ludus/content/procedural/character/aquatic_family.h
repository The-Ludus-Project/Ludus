#pragma once

// Parametric aquatic character family generator sharing one animation rig,
// stable bone and socket identities, skin-weight validation and a short swim
// loop contract across shape variants (Generation P3).
// Contract: docs/architecture/procedural-content-generation.md#p3-character-families-and-chassis-assembly.

// Thanks to the authors of "Procedural Fish Modeling",
// https://graphics.csie.ntust.edu.tw/pub/ProceduralFish/index.html, for the
// lateral-reference parameterization of body depth and fin proportions, and to
// Xiaoyuan Tu and Demetri Terzopoulos, "Artificial Fishes: Physics, Locomotion,
// Perception, Behavior", SIGGRAPH 1994, https://doi.org/10.1145/192161.192170,
// for separating body geometry from locomotion.

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <ludus/animation/clip.hpp>
#include <ludus/animation/skeleton.hpp>
#include <ludus/animation/skin_binding.hpp>
#include <ludus/animation/status.hpp>
#include <ludus/content/content.h>
#include <ludus/content/procedural/core/generation_bytes.h>
#include <ludus/content/procedural/core/generation_trace.h>

#include <string_view>

namespace ludus::content::procedural
{
/// Number of bones in the shared aquatic skeleton.
inline constexpr usize AQUATIC_BONE_COUNT = 7;
/// Number of stable sockets exposed by the aquatic family.
inline constexpr usize AQUATIC_SOCKET_COUNT = 4;
/// Number of named body and fin landmarks generated for every variant.
inline constexpr usize AQUATIC_LANDMARK_COUNT = 11;
/// Maximum bone influences per skin vertex in the aquatic fixture.
inline constexpr usize AQUATIC_MAX_INFLUENCES = 4;
/// Magic tag (`LAQF`) for serialized aquatic variant records.
inline constexpr uint32 AQUATIC_BINARY_MAGIC = 0x4C415146;
/// Version tag for serialized aquatic variant records.
inline constexpr uint32 AQUATIC_BINARY_VERSION = 1;
/// Duration of the shared swim loop clip in seconds.
inline constexpr foundation::float64 AQUATIC_SWIM_DURATION_SECONDS = 1.0;
/// Sample rate of the shared swim loop clip in hertz.
inline constexpr foundation::float64 AQUATIC_SWIM_SAMPLE_RATE_HZ = 24.0;
/// Maximum accepted twist step between consecutive swim samples, in radians.
inline constexpr foundation::float64 AQUATIC_MAX_TWIST_STEP_RADIANS = 0.65;
/// Smallest tolerated sum-of-weights deviation from one.
inline constexpr foundation::float64 AQUATIC_WEIGHT_TOLERANCE = 1e-5;
/// Smallest admitted body-to-fin clearance across rest and swim motion, in metres.
inline constexpr foundation::float64 AQUATIC_MIN_FIN_CLEARANCE_METRES = 0.02;

/// Admissible lower and upper limits for procedural aquatic shape parameters (metres).
inline constexpr foundation::float64 AQUATIC_MIN_BODY_LENGTH_METRES = 0.55;
/// Maximum admitted aquatic body length in metres.
inline constexpr foundation::float64 AQUATIC_MAX_BODY_LENGTH_METRES = 1.15;
/// Minimum admitted aquatic body depth in metres.
inline constexpr foundation::float64 AQUATIC_MIN_BODY_DEPTH_METRES = 0.14;
/// Maximum admitted aquatic body depth in metres.
inline constexpr foundation::float64 AQUATIC_MAX_BODY_DEPTH_METRES = 0.42;
/// Minimum admitted aquatic body width in metres.
inline constexpr foundation::float64 AQUATIC_MIN_BODY_WIDTH_METRES = 0.09;
/// Maximum admitted aquatic body width in metres.
inline constexpr foundation::float64 AQUATIC_MAX_BODY_WIDTH_METRES = 0.26;
/// Minimum admitted dorsal fin height in metres.
inline constexpr foundation::float64 AQUATIC_MIN_DORSAL_FIN_HEIGHT_METRES = 0.07;
/// Maximum admitted dorsal fin height in metres.
inline constexpr foundation::float64 AQUATIC_MAX_DORSAL_FIN_HEIGHT_METRES = 0.26;
/// Minimum admitted pectoral fin span in metres.
inline constexpr foundation::float64 AQUATIC_MIN_PECTORAL_SPAN_METRES = 0.09;
/// Maximum admitted pectoral fin span in metres.
inline constexpr foundation::float64 AQUATIC_MAX_PECTORAL_SPAN_METRES = 0.30;
/// Minimum admitted tail fin height in metres.
inline constexpr foundation::float64 AQUATIC_MIN_TAIL_HEIGHT_METRES = 0.14;
/// Maximum admitted tail fin height in metres.
inline constexpr foundation::float64 AQUATIC_MAX_TAIL_HEIGHT_METRES = 0.46;

/// Default body length for a neutral aquatic character, in metres.
inline constexpr foundation::float64 AQUATIC_DEFAULT_BODY_LENGTH_METRES = 0.80;
/// Default body depth for a neutral aquatic character, in metres.
inline constexpr foundation::float64 AQUATIC_DEFAULT_BODY_DEPTH_METRES = 0.22;
/// Default body width for a neutral aquatic character, in metres.
inline constexpr foundation::float64 AQUATIC_DEFAULT_BODY_WIDTH_METRES = 0.14;
/// Default dorsal fin height for a neutral aquatic character, in metres.
inline constexpr foundation::float64 AQUATIC_DEFAULT_DORSAL_FIN_HEIGHT_METRES = 0.13;
/// Default pectoral fin span for a neutral aquatic character, in metres.
inline constexpr foundation::float64 AQUATIC_DEFAULT_PECTORAL_SPAN_METRES = 0.16;
/// Default tail fin height for a neutral aquatic character, in metres.
inline constexpr foundation::float64 AQUATIC_DEFAULT_TAIL_HEIGHT_METRES = 0.26;

/// Stable nonzero bone IDs shared by every aquatic variant.
inline constexpr foundation::StaticArray<uint64, AQUATIC_BONE_COUNT> AQUATIC_BONE_IDS{{
    100, // root
    101, // spine_mid
    102, // peduncle
    103, // caudal_tip
    104, // dorsal_fin
    105, // pectoral_left
    106, // pectoral_right
}};

/// Stable nonzero socket IDs shared by every aquatic variant.
inline constexpr foundation::StaticArray<uint64, AQUATIC_SOCKET_COUNT> AQUATIC_SOCKET_IDS{{
    200, // dorsal_mount
    201, // pectoral_left_mount
    202, // pectoral_right_mount
    203, // harness_mount
}};

/// @brief Named body and fin landmarks driven by the lateral reference generator.
enum class AquaticLandmarkKind : uint8
{
    /// Anterior snout tip (+Z).
    Snout,
    /// Dorsal fin root along the spine.
    DorsalBase,
    /// Dorsal fin apex (+Y).
    DorsalTip,
    /// Left pectoral fin root (+X).
    PectoralLeftBase,
    /// Left pectoral fin tip (+X).
    PectoralLeftTip,
    /// Right pectoral fin root (-X).
    PectoralRightBase,
    /// Right pectoral fin tip (-X).
    PectoralRightTip,
    /// Tail peduncle hinge (-Z).
    TailBase,
    /// Upper caudal fin lobe tip.
    TailUpperTip,
    /// Lower caudal fin lobe tip.
    TailLowerTip,
    /// Ventral belly nadir (-Y).
    Belly,
};

/// @brief Structural region tag for generated aquatic skin vertices.
enum class AquaticSkinRegion : uint8
{
    /// Lateral body hull.
    Body,
    /// Dorsal fin blade.
    DorsalFin,
    /// Left pectoral fin blade.
    PectoralLeft,
    /// Right pectoral fin blade.
    PectoralRight,
    /// Caudal tail fin blade.
    CaudalFin,
};

/// @brief Authored shape parameters for one aquatic character variant, all in metres.
struct AquaticShapeParameters final
{
    /// Nose-to-peduncle body length in metres.
    foundation::float64 BodyLengthMetres = AQUATIC_DEFAULT_BODY_LENGTH_METRES;
    /// Maximum vertical body depth in metres.
    foundation::float64 BodyDepthMetres = AQUATIC_DEFAULT_BODY_DEPTH_METRES;
    /// Maximum lateral body thickness in metres.
    foundation::float64 BodyWidthMetres = AQUATIC_DEFAULT_BODY_WIDTH_METRES;
    /// Dorsal fin height above the spine ridge in metres.
    foundation::float64 DorsalFinHeightMetres = AQUATIC_DEFAULT_DORSAL_FIN_HEIGHT_METRES;
    /// Lateral span of each pectoral fin in metres.
    foundation::float64 PectoralFinSpanMetres = AQUATIC_DEFAULT_PECTORAL_SPAN_METRES;
    /// Full tip-to-tip vertical height of the caudal fin in metres.
    foundation::float64 TailFinHeightMetres = AQUATIC_DEFAULT_TAIL_HEIGHT_METRES;
};

/// @brief One named landmark evaluated in component bind space.
struct AquaticLandmark final
{
    /// Semantic landmark identifier.
    AquaticLandmarkKind Kind = AquaticLandmarkKind::Snout;
    /// Position in component bind space (metres, right-handed +Y up, +Z forward).
    foundation::math::Vector3 PositionBind;
};

/// @brief One skinned vertex with bounded bone influences and region ownership.
struct AquaticSkinVertex final
{
    /// Vertex position in bind space (metres).
    foundation::math::Vector3 PositionBind;
    /// Number of valid entries in JointIndices and Weights (1..AQUATIC_MAX_INFLUENCES).
    uint8 InfluenceCount = 0;
    /// Region label for clearance and trajectory inspection.
    AquaticSkinRegion Region = AquaticSkinRegion::Body;
    /// Joint indices into the shared skeleton.
    foundation::StaticArray<uint32, AQUATIC_MAX_INFLUENCES> JointIndices{};
    /// Normalized positive blend weights summing to one.
    foundation::StaticArray<foundation::float32, AQUATIC_MAX_INFLUENCES> Weights{};
};

/// @brief Reason an aquatic variant cook or swim evaluation failed.
enum class AquaticShapeIssue : uint8
{
    /// Accepted with no errors.
    None,
    /// At least one parameter is NaN or infinite.
    NonFiniteParameter,
    /// BodyLengthMetres lies outside [AQUATIC_MIN_BODY_LENGTH_METRES, AQUATIC_MAX_BODY_LENGTH_METRES].
    BodyLengthOutOfRange,
    /// BodyDepthMetres lies outside [AQUATIC_MIN_BODY_DEPTH_METRES, AQUATIC_MAX_BODY_DEPTH_METRES].
    BodyDepthOutOfRange,
    /// BodyWidthMetres lies outside [AQUATIC_MIN_BODY_WIDTH_METRES, AQUATIC_MAX_BODY_WIDTH_METRES].
    BodyWidthOutOfRange,
    /// DorsalFinHeightMetres lies outside [AQUATIC_MIN_DORSAL_FIN_HEIGHT_METRES, AQUATIC_MAX_DORSAL_FIN_HEIGHT_METRES].
    DorsalFinOutOfRange,
    /// PectoralFinSpanMetres lies outside [AQUATIC_MIN_PECTORAL_SPAN_METRES, AQUATIC_MAX_PECTORAL_SPAN_METRES].
    PectoralFinOutOfRange,
    /// TailFinHeightMetres lies outside [AQUATIC_MIN_TAIL_HEIGHT_METRES, AQUATIC_MAX_TAIL_HEIGHT_METRES].
    TailFinOutOfRange,
    /// Body-to-fin clearance dropped below AQUATIC_MIN_FIN_CLEARANCE_METRES.
    FinBodyClearanceFailed,
    /// Skin weights failed normalization or influence-count bounds.
    SkinWeightInvalid,
    /// Animation rejected the shared skeleton.
    SkeletonRejected,
    /// Animation rejected the variant's skin binding.
    BindingRejected,
    /// Animation rejected or could not sample the shared swim clip.
    ClipRejected,
    /// Adjacent swim samples exceeded AQUATIC_MAX_TWIST_STEP_RADIANS.
    TwistDiscontinuity,
};

/// @brief Explains an aquatic shape or swim rejection, naming the limit and value.
struct AquaticDiagnostic final
{
    /// Failure classification.
    AquaticShapeIssue Issue = AquaticShapeIssue::None;
    /// Measured offending value.
    foundation::float64 Value = 0;
    /// Admissible lower bound (when range-related).
    foundation::float64 MinimumLimit = 0;
    /// Admissible upper bound (when range-related).
    foundation::float64 MaximumLimit = 0;
    /// Animation status when SkeletonRejected, BindingRejected or ClipRejected.
    animation::AnimationStatus Animation = animation::AnimationStatus::Success;
    /// Actionable message naming the violated limit and repair guidance.
    MessageText Message;
};

/// @brief Cooked immutable aquatic variant bound to the shared skeleton. Move-only.
struct AquaticVariantCook final
{
    /// Persistent variant ID.
    uint32 VariantId = 0;
    /// Human-readable variant name.
    ResourceId Name;
    /// Shape parameters that produced this variant.
    AquaticShapeParameters Parameters;
    /// Named body and fin landmarks in canonical AquaticLandmarkKind order.
    foundation::StaticArray<AquaticLandmark, AQUATIC_LANDMARK_COUNT> Landmarks{};
    /// Shared stable bone IDs.
    foundation::StaticArray<uint64, AQUATIC_BONE_COUNT> BoneIds = AQUATIC_BONE_IDS;
    /// Shared stable socket IDs.
    foundation::StaticArray<uint64, AQUATIC_SOCKET_COUNT> SocketIds = AQUATIC_SOCKET_IDS;
    /// Shared validated animation skeleton.
    animation::Skeleton Skeleton;
    /// Validated skin binding matching Skeleton.
    animation::SkinBinding SkinBinding;
    /// Generated skinned mesh vertices for body and fins.
    foundation::Array<AquaticSkinVertex> Vertices;
    /// Minimum rest-pose clearance between fin tips and body surface, in metres.
    foundation::float64 RestFinClearanceMetres = 0;
    /// Canonical SHA-256 digest of parameters, landmarks, bone/socket IDs and vertices.
    GenerationDigest Digest;
};

/// @brief Evaluated landmark positions and continuity metrics at one swim clip timestamp.
struct AquaticSwimSample final
{
    /// Clip time in seconds.
    foundation::float64 TimeSeconds = 0;
    /// Skinned dorsal fin tip position (metres).
    foundation::math::Vector3 DorsalTip;
    /// Skinned left pectoral fin tip position (metres).
    foundation::math::Vector3 PectoralLeftTip;
    /// Skinned right pectoral fin tip position (metres).
    foundation::math::Vector3 PectoralRightTip;
    /// Skinned caudal tail upper tip position (metres).
    foundation::math::Vector3 TailUpperTip;
    /// Skinned caudal tail lower tip position (metres).
    foundation::math::Vector3 TailLowerTip;
    /// Largest local bone rotation step from the previous sample, in radians.
    foundation::float64 LocalTwistDeltaRadians = 0;
    /// Minimum distance from any fin tip landmark to the lateral body hull, in metres.
    foundation::float64 BodyToFinClearanceMetres = 0;
};

/// @brief Full swim loop evaluation across matched clip times for one variant.
struct AquaticSwimEvaluation final
{
    /// Matched samples across [0, AQUATIC_SWIM_DURATION_SECONDS).
    foundation::Array<AquaticSwimSample> Samples;
    /// Peak local twist step across all samples, in radians.
    foundation::float64 MaxTwistDeltaRadians = 0;
    /// Minimum body-to-fin clearance across all samples, in metres.
    foundation::float64 MinBodyToFinClearanceMetres = 0;
    /// Lateral X sweep range of the tail tips across the loop, in metres.
    foundation::float64 TailSweepMetres = 0;
    /// Lateral/vertical sweep range of the pectoral fin tips across the loop, in metres.
    foundation::float64 FinSweepMetres = 0;
};

/// @brief Comparison report between two cooked variants sharing one skeleton and swim loop.
struct AquaticVariantComparison final
{
    /// Whether both variants share identical bone IDs, socket IDs and skeleton compatibility.
    bool HasMatchingRigContract = false;
    /// Maximum tail tip trajectory separation at matched times, in metres.
    foundation::float64 MaxTailTrajectoryDifferenceMetres = 0;
    /// Maximum pectoral fin tip trajectory separation at matched times, in metres.
    foundation::float64 MaxFinTrajectoryDifferenceMetres = 0;
    /// Peak local twist delta observed across both variants, in radians.
    foundation::float64 PeakTwistDeltaRadians = 0;
    /// Minimum body-to-fin clearance across both variants, in metres.
    foundation::float64 MinBodyToFinClearanceMetres = 0;
};

/// @brief Cook one aquatic shape variant against the shared rig and landmarks.
/// @param variantId Nonzero persistent variant identifier.
/// @param name Human-readable variant label.
/// @param parameters Authored body and fin dimensions in metres.
/// @param outVariant Replaced only on Success; preserved untouched on failure.
/// @param outDiagnostic Populated with the violated limit on failure; cleared on Success.
/// @return Success, InvalidInput or ConstraintFailed when parameters or clearance fail.
[[nodiscard]] GenerationStatus TryCookAquaticVariant(uint32 variantId,
                                                     std::string_view name,
                                                     const AquaticShapeParameters& parameters,
                                                     AquaticVariantCook& outVariant,
                                                     AquaticDiagnostic& outDiagnostic) noexcept;

/// @brief Cook the short authored swim loop clip bound to the shared aquatic skeleton.
[[nodiscard]] GenerationStatus TryCookAquaticSwimClip(const animation::Skeleton& sharedSkeleton,
                                                      animation::Clip& outClip,
                                                      AquaticDiagnostic& outDiagnostic) noexcept;

/// @brief Evaluate landmarks, local twist continuity and body-to-fin clearance over a swim loop.
[[nodiscard]] GenerationStatus TryEvaluateAquaticSwimLoop(const AquaticVariantCook& variant,
                                                          const animation::Clip& swimClip,
                                                          uint32 sampleCount,
                                                          AquaticSwimEvaluation& outEvaluation,
                                                          AquaticDiagnostic& outDiagnostic) noexcept;

/// @brief Compare two aquatic variants at matched clip times against the shared rig contract.
[[nodiscard]] GenerationStatus TryCompareAquaticVariants(const AquaticVariantCook& first,
                                                         const AquaticVariantCook& second,
                                                         const animation::Clip& swimClip,
                                                         uint32 sampleCount,
                                                         AquaticVariantComparison& outComparison,
                                                         AquaticDiagnostic& outDiagnostic) noexcept;

/// @brief Serialize a cooked aquatic variant deterministically in little-endian byte order.
[[nodiscard]] GenerationStatus TryWriteAquaticVariantBinary(const AquaticVariantCook& variant,
                                                            GenerationByteWriter& outWriter) noexcept;

/// @brief Deserialize, verify and re-prepare an aquatic variant from binary bytes.
[[nodiscard]] GenerationStatus TryReadAquaticVariantBinary(foundation::BorrowedView<const uint8> bytes,
                                                           AquaticVariantCook& outVariant,
                                                           AquaticDiagnostic& outDiagnostic) noexcept;
} // namespace ludus::content::procedural
