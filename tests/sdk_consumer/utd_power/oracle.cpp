// Installed-SDK test driver. Binary input and output are native float records on one host only.
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/summation.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/wave_tracing.hpp>

#include <cstdio>

namespace
{
using namespace ludus::foundation;
using namespace ludus::graphics::renderer;
constexpr usize LANES = 4;
using Row = StaticArray<float32, LANES>;
using Powers = StaticArray<float64, LANES>;

struct Plane final
{
    float64 HalfWidth;
    float64 HalfHeight;
    float64 SourceHeight;
    float64 Wavelength;
    float64 Distance;
    float64 Step;
    bool HasEdges;
};

struct Field final
{
    WaveField Total;
    WaveField Contrast;
};

// The two equiprobable slices contain the left/right and bottom/top edge pairs.
// A single draw returns Total +/- Contrast. Both legs are clear for this single planar hole.
Field EvaluateField(const Plane& plane, math::Vector3d pointWorld, float64 centerDistance) noexcept
{
    const float64 height = plane.SourceHeight - pointWorld.Z;
    const float64 projection = plane.SourceHeight / height;
    const bool isVisible = math::Abs(pointWorld.X * projection) < plane.HalfWidth &&
                           math::Abs(pointWorld.Y * projection) < plane.HalfHeight;
    Field field{};
    field.Total.Real = isVisible == true ? 1 : 0;
    if (plane.HasEdges == true)
    {
        for (int32 index = 0; index < 2; ++index)
        {
            const float64 side = index == 0 ? -1 : 1;
            const float64 x = plane.HalfWidth * side;
            const float64 y = plane.HalfHeight * side;
            SoftPecEdgeQuery query
            {
                .BeginWorld = {x, -plane.HalfHeight, 0},
                .EndWorld = {x, plane.HalfHeight, 0},
                .FaceDirectionWorld = {side, 0, 0},
                .SourceWorld = {0, 0, plane.SourceHeight},
                .ReceiverWorld = pointWorld,
                .WavelengthWorld = plane.Wavelength,
            };
            const WaveField vertical = EvaluateSoftPecEdgeField(query);
            query.BeginWorld = {-plane.HalfWidth, y, 0};
            query.EndWorld = {plane.HalfWidth, y, 0};
            query.FaceDirectionWorld = {0, side, 0};
            const WaveField horizontal = EvaluateSoftPecEdgeField(query);
            field.Total.Real += vertical.Real + horizontal.Real;
            field.Total.Imaginary += vertical.Imaginary + horizontal.Imaginary;
            field.Contrast.Real += vertical.Real - horizontal.Real;
            field.Contrast.Imaginary += vertical.Imaginary - horizontal.Imaginary;
        }
    }
    const float64 distance = math::Sqrt(pointWorld.X * pointWorld.X + pointWorld.Y * pointWorld.Y + height * height);
    const float64 phase = 2 * math::kPi * (centerDistance - distance) / plane.Wavelength;
    const float64 cosine = math::Cos(phase) / distance;
    const float64 sine = math::Sin(phase) / distance;
    const auto rotate = [cosine, sine](WaveField value) noexcept {
        return WaveField{value.Real * cosine - value.Imaginary * sine, value.Real * sine + value.Imaginary * cosine};
    };
    return {rotate(field.Total), rotate(field.Contrast)};
}

Powers Measure(const Plane& plane, const Row& probe) noexcept
{
    const float64 x = probe[0];
    const float64 y = probe[1];
    const float64 height = plane.SourceHeight + plane.Distance;
    const float64 distance = math::Sqrt(x * x + y * y + height * height);
    const Field center = EvaluateField(plane, {x, y, -plane.Distance}, distance);
    const Field plus = EvaluateField(plane, {x, y, -plane.Distance - plane.Step}, distance);
    const Field minus = EvaluateField(plane, {x, y, -plane.Distance + plane.Step}, distance);
    // Same signed scalar current as Wave power. Remove only a common phase from the stencil.
    const float64 denominator = 2 * plane.Step * (2 * math::kPi / plane.Wavelength) * (4 * math::kPi);
    const auto flux = [denominator](WaveField field, WaveField forward, WaveField backward) noexcept {
        return (field.Imaginary * (forward.Real - backward.Real) -
                field.Real * (forward.Imaginary - backward.Imaginary)) /
               denominator;
    };
    const float64 exact = flux(center.Total, plus.Total, minus.Total);
    const float64 linear =
        flux(center.Total, plus.Contrast, minus.Contrast) + flux(center.Contrast, plus.Total, minus.Total);
    const float64 quadratic = flux(center.Contrast, plus.Contrast, minus.Contrast);
    const float64 a = probe[2];
    const float64 b = probe[3];
    return {{exact, exact + 0.5 * (a + b) * linear + a * b * quadratic, linear, quadratic}};
}
} // namespace

int main()
{
    Row shape{};
    Row sampling{};
    if (std::fread(shape.GetData(), sizeof(float32), LANES, stdin) != LANES ||
        std::fread(sampling.GetData(), sizeof(float32), LANES, stdin) != LANES)
    {
        return 1;
    }
    const Plane plane{shape[0], shape[1], shape[2], shape[3], sampling[0], sampling[1], sampling[2] == 1};
    StaticArray<math::CompensatedSum, LANES> sums{};
    Row probe{};
    while (std::fread(probe.GetData(), sizeof(float32), LANES, stdin) == LANES)
    {
        const Powers values = Measure(plane, probe);
        if (std::fwrite(values.GetData(), sizeof(float64), LANES, stdout) != LANES)
        {
            return 1;
        }
        for (usize i = 0; i < LANES; ++i)
        {
            sums[i].Add(values[i]);
        }
    }
    for (const math::CompensatedSum& sum : sums)
    {
        const float64 value = sum.GetResult();
        if (std::fwrite(&value, sizeof(value), 1, stdout) != 1)
        {
            return 1;
        }
    }
    return std::ferror(stdin);
}
