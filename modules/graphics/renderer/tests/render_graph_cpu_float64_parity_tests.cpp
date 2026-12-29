// A graph whose result needs binary64, on the CPU render-graph executor and on a device with native binary64 shaders:
// two coherent optical paths of 64 m at 550 nm (tests/sdk_consumer/rg2/optical_path). One binary32 step at 64 m is 14
// wavelengths, so a silent conversion to binary32 anywhere in the shader, the compiler or the records destroys the
// result instead of reducing its accuracy.
//
// The expected values come from closed forms that never form a path length minus a multiple of the wavelength:
// 64 m is 116,363,636 + 4/11 wavelengths, and a path exceeds 64 m by d^2 / (r + 64 m) for a lateral offset d.
//
// Tolerances, set from the arithmetic before the comparison:
//
// * Paths: PATH_TOLERANCE, a few binary64 roundings relative to 64 m.
// * Field and power: the path's rounding becomes 2 pi / 550 nm times as large in radians. Four roundings of 2^-53
//   relative to 64 m give 3.2e-7 rad, and FIELD_TOLERANCE leaves a factor of 30 for the reciprocal and trigonometric
//   functions of a device.
#include "cpu_graph_capture.h"
#include "render_graph_record_run.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/jobs.hpp>
#include <ludus/graphics/rhi/device.h>

#include <catch2/catch_test_macros.hpp>

#include <limits>

namespace
{
using namespace ludus::foundation;
using namespace ludus::graphics::renderer::testing;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;

constexpr usize RECEIVER_COUNT = 64;
constexpr float64 CENTER_RECEIVER = 32;
constexpr usize CORRUPTED_RECORD = 3; ///< Record that the rejection test overwrites, before other valid records.
constexpr float64 PATH_TOLERANCE = 1e-15;
constexpr float64 FIELD_TOLERANCE = 1e-5;
constexpr float64 DISTANCE_WORLD = 64;
constexpr float64 WAVELENGTH_WORLD = 550e-9;
constexpr float64 SOURCE_OFFSET_WORLD = 1.0 / 256;
constexpr float64 RECEIVER_SPACING_WORLD = 1.0 / 4096;

/// One record, as main_shaders/optical_path_record.luslh lays it out. Every supported host is little-endian.
struct OpticalPathRecord final
{
    float64 PathsWorld[2];
    float64 Field[2];
    float64 Power;
    float32 Binary32Power;
    uint32 IsWritten;
};
static_assert(sizeof(OpticalPathRecord) == 48);

struct ExpectedPath final
{
    float64 PathWorld = 0;
    float64 PhaseRadians = 0; ///< Phase after the whole wavelengths, without their rounding.
};

[[nodiscard]] ExpectedPath GetExpectedPath(float64 offsetWorld)
{
    // 64 m / 550 nm = 1280000000 / 11 = 116363636 + 4 / 11.
    constexpr float64 DISTANCE_FRACTION = 4.0 / 11;
    const float64 pathWorld = math::Sqrt(DISTANCE_WORLD * DISTANCE_WORLD + offsetWorld * offsetWorld);
    const float64 excessWorld = offsetWorld * offsetWorld / (pathWorld + DISTANCE_WORLD);
    return
    {
        .PathWorld = pathWorld,
        .PhaseRadians = 2 * math::kPi * (DISTANCE_FRACTION + excessWorld / WAVELENGTH_WORLD),
    };
}

struct RecordErrors final
{
    float64 Path = 0;          ///< Largest relative path error.
    float64 Field = 0;         ///< Largest field component error.
    float64 Power = 0;         ///< Largest power error.
    float64 Binary32Power = 0; ///< Largest error of the same power from binary32 paths.
};

[[nodiscard]] RecordErrors MeasureErrors(const Array<OpticalPathRecord>& records)
{
    REQUIRE(records.GetSize() == RECEIVER_COUNT);
    RecordErrors errors;
    for (usize index = 0; index < RECEIVER_COUNT; ++index)
    {
        const OpticalPathRecord& record = records[index];
        CAPTURE(index);
        REQUIRE(record.IsWritten == 1);
        const float64 receiverWorld = (static_cast<float64>(index) - CENTER_RECEIVER) * RECEIVER_SPACING_WORLD;
        const ExpectedPath first = GetExpectedPath(receiverWorld - SOURCE_OFFSET_WORLD);
        const ExpectedPath second = GetExpectedPath(receiverWorld + SOURCE_OFFSET_WORLD);
        const float64 real = (math::Cos(first.PhaseRadians) + math::Cos(second.PhaseRadians)) / 2;
        const float64 imaginary = (math::Sin(first.PhaseRadians) + math::Sin(second.PhaseRadians)) / 2;
        const float64 power = real * real + imaginary * imaginary;
        errors.Path = GetLargerError(errors.Path, math::Abs(record.PathsWorld[0] / first.PathWorld - 1));
        errors.Path = GetLargerError(errors.Path, math::Abs(record.PathsWorld[1] / second.PathWorld - 1));
        errors.Field = GetLargerError(errors.Field, math::Abs(record.Field[0] - real));
        errors.Field = GetLargerError(errors.Field, math::Abs(record.Field[1] - imaginary));
        errors.Power = GetLargerError(errors.Power, math::Abs(record.Power - power));
        errors.Binary32Power =
            GetLargerError(errors.Binary32Power, math::Abs(static_cast<float64>(record.Binary32Power) - power));
    }
    return errors;
}

void CheckErrors(const char* executor, const Array<OpticalPathRecord>& records)
{
    const RecordErrors errors = MeasureErrors(records);
    WARN(executor << ": path_error=" << errors.Path << " field_error=" << errors.Field
                  << " power_error=" << errors.Power << " binary32_power_error=" << errors.Binary32Power);
    CHECK(errors.Path <= PATH_TOLERANCE);
    CHECK(errors.Field <= FIELD_TOLERANCE);
    CHECK(errors.Power <= FIELD_TOLERANCE);
    // The graph is sensitive to the precision that it claims to need.
    CHECK(errors.Binary32Power > 0.5);
    CHECK(math::IsFinite(errors.Binary32Power) == true);
}

void PrepareCapture(CpuGraphCapture& inoutCapture)
{
    renderer::ViewDescription camera;
    camera.OrthographicCamera = true;
    renderer::RenderGraphSceneDescription scene;
    scene.HasMaterialInterface = true;
    scene.SourceGeneration = 1;
    inoutCapture.Prepare(scene, camera);
}
} // namespace

