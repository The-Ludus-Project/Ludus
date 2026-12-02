#include "renderer_composite.h"
#include "renderer_flat.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/renderer/views.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>

#include <catch2/catch_test_macros.hpp>
#include <cmath>

namespace
{
using namespace ludus::foundation;
namespace rr = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
using Status = rhi::RasterStatus;

constexpr usize CHANNELS = 4;
constexpr usize ALPHA = CHANNELS - 1;
constexpr uint32 MAX_BYTE = 255;
using Pixel = StaticArray<uint8, CHANNELS>;
using Color = StaticArray<float32, CHANNELS>;

struct Device final
{
    rhi::DeviceHandle Handle;
    rhi::SurfaceHandle Surface;

    ~Device()
    {
        static_cast<void>(rhi::DestroyDevice(Handle));
    }
};

template <typename Poll>
Status WaitFor(rhi::DeviceHandle device, const Poll& poll)
{
    constexpr uint64 TIMEOUT = 15 * time::NANOSECONDS_PER_SECOND;
    const uint64 start = time::NowTicks();
    Status status = poll();
    while (status == Status::Pending && time::NowTicks() - start < TIMEOUT)
    {
        threading::YieldThread();
        REQUIRE(rhi::PollLifetime(device) == Status::Ready);
        status = poll();
    }
    return status;
}

// IEC sRGB forward transfer evaluated in double precision independently of the production shader.
uint8 GetExpectedCode(float32 linear, bool isAlpha)
{
    const float64 channel = static_cast<float64>(linear);
    const float64 encoded = isAlpha == true        ? channel
                            : channel <= 0.0031308 ? channel * 12.92
                                                   : 1.055 * std::pow(channel, 1.0 / 2.4) - 0.055;
    return static_cast<uint8>(std::lround(encoded * MAX_BYTE));
}

Pixel ReadPixel(rhi::DeviceHandle device, rhi::TextureHandle texture)
{
    rhi::ReadbackTicket ticket;
    REQUIRE(rhi::RequestTextureReadback(device, texture, { .Width = 1, .Height = 1 }, CHANNELS, ticket) ==
            Status::Pending);
    REQUIRE(WaitFor(device, [&] { return rhi::GetStatus(device, ticket); }) == Status::Ready);
    Pixel pixel;
    REQUIRE(rhi::CopyReadback(device, ticket, pixel.GetData(), pixel.GetSize()) == Status::Ready);
    REQUIRE(rhi::Release(device, ticket) == Status::Ready);
    return pixel;
}

struct Destination final
{
    rhi::RasterTarget Target;
    rhi::RasterFormat Format;
    rhi::TextureHandle Texture;
    rr::Presentation Presentation;
};

void CheckPresentation(rr::PresentationTransfer transfer, const Device& device, rr::Renderer& inoutRenderer)
{
    const bool isEncoded = transfer == rr::PresentationTransfer::Srgb;
    const rhi::RasterFormat sourceFormat =
        isEncoded == true ? rhi::RasterFormat::Rgba8Unorm : rhi::RasterFormat::Rgba16Float;
    rhi::TextureHandle source;
    REQUIRE(rhi::CreateTexture(device.Handle, {1, 1, sourceFormat, true}, {}, source) == Status::Ready);
    rr::ViewMapping mapping;
    REQUIRE(rr::ResolveViewMapping({1, 1, rr::ScreenFit::Stretch}, {0, 0, 1, 1}, 1, 1, mapping) == Status::Ready);
    Destination destinations[]{
        {rhi::RasterTarget::Rgba8Unorm, rhi::RasterFormat::Rgba8Unorm, {}, {}},
        {rhi::RasterTarget::Rgba8Srgb, rhi::RasterFormat::Rgba8Srgb, {}, {}},
    };
    for (Destination& destination : destinations)
    {
        REQUIRE(rhi::CreateTexture(device.Handle, {1, 1, destination.Format, true}, {}, destination.Texture) ==
                Status::Ready);
        const Status prepared = inoutRenderer.PrepareSdrPresentation(source,
                                                                     mapping,
                                                                     transfer,
                                                                     destination.Target,
                                                                     destination.Presentation);
        REQUIRE((prepared == Status::Ready || prepared == Status::Pending));
        REQUIRE(WaitFor(device.Handle, [&] { return inoutRenderer.GetStatus(destination.Presentation); }) ==
                Status::Ready);
    }
    // Binary fractions in the toe and across the knee are exactly representable in RGBA16F.
    constexpr Color SWATCHES[]{
        {{0, 0, 0, 0}},
        {{1.0F / 4096, 2.0F / 4096, 3.0F / 4096, 0.125F}},
        {{1.0F / 1024, 2.0F / 1024, 3.0F / 1024, 0.25F}},
        {{3.0F / 1024, 4.0F / 1024, 5.0F / 1024, 0.75F}},
        {{0.5F, 0.5F, 0.5F, 0.5F}},
        {{1, 0.125F, 0, 0.375F}},
        {{0, 1, 0.25F, 0.625F}},
        {{0.25F, 0, 1, 0.875F}},
        {{1, 1, 1, 1}},
    };
    for (const Color& color : SWATCHES)
    {
        Pixel expected;
        rhi::RasterPassDescription producer{ .Color = source };
        for (usize channel = 0; channel < CHANNELS; ++channel)
        {
            expected[channel] = GetExpectedCode(color[channel], channel == ALPHA);
            producer.Clear[channel] =
                isEncoded == true ? static_cast<float32>(expected[channel]) / MAX_BYTE : color[channel];
        }
        REQUIRE(rhi::BeginFrame(device.Handle, device.Surface) == rhi::DeviceStatus::Ready);
        REQUIRE(rhi::BeginRasterPass(device.Handle, producer) == Status::Ready);
        for (const Destination& destination : destinations)
        {
            REQUIRE(inoutRenderer.DrawPresentation(destination.Presentation, { .Color = destination.Texture }) ==
                    Status::Ready);
        }
        rhi::SubmissionToken completion;
        REQUIRE(rhi::EndFrame(device.Handle, completion) == Status::Ready);
        REQUIRE(WaitFor(device.Handle, [&] { return rhi::GetStatus(device.Handle, completion); }) == Status::Ready);

        const Pixel unorm = ReadPixel(device.Handle, destinations[0].Texture);
        const Pixel srgb = ReadPixel(device.Handle, destinations[1].Texture);
        for (usize channel = 0; channel < CHANNELS; ++channel)
        {
            const int32 tolerance = channel == ALPHA ? 0 : 1;
            CAPTURE(channel, color[channel], isEncoded);
            CHECK(std::abs(static_cast<int32>(unorm[channel]) - expected[channel]) <= tolerance);
            CHECK(std::abs(static_cast<int32>(srgb[channel]) - expected[channel]) <= tolerance);
            CHECK(std::abs(static_cast<int32>(unorm[channel]) - srgb[channel]) <= tolerance);
        }
    }
    for (Destination& destination : destinations)
    {
        REQUIRE(inoutRenderer.Release(destination.Presentation) == Status::Ready);
        REQUIRE(rhi::Destroy(device.Handle, destination.Texture) == Status::Ready);
    }
    REQUIRE(rhi::Destroy(device.Handle, source) == Status::Ready);
}
} // namespace

