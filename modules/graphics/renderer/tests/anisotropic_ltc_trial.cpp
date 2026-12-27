#include "anisotropic_ltc_trial.h"
#include "../src/internal/ltc_table.h"
#include "anisotropic_ggx_oracle.h"

#include <ludus/foundation/math/linearly_transformed_cosine.hpp>
#include <ludus/foundation/math/projected_solid_angle.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_test_macros.hpp>

namespace ludus::renderer_tests::brush
{
namespace
{
namespace internal = graphics::renderer::internal;
constexpr usize FIT_SIDE = 32;
constexpr usize RESIDUAL_SIDE = 128;
constexpr usize PARAMETER_COUNT = 5;
using Parameters = StaticArray<float64, PARAMETER_COUNT>;

math::Vector3d MakeView(float64 degrees)
{
    const float64 angle = math::DegreesToRadians(degrees);
    return {0, math::Sin(angle), math::Cos(angle)};
}

struct Target
{
    math::Vector3d View;
    DistributionWidths Widths;
    float64 Cosine;
    float64 Sine;

    [[nodiscard]] LUDUS_INLINE math::Vector3d TransformToBrush(math::Vector3d directionTangent) const
    {
        return {Cosine * directionTangent.X + Sine * directionTangent.Y,
                Cosine * directionTangent.Y - Sine * directionTangent.X,
                directionTangent.Z};
    }

