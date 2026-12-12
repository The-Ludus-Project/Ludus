#include "internal/readback.h"
#include "renderer_overlay.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/overlays.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/lifetime.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

namespace
{
using namespace ludus::foundation;
namespace rr = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
using Status = rhi::RasterStatus;
constexpr uint64 TIMEOUT_TICKS = 5 * time::NANOSECONDS_PER_SECOND;
constexpr uint32 EXTENT_PIXELS = 64;
constexpr uint32 MAX_SCALE = 2;
constexpr usize CHANNEL_COUNT = 4;
constexpr float64 UNORM_SCALE = 255;
constexpr float64 READBACK_TOLERANCE = 1.1 / UNORM_SCALE;
constexpr usize MAX_IMAGE_BYTES = EXTENT_PIXELS * EXTENT_PIXELS * MAX_SCALE * MAX_SCALE * CHANNEL_COUNT;
using Image = StaticArray<uint8, MAX_IMAGE_BYTES>;
constexpr uint32 PHASES_PER_AXIS = 4;
constexpr usize PHASE_COUNT = PHASES_PER_AXIS * PHASES_PER_AXIS;
constexpr uint32 TILE_PIXELS = EXTENT_PIXELS / PHASES_PER_AXIS;
constexpr math::Vector4 WHITE{1, 1, 1, 1};

struct SurfaceFixture final
{
    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;
    rr::OverlayRenderer Overlays;

    ~SurfaceFixture()
    {
        Overlays.Reset();
        rhi::Shutdown();
    }

    void Start(uint32 extent)
    {
        rhi::Shutdown();
        rhi::DeviceDescription description;
        description.Required.PortableRaster = true;
        rhi::StartupInfo startup;
        const rhi::DeviceStatus started =
            rhi::CreateDevice({}, { .Width = extent, .Height = extent }, description, Device, Surface, &startup);
#if defined(LUDUS_TEST_METAL)
        if (started != rhi::DeviceStatus::Ready && startup.Error == rhi::StartupError::AdapterUnavailable)
        {
            SKIP("[capability-unavailable:portable-raster] No Metal adapter for overlay stroke readback");
        }
#endif
        REQUIRE(started == rhi::DeviceStatus::Ready);
        const Status initialized = Overlays.Initialize(Device,
                                                       ludus::shaders::renderer_overlay::Vertex(),
                                                       ludus::shaders::renderer_overlay::Fragment());
        REQUIRE((initialized == Status::Ready || initialized == Status::Pending));
        Status setup = initialized;
        const uint64 startedAt = time::NowTicks();
        while (setup == Status::Pending && time::NowTicks() - startedAt < TIMEOUT_TICKS)
        {
            threading::YieldThread();
            setup = Overlays.Poll();
        }
        REQUIRE(setup == Status::Ready);
    }

    void Read(const rr::OverlayList& list, uint32 extent, Image& outImage)
    {
        rr::PreparedOverlay overlay;
        Status status = Overlays.Prepare(list, {}, overlay);
        REQUIRE((status == Status::Ready || status == Status::Pending));
        const uint64 startedAt = time::NowTicks();
        do
        {
            threading::YieldThread();
            REQUIRE(Overlays.Poll() == Status::Ready);
            status = Overlays.GetStatus(overlay);
        } while (status == Status::Pending && time::NowTicks() - startedAt < TIMEOUT_TICKS);
        REQUIRE(status == Status::Ready);
        REQUIRE(rhi::BeginFrame(Device, Surface) == rhi::DeviceStatus::Ready);
        rhi::RasterPassDescription pass;
        pass.ClearDepth = .5F;
        pass.DepthStore = rhi::RasterStore::Store;
        REQUIRE(rhi::BeginRasterPass(Device, pass) == Status::Ready);
        REQUIRE(Overlays.Draw(overlay, pass) == Status::Ready);
        rhi::SubmissionToken submission;
        REQUIRE(rhi::EndFrame(Device, submission) == Status::Ready);
        REQUIRE(rhi::backend::ReadHeadlessPixels({outImage.GetData(), extent * extent * CHANNEL_COUNT}));
        REQUIRE(Overlays.Release(overlay) == Status::Ready);
    }
};

math::Vector4 ToClip(math::Vector3d positionPixel, uint32 extent, float32 depth = .5F, float32 w = 1)
{
    return {w * static_cast<float32>(2 * positionPixel.X / extent - 1),
            w * static_cast<float32>(1 - 2 * positionPixel.Y / extent),
            w * depth,
            w};
}

usize GetPixelOffset(uint32 extent, uint32 x, uint32 y)
{
    return (static_cast<usize>(y) * extent + x) * CHANNEL_COUNT;
}

float64 ReadRed(const Image& image, uint32 extent, uint32 x, uint32 y)
{
    return image[GetPixelOffset(extent, x, y)] / UNORM_SCALE;
}

// Integrate the kernel directly over the part of the ideal interval within one pixel of the
// sample. Composite midpoint quadrature is independent of the shader's piecewise CDF.
float64 IntegrateTent(float64 start, float64 end, float64 sample)
{
    constexpr uint32 SUBINTERVALS = 256;
    const float64 low = math::Max(start, sample - 1);
    const float64 high = math::Min(end, sample + 1);
    if (low >= high)
    {
        return 0;
    }
    const float64 step = (high - low) / SUBINTERVALS;
    float64 sum = 0;
    for (uint32 i = 0; i < SUBINTERVALS; ++i)
    {
        sum += 1 - math::Abs(low + (i + .5) * step - sample);
    }
    return step * sum;
}

struct Metrics final
{
    float64 WorstInteriorError = 0;
    float64 WorstEndpointError = 0;
    float64 MinimumContrast = 0;
    float64 MaximumContrast = 0;
    float64 WorstIntegratedError = 0;
};
} // namespace

