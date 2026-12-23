// Generated from emitter_chord.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Chords of emissive triangles for line sampling: the segment of an emitter triangle through a point along a
// direction in its plane, ready for FindVisibleLineIntervals, and the draws of one line strategy built on it. Every
// scene compute and ray program receives this file through scene_shader.slang; see
// docs/development/render-graph-authoring.md#sample-lights-along-lines.
// Thanks to Niels Billen and Philip Dutre, "Line Sampling for Direct Illumination", Computer Graphics Forum 35(4)
// (EGSR 2016), pp. 93-102, https://doi.org/10/f84z2h : their surface-area line estimator places a line with density
// proportional to its chord length and integrates only the chord's visible parts. Thanks to Katherine Salesin and
// Wojciech Jarosz, "Combining Point and Line Samples for Direct Illumination", Computer Graphics Forum 38(4)
// (EGSR 2019), pp. 159-169, https://doi.org/10.1111/cgf.13779 , section 4: a line sample is a point sample with the
// joint density p(u, v) = p(v) p(u | v). Ludus's departure (point-line design D6): lines are chords of one emitter
// triangle, not of a quad light.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
LineSegment LudusEmitterChordZero0()
{
    LineSegment value;
    value.StartWorld = float3(0.0f);
    value.EndWorld = float3(0.0f);
    value.TriangleIndex = 0u;
    return value;
}
SceneEmitterChord LudusEmitterChordZero1()
{
    SceneEmitterChord value;
    value.Segment = LudusEmitterChordZero0();
    value.StartBarycentric = float2(0.0f);
    value.EndBarycentric = float2(0.0f);
    value.LengthWorld = 0.0f;
    return value;
}
#line 61 "emitter_chord.lusl"
static const float SCENE_EMITTER_CHORD_UNBOUNDED_PARAMETER = 1.0e30f;
#line 64 "emitter_chord.lusl"
struct SceneEmitterChord
{
    LineSegment Segment;
    float2 StartBarycentric;
    float2 EndBarycentric;
    float LengthWorld;
};
#line 76 "emitter_chord.lusl"
struct EmitterLineProposal
{
    IncidentLightSample PointSample;
    float SelectionPmf;
    SceneEmitterChord Chord;
    float EmitterAreaWorld;
    float VisibleLengthWorld;
    float DrawnParameter;
    bool HasMaskedOccluders;
    bool IsMeshChord;
    bool HasProposal;
};
#line 93 "emitter_chord.lusl"
bool TryMakeSceneEmitterChord(TriangleData triangle, float2 barycentric, float3 alongWorld, out SceneEmitterChord outChord)
{
#line 98 "emitter_chord.lusl"
    outChord = LudusEmitterChordZero1();
    float3 edge1World = triangle.Position1World - triangle.Position0World;
    float3 edge2World = triangle.Position2World - triangle.Position0World;
    float3 normalWorld = cross(edge1World, edge2World);
    float normalLengthSquared = dot(normalWorld, normalWorld);
    if ((triangle.IsValid == false) || (normalLengthSquared <= 0.0f))
    {
#line 104 "emitter_chord.lusl"
        return false;
    }
    float deltaB1 = dot(cross(alongWorld, edge2World), normalWorld) / normalLengthSquared;
    float deltaB2 = dot(cross(edge1World, alongWorld), normalWorld) / normalLengthSquared;
    float3 weights = float3((1.0f - barycentric.x) - barycentric.y, barycentric.x, barycentric.y);
    float3 deltas = float3((-deltaB1) - deltaB2, deltaB1, deltaB2);
    float minimum = -SCENE_EMITTER_CHORD_UNBOUNDED_PARAMETER;
    float maximum = SCENE_EMITTER_CHORD_UNBOUNDED_PARAMETER;
    for (uint k = 0u; k < 3u; k++)
    {
        if (deltas[k] > 0.0f)
        {
#line 115 "emitter_chord.lusl"
            minimum = max(minimum, (-weights[k]) / deltas[k]);
        }
        else
        {
#line 116 "emitter_chord.lusl"
            if (deltas[k] < 0.0f)
            {
#line 117 "emitter_chord.lusl"
                maximum = min(maximum, (-weights[k]) / deltas[k]);
            }
        }
    }
#line 119 "emitter_chord.lusl"
    if (IsFiniteBits(float2(minimum, maximum)) == false)
    {
#line 120 "emitter_chord.lusl"
        return false;
    }
    maximum = max(maximum, minimum);
    outChord.StartBarycentric = barycentric + (float2(deltaB1, deltaB2) * minimum);
    outChord.EndBarycentric = barycentric + (float2(deltaB1, deltaB2) * maximum);
    float3 pointWorld = (triangle.Position0World + (edge1World * barycentric.x)) + (edge2World * barycentric.y);
    outChord.Segment.StartWorld = pointWorld + (alongWorld * minimum);
    outChord.Segment.EndWorld = pointWorld + (alongWorld * maximum);
    outChord.Segment.TriangleIndex = triangle.TriangleIndex;
    outChord.LengthWorld = length(outChord.Segment.EndWorld - outChord.Segment.StartWorld);
    return true;
}
#line 139 "emitter_chord.lusl"
bool IsSceneEmitterChordQueryable(SceneEmitterChord chord)
{
    return chord.LengthWorld >= SCENE_UNIT_TOLERANCE;
}
#line 145 "emitter_chord.lusl"
float2 GetSceneEmitterChordBarycentric(SceneEmitterChord chord, float t)
{
    float2 barycentric = max(lerp(chord.StartBarycentric, chord.EndBarycentric, t), float2(0.0f));
    float sum = barycentric.x + barycentric.y;
    return (sum > 1.0f) ? (barycentric / sum) : barycentric;
}
// clang-format on
