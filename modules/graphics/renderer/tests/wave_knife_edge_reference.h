#pragma once
#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/wave_tracing.hpp>

// Paraxial multiple knife-edge reference for the multiple-edge UTD operator (issue #2579). It shares no code with the
// production operator. Behind parallel absorbing half-planes, the Fresnel-Kirchhoff field relative to the unobstructed
// one is a ratio of Gaussian integrals over the open half-lines of the screens: the double Fresnel integral for two
// edges, and the n-fold integral in general. Thanks to Lewis E. Vogler, "An attenuation function for multiple
// knife-edge diffraction", Radio Science 17(6), 1541-1546 (1982), https://doi.org/10.1029/RS017i006p01541 , for that
// formulation and for evaluating it on contours rotated by pi/4, where its Gaussian decays. Vogler expands the rotated
// integral in a series; here it is integrated directly by Simpson quadrature. Free coordinates are integrated
// analytically (a Schur complement), and a half-line whose corner gradient would make its rotated integrand grow is
// replaced by the whole line minus the opposite half-line. Fields use the operator's exp(-i k d) phase convention.
namespace wave_test
{
using ludus::foundation::float64;
using ludus::foundation::uint32;
using ludus::foundation::usize;
using ludus::graphics::renderer::WaveField;
namespace math = ludus::foundation::math;
namespace foundation = ludus::foundation;

/// Most screens of a knife-edge series.
inline constexpr usize KNIFE_EDGE_MAX_SCREENS = 3;
/// Simpson intervals per rotated coordinate: the integrand decays and oscillates through about six turns over its
/// span. One or two coordinates take the finer count (quadrature error near 1e-6), three the coarser (near 1e-4).
inline constexpr uint32 KNIFE_EDGE_INTERVALS = 400;
inline constexpr uint32 KNIFE_EDGE_VOLUME_INTERVALS = 160;
/// The rotated integrands are truncated where their bound falls to exp(-36).
inline constexpr float64 KNIFE_EDGE_DECAY_SPAN = 36;

/// One absorbing half-plane of a series, perpendicular to the axis: it blocks heights below EdgeHeightWorld.
struct KnifeEdgeScreen final
{
    /// Distance along the axis from the previous screen (or the source) to this one, in metres.
    float64 DistanceWorld = 0;
    /// Height of the edge above the axis, in metres.
    float64 EdgeHeightWorld = 0;
};
/// Parallel knife edges between a point source (or a plane wave along the axis) on the axis and a receiver.
struct KnifeEdgeSeries final
{
    foundation::StaticArray<KnifeEdgeScreen, KNIFE_EDGE_MAX_SCREENS> Screens{};
    uint32 Count = 0;
    /// Distance from the last screen to the receiver, and the receiver's height.
    float64 ReceiverDistanceWorld = 0;
    float64 ReceiverHeightWorld = 0;
    /// The source is a plane wave; the first screen's DistanceWorld is then ignored.
    bool IsPlaneWave = false;
    /// A plane wave's small tilt towards +y, in radians: its phase at the first screen is exp(-i k slope y).
    float64 PlaneWaveSlope = 0;
};

namespace knife_edge_detail
{
inline WaveField Add(WaveField first, WaveField second)
{
    return {first.Real + second.Real, first.Imaginary + second.Imaginary};
}
inline WaveField Scale(WaveField field, float64 scale)
{
    return {field.Real * scale, field.Imaginary * scale};
}
inline WaveField Multiply(WaveField first, WaveField second)
{
    return {first.Real * second.Real - first.Imaginary * second.Imaginary,
            first.Real * second.Imaginary + first.Imaginary * second.Real};
}
inline WaveField Exponential(WaveField exponent)
{
    const float64 magnitude = math::Exp(exponent.Real);
    return {magnitude * math::Cos(exponent.Imaginary), magnitude * math::Sin(exponent.Imaginary)};
}
/// How one coordinate is integrated: over the whole line, or a half-line above or below its edge.
enum class Range : ludus::foundation::uint8
{
    Whole,
    Above,
    Below,
};
/// A symmetric matrix over the coordinates of a series.
using KnifeEdgeMatrix =
    foundation::StaticArray<foundation::StaticArray<float64, KNIFE_EDGE_MAX_SCREENS>, KNIFE_EDGE_MAX_SCREENS>;
/// The quadratic phase y^T A y - 2 b^T y over the coordinates still integrated, and the factor already taken out.
struct GaussianForm final
{
    KnifeEdgeMatrix A{};
    foundation::StaticArray<float64, KNIFE_EDGE_MAX_SCREENS> B{};
    foundation::StaticArray<float64, KNIFE_EDGE_MAX_SCREENS> Heights{};
    foundation::StaticArray<Range, KNIFE_EDGE_MAX_SCREENS> Ranges{};
    uint32 Count = 0;
    WaveField Factor{1, 0};
};
/// Integrate coordinate `index` over the whole line: sqrt(pi / (i k A_jj)) exp(i k b_j^2 / A_jj), leaving the Schur
/// complement of A and the matching b on the other coordinates.
inline GaussianForm Marginalize(const GaussianForm& form, uint32 index, float64 wavenumber)
{
    GaussianForm result;
    const float64 pivot = form.A[index][index];
    const float64 magnitude = math::Sqrt(math::kPi / (wavenumber * pivot));
    const float64 phase = wavenumber * form.B[index] * form.B[index] / pivot - math::kPi / 4;
    result.Factor = Multiply(form.Factor, {magnitude * math::Cos(phase), magnitude * math::Sin(phase)});
    uint32 row = 0;
    for (uint32 first = 0; first < form.Count; ++first)
    {
        if (first == index)
        {
            continue;
        }
        uint32 column = 0;
        for (uint32 second = 0; second < form.Count; ++second)
        {
            if (second == index)
            {
                continue;
            }
            result.A[row][column] = form.A[first][second] - form.A[first][index] * form.A[index][second] / pivot;
            ++column;
        }
        result.B[row] = form.B[first] - form.A[first][index] * form.B[index] / pivot;
        result.Heights[row] = form.Heights[first];
        result.Ranges[row] = form.Ranges[first];
        ++row;
    }
    result.Count = form.Count - 1;
    return result;
}
/// trace(A^-1) of a positive definite form of up to three coordinates, from its principal minors.
inline float64 TraceInverse(const GaussianForm& form)
{
    const KnifeEdgeMatrix& a = form.A;
    if (form.Count == 1)
    {
        return 1 / a[0][0];
    }
    if (form.Count == 2)
    {
        return (a[0][0] + a[1][1]) / (a[0][0] * a[1][1] - a[0][1] * a[1][0]);
    }
    const float64 minor00 = a[1][1] * a[2][2] - a[1][2] * a[2][1];
    const float64 minor11 = a[0][0] * a[2][2] - a[0][2] * a[2][0];
    const float64 minor22 = a[0][0] * a[1][1] - a[0][1] * a[1][0];
    const float64 determinant = a[0][0] * minor00 - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
                                a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
    return (minor00 + minor11 + minor22) / determinant;
}
/// The integral of exp(-i k (y^T A y - 2 b^T y)) over the form's ranges, every one of them a half-line whose rotated
/// contour y = h + sign exp(-i pi/4) t decays: sign times the corner gradient is nonnegative.
inline WaveField IntegrateRotated(const GaussianForm& form, float64 wavenumber)
{
    const WaveField rotation{math::Cos(math::kPi / 4), -math::Sin(math::kPi / 4)};
    foundation::StaticArray<float64, KNIFE_EDGE_MAX_SCREENS> signs{};
    foundation::StaticArray<float64, KNIFE_EDGE_MAX_SCREENS> steps{};
    foundation::StaticArray<uint32, KNIFE_EDGE_MAX_SCREENS> intervals{};
    // The quadratic part decays at least as exp(-k lambda t^2), with lambda the smallest eigenvalue of A, which is at
    // least 1 / trace(A^-1); each coordinate's linear part decays as exp(-k |g_j| t_j / sqrt(2)).
    const float64 smallest = 1 / TraceInverse(form);
    for (uint32 row = 0; row < form.Count; ++row)
    {
        float64 gradient = -2 * form.B[row];
        for (uint32 column = 0; column < form.Count; ++column)
        {
            gradient += 2 * form.A[row][column] * form.Heights[column];
        }
        signs[row] = form.Ranges[row] == Range::Above ? 1.0 : -1.0;
        float64 span = math::Sqrt(KNIFE_EDGE_DECAY_SPAN / (wavenumber * smallest));
        const float64 linear = signs[row] * gradient * wavenumber / math::Sqrt(2.0);
        if (linear > 0)
        {
            span = math::Min(span, KNIFE_EDGE_DECAY_SPAN / linear);
        }
        intervals[row] = form.Count == KNIFE_EDGE_MAX_SCREENS ? KNIFE_EDGE_VOLUME_INTERVALS : KNIFE_EDGE_INTERVALS;
        steps[row] = span / static_cast<float64>(intervals[row]);
    }
    WaveField sum{};
    foundation::StaticArray<uint32, KNIFE_EDGE_MAX_SCREENS> node{};
    bool hasNext = true;
    while (hasNext == true)
    {
        float64 weight = 1;
        foundation::StaticArray<WaveField, KNIFE_EDGE_MAX_SCREENS> y{};
        for (uint32 row = 0; row < form.Count; ++row)
        {
            const uint32 index = node[row];
            weight *= index == 0 || index == intervals[row] ? 1.0 : (index % 2 == 1 ? 4.0 : 2.0);
            const float64 t = static_cast<float64>(index) * steps[row];
            y[row] = Add({form.Heights[row], 0}, Scale(rotation, signs[row] * t));
        }
        WaveField phase{};
        for (uint32 row = 0; row < form.Count; ++row)
        {
            WaveField product{};
            for (uint32 column = 0; column < form.Count; ++column)
            {
                product = Add(product, Scale(y[column], form.A[row][column]));
            }
            phase = Add(phase, Multiply(y[row], Add(product, {-2 * form.B[row], 0})));
        }
        // exp(-i k phase).
        sum = Add(sum, Scale(Exponential({wavenumber * phase.Imaginary, -wavenumber * phase.Real}), weight));
        hasNext = false;
        for (uint32 row = 0; row < form.Count; ++row)
        {
            if (node[row] < intervals[row])
            {
                ++node[row];
                hasNext = true;
                break;
            }
            node[row] = 0;
        }
    }
    // dy = sign exp(-i pi/4) dt, and a half-line below its edge runs from minus infinity up to it, against t: both
    // orientations give exp(-i pi/4) dt.
    WaveField jacobian{1, 0};
    for (uint32 row = 0; row < form.Count; ++row)
    {
        jacobian = Multiply(jacobian, Scale(rotation, steps[row] / 3));
    }
    return Multiply(form.Factor, Multiply(jacobian, sum));
}
/// The integral of exp(-i k (y^T A y - 2 b^T y)) over the form's ranges.
inline WaveField IntegrateForm(const GaussianForm& form, float64 wavenumber)
{
    for (uint32 index = 0; index < form.Count; ++index)
    {
        if (form.Ranges[index] == Range::Whole)
        {
            return IntegrateForm(Marginalize(form, index, wavenumber), wavenumber);
        }
    }
    if (form.Count == 0)
    {
        return form.Factor;
    }
    for (uint32 row = 0; row < form.Count; ++row)
    {
        float64 gradient = -2 * form.B[row];
        for (uint32 column = 0; column < form.Count; ++column)
        {
            gradient += 2 * form.A[row][column] * form.Heights[column];
        }
        const float64 sign = form.Ranges[row] == Range::Above ? 1.0 : -1.0;
        if (sign * gradient < 0)
        {
            // This half-line is the whole line minus the opposite half-line, whose rotated contour decays.
            GaussianForm whole = form;
            whole.Ranges[row] = Range::Whole;
            GaussianForm opposite = form;
            opposite.Ranges[row] = form.Ranges[row] == Range::Above ? Range::Below : Range::Above;
            return Add(IntegrateForm(whole, wavenumber), Scale(IntegrateForm(opposite, wavenumber), -1));
        }
    }
    return IntegrateRotated(form, wavenumber);
}
} // namespace knife_edge_detail

/// Paraxial Fresnel-Kirchhoff field behind the series of absorbing knife edges, relative to the unobstructed field at
/// the receiver: the ratio of the integral of exp(-i k sum (y_{j+1} - y_j)^2 / (2 d_j)) over the screens' open
/// half-lines (heights above each edge) to its integral over whole lines. One screen gives EvaluateFresnelEdge.
inline WaveField EvaluateKnifeEdgeSeries(const KnifeEdgeSeries& series, float64 wavelengthWorld)
{
    using namespace knife_edge_detail;
    const float64 wavenumber = 2 * math::kPi / wavelengthWorld;
    GaussianForm form;
    form.Count = series.Count;
    for (uint32 index = 0; index < series.Count; ++index)
    {
        const float64 before =
            index == 0 && series.IsPlaneWave == true ? 0.0 : 1 / (2 * series.Screens[index].DistanceWorld);
        const float64 after = 1 / (2 * (index + 1 < series.Count ? series.Screens[index + 1].DistanceWorld
                                                                 : series.ReceiverDistanceWorld));
        form.A[index][index] = before + after;
        if (index + 1 < series.Count)
        {
            form.A[index][index + 1] = -after;
            form.A[index + 1][index] = -after;
        }
        form.Heights[index] = series.Screens[index].EdgeHeightWorld;
        form.Ranges[index] = Range::Above;
    }
    form.B[series.Count - 1] += series.ReceiverHeightWorld / (2 * series.ReceiverDistanceWorld);
    if (series.IsPlaneWave == true)
    {
        form.B[0] -= series.PlaneWaveSlope * 0.5;
    }
    GaussianForm open = form;
    for (uint32 index = 0; index < series.Count; ++index)
    {
        open.Ranges[index] = Range::Whole;
    }
    const WaveField blocked = IntegrateForm(form, wavenumber);
    const WaveField unobstructed = IntegrateForm(open, wavenumber);
    const float64 power = unobstructed.Real * unobstructed.Real + unobstructed.Imaginary * unobstructed.Imaginary;
    return {(blocked.Real * unobstructed.Real + blocked.Imaginary * unobstructed.Imaginary) / power,
            (blocked.Imaginary * unobstructed.Real - blocked.Real * unobstructed.Imaginary) / power};
}
} // namespace wave_test
