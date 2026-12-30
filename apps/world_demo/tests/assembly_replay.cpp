#include "assembly/assembly_world.h"

#include <ludus/foundation/base/core.h>

#include <string_view>

namespace
{
using namespace ludus::world_demo::assembly;
constexpr int EXPECTED_ARGC = 3;

[[nodiscard]] bool RunCook(std::string_view directory) noexcept
{
    AssemblySession session;
    if (session.Initialize() != GenerationStatus::Success)
    {
        return false;
    }
    // Exercise deep-sea guard with kelp override, reordered-source invariance, aquatic DeepKeel and chassis.
    if (session.StageWardrobe(OUTFIT_DEEP_SEA_GUARD, 0, false, true) != GenerationStatus::Success ||
        session.AcceptWardrobeCandidate() != GenerationStatus::Success)
    {
        return false;
    }
    const GenerationDigest digestBeforeReorder = session.GetAcceptedWardrobe().ManifestDigest;
    if (session.StageWardrobe(OUTFIT_DEEP_SEA_GUARD, 0, true, false) != GenerationStatus::Success ||
        session.GetLastWardrobeStats().DidExecuteGeometry == true ||
        session.AcceptWardrobeCandidate() != GenerationStatus::Success ||
        session.GetAcceptedWardrobe().ManifestDigest != digestBeforeReorder)
    {
        return false;
    }
    if (session.StageWardrobe(OUTFIT_DEEP_SEA_GUARD, MATERIAL_MISSING, false, true) != GenerationStatus::InvalidInput ||
        session.GetAcceptedWardrobe().ManifestDigest != digestBeforeReorder)
    {
        return false;
    }
    if (session.RepairAndAcceptHarnessMaterial(MATERIAL_KELP_OVERRIDE) != GenerationStatus::Success)
    {
        return false;
    }
    if (session.StageAquaticVariant(AquaticPreset::DeepKeel) != GenerationStatus::Success)
    {
        return false;
    }
    const GenerationDigest acceptedAquaticDigest = session.GetAcceptedAquatic().Digest;
    if (session.StageAquaticVariant(AquaticPreset::OversizedDepth) != GenerationStatus::ConstraintFailed ||
        session.GetAcceptedAquatic().Digest != acceptedAquaticDigest)
    {
        return false;
    }
    if (session.StageChassis(true, false) != GenerationStatus::Success)
    {
        return false;
    }
    return session.TrySave(directory);
}

[[nodiscard]] bool RunPlay(std::string_view directory) noexcept
{
    AssemblySession session;
    if (session.Initialize() != GenerationStatus::Success)
    {
        return false;
    }
    if (session.TryLoad(directory) == false)
    {
        return false;
    }
    if (session.GetAcceptedOutfitState().ChoiceId != OUTFIT_DEEP_SEA_GUARD ||
        session.GetAcceptedOutfitState().HarnessOverrideMaterialId != MATERIAL_KELP_OVERRIDE)
    {
        return false;
    }
    if (session.GetAcceptedWardrobe().Bindings.GetSize() != 3)
    {
        return false;
    }
    const ResolvedSlotBinding& harness = session.GetAcceptedWardrobe().Bindings[1];
    if (harness.SlotId != SLOT_HARNESS || harness.PartId != PART_HARNESS_CORE || harness.IsSharedPart == false ||
        harness.MaterialId != MATERIAL_KELP_OVERRIDE)
    {
        return false;
    }
    // Check shared aquatic rig contract against baseline ReefRunner.
    AquaticVariantComparison comparison;
    AquaticDiagnostic aquaticDiagnostic;
    if (TryCompareAquaticVariants(session.GetBaselineAquatic(),
                                  session.GetAcceptedAquatic(),
                                  session.GetSwimClip(),
                                  24,
                                  comparison,
                                  aquaticDiagnostic) != GenerationStatus::Success ||
        comparison.HasMatchingRigContract == false)
    {
        return false;
    }
    // Switch outfits and verify missing-choice fallback and error.
    if (session.StageWardrobe(OUTFIT_COASTAL_SCOUT, 0, false, true) != GenerationStatus::Success ||
        session.AcceptWardrobeCandidate() != GenerationStatus::Success)
    {
        return false;
    }
    ResolvedWardrobe probe;
    WardrobeDiagnostic diagnostic;
    if (session.ProbeMissingChoice(true, probe, diagnostic) != GenerationStatus::Success ||
        probe.HasUsedFallback == false)
    {
        return false;
    }
    if (session.ProbeMissingChoice(false, probe, diagnostic) != GenerationStatus::InvalidInput ||
        diagnostic.Kind != WardrobeIssueKind::MissingChoice)
    {
        return false;
    }
    // Reload saved choice to confirm round-trip consistency.
    if (session.TryLoad(directory) == false || session.GetAcceptedOutfitState().ChoiceId != OUTFIT_DEEP_SEA_GUARD)
    {
        return false;
    }
    return session.GetAcceptedChassis().Physics.TotalMassKg > 0.0;
}
} // namespace

int main(int argumentCount, char** arguments)
{
    if (argumentCount != EXPECTED_ARGC)
    {
        return 1;
    }
    const std::string_view phase(arguments[1]);
    const std::string_view directory(arguments[2]);
    if (phase == "cook")
    {
        return RunCook(directory) ? 0 : 1;
    }
    if (phase == "play")
    {
        return RunPlay(directory) ? 0 : 1;
    }
    return 1;
}
