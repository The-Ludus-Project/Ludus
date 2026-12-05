#include "internal/wave_sampling.h"

#include <ludus/foundation/math/scalar.hpp>

// Thanks to Shlomi Steinberg and Matt Pharr, "Wave Tracing: Generalizing The Path Integral To Wave Optics", Computer
// Graphics Forum 45(2), e70322 (2026), Section 5.2.1 ("Importance sampling"), https://doi.org/10.1111/cgf.70322 :
// a scattered direction is drawn from the incoherent sum of an interaction's terms and accepted with the ratio of
// their interfering sum to N times the incoherent sum, which Cauchy-Schwarz (their Eqs. 15 and 16) bounds by one.
//
// Here the interaction is a light segment's free-space diffraction and the sampled direction is next-event
// estimation's light point (render-graph-authoring.md, "Wave-aware light sampling"). Departures, each declared there:
// - The terms are the UTD decomposition of the segment for a source at the emitter triangle's centroid, each with
//   constant amplitude and a phase linear in the source position. Their incoherent sum is then constant, so the
//   proposal is the classical area-uniform point.
// - The bound is (sum |A_l|)^2, the triangle inequality, which is at most the paper's N sum |A_l|^2.
// - The paper redraws until acceptance. Here the K-th trial is taken without a test, so the density of the returned
//   point is known in closed form: with acceptance probability a(s) and P = E[a] under the proposal,
//   p(s) / q(s) = a(s) (1 - (1 - P)^(K - 1)) / P + (1 - P)^(K - 1). P is exact: the mean of each cross term over the
//   triangle is its characteristic function, a second divided difference of the exponential.
// The estimator divides by that density, so it is unbiased for any model; the model only sets its variance.
// This implementation is original.
namespace ludus::graphics::renderer::internal
{
namespace
{
constexpr float64 TWO_PI = 2 * math::kPi;
constexpr float64 CENTROID_WEIGHT = 1.0 / 3;
/// The simplex's mean doubles its integral, whose area is one half.
constexpr float64 SIMPLEX_MEAN_SCALE = 2;
WaveField AddFields(WaveField first, WaveField second) noexcept
{
    return {first.Real + second.Real, first.Imaginary + second.Imaginary};
}
WaveField SubtractFields(WaveField first, WaveField second) noexcept
{
    return {first.Real - second.Real, first.Imaginary - second.Imaginary};
}
WaveField MultiplyFields(WaveField first, WaveField second) noexcept
{
    return {first.Real * second.Real - first.Imaginary * second.Imaginary,
            first.Real * second.Imaginary + first.Imaginary * second.Real};
}
WaveField ScaleField(WaveField field, float64 scale) noexcept
{
    return {field.Real * scale, field.Imaginary * scale};
}
WaveField MakePhase(float64 phase) noexcept
{
    return {math::Cos(phase), math::Sin(phase)};
}
float64 GetPower(WaveField field) noexcept
{
    return field.Real * field.Real + field.Imaginary * field.Imaginary;
}
/// (exp(i x) - 1) / (i x): the first divided difference of exp(i t) over [0, x] in i t.
WaveField EvaluateFirstDifference(float64 x) noexcept
{
    if (math::Abs(x) < LUDUS_WAVE_SAMPLING_DIFFERENCE_SERIES_ARGUMENT)
    {
        // sum (i x)^n / (n + 1)!
        WaveField term{1, 0};
        WaveField sum = term;
        for (uint32 n = 1; n < LUDUS_WAVE_SAMPLING_DIFFERENCE_TERMS; ++n)
        {
            term = ScaleField(MultiplyFields(term, {0, x}), 1.0 / static_cast<float64>(n + 1));
            sum = AddFields(sum, term);
        }
        return sum;
    }
    return {math::Sin(x) / x, (1 - math::Cos(x)) / x};
}
/// exp(i first) (exp(i (second - first)) - 1) / (i (second - first)).
WaveField EvaluateFirstDividedDifference(float64 first, float64 second) noexcept
{
    return MultiplyFields(MakePhase(first), EvaluateFirstDifference(second - first));
}
} // namespace
void AddWaveSamplingTerm(WaveSamplingTerms& inoutTerms, WaveField field, math::Vector3d pointWorld) noexcept
{
    const float64 power = GetPower(field);
    if ((power > 0) == false || math::IsFinite(power) == false || math::IsFinite(pointWorld) == false)
    {
        return;
    }
    if (inoutTerms.Count < WAVE_SAMPLING_TERMS)
    {
        inoutTerms.Terms[inoutTerms.Count++] = { .Field = field, .PointWorld = pointWorld };
        return;
    }
    uint32 weakest = 0;
    for (uint32 index = 1; index < WAVE_SAMPLING_TERMS; ++index)
    {
        if (GetPower(inoutTerms.Terms[index].Field) < GetPower(inoutTerms.Terms[weakest].Field))
        {
            weakest = index;
        }
    }
    if (power > GetPower(inoutTerms.Terms[weakest].Field))
    {
        inoutTerms.Terms[weakest] = { .Field = field, .PointWorld = pointWorld };
    }
}
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the mean is symmetric in alpha and beta.
WaveField EvaluateWaveTriangleCharacteristic(float64 alpha, float64 beta) noexcept
{
    // The mean is twice the second divided difference of exp at i {0, alpha, beta}, a symmetric function of the three
    // phases. Sort them: t0 <= t1 <= t2.
    float64 t0 = 0;
    float64 t1 = alpha;
    float64 t2 = beta;
    if (t0 > t1)
    {
        const float64 saved = t0;
        t0 = t1;
        t1 = saved;
    }
    if (t1 > t2)
    {
        const float64 saved = t1;
        t1 = t2;
        t2 = saved;
    }
    if (t0 > t1)
    {
        const float64 saved = t0;
        t0 = t1;
        t1 = saved;
    }
    if (t2 - t0 < LUDUS_WAVE_SAMPLING_SERIES_SPREAD)
    {
        // About the middle phase: exp(i t1) sum h_n(x, y) / (n + 2)!, with x = i (t0 - t1), y = i (t2 - t1) and
        // h_n the complete homogeneous polynomial of degree n, h_n = x^n + y h_(n-1).
        const WaveField x{0, t0 - t1};
        const WaveField y{0, t2 - t1};
        WaveField power{1, 0};
        WaveField homogeneous{1, 0};
        float64 factorial = 2;
        WaveField sum = ScaleField(homogeneous, 1 / factorial);
        for (uint32 n = 1; n < LUDUS_WAVE_SAMPLING_SERIES_TERMS; ++n)
        {
            power = MultiplyFields(power, x);
            homogeneous = AddFields(power, MultiplyFields(y, homogeneous));
            factorial *= static_cast<float64>(n + 2);
            sum = AddFields(sum, ScaleField(homogeneous, 1 / factorial));
        }
        return ScaleField(MultiplyFields(MakePhase(t1), sum), SIMPLEX_MEAN_SCALE);
    }
    // The outer phases are at least the series spread apart, so the recursion divides by no small difference.
    const WaveField upper = EvaluateFirstDividedDifference(t1, t2);
    const WaveField lower = EvaluateFirstDividedDifference(t0, t1);
    // (upper - lower) / (i (t2 - t0)) = -i (upper - lower) / (t2 - t0).
    const WaveField difference = SubtractFields(upper, lower);
    const float64 scale = SIMPLEX_MEAN_SCALE / (t2 - t0);
    return {difference.Imaginary * scale, -difference.Real * scale};
}
WaveSamplingModel MakeWaveSamplingModel(const WaveSamplingTerms& terms,
                                        math::Vector3d corner0World,
                                        math::Vector3d corner1World,
                                        math::Vector3d corner2World,
                                        float64 wavelengthWorld) noexcept
{
    WaveSamplingModel model;
    if ((wavelengthWorld > 0) == false || math::IsFinite(wavelengthWorld) == false)
    {
        return model;
    }
    const float64 wavenumber = TWO_PI / wavelengthWorld;
    const math::Vector3d centroidWorld = (corner0World + corner1World + corner2World) * CENTROID_WEIGHT;
    const math::Vector3d firstEdgeWorld = corner1World - corner0World;
    const math::Vector3d secondEdgeWorld = corner2World - corner0World;
    const math::Vector3d cornerOffsetWorld = corner0World - centroidWorld;
    float64 magnitudeSum = 0;
    for (uint32 index = 0; index < terms.Count && index < WAVE_SAMPLING_TERMS; ++index)
    {
        const math::Vector3d offsetWorld = terms.Terms[index].PointWorld - centroidWorld;
        const float64 distanceWorld = math::Sqrt(math::Dot(offsetWorld, offsetWorld));
        if ((distanceWorld > 0) == false || math::IsFinite(distanceWorld) == false)
        {
            continue;
        }
        // Moving the source by d shortens the path to the term's point by t . d, with t the unit direction to it.
        const math::Vector3d wavevector = offsetWorld * (wavenumber / distanceWorld);
        const uint32 slot = model.Count++;
        model.Amplitudes[slot] =
            MultiplyFields(terms.Terms[index].Field, MakePhase(math::Dot(wavevector, cornerOffsetWorld)));
        model.Alpha[slot] = math::Dot(wavevector, firstEdgeWorld);
        model.Beta[slot] = math::Dot(wavevector, secondEdgeWorld);
        magnitudeSum += math::Sqrt(GetPower(terms.Terms[index].Field));
    }
    model.Bound = magnitudeSum * magnitudeSum;
    if (model.Count < 2 || (model.Bound > 0) == false || math::IsFinite(model.Bound) == false)
    {
        return model;
    }
    // The triangle's mean of |sum a_l|^2: the incoherent sum plus twice the real part of each pair's mean.
    float64 mean = 0;
    for (uint32 first = 0; first < model.Count; ++first)
    {
        mean += GetPower(model.Amplitudes[first]);
        for (uint32 second = first + 1; second < model.Count; ++second)
        {
            const WaveField conjugate{model.Amplitudes[second].Real, -model.Amplitudes[second].Imaginary};
            const WaveField pair = MultiplyFields(model.Amplitudes[first], conjugate);
            const WaveField characteristic =
                EvaluateWaveTriangleCharacteristic(model.Alpha[first] - model.Alpha[second],
                                                   model.Beta[first] - model.Beta[second]);
            mean += 2 * MultiplyFields(pair, characteristic).Real;
        }
    }
    const float64 acceptance = mean / model.Bound;
    if ((acceptance > 0) == false || math::IsFinite(acceptance) == false)
    {
        return model;
    }
    // The bound holds pointwise, so P exceeds one only by rounding.
    model.Acceptance = math::Min(acceptance, 1.0);
    model.IsRejecting = true;
    return model;
}
float64 EvaluateWaveSamplingAcceptance(const WaveSamplingModel& model, float64 b1, float64 b2) noexcept
{
    if (model.IsRejecting == false)
    {
        return 1;
    }
    WaveField field{};
    for (uint32 index = 0; index < model.Count; ++index)
    {
        field = AddFields(
            field,
            MultiplyFields(model.Amplitudes[index], MakePhase(model.Alpha[index] * b1 + model.Beta[index] * b2)));
    }
    return math::Min(GetPower(field) / model.Bound, 1.0);
}
float64 EvaluateWaveSamplingDensityRatio(const WaveSamplingModel& model, float64 b1, float64 b2) noexcept
{
    if (model.IsRejecting == false)
    {
        return 1;
    }
    // (1 - P)^(K - 1): the probability that the first K - 1 trials all reject.
    float64 remaining = 1;
    for (uint32 trial = 1; trial < WAVE_SAMPLING_TRIALS; ++trial)
    {
        remaining *= 1 - model.Acceptance;
    }
    return EvaluateWaveSamplingAcceptance(model, b1, b2) * (1 - remaining) / model.Acceptance + remaining;
}
WaveSamplingPoint SampleWaveTriangleBarycentric(float64 first, float64 second) noexcept
{
    const float64 root = math::Sqrt(first);
    const float64 b1 = root * (1 - second);
    return { .B1 = b1, .B2 = root - b1 };
}
WaveSamplingPoint SampleWaveSamplingPoint(const WaveSamplingModel& model,
                                          WaveSamplingPoint classical,
                                          const WaveSamplingDraws& draws) noexcept
{
    if (model.IsRejecting == false)
    {
        return classical;
    }
    WaveSamplingPoint point = classical;
    for (uint32 trial = 0; trial < WAVE_SAMPLING_TRIALS; ++trial)
    {
        const usize test = usize{WAVE_SAMPLING_TRIAL_DIMENSIONS} * trial;
        if (trial > 0)
        {
            point = SampleWaveTriangleBarycentric(draws.Draws[test - 2], draws.Draws[test - 1]);
        }
        if (trial + 1 == WAVE_SAMPLING_TRIALS ||
            draws.Draws[test] < EvaluateWaveSamplingAcceptance(model, point.B1, point.B2))
        {
            return point;
        }
    }
    return point;
}
} // namespace ludus::graphics::renderer::internal