TEST_CASE("Prefiltered debug strokes match numerical integration across widths and subpixel phases",
          "[renderer][l2][gpu]")
{
    const uint32 scale = GENERATE(1U, MAX_SCALE);
    const float32 requestedWidth = GENERATE(.5F, 1.0F, 4.0F);
    const uint32 extent = EXTENT_PIXELS * scale;
    const uint32 tile = TILE_PIXELS * scale;
    const float64 halfWidth = static_cast<float64>(math::Max(requestedWidth, 1.0F)) * .5;
    const math::Vector3d differencePixel{9.0 * scale, 7.0 * scale, 0};
    const float64 length = math::Length(differencePixel);
    const math::Vector3d directionPixel = differencePixel * (1 / length);
    StaticArray<math::Vector3d, PHASE_COUNT> startsPixel;
    SurfaceFixture fixture;
    fixture.Start(extent);
    const auto draw = [&](rr::OverlayStrokeFilter filter, Image& outImage) {
        rr::OverlayList list;
        REQUIRE(list.Initialize() == Status::Ready);
        for (uint32 i = 0; i < PHASE_COUNT; ++i)
        {
            const uint32 column = i % PHASES_PER_AXIS;
            const uint32 row = i / PHASES_PER_AXIS;
            startsPixel[i] = {column * tile + 3.25 * scale + static_cast<float64>(row) / PHASES_PER_AXIS,
                              row * tile + 3.25 * scale + static_cast<float64>(column) / PHASES_PER_AXIS,
                              0};
            const math::Vector3d endPixel = startsPixel[i] + differencePixel;
            REQUIRE(list.Line(ToClip(startsPixel[i], extent),
                              ToClip(endPixel, extent),
                              WHITE,
                              requestedWidth,
                              extent,
                              extent,
                              {},
                              filter) == Status::Ready);
        }
        REQUIRE(list.VertexCount() == PHASE_COUNT * 6);
        REQUIRE(list.CommandCount() == 1);
        fixture.Read(list, extent, outImage);
    };
    Image hard{};
    Image tent{};
    draw(rr::OverlayStrokeFilter::Hard, hard);
    draw(rr::OverlayStrokeFilter::Tent, tent);

    Metrics hardMetrics;
    Metrics tentMetrics;
    for (uint32 i = 0; i < PHASE_COUNT; ++i)
    {
        const uint32 tileX = (i % PHASES_PER_AXIS) * tile;
        const uint32 tileY = (i / PHASES_PER_AXIS) * tile;
        float64 oracleContrast = 0;
        float64 hardContrast = 0;
        float64 tentContrast = 0;
        for (uint32 y = tileY; y < tileY + tile; ++y)
        {
            for (uint32 x = tileX; x < tileX + tile; ++x)
            {
                const math::Vector3d samplePixel = math::Vector3d{x + .5, y + .5, 0} - startsPixel[i];
                const float64 along = math::Dot(samplePixel, directionPixel);
                const float64 across = samplePixel.Y * directionPixel.X - samplePixel.X * directionPixel.Y;
                const float64 expected = IntegrateTent(0, length, along) * IntegrateTent(-halfWidth, halfWidth, across);
                const float64 hardRed = ReadRed(hard, extent, x, y);
                const float64 tentRed = ReadRed(tent, extent, x, y);
                const float64 hardError = math::Abs(hardRed - expected);
                const float64 tentError = math::Abs(tentRed - expected);
                if (along >= 1 && along <= length - 1)
                {
                    hardMetrics.WorstInteriorError = math::Max(hardMetrics.WorstInteriorError, hardError);
                    tentMetrics.WorstInteriorError = math::Max(tentMetrics.WorstInteriorError, tentError);
                }
                else
                {
                    hardMetrics.WorstEndpointError = math::Max(hardMetrics.WorstEndpointError, hardError);
                    tentMetrics.WorstEndpointError = math::Max(tentMetrics.WorstEndpointError, tentError);
                }
                oracleContrast += expected;
                hardContrast += hardRed;
                tentContrast += tentRed;
            }
        }
        hardMetrics.MinimumContrast = i == 0 ? hardContrast : math::Min(hardMetrics.MinimumContrast, hardContrast);
        tentMetrics.MinimumContrast = i == 0 ? tentContrast : math::Min(tentMetrics.MinimumContrast, tentContrast);
        hardMetrics.MaximumContrast = math::Max(hardMetrics.MaximumContrast, hardContrast);
        tentMetrics.MaximumContrast = math::Max(tentMetrics.MaximumContrast, tentContrast);
        hardMetrics.WorstIntegratedError =
            math::Max(hardMetrics.WorstIntegratedError, math::Abs(hardContrast - oracleContrast));
        tentMetrics.WorstIntegratedError =
            math::Max(tentMetrics.WorstIntegratedError, math::Abs(tentContrast - oracleContrast));
    }
    const float64 hardVariation = hardMetrics.MaximumContrast - hardMetrics.MinimumContrast;
    const float64 tentVariation = tentMetrics.MaximumContrast - tentMetrics.MinimumContrast;
    CAPTURE(extent,
            requestedWidth,
            hardVariation,
            tentVariation,
            hardMetrics.WorstInteriorError,
            tentMetrics.WorstInteriorError,
            hardMetrics.WorstEndpointError,
            tentMetrics.WorstEndpointError,
            hardMetrics.WorstIntegratedError,
            tentMetrics.WorstIntegratedError);
    CHECK(tentMetrics.WorstInteriorError < READBACK_TOLERANCE);
    CHECK(tentMetrics.WorstEndpointError < READBACK_TOLERANCE);
    CHECK(tentMetrics.WorstEndpointError < hardMetrics.WorstEndpointError);
    CHECK(tentMetrics.WorstIntegratedError < hardMetrics.WorstIntegratedError);
    CHECK(tentVariation < hardVariation);
}

