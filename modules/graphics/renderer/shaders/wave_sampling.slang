// Generated from wave_sampling.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// GPU wave-aware light sampling: the binary32 twin of wave_sampling.cpp, which owns the attribution (Steinberg and
// Pharr 2026, "Wave Tracing", Section 5.2.1), the declared proposal, acceptance rule and bound, and their limits
// (render-graph-authoring.md, "Wave-aware light sampling"). Included by wave_edge_diffraction.slang, whose UTD walk
// records the terms. The includer provides PI, as scene_shader.slang does.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#include "wave_field.slang"
#include "wave_sampling_layout.h"
typealias LudusWaveSamplingArray139 = float2[8];
typealias LudusWaveSamplingArray140 = float3[8];
typealias LudusWaveSamplingArray142 = float[8];
LudusWaveSamplingArray139 LudusWaveSamplingZero0()
{
    LudusWaveSamplingArray139 value;
    for (uint i = 0u; i < 8u; ++i)
    {
        value[i] = float2(0.0f);
    }
    return value;
}
LudusWaveSamplingArray140 LudusWaveSamplingZero1()
{
    LudusWaveSamplingArray140 value;
    for (uint i = 0u; i < 8u; ++i)
    {
        value[i] = float3(0.0f);
    }
    return value;
}
WaveSamplingTerms LudusWaveSamplingZero2()
{
    WaveSamplingTerms value;
    value.Fields = LudusWaveSamplingZero0();
    value.PointsWorld = LudusWaveSamplingZero1();
    value.Count = 0u;
    return value;
}
LudusWaveSamplingArray142 LudusWaveSamplingZero3()
{
    LudusWaveSamplingArray142 value;
    for (uint i = 0u; i < 8u; ++i)
    {
        value[i] = 0.0f;
    }
    return value;
}
WaveSamplingModel LudusWaveSamplingZero4()
{
    WaveSamplingModel value;
    value.Amplitudes = LudusWaveSamplingZero0();
    value.Alpha = LudusWaveSamplingZero3();
    value.Beta = LudusWaveSamplingZero3();
    value.Count = 0u;
    value.Bound = 0.0f;
    value.Acceptance = 0.0f;
    value.IsRejecting = false;
    return value;
}
#line 12 "wave_sampling.lusl"
static const uint WAVE_SAMPLING_TERMS = 8u;
static const uint WAVE_SAMPLING_TRIALS = 8u;
static const uint WAVE_SAMPLING_DIMENSIONS = 22u;
static const uint WAVE_SAMPLING_TRIAL_DIMENSIONS = 3u;
static const float WAVE_SAMPLING_CENTROID_WEIGHT = 1.0f / 3.0f;
#line 18 "wave_sampling.lusl"
static const float WAVE_SAMPLING_SIMPLEX_MEAN_SCALE = 2.0f;
#line 21 "wave_sampling.lusl"
static const uint WAVE_TERM_CAPACITY = 8u;
#line 23 "wave_sampling.lusl"
struct WaveSamplingTerms
{
    float2 Fields[8];
    float3 PointsWorld[8];
    uint Count;
};
WaveSamplingTerms BeginWaveSamplingTerms()
{
    WaveSamplingTerms terms = LudusWaveSamplingZero2();
    return terms;
}
#line 36 "wave_sampling.lusl"
void AddWaveSamplingTerm(inout WaveSamplingTerms inoutTerms, float2 field, float3 pointWorld)
{
    float power = dot(field, field);
    if ((((power > 0.0f) == false) || (IsFiniteBits(power) == false)) || (IsFiniteBits(pointWorld) == false))
    {
#line 40 "wave_sampling.lusl"
        return;
    }
#line 41 "wave_sampling.lusl"
    if (inoutTerms.Count < WAVE_SAMPLING_TERMS)
    {
        inoutTerms.Fields[inoutTerms.Count] = field;
        inoutTerms.PointsWorld[inoutTerms.Count] = pointWorld;
        inoutTerms.Count++;
        return;
    }
    uint weakest = 0u;
    for (uint index = 1u; index < WAVE_SAMPLING_TERMS; index++)
    {
        if (dot(inoutTerms.Fields[index], inoutTerms.Fields[index]) < dot(inoutTerms.Fields[weakest], inoutTerms.Fields[weakest]))
        {
            weakest = index;
        }
    }
#line 55 "wave_sampling.lusl"
    if (power > dot(inoutTerms.Fields[weakest], inoutTerms.Fields[weakest]))
    {
        inoutTerms.Fields[weakest] = field;
        inoutTerms.PointsWorld[weakest] = pointWorld;
    }
}
float2 MultiplyWaveSamplingFields(float2 first, float2 second)
{
    return MultiplyWaveField(first, second);
}
float2 MakeWaveSamplingPhase(float phase)
{
    return MakeWavePhase(phase);
}
#line 70 "wave_sampling.lusl"
float2 EvaluateWaveSamplingFirstDifference(float x)
{
    if (abs(x) < 0.5f)
    {
#line 75 "wave_sampling.lusl"
        float2 term = float2(1.0f, 0.0f);
        float2 sum = term;
        for (uint n = 1u; n < 12u; n++)
        {
            term = MultiplyWaveSamplingFields(term, float2(0.0f, x)) / float(n + 1u);
            sum += term;
        }
        return sum;
    }
    return float2(sin(x) / x, (1.0f - cos(x)) / x);
}
#line 88 "wave_sampling.lusl"
float2 EvaluateWaveTriangleCharacteristic(float alpha, float beta)
{
    float t0 = 0.0f;
    float t1 = alpha;
    float t2 = beta;
    if (t0 > t1)
    {
        float saved = t0;
        t0 = t1;
        t1 = saved;
    }
    if (t1 > t2)
    {
        float saved = t1;
        t1 = t2;
        t2 = saved;
    }
    if (t0 > t1)
    {
        float saved = t0;
        t0 = t1;
        t1 = saved;
    }
    if ((t2 - t0) < 2.0f)
    {
#line 114 "wave_sampling.lusl"
        float2 x = float2(0.0f, t0 - t1);
        float2 y = float2(0.0f, t2 - t1);
        float2 power = float2(1.0f, 0.0f);
        float2 homogeneous = float2(1.0f, 0.0f);
        float factorial = 2.0f;
        float2 sum = homogeneous / factorial;
        for (uint n = 1u; n < 20u; n++)
        {
            power = MultiplyWaveSamplingFields(power, x);
            homogeneous = power + MultiplyWaveSamplingFields(y, homogeneous);
            factorial *= float(n + 2u);
            sum += homogeneous / factorial;
        }
        return MultiplyWaveSamplingFields(MakeWaveSamplingPhase(t1), sum) * WAVE_SAMPLING_SIMPLEX_MEAN_SCALE;
    }
    float2 upper = MultiplyWaveSamplingFields(MakeWaveSamplingPhase(t1), EvaluateWaveSamplingFirstDifference(t2 - t1));
    float2 lower = MultiplyWaveSamplingFields(MakeWaveSamplingPhase(t0), EvaluateWaveSamplingFirstDifference(t1 - t0));
#line 132 "wave_sampling.lusl"
    float2 difference = upper - lower;
    float scale = WAVE_SAMPLING_SIMPLEX_MEAN_SCALE / (t2 - t0);
    return float2(difference.y * scale, (-difference.x) * scale);
}
#line 138 "wave_sampling.lusl"
struct WaveSamplingModel
{
    float2 Amplitudes[8];
    float Alpha[8];
    float Beta[8];
    uint Count;
    float Bound;
    float Acceptance;
    bool IsRejecting;
};
WaveSamplingModel MakeClassicalWaveSamplingModel()
{
    WaveSamplingModel model = LudusWaveSamplingZero4();
    model.Acceptance = 1.0f;
    return model;
}
WaveSamplingModel MakeWaveSamplingModel(WaveSamplingTerms terms, float3 corner0World, float3 corner1World, float3 corner2World, float wavelengthWorld)
{
#line 160 "wave_sampling.lusl"
    WaveSamplingModel model = MakeClassicalWaveSamplingModel();
    if (((wavelengthWorld > 0.0f) == false) || (IsFiniteBits(wavelengthWorld) == false))
    {
#line 162 "wave_sampling.lusl"
        return model;
    }
#line 163 "wave_sampling.lusl"
    float wavenumber = (2.0f * PI) / wavelengthWorld;
    float3 centroidWorld = ((corner0World + corner1World) + corner2World) * WAVE_SAMPLING_CENTROID_WEIGHT;
    float3 firstEdgeWorld = corner1World - corner0World;
    float3 secondEdgeWorld = corner2World - corner0World;
    float3 cornerOffsetWorld = corner0World - centroidWorld;
    float magnitudeSum = 0.0f;
    for (uint index = 0u; (index < terms.Count) && (index < WAVE_SAMPLING_TERMS); index++)
    {
        float3 offsetWorld = terms.PointsWorld[index] - centroidWorld;
        float distanceWorld = length(offsetWorld);
        if (((distanceWorld > 0.0f) == false) || (IsFiniteBits(distanceWorld) == false))
        {
#line 174 "wave_sampling.lusl"
            continue;
        }
#line 175 "wave_sampling.lusl"
        float3 wavevector = offsetWorld * (wavenumber / distanceWorld);
        uint slot = model.Count;
        model.Count++;
        model.Amplitudes[slot] = MultiplyWaveSamplingFields(terms.Fields[index], MakeWaveSamplingPhase(dot(wavevector, cornerOffsetWorld)));
#line 180 "wave_sampling.lusl"
        model.Alpha[slot] = dot(wavevector, firstEdgeWorld);
        model.Beta[slot] = dot(wavevector, secondEdgeWorld);
        magnitudeSum += length(terms.Fields[index]);
    }
    model.Bound = magnitudeSum * magnitudeSum;
    if (((model.Count < 2u) || ((model.Bound > 0.0f) == false)) || (IsFiniteBits(model.Bound) == false))
    {
#line 186 "wave_sampling.lusl"
        return model;
    }
#line 187 "wave_sampling.lusl"
    float mean = 0.0f;
    for (uint first = 0u; first < model.Count; first++)
    {
        mean += dot(model.Amplitudes[first], model.Amplitudes[first]);
        for (uint second = first + 1u; second < model.Count; second++)
        {
            float2 pair = MultiplyWaveSamplingFields(model.Amplitudes[first], float2(model.Amplitudes[second].x, -model.Amplitudes[second].y));
#line 195 "wave_sampling.lusl"
            float2 characteristic = EvaluateWaveTriangleCharacteristic(model.Alpha[first] - model.Alpha[second], model.Beta[first] - model.Beta[second]);
#line 197 "wave_sampling.lusl"
            mean += 2.0f * MultiplyWaveSamplingFields(pair, characteristic).x;
        }
    }
    float acceptance = mean / model.Bound;
    if (((acceptance > 0.0f) == false) || (IsFiniteBits(acceptance) == false))
    {
#line 202 "wave_sampling.lusl"
        return model;
    }
#line 203 "wave_sampling.lusl"
    model.Acceptance = min(acceptance, 1.0f);
    model.IsRejecting = true;
    return model;
}
#line 208 "wave_sampling.lusl"
float EvaluateWaveSamplingAcceptance(WaveSamplingModel model, float2 barycentric)
{
    if (model.IsRejecting == false)
    {
#line 211 "wave_sampling.lusl"
        return 1.0f;
    }
#line 212 "wave_sampling.lusl"
    float2 field = float2(0.0f);
    for (uint index = 0u; index < model.Count; index++)
    {
#line 214 "wave_sampling.lusl"
        field += MultiplyWaveSamplingFields(model.Amplitudes[index], MakeWaveSamplingPhase((model.Alpha[index] * barycentric.x) + (model.Beta[index] * barycentric.y)));
    }
#line 217 "wave_sampling.lusl"
    return min(dot(field, field) / model.Bound, 1.0f);
}
#line 220 "wave_sampling.lusl"
float EvaluateWaveSamplingDensityRatio(WaveSamplingModel model, float2 barycentric)
{
    if (model.IsRejecting == false)
    {
#line 223 "wave_sampling.lusl"
        return 1.0f;
    }
#line 224 "wave_sampling.lusl"
    float remaining = 1.0f;
    for (uint trial = 1u; trial < WAVE_SAMPLING_TRIALS; trial++)
    {
#line 226 "wave_sampling.lusl"
        remaining *= 1.0f - model.Acceptance;
    }
#line 227 "wave_sampling.lusl"
    return ((EvaluateWaveSamplingAcceptance(model, barycentric) * (1.0f - remaining)) / model.Acceptance) + remaining;
}
bool IsWaveSamplingRejecting(WaveSamplingModel model)
{
    return model.IsRejecting;
}
#line 234 "wave_sampling.lusl"
float2 SampleWaveTriangleBarycentric(float first, float second)
{
    float root = sqrt(first);
    float b1 = root * (1.0f - second);
    return float2(b1, root - b1);
}
#line 245 "wave_sampling.lusl"
float2 SampleWaveSamplingBarycentric(WaveSamplingModel model, float2 classical, float draws[22])
{
    if (model.IsRejecting == false)
    {
#line 248 "wave_sampling.lusl"
        return classical;
    }
#line 249 "wave_sampling.lusl"
    float2 barycentric = classical;
    bool isAccepted = false;
    for (uint trial = 0u; trial < WAVE_SAMPLING_TRIALS; trial++)
    {
        if (isAccepted == false)
        {
            uint test = WAVE_SAMPLING_TRIAL_DIMENSIONS * trial;
            if (trial > 0u)
            {
#line 257 "wave_sampling.lusl"
                barycentric = SampleWaveTriangleBarycentric(draws[test - 2u], draws[test - 1u]);
            }
#line 258 "wave_sampling.lusl"
            isAccepted = ((trial + 1u) == WAVE_SAMPLING_TRIALS) || (draws[test] < EvaluateWaveSamplingAcceptance(model, barycentric));
        }
    }
#line 262 "wave_sampling.lusl"
    return barycentric;
}
// clang-format on
