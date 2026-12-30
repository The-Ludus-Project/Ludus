#pragma once

// Benches of the Virtual detector template and the comparison of its raw cell records with the binary64 CPU reference
// (MeasureVirtualDetector). The GPU suite and the CPU/GPU execution comparison measure the same ones. Test-only.

#include "../src/internal/reference_data.h"
#include "virtual_detector_bench.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/virtual_detector.hpp>

#include <catch2/catch_test_macros.hpp>

namespace ludus::graphics::renderer::testing
{
/// Largest difference of a binary32 relative field from the reference: the transition function's 5e-4 and the admitted
/// phase rounding.
inline constexpr float64 DETECTOR_FIELD_TOLERANCE = 1.5e-3;
inline constexpr float64 DETECTOR_POWER_TOLERANCE = 4e-3;
inline constexpr float64 DETECTOR_POSITION_TOLERANCE_WORLD = 1e-6;
/// Both halves nonzero, so both generation words are checked.
inline constexpr uint64 DETECTOR_FIRST_REVISION = (uint64{3} << 32) | 5;

struct DetectorCellBytes final
{
    StaticArray<uint8, LUDUS_DETECTOR_CELL_BYTES> Values{};
};

[[nodiscard]] inline VirtualDetectorRecord DecodeDetectorCell(const DetectorCellBytes& bytes)
{
    VirtualDetectorRecord record;
    REQUIRE(TryDecodeVirtualDetectorRecord({bytes.Values.GetData(), bytes.Values.GetSize()}, record) == true);
    return record;
}

[[nodiscard]] inline float64 MeasureFieldDistance(WaveField first, WaveField second)
{
    const float64 real = first.Real - second.Real;
    const float64 imaginary = first.Imaginary - second.Imaginary;
    return math::Sqrt(real * real + imaginary * imaginary);
}

enum class DetectorScenario : uint8
{
    SkewedPlaneWave,     ///< A tilted plane wave on a skewed bench, with a sampled footprint and the linear response.
    RejectedQuad,        ///< One cell behind a mesh that the field model does not cover.
    BlockingQuad,        ///< The same mesh as a ray blocker.
    ReversedKnife,       ///< A point source and a knife whose occupied side is reversed apart from its front.
    Slit,                ///< A point source behind two half-planes.
    DoubleSlit,          ///< Four edges of one planar mask, and a strip that shades the middle.
    DoubleSlitFootprint, ///< The same mask over a sampled footprint.
    RejectedObstacles,   ///< A mesh and a sphere over some of the straight and edge paths.
    BlockingObstacles,   ///< The same obstacles as ray blockers.
    ConsecutiveScreens,  ///< Two screens in a row, the second in the first edge's way to some cells.
    PartlyCoherentLight, ///< The same screens without a coherent source.
    GreenLight,          ///< 550 nm: binary32 resolves the phase only near the shadow boundary, and says so elsewhere.
    Count,
};

/// Forty-eight by six cells behind a half-plane at the origin.
inline void MakeKnifeEdge(DetectorBench& outBench)
{
    constexpr uint32 COLUMNS = 48;
    constexpr uint32 ROWS = 6;
    outBench.AddSurface(AnalyticSurfaceKind::HalfPlane, {});
    outBench.Detector.Columns = COLUMNS;
    outBench.Detector.Rows = ROWS;
    outBench.Detector.WidthWorld = 1.2F;
    outBench.Detector.HeightWorld = 0.4F;
}

/// Build a scenario in a bench that nothing was added to.
inline void MakeDetectorScenario(DetectorScenario scenario, DetectorBench& outBench)
{
    const auto setPointLight = [&outBench](const math::Vector3& positionWorld) {
        outBench.Light.Kind = LightKind::Point;
        outBench.Light.Position = positionWorld;
    };
    switch (scenario)
    {
        case DetectorScenario::SkewedPlaneWave:
            MakeKnifeEdge(outBench);
            outBench.Light.Direction = {0.1F, 0.3F, -0.95F};
            outBench.Detector.FootprintSamples = 3;
            outBench.Detector.Response = VirtualDetectorResponse::LinearXV1;
            MoveBench(outBench, MakeSkewedBenchFrame());
            break;
        case DetectorScenario::RejectedQuad:
        case DetectorScenario::BlockingQuad:
            outBench.Detector.FootprintSamples = 2;
            outBench.Detector.Response = VirtualDetectorResponse::LinearXV1;
            outBench.Detector.Geometry = scenario == DetectorScenario::BlockingQuad ? VirtualDetectorGeometry::BlockOnly
                                                                                    : VirtualDetectorGeometry::Reject;
            outBench.AddQuad({-0.25F, 0, 0}, {0.1F, 0, 0}, {0, 1, 0});
            break;
        case DetectorScenario::ReversedKnife:
            MakeKnifeEdge(outBench);
            outBench.Surfaces[0].ShapeToWorld.Columns[0] = {-1, 0, 0};
            setPointLight({0.02F, 0.1F, 0.8F});
            outBench.Light.WavelengthWorld = outBench.Detector.WavelengthWorld;
            MoveBench(outBench, MakeSkewedBenchFrame());
            break;
        case DetectorScenario::Slit:
            MakeKnifeEdge(outBench);
            outBench.Surfaces[0].ShapeToWorld.Translation = {0.1F, 0, 0};
            outBench.AddSurface(AnalyticSurfaceKind::HalfPlane, {{{-1, 0, 0}, {0, -1, 0}, {0, 0, 1}}, {-0.1F, 0, 0}});
            setPointLight({0.02F, 0.1F, 0.8F});
            MoveBench(outBench, MakeSkewedBenchFrame());
            break;
        case DetectorScenario::DoubleSlit:
        case DetectorScenario::DoubleSlitFootprint:
            MakeKnifeEdge(outBench);
            outBench.SurfaceCount = 0;
            outBench.AddMask(BENCH_DOUBLE_SLIT, {});
            setPointLight({0.01F, 0.1F, 0.5F});
            MoveBench(outBench, MakeSkewedBenchFrame());
            if (scenario == DetectorScenario::DoubleSlitFootprint)
            {
                outBench.Detector.FootprintSamples = 2;
                outBench.Detector.Response = VirtualDetectorResponse::LinearXV1;
            }
            break;
        case DetectorScenario::RejectedObstacles:
        case DetectorScenario::BlockingObstacles:
            MakeKnifeEdge(outBench);
            setPointLight({-0.2F, 0, 1});
            outBench.Detector.Geometry = scenario == DetectorScenario::BlockingObstacles
                                             ? VirtualDetectorGeometry::BlockOnly
                                             : VirtualDetectorGeometry::Reject;
            outBench.AddQuad({-0.35F, 0.05F, -0.5F}, {0.03F, 0, 0}, {0, 0.03F, 0});
            outBench.AddSurface(AnalyticSurfaceKind::Sphere,
                                {{{0.04F, 0, 0}, {0, 0.04F, 0}, {0, 0, 0.04F}}, {-0.3F, -0.05F, 0.2F}});
            break;
        case DetectorScenario::ConsecutiveScreens:
        case DetectorScenario::PartlyCoherentLight:
            MakeKnifeEdge(outBench);
            outBench.AddSurface(AnalyticSurfaceKind::HalfPlane, {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, {-0.1F, 0, -0.5F}});
            outBench.Light.CoherenceWidthMeters = scenario == DetectorScenario::PartlyCoherentLight ? 1.0F : 0.0F;
            break;
        case DetectorScenario::GreenLight:
            MakeKnifeEdge(outBench);
            outBench.Detector.WavelengthWorld = 550e-9F;
            outBench.Detector.WidthWorld = 0.01F;
            break;
        case DetectorScenario::Count:
            FAIL("Count names no scenario");
            break;
    }
}

/// How many cells of a run ended in each way.
struct DetectorSummary final
{
    usize Measured = 0;
    usize Unresolved = 0;
    usize PrecisionLimited = 0;
};

/// Check the stored cells of a bench, and the first unused cell after them, against the binary64 reference.
[[nodiscard]] inline DetectorSummary
CheckDetectorCells(BorrowedView<const DetectorCellBytes> stored, DetectorBench& inoutBench, uint64 revision)
{
    const Array<VirtualDetectorCell> expected = inoutBench.Measure();
    REQUIRE(stored.GetSize() > expected.GetSize());
    DetectorSummary summary;
    for (usize index = 0; index < expected.GetSize(); ++index)
    {
        const VirtualDetectorRecord actual = DecodeDetectorCell(stored[index]);
        const VirtualDetectorCell& cell = expected[index];
        CAPTURE(revision, index, actual.Cell.Status, cell.Status);
        CAPTURE(actual.Cell.Field.Real, actual.Cell.Field.Imaginary, cell.Field.Real, cell.Field.Imaginary);
        CHECK(actual.Response == inoutBench.Detector.Response);
        CHECK(actual.Columns == inoutBench.Detector.Columns);
        CHECK(actual.Rows == inoutBench.Detector.Rows);
        CHECK(actual.SourceGeneration == revision);
        const math::Vector3d offsetWorld = actual.Cell.PositionWorld - cell.PositionWorld;
        CHECK(math::Dot(offsetWorld, offsetWorld) <
              DETECTOR_POSITION_TOLERANCE_WORLD * DETECTOR_POSITION_TOLERANCE_WORLD);
        if (actual.Cell.Status == VirtualDetectorStatus::PhasePrecision)
        {
            CHECK(actual.Cell.RelativePower == 0);
            ++summary.PrecisionLimited;
            continue;
        }
        CHECK(actual.Cell.Status == cell.Status);
        CHECK(actual.Cell.HasBlockedPath == cell.HasBlockedPath);
        CHECK(MeasureFieldDistance(actual.Cell.Field, cell.Field) < DETECTOR_FIELD_TOLERANCE);
        CHECK(math::Abs(actual.Cell.RelativePower - cell.RelativePower) < DETECTOR_POWER_TOLERANCE);
        // The two may put a sample within rounding of the shadow boundary on different sides; the total agrees.
        if (actual.Cell.IsDirectVisible == cell.IsDirectVisible)
        {
            CHECK(MeasureFieldDistance(actual.Cell.DiffractedField, cell.DiffractedField) < DETECTOR_FIELD_TOLERANCE);
        }
        summary.Measured += cell.Status == VirtualDetectorStatus::Measured ? 1 : 0;
        summary.Unresolved += cell.Status == VirtualDetectorStatus::Measured ? 0 : 1;
    }
    // Memory past the last cell is cleared.
    CHECK(DecodeDetectorCell(stored[expected.GetSize()]).Cell.Status == VirtualDetectorStatus::Unwritten);
    return summary;
}

/// Check that a scenario reached the outcomes that it exists for.
inline void CheckDetectorSummary(DetectorScenario scenario, const DetectorSummary& summary, const DetectorBench& bench)
{
    switch (scenario)
    {
        case DetectorScenario::RejectedQuad:
            CHECK(summary.Unresolved == 1);
            break;
        case DetectorScenario::RejectedObstacles:
        case DetectorScenario::ConsecutiveScreens:
            CHECK(summary.Measured > 0);
            CHECK(summary.Unresolved > 0);
            break;
        case DetectorScenario::PartlyCoherentLight:
            CHECK(summary.Measured == 0);
            break;
        case DetectorScenario::GreenLight:
            CHECK(summary.Measured > 0);
            CHECK(summary.PrecisionLimited > 0);
            break;
        case DetectorScenario::BlockingObstacles:
            CHECK(summary.Measured > 0);
            CHECK(summary.Unresolved == 0);
            break;
        default:
            CHECK(summary.Measured == usize{bench.Detector.Columns} * bench.Detector.Rows);
            break;
    }
}
} // namespace ludus::graphics::renderer::testing
