#pragma once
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

/// Bound on chord end parameters before clipping to the triangle; any finite triangle lies inside it.
static const float SCENE_EMITTER_CHORD_UNBOUNDED_PARAMETER = 1.0e30;

/// The chord of an emitter triangle through a point, as a line query segment and in barycentrics.
struct SceneEmitterChord
{
    LineSegment Segment;     ///< The chord; TriangleIndex is the emitter triangle.
    float2 StartBarycentric; ///< Weights of Position1World and Position2World at Segment.StartWorld.
    float2 EndBarycentric;   ///< The same weights at Segment.EndWorld.
    float LengthWorld;       ///< Distance from Segment.StartWorld to Segment.EndWorld, in metres.
};

/// Draws of one line strategy: the selected light's point proposal and, for a mesh light, the chord through that
/// point, its visible length and the chord parameter drawn over its visible intervals. Keep the LineVisibility that
/// produced VisibleLengthWorld and DrawnParameter in the function that ran the query: copying it between functions
/// lost its intervals on Metal in merged kernels (point-line PL1).
struct EmitterLineProposal
{
    IncidentLightSample PointSample; ///< The light's ordinary point or direction proposal.
    float SelectionPmf;              ///< Probability of selecting the light.
    SceneEmitterChord Chord;         ///< The chord through PointSample, for a mesh light.
    float EmitterAreaWorld;          ///< Area of the chord's emitter triangle, in square metres.
    float VisibleLengthWorld;        ///< Visible length of Chord from the receiver, in metres.
    float DrawnParameter;            ///< Chord parameter in [0, 1] drawn uniformly by visible length.
    bool HasMaskedOccluders;         ///< An alpha-tested triangle crossed the chord; confirm with TestVisibility.
    bool IsMeshChord;                ///< Chord and its draws are set: the light is a mesh emitter.
    bool HasProposal;                ///< The strategy proposed a sample.
};

/// Chord of the triangle through barycentric (b1, b2), along alongWorld in the triangle's plane. Returns false for an
/// invalid or degenerate triangle or nonfinite bounds. Where the line leaves the triangle at once, as at a vertex
/// whose interior angle excludes alongWorld, the chord is returned with zero length;
/// IsSceneEmitterChordQueryable rejects it.
bool TryMakeSceneEmitterChord(TriangleData triangle,
                              float2 barycentric,
                              float3 alongWorld,
                              out SceneEmitterChord outChord)
{
    outChord = (SceneEmitterChord)0;
    float3 edge1World = triangle.Position1World - triangle.Position0World;
    float3 edge2World = triangle.Position2World - triangle.Position0World;
    float3 normalWorld = cross(edge1World, edge2World);
    float normalLengthSquared = dot(normalWorld, normalWorld);
    if (triangle.IsValid == false || normalLengthSquared <= 0)
        return false;
    // alongWorld = deltaB1 * edge1 + deltaB2 * edge2, so the barycentric weights move by these deltas.
    float deltaB1 = dot(cross(alongWorld, edge2World), normalWorld) / normalLengthSquared;
    float deltaB2 = dot(cross(edge1World, alongWorld), normalWorld) / normalLengthSquared;
    float3 weights = float3(1 - barycentric.x - barycentric.y, barycentric.x, barycentric.y);
    float3 deltas = float3(-deltaB1 - deltaB2, deltaB1, deltaB2);
    float minimum = -SCENE_EMITTER_CHORD_UNBOUNDED_PARAMETER;
    float maximum = SCENE_EMITTER_CHORD_UNBOUNDED_PARAMETER;
    for (uint k = 0; k < 3; ++k)
    {
        if (deltas[k] > 0)
            minimum = max(minimum, -weights[k] / deltas[k]);
        else if (deltas[k] < 0)
            maximum = min(maximum, -weights[k] / deltas[k]);
    }
    if (all(isfinite(float2(minimum, maximum))) == false)
        return false;
    // In exact arithmetic maximum == minimum only for a chord of zero length; rounding can reverse them.
    maximum = max(maximum, minimum);
    outChord.StartBarycentric = barycentric + float2(deltaB1, deltaB2) * minimum;
    outChord.EndBarycentric = barycentric + float2(deltaB1, deltaB2) * maximum;
    float3 pointWorld = triangle.Position0World + edge1World * barycentric.x + edge2World * barycentric.y;
    outChord.Segment.StartWorld = pointWorld + alongWorld * minimum;
    outChord.Segment.EndWorld = pointWorld + alongWorld * maximum;
    outChord.Segment.TriangleIndex = triangle.TriangleIndex;
    outChord.LengthWorld = length(outChord.Segment.EndWorld - outChord.Segment.StartWorld);
    return true;
}

/// True when FindVisibleLineIntervals accepts the chord's length, the same length it computes from the segment. A
/// shorter chord lies within SCENE_UNIT_TOLERANCE of a vertex where the line direction leaves the triangle, or on an
/// edge along the line that rounding makes it leave at once. A line strategy proposes nothing there and its density
/// there is zero, so the set of such points, which has zero area in exact arithmetic, only leaves the strategy's
/// support (point-line design D6). An area-uniform point lands on vertex P0 exactly when its radial draw is zero, a
/// probability of 2^-24 with 24-bit draws, and the chord across the first edge through an acute P0 has zero length.
bool IsSceneEmitterChordQueryable(SceneEmitterChord chord)
{
    return chord.LengthWorld >= SCENE_UNIT_TOLERANCE;
}

/// Barycentrics of chord parameter t in [0, 1], clamped into the triangle against rounding.
float2 GetSceneEmitterChordBarycentric(SceneEmitterChord chord, float t)
{
    float2 barycentric = max(lerp(chord.StartBarycentric, chord.EndBarycentric, t), float2(0));
    float sum = barycentric.x + barycentric.y;
    return sum > 1 ? barycentric / sum : barycentric;
}
