#pragma once

// A project proposal for continuous reflective surfaces, using two coordinates of the fixed block.
struct CosineHemisphereProposal : DirectionProposal
{
    static bool TrySampleDirection(PrimaryShadingPoint shadingPoint, float3 coordinates, out float3 outDirectionWorld)
    {
        float3 normalWorld = shadingPoint.Material.ShadingNormalWorld;
        float3 tangentWorld;
        float3 bitangentWorld;
        MakeOrthonormalBasis(normalWorld, tangentWorld, bitangentWorld);
        float radius = sqrt(coordinates.x);
        float azimuth = 2 * PI * coordinates.y;
        float cosine = sqrt(1 - coordinates.x);
        outDirectionWorld =
            tangentWorld * (radius * cos(azimuth)) + bitangentWorld * (radius * sin(azimuth)) + normalWorld * cosine;
        return true;
    }

    static float EvaluatePdfSolidAngle(PrimaryShadingPoint shadingPoint, float3 directionWorld)
    {
        return max(0, dot(shadingPoint.Material.ShadingNormalWorld, directionWorld)) / PI;
    }
};
