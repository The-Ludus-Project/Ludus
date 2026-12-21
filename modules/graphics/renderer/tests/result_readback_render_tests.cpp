// RS3 result readback on a device adapter: one coherent set of a buffer range and a texture rectangle,
// reduced on the CPU and compared with the same reduction of the uploaded bytes. Reports copy bytes,
// end-to-end latency and pending polls. result_readback_tests.cpp covers the lifecycle deterministically.
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/summation.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/graphics/renderer/result_readback.hpp>
#include <ludus/graphics/rhi/device.h>

#include <catch2/catch_test_macros.hpp>

#include <cstring>

using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace
{
using renderer::ReadbackStatus;
constexpr uint32 WINDOW_PIXELS = 16;
constexpr usize RECORD_COUNT = 8192;
constexpr usize RECORD_BYTES = 8;
constexpr usize BUFFER_BYTES = RECORD_COUNT * RECORD_BYTES;
constexpr usize INDEX_OFFSET = 4;
constexpr uint32 SELECTED_RECORD = 100;
constexpr uint32 TEXTURE_EXTENT = 64;
constexpr usize TEXEL_BYTES = 4;
constexpr usize TEXTURE_BYTES = usize{TEXTURE_EXTENT} * TEXTURE_EXTENT * TEXEL_BYTES;
constexpr rhi::TextureRegion REGION{ .Mip = 0, .X = 8, .Y = 8, .Width = 32, .Height = 16 };
constexpr uint32 REGION_TEXELS = REGION.Width * REGION.Height;
constexpr float64 UNORM8_MAXIMUM = 255.0;
constexpr uint32 ROUNDS = 16;
constexpr uint64 OWNER = 3;
constexpr uint32 FIRST_FRAME = 41;
constexpr uint64 TIMEOUT_SECONDS = 30;
constexpr uint32 IDLE_POLLS = 100;

struct RhiSession final
{
    RhiSession() noexcept
    {
        rhi::Shutdown();
    }
    ~RhiSession() noexcept
    {
        rhi::Shutdown();
    }
    RhiSession(const RhiSession&) = delete;
    RhiSession& operator=(const RhiSession&) = delete;
};

template <typename Handle>
rhi::RasterStatus WaitForResource(rhi::DeviceHandle device, Handle handle)
{
    time::Deadline deadline;
    REQUIRE(deadline.Arm(time::Now(), time::Seconds(TIMEOUT_SECONDS)) == time::TimeStatus::Ok);
    rhi::RasterStatus status = rhi::GetStatus(device, handle);
    while (status == rhi::RasterStatus::Pending && deadline.IsExpired(time::Now()) == false)
    {
        threading::SleepFor(time::Milliseconds(1));
        REQUIRE(rhi::PollLifetime(device) == rhi::RasterStatus::Ready);
        status = rhi::GetStatus(device, handle);
    }
    return status;
}

ReadbackStatus PollUntilDelivered(renderer::ResultReadback& inoutReadback, renderer::ReadbackResult& outResult)
{
    time::Deadline deadline;
    REQUIRE(deadline.Arm(time::Now(), time::Seconds(TIMEOUT_SECONDS)) == time::TimeStatus::Ok);
    ReadbackStatus status = inoutReadback.Poll(outResult);
    while (status == ReadbackStatus::Pending && deadline.IsExpired(time::Now()) == false)
    {
        // A render loop would do other work here; the service itself never waits.
        threading::SleepFor(time::Microseconds(100));
        status = inoutReadback.Poll(outResult);
    }
    return status;
}
} // namespace

