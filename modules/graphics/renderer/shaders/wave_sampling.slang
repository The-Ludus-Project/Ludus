#pragma once
#include "wave_sampling_layout.h"
// GPU wave-aware light sampling: the binary32 twin of wave_sampling.cpp, which owns the attribution (Steinberg and
// Pharr 2026, "Wave Tracing", Section 5.2.1), the declared proposal, acceptance rule and bound, and their limits
// (render-graph-authoring.md, "Wave-aware light sampling"). Included by wave_edge_diffraction.slang, whose UTD walk
// records the terms. The includer provides PI, as scene_shader.slang does.
static const uint WAVE_SAMPLING_TERMS = LUDUS_WAVE_SAMPLING_TERMS;
static const uint WAVE_SAMPLING_TRIALS = LUDUS_WAVE_SAMPLING_TRIALS;
static const uint WAVE_SAMPLING_DIMENSIONS = LUDUS_WAVE_SAMPLING_DIMENSIONS;
static const uint WAVE_SAMPLING_TRIAL_DIMENSIONS = LUDUS_WAVE_SAMPLING_TRIAL_DIMENSIONS;
static const float WAVE_SAMPLING_CENTROID_WEIGHT = 1.0 / 3;
/// The simplex's mean doubles its integral, whose area is one half.
static const float WAVE_SAMPLING_SIMPLEX_MEAN_SCALE = 2;
/// The single-edge UTD terms of one light segment (WaveSamplingTerms in wave_sampling.h): each term's field at the
/// receiver and the first point its path visits after the source.
struct WaveSamplingTerms
{
    float2 Fields[LUDUS_WAVE_SAMPLING_TERMS];
    float3 PointsWorld[LUDUS_WAVE_SAMPLING_TERMS];
    uint Count;
};
WaveSamplingTerms BeginWaveSamplingTerms()
{
    WaveSamplingTerms terms = (WaveSamplingTerms)0;
    return terms;
}
/// AddWaveSamplingTerm in wave_sampling.cpp: a full list replaces its weakest term by a stronger one; ties keep the
/// earlier term; a zero or nonfinite field adds nothing.
void AddWaveSamplingTerm(inout WaveSamplingTerms inoutTerms, float2 field, float3 pointWorld)
{
    float power = dot(field, field);
    if ((power > 0) == false || isfinite(power) == false || all(isfinite(pointWorld)) == false)
        return;
    if (inoutTerms.Count < WAVE_SAMPLING_TERMS)
    {
        inoutTerms.Fields[inoutTerms.Count] = field;
        inoutTerms.PointsWorld[inoutTerms.Count] = pointWorld;
        ++inoutTerms.Count;
        return;
    }
    uint weakest = 0;
    for (uint index = 1; index < WAVE_SAMPLING_TERMS; ++index)
    {
        if (dot(inoutTerms.Fields[index], inoutTerms.Fields[index]) <
            dot(inoutTerms.Fields[weakest], inoutTerms.Fields[weakest]))
            weakest = index;
    }
    if (power > dot(inoutTerms.Fields[weakest], inoutTerms.Fields[weakest]))
    {
        inoutTerms.Fields[weakest] = field;
        inoutTerms.PointsWorld[weakest] = pointWorld;
    }
}
float2 MultiplyWaveSamplingFields(float2 first, float2 second)
{
    return float2(first.x * second.x - first.y * second.y, first.x * second.y + first.y * second.x);
}
float2 MakeWaveSamplingPhase(float phase)
{
    return float2(cos(phase), sin(phase));
}
/// (exp(i x) - 1) / (i x).
float2 EvaluateWaveSamplingFirstDifference(float x)
{
    if (abs(x) < LUDUS_WAVE_SAMPLING_DIFFERENCE_SERIES_ARGUMENT)
    {
        // sum (i x)^n / (n + 1)!
        float2 term = float2(1, 0);
        float2 sum = term;
        for (uint n = 1; n < LUDUS_WAVE_SAMPLING_DIFFERENCE_TERMS; ++n)
        {
            term = MultiplyWaveSamplingFields(term, float2(0, x)) / float(n + 1);
            sum += term;
        }
        return sum;
    }
    return float2(sin(x) / x, (1 - cos(x)) / x);
}
/// EvaluateWaveTriangleCharacteristic in wave_sampling.cpp: the mean over the unit simplex of
/// exp(i (alpha u + beta v)), twice the second divided difference of exp at i {0, alpha, beta}.
float2 EvaluateWaveTriangleCharacteristic(float alpha, float beta)
{
    float t0 = 0;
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
    if (t2 - t0 < LUDUS_WAVE_SAMPLING_SERIES_SPREAD)
    {
        // exp(i t1) sum h_n(x, y) / (n + 2)!, h_n = x^n + y h_(n-1), x = i (t0 - t1), y = i (t2 - t1).
        float2 x = float2(0, t0 - t1);
        float2 y = float2(0, t2 - t1);
        float2 power = float2(1, 0);
        float2 homogeneous = float2(1, 0);
        float factorial = 2;
        float2 sum = homogeneous / factorial;
        for (uint n = 1; n < LUDUS_WAVE_SAMPLING_SERIES_TERMS; ++n)
        {
            power = MultiplyWaveSamplingFields(power, x);
            homogeneous = power + MultiplyWaveSamplingFields(y, homogeneous);
            factorial *= float(n + 2);
            sum += homogeneous / factorial;
        }
        return MultiplyWaveSamplingFields(MakeWaveSamplingPhase(t1), sum) * WAVE_SAMPLING_SIMPLEX_MEAN_SCALE;
    }
    float2 upper = MultiplyWaveSamplingFields(MakeWaveSamplingPhase(t1), EvaluateWaveSamplingFirstDifference(t2 - t1));
    float2 lower = MultiplyWaveSamplingFields(MakeWaveSamplingPhase(t0), EvaluateWaveSamplingFirstDifference(t1 - t0));
    // (upper - lower) / (i (t2 - t0)).
    float2 difference = upper - lower;
    float scale = WAVE_SAMPLING_SIMPLEX_MEAN_SCALE / (t2 - t0);
    return float2(difference.y * scale, -difference.x * scale);
}
/// MakeWaveSamplingModel in wave_sampling.cpp: a_l(b1, b2) = Amplitudes[l] exp(i (Alpha[l] b1 + Beta[l] b2)) over an
/// emitter triangle, the acceptance bound (sum |A_l|)^2 and one trial's acceptance probability.
struct WaveSamplingModel
{
    float2 Amplitudes[LUDUS_WAVE_SAMPLING_TERMS];
    float Alpha[LUDUS_WAVE_SAMPLING_TERMS];
    float Beta[LUDUS_WAVE_SAMPLING_TERMS];
    uint Count;
    float Bound;
    float Acceptance;
    bool IsRejecting;
};
WaveSamplingModel MakeClassicalWaveSamplingModel()
{
    WaveSamplingModel model = (WaveSamplingModel)0;
    model.Acceptance = 1;
    return model;
}
WaveSamplingModel MakeWaveSamplingModel(WaveSamplingTerms terms,
                                        float3 corner0World,
                                        float3 corner1World,
                                        float3 corner2World,
                                        float wavelengthWorld)
{
    WaveSamplingModel model = MakeClassicalWaveSamplingModel();
    if ((wavelengthWorld > 0) == false || isfinite(wavelengthWorld) == false)
        return model;
    float wavenumber = 2 * PI / wavelengthWorld;
    float3 centroidWorld = (corner0World + corner1World + corner2World) * WAVE_SAMPLING_CENTROID_WEIGHT;
    float3 firstEdgeWorld = corner1World - corner0World;
    float3 secondEdgeWorld = corner2World - corner0World;
    float3 cornerOffsetWorld = corner0World - centroidWorld;
    float magnitudeSum = 0;
    for (uint index = 0; index < terms.Count && index < WAVE_SAMPLING_TERMS; ++index)
    {
        float3 offsetWorld = terms.PointsWorld[index] - centroidWorld;
        float distanceWorld = length(offsetWorld);
        if ((distanceWorld > 0) == false || isfinite(distanceWorld) == false)
            continue;
        float3 wavevector = offsetWorld * (wavenumber / distanceWorld);
        uint slot = model.Count;
        ++model.Count;
        model.Amplitudes[slot] =
            MultiplyWaveSamplingFields(terms.Fields[index], MakeWaveSamplingPhase(dot(wavevector, cornerOffsetWorld)));
        model.Alpha[slot] = dot(wavevector, firstEdgeWorld);
        model.Beta[slot] = dot(wavevector, secondEdgeWorld);
        magnitudeSum += length(terms.Fields[index]);
    }
    model.Bound = magnitudeSum * magnitudeSum;
    if (model.Count < 2 || (model.Bound > 0) == false || isfinite(model.Bound) == false)
        return model;
    float mean = 0;
    for (uint first = 0; first < model.Count; ++first)
    {
        mean += dot(model.Amplitudes[first], model.Amplitudes[first]);
        for (uint second = first + 1; second < model.Count; ++second)
        {
            float2 pair = MultiplyWaveSamplingFields(model.Amplitudes[first],
                                                     float2(model.Amplitudes[second].x, -model.Amplitudes[second].y));
            float2 characteristic = EvaluateWaveTriangleCharacteristic(model.Alpha[first] - model.Alpha[second],
                                                                       model.Beta[first] - model.Beta[second]);
            mean += 2 * MultiplyWaveSamplingFields(pair, characteristic).x;
        }
    }
    float acceptance = mean / model.Bound;
    if ((acceptance > 0) == false || isfinite(acceptance) == false)
        return model;
    model.Acceptance = min(acceptance, 1.0);
    model.IsRejecting = true;
    return model;
}
/// |sum a_l(b)|^2 / B, at most one; one when the model is not rejecting.
float EvaluateWaveSamplingAcceptance(WaveSamplingModel model, float2 barycentric)
{
    if (model.IsRejecting == false)
        return 1;
    float2 field = float2(0);
    for (uint index = 0; index < model.Count; ++index)
        field += MultiplyWaveSamplingFields(
            model.Amplitudes[index],
            MakeWaveSamplingPhase(model.Alpha[index] * barycentric.x + model.Beta[index] * barycentric.y));
    return min(dot(field, field) / model.Bound, 1.0);
}
/// The sampled point's density relative to the area-uniform density: a (1 - (1 - P)^(K - 1)) / P + (1 - P)^(K - 1).
float EvaluateWaveSamplingDensityRatio(WaveSamplingModel model, float2 barycentric)
{
    if (model.IsRejecting == false)
        return 1;
    float remaining = 1;
    for (uint trial = 1; trial < WAVE_SAMPLING_TRIALS; ++trial)
        remaining *= 1 - model.Acceptance;
    return EvaluateWaveSamplingAcceptance(model, barycentric) * (1 - remaining) / model.Acceptance + remaining;
}
bool IsWaveSamplingRejecting(WaveSamplingModel model)
{
    return model.IsRejecting;
}
/// The area-uniform barycentric point of two unit draws: (sqrt(first) (1 - second), sqrt(first) second).
float2 SampleWaveTriangleBarycentric(float first, float second)
{
    float root = sqrt(first);
    float b1 = root * (1 - second);
    return float2(b1, root - b1);
}
/// SampleWaveSamplingPoint in wave_sampling.cpp: Section 5.2.1's rejection procedure over the triangle. Trial 0 tests
/// the classical point `classical` with draws[0]; trial k >= 1 places its area-uniform point with draws[3 k - 2] and
/// draws[3 k - 1] and tests it with draws[3 k] against EvaluateWaveSamplingAcceptance. The last trial is taken without
/// a test. Returns the accepted barycentric point, or `classical` when the model is not rejecting; its density relative
/// to the classical proposal is EvaluateWaveSamplingDensityRatio.
float2 SampleWaveSamplingBarycentric(WaveSamplingModel model, float2 classical, float draws[WAVE_SAMPLING_DIMENSIONS])
{
    if (model.IsRejecting == false)
        return classical;
    float2 barycentric = classical;
    bool isAccepted = false;
    for (uint trial = 0; trial < WAVE_SAMPLING_TRIALS; ++trial)
    {
        if (isAccepted == false)
        {
            uint test = WAVE_SAMPLING_TRIAL_DIMENSIONS * trial;
            if (trial > 0)
                barycentric = SampleWaveTriangleBarycentric(draws[test - 2], draws[test - 1]);
            isAccepted =
                trial + 1 == WAVE_SAMPLING_TRIALS || draws[test] < EvaluateWaveSamplingAcceptance(model, barycentric);
        }
    }
    return barycentric;
}
