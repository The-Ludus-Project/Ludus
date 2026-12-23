// Generated from wave_reference_scene.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Reference-compute adapter for the same immutable scene API used by authored optical graphs.
// Keep one optical dispatch per kernel to limit Metal compiler memory. A separate output lets Slang retain
// this call boundary; the wave queries' inout field would force inlining. With isConducting, a UTD connection's
// conducting edges set outAnisotropy in the frame of outAxisXWorld across the connection's light end
// (ReferenceOpticalEdgeBoundary::Conducting).
#include "wave_connection.slang"
GeometryHierarchyNode LudusWaveReferenceSceneZero0()
{
    GeometryHierarchyNode value;
    value.MinimumWorld = float3(0.0f);
    value.MaximumWorld = float3(0.0f);
    value.Left = 0u;
    value.Right = 0u;
    value.FirstTriangle = 0u;
    value.TriangleCount = 0u;
    value.IsValid = false;
    return value;
}
TriangleData LudusWaveReferenceSceneZero1()
{
    TriangleData value;
    value.Position0World = float3(0.0f);
    value.Position1World = float3(0.0f);
    value.Position2World = float3(0.0f);
    value.IsValid = false;
    return value;
}
WaveJonesAnisotropy LudusWaveReferenceSceneZero2()
{
    WaveJonesAnisotropy value;
    value.Linear = float2(0.0f);
    value.Diagonal = float2(0.0f);
    value.Rotation = float2(0.0f);
    return value;
}
SceneContext LudusWaveReferenceSceneZero3()
{
    SceneContext value;
    value.Reserved = 0u;
    return value;
}
#line 4 "wave_reference_scene.lusl"
static const uint WAVE_REFERENCE_SCENE_WAVE_CONNECTION_LEGS = 9u;
struct SceneContext
{
    uint Reserved;
};
#line 89 "wave_reference_scene.lusl"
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
    GeometryHierarchyNode result = LudusWaveReferenceSceneZero0();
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
    return (slot < Counts.x) ? GetBvhLeafTriangle(slot) : NO_TRIANGLE;
}
TriangleData GetTriangle(SceneContext scene, uint index)
{
    TriangleData result = LudusWaveReferenceSceneZero1();
    result.IsValid = index < Counts.x;
    if (result.IsValid == true)
    {
        uint base = index * 16u;
        result.Position0World = SceneValue(base).xyz;
        result.Position1World = SceneValue(base + 1u).xyz;
        result.Position2World = SceneValue(base + 2u).xyz;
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
    {
#line 150 "wave_reference_scene.lusl"
        return false;
    }
    uint instance = asuint(SceneValue(triangleIndex * 16u).w);
    MaterialModel model = MaterialModel(asuint(SceneValue((Offsets.w + (instance * SurfaceLayout.x)) + 9u).w));
#line 155 "wave_reference_scene.lusl"
    return (model == MaterialModel::Conductor) || (model == MaterialModel::AnisotropicMetal);
}
#line 165 "wave_reference_scene.lusl"
[noinline]
WaveQuery EvaluateReferenceWaveBoundaryConnection(bool hasFiniteEndpoint, float3 sourceWorld, float3 receiverWorld, float3 towardLightWorld, float distanceWorld, float wavelengthWorld, WaveConnectionOperator distantOperator, bool isConducting, out float2 outField, out WaveJonesAnisotropy outAnisotropy, out float3 outAxisXWorld)
{
#line 177 "wave_reference_scene.lusl"
    outField = float2(0.0f);
    outAnisotropy = LudusWaveReferenceSceneZero2();
    outAxisXWorld = MakeWaveConnectionAxis(-towardLightWorld);
    SceneContext scene = LudusWaveReferenceSceneZero3();
    WaveConnectionChain chain;
    WaveConnectionOperator connectionOperator = distantOperator;
    if (hasFiniteEndpoint == true)
    {
        chain = MakeStraightWaveConnection(sourceWorld, receiverWorld, -towardLightWorld, distanceWorld);
        if ((Sampling.z & 512u) != 0u)
        {
#line 187 "wave_reference_scene.lusl"
            connectionOperator = WaveConnectionOperator::UtdEdgeDiffraction;
        }
        else
        {
#line 188 "wave_reference_scene.lusl"
            if ((Sampling.z & 8192u) != 0u)
            {
#line 189 "wave_reference_scene.lusl"
                connectionOperator = WaveConnectionOperator::UtdMultipleEdgeDiffraction;
            }
            else
            {
#line 190 "wave_reference_scene.lusl"
                if ((Sampling.z & 1024u) != 0u)
                {
#line 191 "wave_reference_scene.lusl"
                    connectionOperator = WaveConnectionOperator::FraunhoferEdgeDiffraction;
                }
                else
                {
#line 193 "wave_reference_scene.lusl"
                    connectionOperator = WaveConnectionOperator::AngularSpectrum;
                }
            }
        }
    }
    else
    {
#line 195 "wave_reference_scene.lusl"
        if (TryMakeDistantWaveConnection(scene, receiverWorld, towardLightWorld, wavelengthWorld, chain) == false)
        {
#line 196 "wave_reference_scene.lusl"
            return WaveQuery::Invalid;
        }
    }
#line 197 "wave_reference_scene.lusl"
    outAxisXWorld = MakeWaveConnectionAxis(chain.DirectionWorld[0u]);
    return EvaluateWaveBoundaryChain(scene, chain, wavelengthWorld, connectionOperator, isConducting, outAnisotropy, outField);
}
#line 207 "wave_reference_scene.lusl"
WaveQuery EvaluateReferenceWaveConnection(bool hasFiniteEndpoint, float3 sourceWorld, float3 receiverWorld, float3 towardLightWorld, float distanceWorld, float wavelengthWorld, WaveConnectionOperator distantOperator, out float2 outField)
{
#line 216 "wave_reference_scene.lusl"
    WaveJonesAnisotropy ignoredAnisotropy;
    float3 ignoredAxisXWorld;
    return EvaluateReferenceWaveBoundaryConnection(hasFiniteEndpoint, sourceWorld, receiverWorld, towardLightWorld, distanceWorld, wavelengthWorld, distantOperator, false, outField, ignoredAnisotropy, ignoredAxisXWorld);
}
// clang-format on