TEST_CASE("RS3 device readback matches the CPU reduction and reports its cost", "[render-scripts][readback][gpu]")
{
    const RhiSession session;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    rhi::StartupInfo failure;
    const rhi::DeviceStatus started = rhi::CreateDevice({},
                                                        { .Width = WINDOW_PIXELS, .Height = WINDOW_PIXELS },
                                                        description,
                                                        device,
                                                        surface,
                                                        &failure);
    if (started != rhi::DeviceStatus::Ready && failure.Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("[capability-unavailable:portable-raster] No GPU adapter on this host");
    }
    REQUIRE(started == rhi::DeviceStatus::Ready);

    Array<uint8> records;
    REQUIRE(records.TryResize(BUFFER_BYTES) == true);
    math::CompensatedSum power;
    math::CompensatedSum index;
    for (usize i = 0; i < RECORD_COUNT; ++i)
    {
        // Mixed magnitudes so the order and precision of the sum matter.
        const float32 value = (i % 2 == 0 ? 1.0e6F : 1.0e-3F) * static_cast<float32>(i + 1);
        const uint32 word = static_cast<uint32>(i * 3 + 1);
        std::memcpy(records.GetData() + i * RECORD_BYTES, &value, sizeof(value));
        std::memcpy(records.GetData() + i * RECORD_BYTES + INDEX_OFFSET, &word, sizeof(word));
        power.Add(static_cast<float64>(value));
        index.Add(word);
    }
    StaticArray<uint8, TEXTURE_BYTES> texels{};
    math::CompensatedSum red;
    for (usize i = 0; i < TEXTURE_BYTES; ++i)
    {
        texels[i] = static_cast<uint8>((i * 7) % 256);
    }
    for (uint32 y = REGION.Y; y < REGION.Y + REGION.Height; ++y)
    {
        for (uint32 x = REGION.X; x < REGION.X + REGION.Width; ++x)
        {
            red.Add(texels[(usize{y} * TEXTURE_EXTENT + x) * TEXEL_BYTES] / UNORM8_MAXIMUM);
        }
    }
    rhi::BufferHandle buffer;
    const rhi::RasterStatus created = rhi::CreateBuffer(device,
                                                        {rhi::BufferRole::Storage, BUFFER_BYTES},
                                                        {records.GetData(), records.GetSize()},
                                                        buffer);
    REQUIRE((created == rhi::RasterStatus::Ready || created == rhi::RasterStatus::Pending) == true);
    REQUIRE(WaitForResource(device, buffer) == rhi::RasterStatus::Ready);
    rhi::TextureDescription textureDescription;
    textureDescription.Width = TEXTURE_EXTENT;
    textureDescription.Height = TEXTURE_EXTENT;
    rhi::TextureHandle texture;
    const rhi::RasterStatus uploaded =
        rhi::CreateTexture(device,
                           textureDescription,
                           { .Bytes = {texels.GetData(), texels.GetSize()}, .RowPitch = TEXTURE_EXTENT * TEXEL_BYTES },
                           texture);
    REQUIRE((uploaded == rhi::RasterStatus::Ready || uploaded == rhi::RasterStatus::Pending) == true);
    REQUIRE(WaitForResource(device, texture) == rhi::RasterStatus::Ready);

    const StaticArray<renderer::ReadbackSource, 2> sources{{
        { .Kind = renderer::ReadbackSourceKind::Buffer, .Buffer = buffer, .Offset = 0, .Size = BUFFER_BYTES },
        { .Kind = renderer::ReadbackSourceKind::Texture, .Texture = texture, .Region = REGION },
    }};
    const StaticArray<renderer::ReadbackField, 4> fields{{
        { .Element = renderer::ReadbackElement::Float32, .Offset = SELECTED_RECORD * RECORD_BYTES },
        {
            .Element = renderer::ReadbackElement::Float32,
            .Reduction = renderer::ReadbackReduction::Sum,
            .Stride = RECORD_BYTES,
            .Count = RECORD_COUNT,
        },
        {
            .Element = renderer::ReadbackElement::UInt32,
            .Reduction = renderer::ReadbackReduction::Sum,
            .Offset = INDEX_OFFSET,
            .Stride = RECORD_BYTES,
            .Count = RECORD_COUNT,
        },
        {
            .Source = 1,
            .Element = renderer::ReadbackElement::Unorm8,
            .Reduction = renderer::ReadbackReduction::Sum,
            .Stride = TEXEL_BYTES,
            .Count = REGION_TEXELS,
        },
    }};
    float32 selected = 0;
    std::memcpy(&selected, records.GetData() + SELECTED_RECORD * RECORD_BYTES, sizeof(selected));
    constexpr usize SET_BYTES = BUFFER_BYTES + usize{REGION_TEXELS} * TEXEL_BYTES;

    renderer::ResultReadback readback;
    REQUIRE(readback.Initialize(device) == ReadbackStatus::Ready);
    renderer::ReadbackResult result;
    for (uint32 i = 0; i < IDLE_POLLS; ++i)
    {
        REQUIRE(readback.Poll(result) == ReadbackStatus::Idle);
    }
    CHECK(readback.GetReport().CopiedBytes == 0);

    uint64 totalLatency = 0;
    uint64 totalPolls = 0;
    for (uint32 round = 0; round < ROUNDS; ++round)
    {
        const renderer::ReadbackRequest request
        {
            .Identity = { .Owner = OWNER, .View = 1, .Frame = FIRST_FRAME + round, .Request = round + 1 },
            .Sources = {sources.GetData(), sources.GetSize()},
            .Fields = {fields.GetData(), fields.GetSize()},
        };
        REQUIRE(readback.Request(request) == ReadbackStatus::Pending);
        CHECK(readback.Request(request) == ReadbackStatus::Busy);
        REQUIRE(PollUntilDelivered(readback, result) == ReadbackStatus::Ready);
        CHECK(result.Identity == request.Identity);
        REQUIRE(result.Values.GetSize() == fields.GetSize());
        CHECK(result.Values[0] == static_cast<float64>(selected));
        CHECK(result.Values[1] == power.GetResult());
        CHECK(result.Values[2] == index.GetResult());
        CHECK(result.Values[3] == red.GetResult());
        CHECK(result.CopiedBytes == SET_BYTES);
        CHECK(readback.Poll(result) == ReadbackStatus::Idle);
        totalLatency += result.LatencyNanoseconds;
        totalPolls += result.PendingPolls;
    }
    // The copied version survives destruction of the public handles before completion.
    const renderer::ReadbackRequest detached
    {
        .Identity = { .Owner = OWNER, .View = 2, .Frame = FIRST_FRAME, .Request = ROUNDS + 1 },
        .Sources = {sources.GetData(), sources.GetSize()},
        .Fields = {fields.GetData(), fields.GetSize()},
    };
    REQUIRE(readback.Request(detached) == ReadbackStatus::Pending);
    REQUIRE(rhi::Destroy(device, buffer) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(device, texture) == rhi::RasterStatus::Ready);
    REQUIRE(PollUntilDelivered(readback, result) == ReadbackStatus::Ready);
    CHECK(result.Values[1] == power.GetResult());
    CHECK(result.Values[3] == red.GetResult());

    const renderer::ReadbackReport report = readback.GetReport();
    CHECK(report.DeliveredSets == ROUNDS + 1);
    CHECK(report.SkippedRequests == ROUNDS);
    CHECK(report.CopiedBytes == (ROUNDS + 1) * SET_BYTES);
    CHECK(report.OutstandingSets == 0);
    CHECK(report.ReservedBytes == 0);
    WARN("RS3 measurement: " << ROUNDS << " sets of " << SET_BYTES << " copied bytes; mean latency "
                             << totalLatency / ROUNDS / time::NANOSECONDS_PER_MICROSECOND << " us, max "
                             << report.MaxLatencyNanoseconds / time::NANOSECONDS_PER_MICROSECOND
                             << " us; mean pending polls " << totalPolls / ROUNDS);
    readback.Reset();
}
