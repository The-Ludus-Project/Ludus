#include "render_graph_readback_fixture.h"
#include "renderer_composite.h"

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>

#include <bit>
#include <cmath>

namespace
{
using namespace ludus::foundation;
using namespace ludus::graphics::renderer::testing;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace format = ludus::content::render_graph_format;

constexpr float32 NEAR_METRES = .01F;
constexpr float32 FAR_METRES = 400;
constexpr float32 FAR_CONTROL_METRES = 120;
constexpr float32 QUANTIZATION_CONTROL_METRES = 12;
constexpr float32 NARROW_FOV_RADIANS = .24F;
constexpr float32 WIDE_FOV_RADIANS = .8F;
constexpr float64 OBLIQUE_SLOPE = .65;
constexpr float64 SUBPIXEL_SHIFT = .375;
constexpr usize CORNER_COUNT = 4;
constexpr usize QUAD_INDEX_COUNT = 6;
constexpr usize SURFACE_COUNT = 2;
constexpr usize FRONT = 0;
constexpr usize REAR = 1;
constexpr usize PROBE_COUNT = 2;
constexpr usize SCENARIO_COUNT = 10;
constexpr usize GAP_COUNT = 17;
// Power-of-two multiples of the world-coordinate spacing at the rear centre.
constexpr StaticArray<float64, GAP_COUNT> GAP_STEPS{
    {0, .25, 1, 2, 4, 8, 16, 32, 128, 512, 2048, 8192, 32768, 65536, 131072, 262144, 524288}};
constexpr float64 PROJECTED_HALF_WIDTH = .6;
constexpr float64 PROJECTED_HALF_HEIGHT = .6;
constexpr float64 NUMERICAL_MARGIN = 8;
constexpr float64 FLOAT32_RELATIVE_STEP = 0x1p-23;
constexpr uint8 MINIMUM_VISIBLE_CHANNEL = 32;

struct Scenario final
{
    float32 Distance;
    float32 VerticalFov = NARROW_FOV_RADIANS;
    float64 Slope = 0;
    float64 Phase = 0;
};
constexpr StaticArray<Scenario, SCENARIO_COUNT> SCENARIOS{
    {{.12F},
     {1.2F},
     {QUANTIZATION_CONTROL_METRES},
     {FAR_CONTROL_METRES},
     {.12F, NARROW_FOV_RADIANS, OBLIQUE_SLOPE},
     {.12F, WIDE_FOV_RADIANS, OBLIQUE_SLOPE},
     {.12F, WIDE_FOV_RADIANS, OBLIQUE_SLOPE, SUBPIXEL_SHIFT},
     {FAR_CONTROL_METRES, NARROW_FOV_RADIANS, OBLIQUE_SLOPE},
     {FAR_CONTROL_METRES, WIDE_FOV_RADIANS, OBLIQUE_SLOPE},
     {FAR_CONTROL_METRES, WIDE_FOV_RADIANS, OBLIQUE_SLOPE, SUBPIXEL_SHIFT}}};

struct Pixel final
{
    uint32 X;
    uint32 Y;
};
constexpr StaticArray<Pixel, PROBE_COUNT> PROBES{{{42, 27}, {53, 38}}};

enum class Winner : uint8
{
    Front,
    Rear,
};
struct Sample final
{
    float32 Depth;
    Winner Surface;
};
using Samples = StaticArray<Sample, PROBE_COUNT>;
using Quad = StaticArray<math::Vector3, CORNER_COUNT>;

// Thanks to Eugene Lapidous and Guofang Jiao, "Optimal Depth Buffer for Low-Cost Graphics
// Hardware" (GH '99, pp. 67–74), for motivating the separate storage and vertex-precision estimates.
// https://diglib.eg.org/bitstream/handle/10.2312/EGGH.EGGH99.067-074/067-074.pdf
float64 ProjectDepth(float64 axialMetres, bool isReverse)
{
    const float64 nearMetres = static_cast<float64>(NEAR_METRES);
    const float64 farMetres = static_cast<float64>(FAR_METRES);
    const float64 reversed = nearMetres * (farMetres / axialMetres - 1) / (farMetres - nearMetres);
    return isReverse == true ? reversed : 1 - reversed;
}

float64 InvertDepth(float32 stored, bool isReverse)
{
    const float64 nearMetres = static_cast<float64>(NEAR_METRES);
    const float64 farMetres = static_cast<float64>(FAR_METRES);
    const float64 depth = static_cast<float64>(stored);
    const float64 reversed = isReverse == true ? depth : 1 - depth;
    return nearMetres * farMetres / (nearMetres + reversed * (farMetres - nearMetres));
}

float64 MeasureAttachmentStep(float64 axialMetres, bool isReverse)
{
    const float32 stored = static_cast<float32>(ProjectDepth(axialMetres, isReverse));
    return math::Abs(InvertDepth(stored, isReverse) - InvertDepth(std::nextafter(stored, 1.F), isReverse));
}

float64 GetSampleNdcX(Pixel pixel)
{
    return 2 * (static_cast<float64>(pixel.X) + .5) / WIDTH - 1;
}

float64 GetTanHalfHorizontalFov(const Scenario& scenario)
{
    return std::tan(static_cast<float64>(scenario.VerticalFov) / 2) * WIDTH / HEIGHT;
}

// Thank you to Kurt Akeley and Jonathan Su, "Minimum Triangle Separation for Correct Z-Buffer
// Occlusion" (GH '06, §§2–4), for the slope, field-of-view and window-coordinate phase experiment.
// https://www.cs.cmu.edu/afs/cs/academic/class/15869-f11/www/readings/akeley06_triseparation.pdf
// Intersect independent binary64 pixel rays with planes z = -distance + slope*x. Both quads
// follow the same four corner rays. Homothety about the eye preserves the coverage and gives
// parallel planes. The sweep adjusts the axial gap by sqrt(1 + slope^2) to preserve the
// requested normal separation across slope, phase and FOV.
float64 IntersectAtSample(const Scenario& scenario, float64 distance, Pixel pixel)
{
    const float64 rayX = GetSampleNdcX(pixel) * GetTanHalfHorizontalFov(scenario);
    return distance / (1 + scenario.Slope * rayX);
}

Quad MakeUnitQuad(const Scenario& scenario)
{
    Quad vertices;
    const float64 tanHalfHorizontal = GetTanHalfHorizontalFov(scenario);
    const float64 tanHalfVertical = tanHalfHorizontal * HEIGHT / WIDTH;
    for (usize corner = 0; corner < CORNER_COUNT; ++corner)
    {
        const bool isRight = corner == 1 || corner == 2;
        const bool isTop = corner >= 2;
        const float64 ndcX =
            (isRight == true ? PROJECTED_HALF_WIDTH : -PROJECTED_HALF_WIDTH) + 2 * scenario.Phase / WIDTH;
        const float64 rayX = ndcX * tanHalfHorizontal;
        const float64 rayY = (isTop == true ? PROJECTED_HALF_HEIGHT : -PROJECTED_HALF_HEIGHT) * tanHalfVertical;
        const float64 axialMetres = 1 / (1 + scenario.Slope * rayX);
        vertices[corner] = {static_cast<float32>(rayX * axialMetres),
                            static_cast<float32>(rayY * axialMetres),
                            static_cast<float32>(1 - axialMetres)};
    }
    return vertices;
}

renderer::ViewDescription MakeCamera(const Scenario& scenario, bool isReverse)
{
    renderer::ViewMapping mapping;
    REQUIRE(renderer::ResolveViewMapping({WIDTH, HEIGHT, renderer::ScreenFit::Stretch},
                                         {0, 0, WIDTH, HEIGHT},
                                         WIDTH,
                                         HEIGHT,
                                         mapping) == rhi::RasterStatus::Ready);
    renderer::ProjectionDescription projection;
    projection.Kind = renderer::ProjectionKind::Perspective;
    projection.VerticalFovRadians = scenario.VerticalFov;
    projection.Near = NEAR_METRES;
    projection.Far = FAR_METRES;
    renderer::ViewDescription view;
    REQUIRE(renderer::BuildViewDescription(projection, mapping, view) == rhi::RasterStatus::Ready);
    view.CameraForward = {0, 0, -1};
    REQUIRE(view.Depth == renderer::DepthConvention::ReverseZ);
    REQUIRE(view.InfiniteFar == false);
    if (isReverse == false)
    {
        for (math::Vector4& column : view.WorldToClip.Columns)
        {
            column.Z = column.W - column.Z;
        }
        view.Depth = renderer::DepthConvention::Conventional;
    }
    return view;
}

renderer::RenderGraphItem MakeItem(float32 distance, const uint32& material)
{
    renderer::RenderGraphItem item;
    item.SourceId = 1;
    item.MeshToWorld = {{{distance, 0, 0}, {0, distance, 0}, {0, 0, distance}}, {0, 0, -distance}};
    item.MaterialOverrides = {&material, 1};
    return item;
}

struct Checkpoint final
{
    float32 LeftWorldZ;
    float32 RightWorldZ;
    float32 LeftDepth;
    float32 RightDepth;
    float32 SampleDepth;
};

// Thanks to Misback et al., "Odyssey: An Interactive Workbench for Expert-Driven
// Floating-Point Expression Rewriting" (UIST '23, Fig. 3), for pairing the range sweep
// with intermediate checkpoints. These CPU estimates do not identify where the GPU
// rounded: shader arithmetic, raster interpolation and depth storage can all contribute.
// https://doi.org/10.1145/3586183.3606819
Checkpoint EstimateCheckpoints(const Quad& quad,
                               const renderer::RenderGraphItem& item,
                               const renderer::ViewDescription& camera,
                               Pixel pixel)
{
    const math::Vector3 leftWorld = math::TransformPoint(item.MeshToWorld, quad[0]);
    const math::Vector3 rightWorld = math::TransformPoint(item.MeshToWorld, quad[1]);
    const math::Vector4 leftClip = camera.WorldToClip * math::Vector4{leftWorld.X, leftWorld.Y, leftWorld.Z, 1};
    const math::Vector4 rightClip = camera.WorldToClip * math::Vector4{rightWorld.X, rightWorld.Y, rightWorld.Z, 1};
    const float32 leftX = leftClip.X / leftClip.W;
    const float32 rightX = rightClip.X / rightClip.W;
    const float32 leftDepth = leftClip.Z / leftClip.W;
    const float32 rightDepth = rightClip.Z / rightClip.W;
    const float32 fraction = (static_cast<float32>(GetSampleNdcX(pixel)) - leftX) / (rightX - leftX);
    return {leftWorld.Z, rightWorld.Z, leftDepth, rightDepth, leftDepth + fraction * (rightDepth - leftDepth)};
}

Samples Draw(GraphGpuFixture& inoutFixture,
             DepthDisplay& inoutDepthDisplay,
             uint32 colorResource,
             uint32 depthResource,
             BorrowedView<const renderer::RenderGraphItem> items,
             const renderer::SceneShaderInputs& inputs,
             uint64& inoutRevision)
{
    renderer::RenderGraphReport report;
    ++inoutRevision;
    const rhi::RasterStatus updated = inoutFixture.Graph.Update({inoutFixture.Meshes.GetData(), 1},
                                                                items,
                                                                {inoutFixture.Cameras.GetData(), 1},
                                                                inoutRevision,
                                                                renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                                report,
                                                                &inputs,
                                                                inoutRevision);
    CAPTURE(inoutRevision,
            items.GetSize(),
            inoutFixture.Graph.GetLastFailureStage(),
            inoutFixture.Graph.GetLastRejection(),
            report.Covered,
            report.Unsupported,
            report.Conflicting);
    REQUIRE(PollAtmosphereGraph(inoutFixture, updated) == rhi::RasterStatus::Ready);
    REQUIRE(inoutFixture.Graph.GetReport().Covered >= items.GetSize());
    ReadGraphColorFrame(inoutFixture, colorResource);
    rhi::TextureHandle texture;
    rhi::TextureAspect aspect = rhi::TextureAspect::Color;
    time::Deadline deadline;
    REQUIRE(deadline.Arm(time::Now(), time::Seconds(LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS)) ==
            time::TimeStatus::Ok);
    rhi::RasterStatus allocation = inoutFixture.Graph.GetResourceAllocation(depthResource, texture, aspect);
    while (allocation == rhi::RasterStatus::NotReady && deadline.IsExpired(time::Now()) == false)
    {
        threading::SleepFor(time::Milliseconds(1));
        allocation = inoutFixture.Graph.GetResourceAllocation(depthResource, texture, aspect);
    }
    REQUIRE(allocation == rhi::RasterStatus::Ready);
    REQUIRE(aspect == rhi::TextureAspect::Depth);
    StaticArray<uint8, PIXEL_BYTES> depthPixels{};
    inoutDepthDisplay.Show(inoutFixture.Surface, texture, depthPixels);
    Samples samples;
    for (usize probe = 0; probe < PROBE_COUNT; ++probe)
    {
        const Pixel pixel = PROBES[probe];
        const usize offset = GetPixel(pixel.X, pixel.Y);
        const uint8 red = inoutFixture.Pixels[offset];
        const uint8 green = inoutFixture.Pixels[offset + 1];
        REQUIRE(math::Max(red, green) >= MINIMUM_VISIBLE_CHANNEL);
        REQUIRE(red != green);
        const float32 depth = ReadDepthBits(depthPixels, pixel.X, pixel.Y);
        REQUIRE(depth > 0);
        REQUIRE(depth < 1);
        samples[probe] = {depth, red > green ? Winner::Front : Winner::Rear};
    }
    return samples;
}

struct Measurement final
{
    float64 Gap;
    float64 FrontAxial;
    float64 RearAxial;
    float64 AttachmentStep;
    float64 ReliableAxialGap;
    Checkpoint FrontCpu;
    Checkpoint RearCpu;
    Sample SoloFront;
    Sample SoloRear;
    Sample FrontFirst;
    Sample RearFirst;
    bool IsResolved;
};
using Sweep = StaticArray<Measurement, GAP_COUNT>;

char GetWinnerCode(Winner winner)
{
    return winner == Winner::Front ? 'F' : 'R';
}

void ReportRow(const Measurement& row, const char* label)
{
    WARN(label << " | " << row.Gap << " | " << row.RearAxial - row.FrontAxial << " | " << row.AttachmentStep << " | "
               << row.ReliableAxialGap << " | " << std::bit_cast<uint32>(row.FrontCpu.LeftWorldZ) << ','
               << std::bit_cast<uint32>(row.FrontCpu.RightWorldZ) << '/'
               << std::bit_cast<uint32>(row.RearCpu.LeftWorldZ) << ',' << std::bit_cast<uint32>(row.RearCpu.RightWorldZ)
               << " | " << std::bit_cast<uint32>(row.FrontCpu.LeftDepth) << ','
               << std::bit_cast<uint32>(row.FrontCpu.RightDepth) << '/' << std::bit_cast<uint32>(row.RearCpu.LeftDepth)
               << ',' << std::bit_cast<uint32>(row.RearCpu.RightDepth) << " | "
               << std::bit_cast<uint32>(row.FrontCpu.SampleDepth) << '/'
               << std::bit_cast<uint32>(row.RearCpu.SampleDepth) << " | " << std::bit_cast<uint32>(row.SoloFront.Depth)
               << '/' << std::bit_cast<uint32>(row.SoloRear.Depth) << " | "
               << std::bit_cast<uint32>(row.FrontFirst.Depth) << GetWinnerCode(row.FrontFirst.Surface) << '/'
               << std::bit_cast<uint32>(row.RearFirst.Depth) << GetWinnerCode(row.RearFirst.Surface));
}

void ReportSweep(const Scenario& scenario, Pixel pixel, const Sweep& sweep, bool isReverse, bool shouldUsePrepass)
{
    usize lastUnresolved = 0;
    for (usize gap = 0; gap < GAP_COUNT; ++gap)
    {
        if (sweep[gap].IsResolved == false)
        {
            lastUnresolved = gap;
        }
    }
    REQUIRE(lastUnresolved + 1 < GAP_COUNT);
    const Measurement& unresolved = sweep[lastUnresolved];
    const Measurement& resolved = sweep[lastUnresolved + 1];
    WARN((isReverse == true ? "reverse-Z" : "conventional")
         << " prepass=" << shouldUsePrepass << " extent=" << WIDTH << 'x' << HEIGHT << " sample=(" << pixel.X + .5
         << ',' << pixel.Y + .5 << ") distance=" << scenario.Distance << " fov=" << scenario.VerticalFov
         << " slope=" << scenario.Slope << " phase=" << scenario.Phase << " transition=(" << unresolved.Gap << ','
         << resolved.Gap << "] m attachment-only optimistic="
         << (unresolved.RearAxial - unresolved.FrontAxial > unresolved.AttachmentStep));
    WARN("case | normal gap m | float64 ray axial gap m | attachment step m | gate margin m | CPU est. world z bits "
         "L,R F/R | "
         "CPU est. vertex depth bits L,R F/R | CPU est. sample depth bits F/R | GPU solo depth bits F/R | "
         "GPU paired depth bits + winner F-first/R-first (binary32 bit patterns in decimal)");
    ReportRow(sweep[0], "equal depth");
    ReportRow(sweep[1], "rounded input");
    if (lastUnresolved > 1)
    {
        ReportRow(unresolved, "last unresolved");
    }
    ReportRow(resolved, "first stable");
    if (lastUnresolved + 2 < GAP_COUNT)
    {
        ReportRow(sweep[lastUnresolved + 2], "next stable");
    }
}

void MeasureScenario(GraphGpuFixture& inoutFixture,
                     DepthDisplay& inoutDepthDisplay,
                     uint32 colorResource,
                     uint32 depthResource,
                     const Scenario& scenario,
                     bool isReverse,
                     bool shouldUsePrepass,
                     uint64& inoutRevision)
{
    const Quad quad = MakeUnitQuad(scenario);
    constexpr StaticArray<uint32, QUAD_INDEX_COUNT> INDICES{{0, 1, 2, 0, 2, 3}};
    inoutFixture.Meshes[0].Geometry = {quad.GetData(), quad.GetSize(), INDICES.GetData(), INDICES.GetSize()};
    const float32 slope = static_cast<float32>(scenario.Slope);
    math::Vector3 normal;
    REQUIRE(math::TryNormalize({-slope, 0, 1}, normal) == math::MathStatus::Success);
    const Quad normals{{normal, normal, normal, normal}};
    inoutFixture.Meshes[0].Geometry.Normals = normals.GetData();
    const renderer::ViewDescription camera = MakeCamera(scenario, isReverse);
    inoutFixture.Cameras[0] = camera;
    StaticArray<renderer::SceneShaderMaterial, SURFACE_COUNT> materials{};
    materials[FRONT].Emission = {1, 0, 0};
    materials[REAR].Emission = {0, 1, 0};
    for (renderer::SceneShaderMaterial& material : materials)
    {
        material.ShouldRegisterRasterMeshLight = false;
    }
    renderer::SceneShaderInputs inputs;
    inputs.Materials = materials.AsView();
    constexpr uint32 FRONT_MATERIAL = FRONT;
    constexpr uint32 REAR_MATERIAL = REAR;
    const float64 rearDistance = static_cast<float64>(scenario.Distance);
    const float64 worldStep = rearDistance - static_cast<float64>(std::nextafter(scenario.Distance, 0.F));
    const float64 axialPerNormalGap = math::Sqrt(1 + scenario.Slope * scenario.Slope);
    StaticArray<Sweep, PROBE_COUNT> sweeps;
    renderer::RenderGraphItem rear = MakeItem(scenario.Distance, REAR_MATERIAL);
    const Samples soloRear =
        Draw(inoutFixture, inoutDepthDisplay, colorResource, depthResource, {&rear, 1}, inputs, inoutRevision);
    for (usize gap = 0; gap < GAP_COUNT; ++gap)
    {
        const float64 requestedGap = worldStep * GAP_STEPS[gap];
        const float64 frontDistance = rearDistance - requestedGap * axialPerNormalGap;
        const float32 frontInput = static_cast<float32>(frontDistance);
        renderer::RenderGraphItem front = MakeItem(frontInput, FRONT_MATERIAL);
        const Samples soloFront =
            Draw(inoutFixture, inoutDepthDisplay, colorResource, depthResource, {&front, 1}, inputs, inoutRevision);
        StaticArray<renderer::RenderGraphItem, SURFACE_COUNT> items{{front, rear}};
        items[1].SourceId = 2;
        const Samples frontFirst = Draw(inoutFixture,
                                        inoutDepthDisplay,
                                        colorResource,
                                        depthResource,
                                        {items.GetData(), items.GetSize()},
                                        inputs,
                                        inoutRevision);
        items = {{rear, front}};
        items[1].SourceId = 2;
        const Samples rearFirst = Draw(inoutFixture,
                                       inoutDepthDisplay,
                                       colorResource,
                                       depthResource,
                                       {items.GetData(), items.GetSize()},
                                       inputs,
                                       inoutRevision);
        for (usize probe = 0; probe < PROBE_COUNT; ++probe)
        {
            const Pixel pixel = PROBES[probe];
            const float64 frontAxial = IntersectAtSample(scenario, frontDistance, pixel);
            const float64 rearAxial = IntersectAtSample(scenario, rearDistance, pixel);
            const Checkpoint frontCpu = EstimateCheckpoints(quad, front, camera, pixel);
            const Checkpoint rearCpu = EstimateCheckpoints(quad, rear, camera, pixel);
            const float64 attachmentStep = MeasureAttachmentStep(rearAxial, isReverse);
            const float64 frontEstimateError = math::Abs(InvertDepth(frontCpu.SampleDepth, isReverse) - frontAxial);
            const float64 rearEstimateError = math::Abs(InvertDepth(rearCpu.SampleDepth, isReverse) - rearAxial);
            const float64 reliableAxialGap =
                NUMERICAL_MARGIN *
                math::Max(attachmentStep + rearAxial * FLOAT32_RELATIVE_STEP, frontEstimateError + rearEstimateError);
            const bool isOrdered = isReverse == true ? soloFront[probe].Depth > soloRear[probe].Depth
                                                     : soloFront[probe].Depth < soloRear[probe].Depth;
            const bool isResolved = isOrdered == true && frontFirst[probe].Surface == Winner::Front &&
                                    rearFirst[probe].Surface == Winner::Front &&
                                    frontFirst[probe].Depth == soloFront[probe].Depth &&
                                    rearFirst[probe].Depth == soloFront[probe].Depth;
            CAPTURE(scenario.Distance,
                    scenario.VerticalFov,
                    scenario.Slope,
                    scenario.Phase,
                    pixel.X,
                    pixel.Y,
                    requestedGap,
                    reliableAxialGap,
                    isReverse,
                    shouldUsePrepass);
            CHECK(soloFront[probe].Surface == Winner::Front);
            CHECK(soloRear[probe].Surface == Winner::Rear);
            if (gap <= 1)
            {
                CHECK(frontInput == scenario.Distance);
                CHECK(soloFront[probe].Depth == soloRear[probe].Depth);
                CHECK(frontFirst[probe].Depth == soloRear[probe].Depth);
                CHECK(rearFirst[probe].Depth == soloRear[probe].Depth);
                CHECK(frontFirst[probe].Surface != rearFirst[probe].Surface);
            }
            if (requestedGap > 0)
            {
                CHECK(frontAxial < rearAxial);
            }
            if (rearAxial - frontAxial > reliableAxialGap)
            {
                CHECK(isResolved == true);
            }
            if (gap + 1 == GAP_COUNT)
            {
                CHECK(rearAxial - frontAxial > reliableAxialGap);
                CHECK(isResolved == true);
            }
            sweeps[probe][gap] = {requestedGap,
                                  frontAxial,
                                  rearAxial,
                                  attachmentStep,
                                  reliableAxialGap,
                                  frontCpu,
                                  rearCpu,
                                  soloFront[probe],
                                  soloRear[probe],
                                  frontFirst[probe],
                                  rearFirst[probe],
                                  isResolved};
        }
    }
    for (usize probe = 0; probe < PROBE_COUNT; ++probe)
    {
        const Sweep& sweep = sweeps[probe];
        ReportSweep(scenario, PROBES[probe], sweep, isReverse, shouldUsePrepass);
        if (scenario.Distance == QUANTIZATION_CONTROL_METRES)
        {
            constexpr usize FIRST_DISTINCT_INPUT = 2;
            const Measurement& control = sweep[FIRST_DISTINCT_INPUT];
            CHECK(control.FrontCpu.LeftWorldZ != control.RearCpu.LeftWorldZ);
            if (isReverse == false)
            {
                // Match analytic storage quantization with an observed tie where projected input
                // positions are already distinct. Either coplanar winner can appear, by draw order.
                CHECK(static_cast<float32>(ProjectDepth(control.FrontAxial, false)) ==
                      static_cast<float32>(ProjectDepth(control.RearAxial, false)));
                CHECK(control.SoloFront.Depth == control.SoloRear.Depth);
                CHECK(control.FrontFirst.Depth == control.SoloRear.Depth);
                CHECK(control.RearFirst.Depth == control.SoloRear.Depth);
                CHECK(control.FrontFirst.Surface != control.RearFirst.Surface);
            }
            ReportRow(control, "distinct-input control");
        }
    }
}
void MeasureConfiguration(bool shouldUsePrepass, bool isReverse)
{
    GraphGpuFixture fixture;
    const PackageLocation location =
        shouldUsePrepass == true
            ? PackageLocation{LUDUS_DEPTH_SEPARATION_ZPREPASS_DIRECTORY, "separation_ZPrepass.lurgrt"}
            : PackageLocation{LUDUS_DEPTH_SEPARATION_DEFAULT_DIRECTORY, "separation_Default.lurgrt"};
    const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(location);
    const renderer::RenderGraphPrograms programs = package->GetPrograms(ludus::shaders::renderer_composite::Vertex(),
                                                                        ludus::shaders::renderer_composite::Fragment());
    REQUIRE(programs.HasClusteredDeferred == true);
    REQUIRE(PollAtmosphereGraph(
                fixture,
                fixture.Graph.Initialize(fixture.Device, package->GetPlan(), programs, nullptr, WIDTH, HEIGHT)) ==
            rhi::RasterStatus::Ready);
    REQUIRE(fixture.Graph.CanUseReverseDepth() == true);
    uint32 depthResource = format::ABSENT;
    uint32 colorResource = format::ABSENT;
    for (usize resource = 0; resource < package->GetPlan().Resources.GetSize(); ++resource)
    {
        const format::Resource& description = package->GetPlan().Resources[resource];
        if (description.IsExported != 0 && description.Kind == format::Aspect::Color)
        {
            REQUIRE(colorResource == format::ABSENT);
            colorResource = static_cast<uint32>(resource);
        }
        if (description.Kind == format::Aspect::Depth)
        {
            REQUIRE(depthResource == format::ABSENT);
            depthResource = static_cast<uint32>(resource);
        }
    }
    REQUIRE(depthResource != format::ABSENT);
    REQUIRE(colorResource != format::ABSENT);
    rhi::DeviceInfo information;
    REQUIRE(rhi::GetDeviceInfo(fixture.Device, information) == rhi::DeviceStatus::Ready);
    WARN(location.File << " backend=" << static_cast<uint32>(information.Startup.SelectedBackend)
                       << " adapter=" << information.Adapter.Name.GetData());
    DepthDisplay depthBits(fixture.Device,
                           ludus::shaders::rg2_depth_bits::Vertex(),
                           ludus::shaders::rg2_depth_bits::Fragment());
    uint64 revision = 0;
    for (const Scenario& scenario : SCENARIOS)
    {
        MeasureScenario(fixture,
                        depthBits,
                        colorResource,
                        depthResource,
                        scenario,
                        isReverse,
                        shouldUsePrepass,
                        revision);
    }
}
} // namespace

TEST_CASE("Default reverse-Z", "[depth-separation][gpu]")
{
    MeasureConfiguration(false, true);
}

TEST_CASE("Default conventional depth", "[depth-separation][gpu]")
{
    MeasureConfiguration(false, false);
}

TEST_CASE("ZPrepass reverse-Z", "[depth-separation][gpu]")
{
    MeasureConfiguration(true, true);
}

TEST_CASE("ZPrepass conventional depth", "[depth-separation][gpu]")
{
    MeasureConfiguration(true, false);
}
