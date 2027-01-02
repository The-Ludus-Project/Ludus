// Issue #2954: the GPU twin of the polarization frame-singularity sweep (wave_polarization_tests.cpp). The test-only
// kernel wave_polarization_sweep_gpu.slang runs the engine's wave_polarization.slang on every case of
// wave_polarization_sweep.h, each with its sensor frame turned by a different angle; its raw outputs (covector, frame,
// measurement, Mueller matrices) match the CPU oracle's, and its measurements the binary64 forward transport.
#include "compute_buffer_probe.h"
#include "wave_polarization_sweep.h"
#include "wave_polarization_sweep_gpu.h"
#include "wave_polarization_sweep_layout.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/rhi/profile.h>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::foundation;
namespace internal = ludus::graphics::renderer::internal;
namespace sweep = ludus::renderer_tests::wave_polarization_sweep;

/// Binary32 arithmetic on either implementation; polarimetric-wave-tracing.md declares the bound.
constexpr float32 PARITY_TOLERANCE = 2e-6F;
constexpr float64 REFERENCE_TOLERANCE = 2e-6;
/// Each case turns the sensor's frame by its index times this angle.
constexpr float64 TURN_STEP_RADIANS = 0.645;
constexpr usize RECORDS = LUDUS_WAVE_POLARIZATION_SWEEP_CASE_RECORDS;
constexpr usize GROUP_SIZE = LUDUS_WAVE_POLARIZATION_SWEEP_GROUP_SIZE;
/// One dispatch reads back at most the RHI profile's default 256 KiB TransferBytes: 16 groups of 64 cases.
constexpr usize BATCH_GROUPS = 16;
constexpr usize BATCH_CASES = BATCH_GROUPS * GROUP_SIZE;
static_assert(BATCH_CASES * RECORDS * sizeof(ludus::foundation::math::Vector4) <=
              ludus::graphics::rhi::StorageLimits{}.TransferBytes);

math::Vector4 MakeRecord(math::Vector3 value, float32 w) noexcept
{
    return {value.X, value.Y, value.Z, w};
}
math::Vector2 GetTurn(usize caseIndex) noexcept
{
    const float64 angle = static_cast<float64>(caseIndex) * TURN_STEP_RADIANS;
    return {static_cast<float32>(math::Cos(angle)), static_cast<float32>(math::Sin(angle))};
}
float32 MakeFlags(const sweep::SweepEvent& event) noexcept
{
    uint32 flags = 0;
    flags |= event.IsThin == true ? LUDUS_WAVE_POLARIZATION_SWEEP_THIN_FLAG : 0;
    flags |= event.IsViewerInside == true ? LUDUS_WAVE_POLARIZATION_SWEEP_INSIDE_FLAG : 0;
    flags |= event.IsReflected == true ? LUDUS_WAVE_POLARIZATION_SWEEP_REFLECTED_FLAG : 0;
    return static_cast<float32>(flags);
}
void WriteCase(const sweep::SweepCase& sweepCase, usize caseIndex, math::Vector4* outRecords) noexcept
{
    const sweep::SweepEvent& last = sweepCase.Events[sweepCase.EventCount - 1];
    outRecords[LUDUS_WAVE_POLARIZATION_SWEEP_SENSOR_RECORD] =
        MakeRecord(last.OutgoingWorld, sweepCase.HasAnalyzer == true ? 1.0F : 0.0F);
    outRecords[LUDUS_WAVE_POLARIZATION_SWEEP_ANALYZER_RECORD] =
        MakeRecord(sweepCase.AnalyzerAxisWorld, static_cast<float32>(sweepCase.EventCount));
    outRecords[LUDUS_WAVE_POLARIZATION_SWEEP_LIGHT_RECORD] =
        MakeRecord(sweepCase.LightAxisWorld, sweepCase.HasLightPolarizer == true ? 1.0F : 0.0F);
    const math::Vector2 turn = GetTurn(caseIndex);
    outRecords[LUDUS_WAVE_POLARIZATION_SWEEP_TURN_RECORD] = {turn.X,
                                                             turn.Y,
                                                             sweepCase.AnalyzerEllipticity,
                                                             sweepCase.LightEllipticity};
    for (usize index = 0; index < sweepCase.EventCount; ++index)
    {
        const sweep::SweepEvent& event = sweepCase.Events[index];
        math::Vector4* eventRecords = outRecords + LUDUS_WAVE_POLARIZATION_SWEEP_EVENT_RECORD +
                                      index * LUDUS_WAVE_POLARIZATION_SWEEP_EVENT_RECORDS;
        eventRecords[0] = MakeRecord(event.IncidentWorld, event.Weight);
        eventRecords[1] = MakeRecord(event.NormalWorld, event.Cosine);
        eventRecords[2] = {event.Eta.X, event.Eta.Y, static_cast<float32>(event.Kind), MakeFlags(event)};
    }
}
bool IsClose(math::Vector4 first, math::Vector4 second, float32 tolerance) noexcept
{
    return math::Abs(first.X - second.X) <= tolerance && math::Abs(first.Y - second.Y) <= tolerance &&
           math::Abs(first.Z - second.Z) <= tolerance && math::Abs(first.W - second.W) <= tolerance;
}
} // namespace