TEST_CASE("A parity comparison rejects a record that is not finite",
          "[render-graph][render-graph-cpu][cpu-parity][host]")
{
    constexpr float64 NOT_A_NUMBER = std::numeric_limits<float64>::quiet_NaN();
    CHECK(GetLargerError(0.25, 0.5) == 0.5);
    CHECK(GetLargerError(0.5, 0.25) == 0.5);
    CHECK(math::IsFinite(GetLargerError(0, NOT_A_NUMBER)) == false);
    // A later finite error does not hide the rejected record.
    CHECK(math::IsFinite(GetLargerError(GetLargerError(0, NOT_A_NUMBER), 0.25)) == false);

    CpuGraphCapture capture("optical_path");
    PrepareCapture(capture);
    capture.Execute();
    Array<OpticalPathRecord> records = capture.Read<OpticalPathRecord>(capture.FindResource("/records"));
    records[CORRUPTED_RECORD].Field[1] = NOT_A_NUMBER;
    records[CORRUPTED_RECORD].Power = NOT_A_NUMBER;
    const RecordErrors errors = MeasureErrors(records);
    CHECK(errors.Path <= PATH_TOLERANCE);
    CHECK((errors.Field <= FIELD_TOLERANCE) == false);
    CHECK((errors.Power <= FIELD_TOLERANCE) == false);
}

TEST_CASE("The CPU keeps binary64 through a graph that binary32 cannot evaluate",
          "[render-graph][render-graph-cpu][cpu-parity][host]")
{
    CpuGraphCapture capture("optical_path");
    PrepareCapture(capture);
    capture.Execute();
    const uint32 resource = capture.FindResource("/records");
    const Array<OpticalPathRecord> records = capture.Read<OpticalPathRecord>(resource);
    CheckErrors("cpu", records);
    OutputDigest digest;
    digest.Add(records);
    digest.Report("optical path records");

    threading::JobSystem jobs;
    REQUIRE(jobs.Initialize({ .WorkerCount = 3 }) == threading::JobStatus::Ok);
    capture.Execute(&jobs);
    const Array<OpticalPathRecord> parallelRecords = capture.Read<OpticalPathRecord>(resource);
    CHECK(HasSameBytes(parallelRecords, records) == true);
}

TEST_CASE("A device with binary64 shaders evaluates the CPU's binary64 graph",
          "[render-graph][render-graph-cpu][gpu][cpu-parity][float64]")
{
#if defined(LUDUS_CPU_PARITY_OPTICAL_PATH_DIRECTORY)
    RecordRun run;
    run.Open(
    {
        .Directory = LUDUS_CPU_PARITY_OPTICAL_PATH_DIRECTORY,
        .File = "cpu_parity_optical_path.lurgrt",
        .ShouldUseFloat64 = true,
    });
    const renderer::SceneShaderInputs inputs;
    run.Draw({ .Meshes = {}, .Items = {}, .Inputs = &inputs, .Revision = 1 });
    Array<OpticalPathRecord> gpuRecords;
    REQUIRE(gpuRecords.TryResize(RECEIVER_COUNT) == true);
    run.Read(run.FindRecordResource({ .WorkItemCount = RECEIVER_COUNT }),
             BorrowedView<OpticalPathRecord>{gpuRecords.GetData(), gpuRecords.GetSize()});
    rhi::DeviceInfo information;
    REQUIRE(rhi::GetDeviceInfo(run.GetDevice(), information) == rhi::DeviceStatus::Ready);
    CheckErrors(information.Adapter.Name.GetData(), gpuRecords);

    CpuGraphCapture capture("optical_path");
    PrepareCapture(capture);
    capture.Execute();
    const Array<OpticalPathRecord> cpuRecords = capture.Read<OpticalPathRecord>(capture.FindResource("/records"));
    float64 maximumDifference = 0;
    for (usize index = 0; index < RECEIVER_COUNT; ++index)
    {
        CAPTURE(index);
        for (usize component = 0; component < 2; ++component)
        {
            CHECK(math::Abs(gpuRecords[index].PathsWorld[component] / cpuRecords[index].PathsWorld[component] - 1) <=
                  PATH_TOLERANCE);
            maximumDifference =
                GetLargerError(maximumDifference,
                               math::Abs(gpuRecords[index].Field[component] - cpuRecords[index].Field[component]));
        }
    }
    WARN("maximum_field_difference=" << maximumDifference);
    CHECK(maximumDifference <= FIELD_TOLERANCE);
#else
    // The package cannot be cooked for Metal, and a Metal device rejects the feature that it needs.
    const RecordRhiGuard session;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.Required.HasShaderFloat64 = true;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    CHECK(rhi::CreateDevice({},
                            {
                                .Width = RECORD_RUN_WIDTH,
                                .Height = RECORD_RUN_HEIGHT,
                            },
                            description,
                            device,
                            surface) == rhi::DeviceStatus::Unsupported);
    SKIP("[capability-unavailable:shader-float64] Metal has no binary64 shaders, and the device rejected the request");
#endif
}
