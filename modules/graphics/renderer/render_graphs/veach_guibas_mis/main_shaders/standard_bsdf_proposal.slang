#pragma once

/// Continuous continuation proposal conditioned on the surface and view used by the integrator.
interface DirectionProposal
{
    /// Draw from the three reserved uniform coordinates in [0, 1). Return false for a rejected draw.
    static bool TrySampleDirection(PrimaryShadingPoint shadingPoint, float3 coordinates, out float3 outDirectionWorld);

    /// Evaluate this proposal in inverse steradians at a unit world-space direction, including zero outside support.
    static float EvaluatePdfSolidAngle(PrimaryShadingPoint shadingPoint, float3 directionWorld);
};

/// The template's original continuous material sampler, including its ordinary rejection probability.
struct StandardBsdfContinuationProposal : DirectionProposal
{
    static bool TrySampleDirection(PrimaryShadingPoint shadingPoint, float3 coordinates, out float3 outDirectionWorld)
    {
        outDirectionWorld = SampleStandardBsdf(shadingPoint.Material, shadingPoint.ViewDirectionWorld, coordinates);
        return any(outDirectionWorld != float3(0));
    }

    static float EvaluatePdfSolidAngle(PrimaryShadingPoint shadingPoint, float3 directionWorld)
    {
        float3 bsdfValue;
        float pdf;
        EvaluateStandardBsdf(shadingPoint.Material, shadingPoint.ViewDirectionWorld, directionWorld, bsdfValue, pdf);
        return pdf;
    }
};

struct CheckedContinuationProposal<Proposal : DirectionProposal>
{
    static bool TrySampleDirection(PrimaryShadingPoint shadingPoint, float3 coordinates, out float3 outDirectionWorld)
    {
        return Proposal.TrySampleDirection(shadingPoint, coordinates, outDirectionWorld);
    }

    static float EvaluatePdfSolidAngle(PrimaryShadingPoint shadingPoint, float3 directionWorld)
    {
        return Proposal.EvaluatePdfSolidAngle(shadingPoint, directionWorld);
    }
};