TEST_CASE("GPU polarimetric helpers match the CPU oracle across the frame-singularity sweep",
          "[renderer][gpu][reference-compute][wave-polarization]")
{
    const Array<sweep::SweepCase> cases = sweep::MakeSweepCases();
    REQUIRE(cases.GetSize() > 0);
    float64 worstReference = 0;
    float32 worstParity = 0;
    float32 worstMuellerParity = 0;
    Array<math::Vector4> records;
    records.Resize(BATCH_CASES * RECORDS, math::Vector4{});
    for (usize batchStart = 0; batchStart < cases.GetSize(); batchStart += BATCH_CASES)
    {
        // Pad each batch to whole workgroups with copies of its first case.
        const usize batchCases = math::Min(BATCH_CASES, cases.GetSize() - batchStart);
        const usize groupCount = (batchCases + GROUP_SIZE - 1) / GROUP_SIZE;
        for (usize slot = 0; slot < groupCount * GROUP_SIZE; ++slot)
        {
            const usize caseIndex = batchStart + (slot < batchCases ? slot : 0);
            WriteCase(cases[caseIndex], caseIndex, records.GetData() + slot * RECORDS);
        }
        ludus::renderer_tests::RunComputeBufferProbe(
            ludus::shaders::wave_polarization_sweep_gpu::Compute(),
            static_cast<uint32>(groupCount),
            {reinterpret_cast<uint8*>(records.GetData()), groupCount * GROUP_SIZE * RECORDS * sizeof(math::Vector4)});
        for (usize slot = 0; slot < batchCases; ++slot)
        {
            const usize caseIndex = batchStart + slot;
            const sweep::SweepCase& sweepCase = cases[caseIndex];
            CAPTURE(caseIndex,
                    sweepCase.Group,
                    static_cast<uint32>(sweepCase.Geometry),
                    static_cast<uint32>(sweepCase.Polarizers),
                    sweepCase.SweepAngleRadians);
            const math::Vector4* gpu = records.GetData() + slot * RECORDS;
            internal::WavePolarization cpu;
            const float32 cpuMeasurement = sweep::MeasureSweepCase(sweepCase, GetTurn(caseIndex), cpu);
            const math::Vector4 gpuCovector = gpu[LUDUS_WAVE_POLARIZATION_SWEEP_COVECTOR_RECORD];
            const math::Vector4 gpuAxis = gpu[LUDUS_WAVE_POLARIZATION_SWEEP_AXIS_RECORD];
            const math::Vector4 gpuPropagation = gpu[LUDUS_WAVE_POLARIZATION_SWEEP_PROPAGATION_RECORD];
            const float32 gpuMeasurement = gpuAxis.W;
            // Near the critical angle both implementations resolve the transmitted cosine only to their rounding.
            const float32 tolerance =
                static_cast<float32>(sweep::GetConditionedTolerance(sweepCase, static_cast<float64>(PARITY_TOLERANCE)));
            CAPTURE(cpuMeasurement, gpuMeasurement, tolerance);
            REQUIRE(math::IsFinite(gpuCovector) == true);
            REQUIRE(math::IsFinite(gpuAxis) == true);
            REQUIRE(math::IsFinite(gpuPropagation) == true);
            for (usize index = 0; index < sweepCase.EventCount; ++index)
            {
                const math::Vector4 cpuMueller = sweep::MakeSweepMueller(sweepCase.Events[index]);
                const math::Vector4 gpuMueller = gpu[LUDUS_WAVE_POLARIZATION_SWEEP_MUELLER_RECORD + index];
                CAPTURE(index, cpuMueller.Y, cpuMueller.Z, cpuMueller.W, gpuMueller.Y, gpuMueller.Z, gpuMueller.W);
                CHECK(IsClose(cpuMueller, gpuMueller, tolerance) == true);
                if (tolerance == PARITY_TOLERANCE)
                {
                    worstMuellerParity = math::Max(worstMuellerParity,
                                                   math::Max(math::Abs(cpuMueller.Y - gpuMueller.Y),
                                                             math::Max(math::Abs(cpuMueller.Z - gpuMueller.Z),
                                                                       math::Abs(cpuMueller.W - gpuMueller.W))));
                }
            }
            // Both implementations end at the light's propagation. Near a frame singularity the s axis is arbitrary,
            // and one rounding (a fused multiply-add on the GPU) can choose another; so compare the GPU's covector
            // expressed in the CPU's frame, which is what any measurement at the light reads.
            CHECK(IsClose(MakeRecord(cpu.PropagationWorld, 0), gpuPropagation, PARITY_TOLERANCE) == true);
            const math::Vector3 gpuAxisWorld{gpuAxis.X, gpuAxis.Y, gpuAxis.Z};
            CHECK(math::Abs(math::Length(gpuAxisWorld) - 1) <= PARITY_TOLERANCE);
            CHECK(math::Abs(math::Dot(gpuAxisWorld, cpu.PropagationWorld)) <= PARITY_TOLERANCE);
            const math::Vector4 gpuInCpuFrame = internal::RotateWaveStokesToAxis(
                gpuCovector,
                {math::Dot(cpu.AxisWorld, gpuAxisWorld),
                 math::Dot(cpu.AxisWorld, math::Cross(cpu.PropagationWorld, gpuAxisWorld))});
            CAPTURE(cpu.Covector.X, cpu.Covector.Y, cpu.Covector.Z, cpu.Covector.W);
            CAPTURE(gpuInCpuFrame.X, gpuInCpuFrame.Y, gpuInCpuFrame.Z, gpuInCpuFrame.W);
            CHECK(IsClose(cpu.Covector, gpuInCpuFrame, tolerance) == true);
            CHECK(math::Abs(cpuMeasurement - gpuMeasurement) <= tolerance);
            if (tolerance == PARITY_TOLERANCE)
            {
                worstParity = math::Max(worstParity, math::Abs(cpuMeasurement - gpuMeasurement));
            }
            if (sweep::HasReference(sweepCase) == true)
            {
                const float64 reference = sweep::ComputeReferenceMeasurement(sweepCase);
                CAPTURE(reference);
                const float64 error = math::Abs(static_cast<float64>(gpuMeasurement) - reference);
                if (tolerance == PARITY_TOLERANCE)
                {
                    worstReference = math::Max(worstReference, error);
                }
                CHECK(error <= sweep::GetConditionedTolerance(sweepCase, REFERENCE_TOLERANCE));
            }
        }
    }
    // The worst values exclude the cases whose tolerance the transmitted cosine's conditioning widens.
    CAPTURE(cases.GetSize(), worstParity, worstMuellerParity, worstReference);
    SUCCEED("worst GPU errors recorded");
}
