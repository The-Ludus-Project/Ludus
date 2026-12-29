#include "assembly/assembly_world.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <filesystem>

using namespace ludus::world_demo::assembly;

TEST_CASE("AssemblySession validates wardrobe repair, undo/redo, save/reopen, aquatic swim and chassis physics",
          "[world-demo][procedural]")
{
    AssemblySession session;
    REQUIRE(session.Initialize() == GenerationStatus::Success);
    CHECK(session.GetWorstOutfitChoiceId() == OUTFIT_DEEP_SEA_GUARD);
    CHECK(session.GetAcceptedOutfitState().ChoiceId == OUTFIT_COASTAL_SCOUT);

    const GenerationDigest initialGeo = session.GetAcceptedWardrobe().GeometryDigest;
    REQUIRE(session.StageWardrobe(OUTFIT_COASTAL_SCOUT, MATERIAL_KELP_OVERRIDE, false, true) ==
            GenerationStatus::Success);
    CHECK(session.GetLastWardrobeStats().DidExecuteGeometry == false);
    CHECK(session.GetLastWardrobeStats().DidExecuteBindings == true);
    REQUIRE(session.AcceptWardrobeCandidate() == GenerationStatus::Success);
    CHECK(session.GetAcceptedWardrobe().GeometryDigest == initialGeo);

    // Switch to deep-sea guard, verify shared part reuse and reordered-cook cache hit.
    REQUIRE(session.StageWardrobe(OUTFIT_DEEP_SEA_GUARD, 0, false, true) == GenerationStatus::Success);
    REQUIRE(session.AcceptWardrobeCandidate() == GenerationStatus::Success);
    const GenerationDigest deepSeaDigest = session.GetAcceptedWardrobe().ManifestDigest;
    REQUIRE(session.StageWardrobe(OUTFIT_DEEP_SEA_GUARD, 0, true, false) == GenerationStatus::Success);
    CHECK(session.GetLastWardrobeStats().DidExecuteGeometry == false);
    CHECK(session.GetLastWardrobeStats().DidExecuteBindings == false);
    REQUIRE(session.AcceptWardrobeCandidate() == GenerationStatus::Success);
    CHECK(session.GetAcceptedWardrobe().ManifestDigest == deepSeaDigest);

    // Break binding: keep accepted view, offer compatible repairs.
    REQUIRE(session.StageWardrobe(OUTFIT_DEEP_SEA_GUARD, MATERIAL_MISSING, false, true) ==
            GenerationStatus::InvalidInput);
    CHECK(session.HasWardrobeError() == true);
    CHECK(session.GetAcceptedWardrobe().ManifestDigest == deepSeaDigest);
    CHECK(session.GetWardrobeDiagnostic().SlotId == SLOT_HARNESS);
    CHECK(session.GetWardrobeDiagnostic().PartId == PART_HARNESS_CORE);
    CHECK(session.GetWardrobeDiagnostic().MaterialId == MATERIAL_MISSING);
    CHECK(session.GetWardrobeDiagnostic().CompatibleMaterialCount >= 2);

    // Repair, undo, redo.
    REQUIRE(session.RepairAndAcceptHarnessMaterial(MATERIAL_KELP_OVERRIDE) == GenerationStatus::Success);
    CHECK(session.GetAcceptedOutfitState().HarnessOverrideMaterialId == MATERIAL_KELP_OVERRIDE);
    REQUIRE(session.TryUndoWardrobe() == true);
    CHECK(session.GetAcceptedOutfitState().HarnessOverrideMaterialId == 0);
    REQUIRE(session.TryRedoWardrobe() == true);
    CHECK(session.GetAcceptedOutfitState().HarnessOverrideMaterialId == MATERIAL_KELP_OVERRIDE);

    // Missing choice fallback vs error.
    ResolvedWardrobe probe;
    WardrobeDiagnostic probeDiagnostic;
    REQUIRE(session.ProbeMissingChoice(true, probe, probeDiagnostic) == GenerationStatus::Success);
    CHECK(probe.HasUsedFallback == true);
    CHECK(probe.ChoiceId == OUTFIT_COASTAL_SCOUT);
    REQUIRE(session.ProbeMissingChoice(false, probe, probeDiagnostic) == GenerationStatus::InvalidInput);
    CHECK(probeDiagnostic.Kind == WardrobeIssueKind::MissingChoice);

    // Aquatic variants and out-of-range rejection preserving accepted variant.
    REQUIRE(session.StageAquaticVariant(AquaticPreset::DeepKeel) == GenerationStatus::Success);
    const GenerationDigest deepDigest = session.GetAcceptedAquatic().Digest;
    REQUIRE(session.StageAquaticVariant(AquaticPreset::OversizedDepth) == GenerationStatus::ConstraintFailed);
    CHECK(session.GetAquaticDiagnostic().Issue == AquaticShapeIssue::BodyDepthOutOfRange);
    CHECK(session.GetAcceptedAquatic().Digest == deepDigest);

    // Decorative chassis edit keeps physics digest; low clearance is rejected.
    const GenerationDigest physicsDigest = session.GetAcceptedChassis().PhysicsDigest;
    REQUIRE(session.StageChassis(true, false) == GenerationStatus::Success);
    CHECK(session.GetAcceptedChassis().PhysicsDigest == physicsDigest);
    REQUIRE(session.StageChassis(false, true) == GenerationStatus::ConstraintFailed);
    CHECK(session.GetChassisDiagnostic().Issue == ChassisIssue::GroundClearance);
    CHECK(session.GetAcceptedChassis().PhysicsDigest == physicsDigest);

    // Save and reopen in a fresh session.
    const std::filesystem::path tempDir = std::filesystem::temp_directory_path() / "ludus-assembly-session-test";
    std::filesystem::create_directories(tempDir);
    REQUIRE(session.TrySave(tempDir.string()) == true);

    AssemblySession reopened;
    REQUIRE(reopened.Initialize() == GenerationStatus::Success);
    REQUIRE(reopened.TryLoad(tempDir.string()) == true);
    CHECK(reopened.GetAcceptedOutfitState() == session.GetAcceptedOutfitState());
    CHECK(reopened.GetAcceptedWardrobe().ManifestDigest == session.GetAcceptedWardrobe().ManifestDigest);
    CHECK(reopened.GetAcceptedAquatic().Digest == session.GetAcceptedAquatic().Digest);
    CHECK(reopened.GetAcceptedChassis().PhysicsDigest == session.GetAcceptedChassis().PhysicsDigest);
    std::filesystem::remove_all(tempDir);
}