TEST_CASE("Prefiltered stroke fringes obey clipping, depth and premultiplied painter order", "[renderer][l2][gpu]")
{
    SurfaceFixture fixture;
    fixture.Start(EXTENT_PIXELS);
    rr::OverlayList list;
    REQUIRE(list.Initialize() == Status::Ready);
    const auto line = [&](math::Vector4 start, math::Vector4 end, math::Vector4 color, const rr::OverlayStyle& style) {
        REQUIRE(list.Line(start, end, color, 1, EXTENT_PIXELS, EXTENT_PIXELS, style, rr::OverlayStrokeFilter::Tent) ==
                Status::Ready);
    };
    const math::Vector4 red{1, 0, 0, .5F};
    const math::Vector4 green{0, 1, 0, .5F};
    const math::Vector4 blue{0, 0, 1, 1};
    // Near-plane clipping leaves a butt end at (24.5, 8.5), including its X-ray fringe.
    line(ToClip({12.5, 8.5, 0}, EXTENT_PIXELS, -.5F), ToClip({36.5, 8.5, 0}, EXTENT_PIXELS, .5F), WHITE, {});
    // The reversed translucent stroke shares precisely the first stroke's support.
    rr::OverlayStyle scissored;
    scissored.Clip = true;
    scissored.Scissor = {18, 15, 10, 8};
    const math::Vector4 first = ToClip({12.5, 18.5, 0}, EXTENT_PIXELS);
    const math::Vector4 last = ToClip({32.5, 18.5, 0}, EXTENT_PIXELS);
    line(first, last, red, scissored);
    line(last, first, green, scissored);
    const math::Vector4 center = ToClip({24.5, 28.5, 0}, EXTENT_PIXELS);
    line(center, center, WHITE, {});
    rr::OverlayStyle conventional;
    conventional.Depth = rr::OverlayDepth::Conventional;
    rr::OverlayStyle reverse;
    reverse.Depth = rr::OverlayDepth::ReverseZ;
    const auto horizontal = [&](float64 y, float32 depth, math::Vector4 color, const rr::OverlayStyle& style) {
        line(ToClip({12.5, y, 0}, EXTENT_PIXELS, depth), ToClip({36.5, y, 0}, EXTENT_PIXELS, depth), color, style);
    };
    horizontal(38.5, .75F, WHITE, conventional);
    horizontal(38.5, .25F, WHITE, reverse);
    horizontal(46.5, .25F, {1, 0, 0, 1}, conventional);
    horizontal(46.5, .375F, blue, conventional); // Would fail if the preceding stroke had written depth.
    horizontal(54.5, .75F, WHITE, {});
    Image image{};
    fixture.Read(list, EXTENT_PIXELS, image);
    const auto check = [&](uint32 x, uint32 y, usize channel, float64 expected) {
        CAPTURE(x, y, channel, expected);
        CHECK(math::Abs(image[GetPixelOffset(EXTENT_PIXELS, x, y) + channel] / UNORM_SCALE - expected) <
              READBACK_TOLERANCE);
    };
    check(23, 8, 0, 0);
    check(24, 8, 0, .375);
    check(25, 8, 0, .75);
    check(17, 19, 0, 0);
    check(18, 19, 0, .0625 * .9375);
    check(18, 19, 1, .0625);
    check(28, 19, 1, 0);
    check(24, 28, 0, .75 * .75);
    check(24, 29, 0, .75 * .125);
    check(24, 38, 0, 0);
    check(24, 39, 0, 0);
    check(24, 47, 2, .125);
    check(24, 55, 0, .125);
}
