#include <ludus/content/procedural/character/aquatic_family.h>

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
}