    [[nodiscard]] LUDUS_INLINE float64 Evaluate(math::Vector3d lightTangent) const
    {
        return EvaluateWhiteDirectionalBrdf(Widths, TransformToBrush(View), TransformToBrush(lightTangent)) *
               lightTangent.Z;
    }
};

Target MakeTarget(Brush brush, float64 viewDegrees)
{
    const float64 angle = math::DegreesToRadians(brush.IsMirrored == true ? -brush.Degrees : brush.Degrees);
    return {MakeView(viewDegrees),
            {float64(brush.IsEqual == true ? NARROW_ALPHA : WIDE_ALPHA), float64(NARROW_ALPHA)},
            math::Cos(angle),
            math::Sin(angle)};
}

// Thanks to Aakash KT, Eric Heitz, Jonathan Dupuy and P. J. Narayanan, "Bringing Linearly Transformed
// Cosines to Anisotropic GGX", I3D 2022, Eqs. 2, 7 and 8, https://arxiv.org/abs/2203.11904.
// Trial v1 fixes both widths and the view meridian. Fit a horizon-preserving triangular inverse,
// not the paper's general 4D table. Positive diagonals survive bilinear interpolation.
struct Sample
{
    math::Vector3d Light;
    float64 Value;
};

template <typename Visitor>
void VisitHemisphere(usize side, Visitor visit)
{
    for (usize row = 0; row < side; ++row)
    {
        const float64 z = (float64(row) + 0.5) / float64(side);
        const float64 radius = math::Sqrt(1 - z * z);
        for (usize column = 0; column < 2 * side; ++column)
        {
            const float64 angle = math::kPi * (float64(column) + 0.5) / float64(side);
            visit(math::Vector3d{radius * math::Cos(angle), radius * math::Sin(angle), z});
        }
    }
}

Cell FitCell(const Target& target)
{
    constexpr usize COUNT = 2 * FIT_SIDE * FIT_SIDE;
    StaticArray<Sample, COUNT> samples{};
    usize index = 0;
    float64 sum = 0;
    VisitHemisphere(FIT_SIDE, [&](math::Vector3d light) {
        const float64 value = target.Evaluate(light);
        samples[index++] = {light, value};
        sum += value;
    });
    const float64 norm = sum * math::kTau / COUNT;
    const auto loss = [&](const Parameters& p) {
        float64 error = 0;
        for (const Sample& sample : samples)
        {
            const math::Vector3d w = sample.Light;
            const float64 x = p[0] * w.X + p[2] * w.Y + p[3] * w.Z;
            const float64 y = p[1] * w.Y + p[4] * w.Z;
            const float64 squared = x * x + y * y + w.Z * w.Z;
            const float64 difference = norm * p[0] * p[1] * w.Z / (math::kPi * squared * squared) - sample.Value;
            error += difference * difference;
        }
        return error;
    };
    Parameters best{{1, 1, 0, 0, 0}};
    float64 minimum = loss(best);
    float64 step = 0.5;
    constexpr usize MAX_SWEEPS = 120;
    for (usize sweep = 0; sweep < MAX_SWEEPS && step > 1e-5; ++sweep)
    {
        const float64 previous = minimum;
        for (usize axis = 0; axis < PARAMETER_COUNT; ++axis)
        {
            const Parameters start = best;
            for (const float64 delta : {-step, step})
            {
                Parameters candidate = start;
                candidate[axis] += delta;
                if ((axis < 2 && candidate[axis] < 0.05) || math::Abs(candidate[axis]) > 8)
                {
                    continue;
                }
                const float64 error = loss(candidate);
                if (error < minimum)
                {
                    minimum = error;
                    best = candidate;
                }
            }
        }
        if (previous == minimum)
        {
            step *= 0.5;
        }
    }
    return {{float32(best[0]), float32(best[1]), float32(best[2]), float32(best[3])},
            {float32(best[4]), float32(norm), 0, 0}};
}

internal::SpecularLtc Lookup(const Table& table, Brush brush, float64 viewDegrees, bool shouldUseFit)
{
    if (shouldUseFit == false || brush.IsEqual == true)
    {
        return internal::LookupSpecularLtc(ROUGHNESS, ConvertAnisotropyProbe(MakeView(viewDegrees)), {1, 1, 1});
    }
    const float64 x = brush.Degrees / BRUSH_STEP;
    const float64 y = viewDegrees / VIEW_STEP;
    const usize column = math::Min(usize(x), BRUSH_COLUMNS - 2);
    const usize row = math::Min(usize(y), VIEW_ROWS - 2);
    const float32 u = float32(x - float64(column));
    const float32 v = float32(y - float64(row));
    const auto interpolate = [&](math::Vector4 Cell::* member) {
        const usize first = row * BRUSH_COLUMNS + column;
        const usize next = first + BRUSH_COLUMNS;
        return (table[first].*member * (1 - u) + table[first + 1].*member * u) * (1 - v) +
               (table[next].*member * (1 - u) + table[next + 1].*member * u) * v;
    };
    const math::Vector4 shape = interpolate(&Cell::Shape);
    const math::Vector4 tail = interpolate(&Cell::OffsetAndNorm);
    const float32 sign = brush.IsMirrored == true ? -1.0F : 1.0F;
    internal::SpecularLtc result;
    result.InverseTransform.Columns[0] = {shape.X, 0, 0};
    result.InverseTransform.Columns[1] = {sign * shape.Z, shape.Y, 0};
    result.InverseTransform.Columns[2] = {sign * shape.W, tail.X, 1};
    result.Norm = tail.Y;
    return result;
}

float64 MeasureResidual(const internal::SpecularLtc& ltc, const Target& target)
{
    math::LinearlyTransformedCosine distribution;
    REQUIRE(math::TryMakeLinearlyTransformedCosine(ltc.InverseTransform, distribution) == math::MathStatus::Success);
    float64 error = 0;
    float64 sum = 0;
    VisitHemisphere(RESIDUAL_SIDE, [&](math::Vector3d light) {
        const float64 expected = target.Evaluate(light);
        const float32 density = math::EvaluateLinearlyTransformedCosine(distribution, ConvertAnisotropyProbe(light));
        error += math::Abs(float64(ltc.Norm * density) - expected);
        sum += expected;
    });
    return error / sum;
}
} // namespace

Table FitTable()
{
    Table table{};
    for (usize row = 0; row < VIEW_ROWS; ++row)
    {
        for (usize column = 0; column < BRUSH_COLUMNS; ++column)
        {
            table[row * BRUSH_COLUMNS + column] =
                FitCell(MakeTarget({float64(column) * BRUSH_STEP}, float64(row) * VIEW_STEP));
        }
    }
    return table;
}

float64 IntegrateRectangle(float64 viewDegrees, Brush brush, usize side)
{
    const Target target = MakeTarget(brush, viewDegrees);
    const float64 width = float64(RIGHT) - float64(LEFT);
    const float64 height = 2 * float64(HALF_HEIGHT);
    float64 sum = 0;
    for (usize row = 0; row < side; ++row)
    {
        for (usize column = 0; column < side; ++column)
        {
            const math::Vector3d displacement{float64(LEFT) + width * (float64(column) + 0.5) / float64(side),
                                              height * (float64(row) + 0.5) / float64(side) - float64(HALF_HEIGHT),
                                              1};
            const math::Vector3d light = NormalizeAnisotropyProbe(displacement);
            sum += target.Evaluate(light) * light.Z / math::Dot(displacement, displacement);
        }
    }
    return sum * width * height / float64(side * side);
}

float64 Predict(const Table& table, Brush brush, float64 viewDegrees, bool shouldUseFit)
{
    const internal::SpecularLtc ltc = Lookup(table, brush, viewDegrees, shouldUseFit);
    math::LinearlyTransformedCosine distribution;
    REQUIRE(math::TryMakeLinearlyTransformedCosine(ltc.InverseTransform, distribution) == math::MathStatus::Success);
    math::ProjectedPolygonInput rectangle{};
    rectangle.VertexCount = 4;
    rectangle.PositionsTangent[0] = {LEFT, -HALF_HEIGHT, 1};
    rectangle.PositionsTangent[1] = {RIGHT, -HALF_HEIGHT, 1};
    rectangle.PositionsTangent[2] = {RIGHT, HALF_HEIGHT, 1};
    rectangle.PositionsTangent[3] = {LEFT, HALF_HEIGHT, 1};
    math::LinearlyTransformedCosinePolygon polygon;
    REQUIRE(math::TryPrepareLinearlyTransformedCosinePolygon(rectangle, distribution, polygon) ==
            math::MathStatus::Success);
    return float64(ltc.Norm * math::GetLinearlyTransformedCosinePolygonIntegral(polygon));
}

float64 ComputeDirectionalResidual(const Table& table, Brush sample, float64 viewDegrees, bool shouldUseFit)
{
    return MeasureResidual(Lookup(table, sample, viewDegrees, shouldUseFit), MakeTarget(sample, viewDegrees));
}

float64 MeasureAxis(const Sweep& values)
{
    // Phase of the second harmonic in the four brush rotations, modulo 180 degrees.
    return math::RadiansToDegrees(0.5 * math::Atan2(values[1] - values[3], values[0] - values[2]));
}
} // namespace ludus::renderer_tests::brush
