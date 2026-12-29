#include <ludus/content/procedural/character/aquatic_family.h>

#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

using namespace ludus::content::procedural;

TEST_CASE("Aquatic variants share rig identities, pass swim loop checks and reject out-of-range proportions",
          "[procedural][character]")
{
    const AquaticShapeParameters reefRunner{0.78, 0.18, 0.12, 0.11, 0.15, 0.24};
    const AquaticShapeParameters deepKeel{0.92, 0.36, 0.20, 0.22, 0.25, 0.40};

    AquaticVariantCook variantA;
    AquaticVariantCook variantB;
    AquaticDiagnostic diagnostic;
    REQUIRE(TryCookAquaticVariant(1, "reef-runner", reefRunner, variantA, diagnostic) == GenerationStatus::Success);
    REQUIRE(TryCookAquaticVariant(2, "deep-keel", deepKeel, variantB, diagnostic) == GenerationStatus::Success);

    CHECK(variantA.Skeleton.GetCompatibility() == variantB.Skeleton.GetCompatibility());
    CHECK(variantA.BoneIds == variantB.BoneIds);
    CHECK(variantA.SocketIds == variantB.SocketIds);

    // Deterministic recook produces identical digest.
    AquaticVariantCook variantARecook;
    REQUIRE(TryCookAquaticVariant(1, "reef-runner", reefRunner, variantARecook, diagnostic) ==
            GenerationStatus::Success);
    CHECK(variantARecook.Digest == variantA.Digest);

    ludus::animation::Clip swimClip;
    REQUIRE(TryCookAquaticSwimClip(variantA.Skeleton, swimClip, diagnostic) == GenerationStatus::Success);

    AquaticVariantComparison comparison;
    REQUIRE(TryCompareAquaticVariants(variantA, variantB, swimClip, 24, comparison, diagnostic) ==
            GenerationStatus::Success);
    CHECK(comparison.HasMatchingRigContract == true);
    CHECK(comparison.MaxTailTrajectoryDifferenceMetres > 0.05);
    CHECK(comparison.MaxFinTrajectoryDifferenceMetres > 0.05);
    CHECK(comparison.PeakTwistDeltaRadians <= AQUATIC_MAX_TWIST_STEP_RADIANS);
    CHECK(comparison.MinBodyToFinClearanceMetres >= AQUATIC_MIN_FIN_CLEARANCE_METRES);

    // Out-of-range proportion explains limit and preserves the accepted variant.
    const GenerationDigest acceptedDigest = variantA.Digest;
    const AquaticShapeParameters oversizedDepth{0.80, 0.65, 0.14, 0.13, 0.16, 0.26};
    REQUIRE(TryCookAquaticVariant(3, "too-deep", oversizedDepth, variantA, diagnostic) ==
            GenerationStatus::ConstraintFailed);
    CHECK(diagnostic.Issue == AquaticShapeIssue::BodyDepthOutOfRange);
    CHECK(diagnostic.MaximumLimit == Catch::Approx(AQUATIC_MAX_BODY_DEPTH_METRES));
    CHECK(variantA.Digest == acceptedDigest);
    CHECK(variantA.VariantId == 1);

    // Binary save/reopen reproduces exact digest and skeleton compatibility.
    GenerationByteWriter writer;
    REQUIRE(TryWriteAquaticVariantBinary(variantB, writer) == GenerationStatus::Success);
    AquaticVariantCook reloaded;
    REQUIRE(TryReadAquaticVariantBinary(writer.GetBytes(), reloaded, diagnostic) == GenerationStatus::Success);
    CHECK(reloaded.Digest == variantB.Digest);
    CHECK(reloaded.Skeleton.GetCompatibility() == variantA.Skeleton.GetCompatibility());

    // A clip that folds the dorsal fin smoothly into the deformed body hull must fail clearance even though
    // fin tip-to-base length is unchanged.
    const ludus::foundation::BorrowedView<const ludus::animation::SkeletonJointRecord> joints =
        variantA.Skeleton.GetJoints();
    constexpr uint32 FOLD_SAMPLE_COUNT = 8;
    const uint64 dorsalTrackId = AQUATIC_BONE_IDS[4];
    ludus::foundation::Array<ludus::foundation::math::TransformTRS> foldSamples;
    REQUIRE(foldSamples.TryEnsureCapacity(FOLD_SAMPLE_COUNT) == true);
    for (uint32 i = 0; i < FOLD_SAMPLE_COUNT; ++i)
    {
        ludus::foundation::math::TransformTRS local = joints[4].RestLocal;
        const ludus::foundation::float32 angle =
            ludus::foundation::math::kPiF * (static_cast<ludus::foundation::float32>(i) / (FOLD_SAMPLE_COUNT - 1));
        REQUIRE(ludus::foundation::math::TryFromAxisAngle({0.0F, 0.0F, 1.0F}, angle, local.Rotation) ==
                ludus::foundation::math::MathStatus::Success);
        REQUIRE(foldSamples.TryAdd(local) == true);
    }
    ludus::animation::ClipPackage foldPackage;
    foldPackage.Identity = {0xF01D0001ULL, 1};
    foldPackage.DurationSeconds = 1.0;
    foldPackage.SampleRateHertz = static_cast<ludus::foundation::float64>(FOLD_SAMPLE_COUNT - 1);
    foldPackage.SampleCount = FOLD_SAMPLE_COUNT;
    foldPackage.WrapMode = ludus::animation::ClipWrapMode::Clamp;
    foldPackage.TrackJointIds = {&dorsalTrackId, 1};
    foldPackage.Samples = {foldSamples.GetData(), foldSamples.GetSize()};
    foldPackage.RootMode = ludus::animation::RootMotionMode::None;
    ludus::animation::Clip foldClip;
    REQUIRE(
        ludus::animation::TryPrepareClip(foldPackage, variantA.Skeleton, ludus::animation::ClipLimits{}, foldClip) ==
        ludus::animation::AnimationStatus::Success);
    AquaticSwimEvaluation foldEvaluation;
    REQUIRE(TryEvaluateAquaticSwimLoop(variantA, foldClip, FOLD_SAMPLE_COUNT, foldEvaluation, diagnostic) ==
            GenerationStatus::ConstraintFailed);
    CHECK(diagnostic.Issue == AquaticShapeIssue::FinBodyClearanceFailed);
    CHECK(diagnostic.Value < AQUATIC_MIN_FIN_CLEARANCE_METRES);
}
