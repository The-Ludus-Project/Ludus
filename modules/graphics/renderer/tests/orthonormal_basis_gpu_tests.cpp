#include "compute_buffer_probe.h"
#include "orthonormal_basis_gpu.h"
#include "orthonormal_basis_gpu_layout.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/orthonormal_basis.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::foundation;

struct SamplingFrameProbe final
{
    math::Vector4 NormalWorld;
    math::Vector4 TangentWorld;
    math::Vector4 BitangentWorld;
};
static_assert(sizeof(SamplingFrameProbe) == LUDUS_ORTHONORMAL_BASIS_VECTORS_PER_PROBE * sizeof(math::Vector4));

constexpr uint32 PROBE_COUNT = 8;
using SamplingFrameProbes = StaticArray<SamplingFrameProbe, PROBE_COUNT>;
constexpr usize PROBE_BYTES = PROBE_COUNT * sizeof(SamplingFrameProbe);
constexpr float32 Z_SIGN_BOUNDARY_OFFSET = 1e-5F;
// Bounds unit-length, dot-product and determinant residuals after binary32 shader and host arithmetic.
constexpr float32 FRAME_TOLERANCE = 2e-6F;

} // namespace

TEST_CASE("GPU orthonormal bases remain orthonormal, right-handed and match the CPU at the poles",
          "[renderer][gpu][reference-compute][orthonormal-basis][restir-gi-sampling-frame]")
{
    // Duff et al., Section 2. Preserve their rounded binary32 inputs: re-normalizing can hide the loss of precision.
    const math::Vector4 lostOrthogonalityWorld{0.00038527316F, 0.00038460016F, -0.99999988079F, 0};
    const math::Vector4 flippedHandednessWorld{-0.00019813581F, -0.00008946839F, -0.99999988079F, 0};
    SamplingFrameProbes probes{{
        {lostOrthogonalityWorld, {}, {}},
        {flippedHandednessWorld, {}, {}},
        {{0, 0, -1, 0}, {}, {}},
        {{0, 0, 1, 0}, {}, {}},
        {{1, 0, -Z_SIGN_BOUNDARY_OFFSET, 0}, {}, {}},
        {{1, 0, Z_SIGN_BOUNDARY_OFFSET, 0}, {}, {}},
        {{1, 0, -0.0F, 0}, {}, {}},
        {{1, 0, 0.0F, 0}, {}, {}},
    }};
    const SamplingFrameProbes inputs = probes;
    ludus::renderer_tests::RunComputeBufferProbe(ludus::shaders::orthonormal_basis_gpu::Compute(),
                                                 PROBE_COUNT,
                                                 {reinterpret_cast<uint8*>(probes.GetData()), PROBE_BYTES});

    for (usize index = 0; index < probes.GetSize(); ++index)
    {
        CAPTURE(index);
        const math::Vector4& inputWorld = inputs[index].NormalWorld;
        const math::Vector4& tangent = probes[index].TangentWorld;
        const math::Vector4& bitangent = probes[index].BitangentWorld;
        const math::Vector3 normalWorld{inputWorld.X, inputWorld.Y, inputWorld.Z};
        const math::Vector3 tangentWorld{tangent.X, tangent.Y, tangent.Z};
        const math::Vector3 bitangentWorld{bitangent.X, bitangent.Y, bitangent.Z};
        REQUIRE(math::IsFinite(tangentWorld) == true);
        REQUIRE(math::IsFinite(bitangentWorld) == true);
        CHECK(math::Abs(math::Dot(tangentWorld, tangentWorld) - 1) < FRAME_TOLERANCE);
        CHECK(math::Abs(math::Dot(bitangentWorld, bitangentWorld) - 1) < FRAME_TOLERANCE);
        CHECK(math::Abs(math::Dot(normalWorld, normalWorld) - 1) < FRAME_TOLERANCE);
        CHECK(math::Abs(math::Dot(normalWorld, tangentWorld)) < FRAME_TOLERANCE);
        CHECK(math::Abs(math::Dot(normalWorld, bitangentWorld)) < FRAME_TOLERANCE);
        CHECK(math::Abs(math::Dot(tangentWorld, bitangentWorld)) < FRAME_TOLERANCE);
        CHECK(math::Abs(math::Dot(math::Cross(tangentWorld, bitangentWorld), normalWorld) - 1) < FRAME_TOLERANCE);
        // The shader is FoundationMath's port: it matches the CPU reference within binary32 rounding.
        const math::OrthonormalBasis cpuBasisWorld = math::MakeOrthonormalBasis(normalWorld);
        CHECK(math::Length(tangentWorld - cpuBasisWorld.Tangent) < FRAME_TOLERANCE);
        CHECK(math::Length(bitangentWorld - cpuBasisWorld.Bitangent) < FRAME_TOLERANCE);
    }
}
