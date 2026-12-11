#pragma once
#include "standard_bsdf_proposal.slang"

// Add a project provider include here and change this alias to bind it.
typealias ContinuationProposal = StandardBsdfContinuationProposal;

// Keep the conformance check at the binding so an incompatible type points back to this file.
typealias BoundContinuationProposal = CheckedContinuationProposal<ContinuationProposal>;

bool TrySampleContinuationDirection(PrimaryShadingPoint shadingPoint, float3 coordinates, out float3 outDirectionWorld)
{
    return BoundContinuationProposal.TrySampleDirection(shadingPoint, coordinates, outDirectionWorld);
}

float EvaluateContinuationPdfSolidAngle(PrimaryShadingPoint shadingPoint, float3 directionWorld)
{
    return BoundContinuationProposal.EvaluatePdfSolidAngle(shadingPoint, directionWorld);
}
