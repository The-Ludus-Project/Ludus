#pragma once
// Reference-compute adapter for the same immutable scene API used by authored optical graphs.
struct SceneContext
{
    uint Reserved;
};
struct GeometryHierarchyNode
{
    float3 MinimumWorld;
    float3 MaximumWorld;
    uint Left;
    uint Right;
    uint FirstTriangle;
    uint TriangleCount;
    bool IsValid;
};
struct TriangleData
{
    float3 Position0World;
    float3 Position1World;
    float3 Position2World;
    bool IsValid;
};
uint GetGeometryHierarchyNodeCount(SceneContext scene)
{
    return Counts.y;
}
GeometryHierarchyNode GetGeometryHierarchyNode(SceneContext scene, uint index)
{
    GeometryHierarchyNode result = (GeometryHierarchyNode)0;
    result.IsValid = index < Counts.y;
    if (result.IsValid == true)
    {
        BvhNode node = LoadBvhNode(index);
        result.MinimumWorld = node.MinimumWorld;
        result.MaximumWorld = node.MaximumWorld;
        result.Left = node.Left;
        result.Right = node.Right;
        result.FirstTriangle = node.First;
        result.TriangleCount = node.Count;
    }
    return result;
}
uint GetGeometryHierarchyTriangle(SceneContext scene, uint slot)
{
    return slot < Counts.x ? GetBvhLeafTriangle(slot) : NO_TRIANGLE;
}
TriangleData GetTriangle(SceneContext scene, uint index)
{
    TriangleData result = (TriangleData)0;
    result.IsValid = index < Counts.x;
    if (result.IsValid == true)
    {
        uint base = index * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS;
        result.Position0World = SceneValue(base).xyz;
        result.Position1World = SceneValue(base + 1).xyz;
        result.Position2World = SceneValue(base + 2).xyz;
    }
    return result;
}
bool IsWaveTriangleCovered(SceneContext scene, uint triangleIndex, float2 barycentric)
{
    return IsBvhCandidateAccepted(triangleIndex, barycentric);
}
bool IsWaveTriangleConducting(SceneContext scene, uint triangleIndex)
{
    if (triangleIndex >= Counts.x)
        return false;
    // The triangle's first word names its instance's surface record (GetInstance in the reference kernels).
    uint instance = asuint(SceneValue(triangleIndex * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS).w);
    MaterialModel model = MaterialModel(
        asuint(SceneValue(Offsets.w + instance * SurfaceLayout.x + LUDUS_GPU_PREVIEW_SCATTERING_ETA_WORD).w));
    return model == MaterialModel::Conductor || model == MaterialModel::AnisotropicMetal;
}
#include "wave_connection.slang"

// Keep one optical dispatch per kernel to limit Metal compiler memory. A separate output lets Slang retain
// this call boundary; the wave queries' inout field would force inlining. With isConducting, a UTD connection's
// conducting edges set outAnisotropy in the frame of outAxisXWorld across the connection's light end
// (ReferenceOpticalEdgeBoundary::Conducting).
[noinline] WaveQuery EvaluateReferenceWaveBoundaryConnection(bool hasFiniteEndpoint,
                                                             float3 sourceWorld,
                                                             float3 receiverWorld,
                                                             float3 towardLightWorld,
                                                             float distanceWorld,
                                                             float wavelengthWorld,
                                                             WaveConnectionOperator distantOperator,
                                                             bool isConducting,
                                                             out float2 outField,
                                                             out WaveJonesAnisotropy outAnisotropy,
                                                             out float3 outAxisXWorld)
{
    outField = float2(0);
    outAnisotropy = (WaveJonesAnisotropy)0;
    outAxisXWorld = MakeWaveConnectionAxis(-towardLightWorld);
    SceneContext scene = (SceneContext)0;
    WaveConnectionChain chain;
    WaveConnectionOperator connectionOperator = distantOperator;
    if (hasFiniteEndpoint == true)
    {
        chain = MakeStraightWaveConnection(sourceWorld, receiverWorld, -towardLightWorld, distanceWorld);
        if ((Sampling.z & LUDUS_REFERENCE_UTD_CONNECTION_FLAG) != 0)
            connectionOperator = WaveConnectionOperator::UtdEdgeDiffraction;
        else if ((Sampling.z & LUDUS_REFERENCE_UTD_MULTIPLE_EDGE_CONNECTION_FLAG) != 0)
            connectionOperator = WaveConnectionOperator::UtdMultipleEdgeDiffraction;
        else if ((Sampling.z & LUDUS_REFERENCE_FRAUNHOFER_CONNECTION_FLAG) != 0)
            connectionOperator = WaveConnectionOperator::FraunhoferEdgeDiffraction;
        else
            connectionOperator = WaveConnectionOperator::AngularSpectrum;
    }
    else if (TryMakeDistantWaveConnection(scene, receiverWorld, towardLightWorld, wavelengthWorld, chain) == false)
        return WaveQuery::Invalid;
    outAxisXWorld = MakeWaveConnectionAxis(chain.DirectionWorld[0]);
    return EvaluateWaveBoundaryChain(scene,
                                     chain,
                                     wavelengthWorld,
                                     connectionOperator,
                                     isConducting,
                                     outAnisotropy,
                                     outField);
}
/// The absorbing EvaluateReferenceWaveBoundaryConnection, whose connection is scalar.
WaveQuery EvaluateReferenceWaveConnection(bool hasFiniteEndpoint,
                                          float3 sourceWorld,
                                          float3 receiverWorld,
                                          float3 towardLightWorld,
                                          float distanceWorld,
                                          float wavelengthWorld,
                                          WaveConnectionOperator distantOperator,
                                          out float2 outField)
{
    WaveJonesAnisotropy ignoredAnisotropy;
    float3 ignoredAxisXWorld;
    return EvaluateReferenceWaveBoundaryConnection(hasFiniteEndpoint,
                                                   sourceWorld,
                                                   receiverWorld,
                                                   towardLightWorld,
                                                   distanceWorld,
                                                   wavelengthWorld,
                                                   distantOperator,
                                                   false,
                                                   outField,
                                                   ignoredAnisotropy,
                                                   ignoredAxisXWorld);
}
