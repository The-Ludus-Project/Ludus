#include "aperture_gpu.h"
#include "aperture_gpu_layout.h"
#include "compute_buffer_probe.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/aperture.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::foundation;

struct ApertureProbe final
{
    /// Two uniform samples, then the blade count.
    math::Vector4 Input;
    math::Vector4 Point;
};
static_assert(sizeof(ApertureProbe) == LUDUS_APERTURE_VECTORS_PER_PROBE * sizeof(math::Vector4));

constexpr uint32 SAMPLES_PER_AXIS = 4;
constexpr StaticArray<uint32, 4> BLADE_COUNTS{{0, 3, 6, 32}};
constexpr uint32 PROBE_COUNT = SAMPLES_PER_AXIS * SAMPLES_PER_AXIS * static_cast<uint32>(BLADE_COUNTS.GetSize());
using ApertureProbes = StaticArray<ApertureProbe, PROBE_COUNT>;
/// Vulkan bounds a shader sine or cosine only to 2^-11 over [-pi, pi]; the unit radius carries that error through.
constexpr float32 POINT_TOLERANCE = 1.0e-3F;
} // namespace

TEST_CASE("GPU aperture samples match the CPU mapping for circles and polygons",
          "[renderer][gpu][reference-compute][thin-lens]")
{
    ApertureProbes probes{};
    usize next = 0;
    for (const uint32 blades : BLADE_COUNTS)
    {
        for (uint32 row = 0; row < SAMPLES_PER_AXIS; ++row)
        {
            for (uint32 column = 0; column < SAMPLES_PER_AXIS; ++column)
            {
                // Include zero, where the first sample selects blade zero and a zero radius.
                probes[next].Input = {static_cast<float32>(column) / SAMPLES_PER_AXIS,
                                      static_cast<float32>(row) / SAMPLES_PER_AXIS,
                                      static_cast<float32>(blades),
                                      0};
                ++next;
            }
        }
    }
    const ApertureProbes inputs = probes;
    ludus::renderer_tests::RunComputeBufferProbe(ludus::shaders::aperture_gpu::Compute(),
                                                 PROBE_COUNT,
                                                 {reinterpret_cast<uint8*>(probes.GetData()), sizeof(probes)});
    for (usize index = 0; index < probes.GetSize(); ++index)
    {
        const math::Vector4& input = inputs[index].Input;
        CAPTURE(index, input.X, input.Y, input.Z);
        const math::Vector2 expected = math::SampleUnitAperture(static_cast<uint32>(input.Z), {input.X, input.Y});
        CHECK(math::Abs(probes[index].Point.X - expected.X) <= POINT_TOLERANCE);
        CHECK(math::Abs(probes[index].Point.Y - expected.Y) <= POINT_TOLERANCE);
    }
}