TEST_CASE("SDR presentation stores one sRGB transfer and linear alpha on UNORM and sRGB attachments",
          "[renderer][sdr][gpu]")
{
    Device device;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    rhi::StartupInfo failure;
    const rhi::DeviceStatus startup =
        rhi::CreateDevice({}, { .Width = 1, .Height = 1 }, description, device.Handle, device.Surface, &failure);
#if defined(LUDUS_PLATFORM_MACOS)
    if (startup != rhi::DeviceStatus::Ready && failure.Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("No Metal adapter on this host");
    }
#endif
    REQUIRE(startup == rhi::DeviceStatus::Ready);

    rr::Renderer renderer;
    const Status initialized = renderer.Initialize(device.Handle,
                                                   ludus::shaders::renderer_flat::Vertex(),
                                                   ludus::shaders::renderer_flat::Fragment());
    REQUIRE((initialized == Status::Ready || initialized == Status::Pending));
    REQUIRE(WaitFor(device.Handle, [&] { return renderer.Poll(); }) == Status::Ready);
    const Status views = renderer.InitializeViews(ludus::shaders::renderer_composite::Vertex(),
                                                  ludus::shaders::renderer_composite::Fragment());
    REQUIRE((views == Status::Ready || views == Status::Pending));
    REQUIRE(WaitFor(device.Handle, [&] { return renderer.PollViews(); }) == Status::Ready);

    CheckPresentation(rr::PresentationTransfer::Srgb, device, renderer);
    CheckPresentation(rr::PresentationTransfer::Linear, device, renderer);
}
