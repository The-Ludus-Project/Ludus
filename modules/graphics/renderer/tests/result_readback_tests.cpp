// Deterministic RS3 readback lifecycle on the RHI reference backend: completion order, queue pressure,
// cancellation, source retirement and device loss are driven explicitly. result_readback_render_tests.cpp
// runs the same service on a physical adapter.
#include "internal/lifecycle.h"
#include "reference_raster.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/summation.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/result_readback.hpp>
#include <ludus/graphics/rhi/device.h>

#include <catch2/catch_test_macros.hpp>

#include <cstring>

using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace format = ludus::content::render_graph_format;
namespace ludus::graphics::rhi::backend
{
extern uint32 PendingToken;
extern StartupError ImmediateError;
extern FrameStatus NextFrame;
extern Backend ActiveKind;
} // namespace ludus::graphics::rhi::backend
namespace
{
using renderer::ReadbackStatus;
constexpr usize RECORD_COUNT = 64;
constexpr usize RECORD_BYTES = 12;
constexpr usize BUFFER_BYTES = RECORD_COUNT * RECORD_BYTES;
constexpr usize POWER_OFFSET = 0;
constexpr usize INDEX_OFFSET = 4;
constexpr usize DELTA_OFFSET = 8;
constexpr uint32 SELECTED_RECORD = 5;
constexpr uint64 OWNER = 7;
constexpr uint32 FIRST_FRAME = 41;
constexpr uint32 SECOND_FRAME = 42;
constexpr uint32 FIRST_REVISION = 7;
constexpr uint32 TEXTURE_WIDTH = 8;
constexpr uint32 TEXTURE_HEIGHT = 4;
constexpr usize TEXEL_BYTES = 4;
constexpr usize TEXTURE_BYTES = usize{TEXTURE_WIDTH} * TEXTURE_HEIGHT * TEXEL_BYTES;
constexpr float64 UNORM8_MAXIMUM = 255.0;
constexpr float32 LARGE_POWER = 1.0e8F;
constexpr float32 SMALL_POWER = 0.375F;
constexpr int32 DELTA_BIAS = 20;
constexpr uint32 EVERY_THIRD = 3;
constexpr uint32 FIRST_EPOCH = 1;
constexpr uint32 SECOND_EPOCH = 2;

struct Session final
{
    rhi::DeviceHandle Device{};
    rhi::SurfaceHandle Surface{};
    Session()
    {
        rhi::Shutdown();
        rhi::reference::Reset();
        rhi::backend::ImmediateError = rhi::StartupError::None;
        rhi::backend::NextFrame = rhi::FrameStatus::Ready;
        rhi::backend::ActiveKind = rhi::Backend::WebGPU;
        REQUIRE(rhi::CreateDevice({}, {}, {}, Device, Surface) == rhi::DeviceStatus::Pending);
        rhi::internal::Complete(rhi::backend::PendingToken, rhi::StartupError::None, {4096, 16384});
    }
    ~Session() noexcept
    {
        rhi::Shutdown();
    }
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
};

/// Complete every occupied reference readback slice, as a GPU queue finishing in slot order would.
void CompleteReadbacks() noexcept
{
    for (usize slot = 0; slot < rhi::internal::LIFETIME_TRANSFERS; ++slot)
    {
        if (rhi::reference::TransferOccupied[1][slot] == true)
        {
            rhi::reference::Transfers[1][slot] = rhi::RasterStatus::Ready;
        }
    }
}

/// Records {Float32 power, UInt32 index, Int32 delta}. One large power makes a binary32 running sum lose the
/// small terms, so only a compensated float64 reduction matches the CPU reference.
StaticArray<uint8, BUFFER_BYTES> MakeRecords() noexcept
{
    StaticArray<uint8, BUFFER_BYTES> bytes{};
    for (usize i = 0; i < RECORD_COUNT; ++i)
    {
        const float32 power = i == 0 ? LARGE_POWER : SMALL_POWER * static_cast<float32>(i);
        const uint32 index = static_cast<uint32>(i * i);
        const int32 delta = static_cast<int32>(i) - DELTA_BIAS;
        std::memcpy(bytes.GetData() + i * RECORD_BYTES + POWER_OFFSET, &power, sizeof(power));
        std::memcpy(bytes.GetData() + i * RECORD_BYTES + INDEX_OFFSET, &index, sizeof(index));
        std::memcpy(bytes.GetData() + i * RECORD_BYTES + DELTA_OFFSET, &delta, sizeof(delta));
    }
    return bytes;
}

rhi::BufferHandle MakeBuffer(const Session& session, BorrowedView<const uint8> bytes)
{
    rhi::BufferHandle buffer;
    REQUIRE(rhi::CreateBuffer(session.Device, {rhi::BufferRole::Storage, bytes.GetSize()}, bytes, buffer) ==
            rhi::RasterStatus::Ready);
    return buffer;
}

renderer::ReadbackIdentity MakeIdentity(uint32 view, uint32 frame, uint32 request) noexcept
{
    return
    {
        .Owner = OWNER,
        .View = view,
        .Frame = frame,
        .Render = frame,
        .Revision = FIRST_REVISION,
        .Request = request,
    };
}

/// One Value field selecting a record's power.
struct ScalarRequest final
{
    renderer::ReadbackSource Source{};
    renderer::ReadbackField Field{};
    renderer::ReadbackRequest Request{};
    ScalarRequest(rhi::BufferHandle buffer, renderer::ReadbackIdentity identity) noexcept
    {
        Source = { .Kind = renderer::ReadbackSourceKind::Buffer, .Buffer = buffer, .Offset = 0, .Size = BUFFER_BYTES };
        Field =
        {
            .Element = renderer::ReadbackElement::Float32,
            .Offset = SELECTED_RECORD * RECORD_BYTES + POWER_OFFSET,
        };
        Request = { .Identity = identity, .Sources = {&Source, 1}, .Fields = {&Field, 1} };
    }
};

float32 ReadPower(const StaticArray<uint8, BUFFER_BYTES>& records, usize record) noexcept
{
    float32 power = 0;
    std::memcpy(&power, records.GetData() + record * RECORD_BYTES + POWER_OFFSET, sizeof(power));
    return power;
}
} // namespace

TEST_CASE("RS3 readback reduces one scalar and compensated sums exactly like the CPU", "[render-scripts][readback]")
{
    const Session session;
    const StaticArray<uint8, BUFFER_BYTES> records = MakeRecords();
    rhi::BufferHandle buffer = MakeBuffer(session, {records.GetData(), records.GetSize()});
    math::CompensatedSum power;
    math::CompensatedSum index;
    math::CompensatedSum delta;
    float32 naive = 0;
    for (usize i = 0; i < RECORD_COUNT; ++i)
    {
        uint32 indexWord = 0;
        int32 deltaWord = 0;
        std::memcpy(&indexWord, records.GetData() + i * RECORD_BYTES + INDEX_OFFSET, sizeof(indexWord));
        std::memcpy(&deltaWord, records.GetData() + i * RECORD_BYTES + DELTA_OFFSET, sizeof(deltaWord));
        power.Add(static_cast<float64>(ReadPower(records, i)));
        index.Add(indexWord);
        delta.Add(deltaWord);
        naive += ReadPower(records, i);
    }
    // The fixture would be meaningless if a binary32 running sum already matched.
    REQUIRE(static_cast<float64>(naive) != power.GetResult());

    const renderer::ReadbackSource source
    {
        .Kind = renderer::ReadbackSourceKind::Buffer,
        .Buffer = buffer,
        .Offset = 0,
        .Size = BUFFER_BYTES,
    };
    const StaticArray<renderer::ReadbackField, 4> fields{{
        { .Element = renderer::ReadbackElement::Float32, .Offset = SELECTED_RECORD * RECORD_BYTES + POWER_OFFSET },
        {
            .Element = renderer::ReadbackElement::Float32,
            .Reduction = renderer::ReadbackReduction::Sum,
            .Offset = POWER_OFFSET,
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
            .Element = renderer::ReadbackElement::Int32,
            .Reduction = renderer::ReadbackReduction::Sum,
            .Offset = DELTA_OFFSET,
            .Stride = RECORD_BYTES,
            .Count = RECORD_COUNT,
        },
    }};
    const renderer::ReadbackRequest request
    {
        .Identity = MakeIdentity(1, FIRST_FRAME, 1),
        .Sources = {&source, 1},
        .Fields = {fields.GetData(), fields.GetSize()},
    };
    usize bytes = 0;
    REQUIRE(renderer::ResultReadback::Measure(request, bytes) == ReadbackStatus::Ready);
    CHECK(bytes == BUFFER_BYTES);

    renderer::ResultReadback readback;
    renderer::ReadbackResult result;
    CHECK(readback.Request(request) == ReadbackStatus::InvalidRequest);
    REQUIRE(readback.Initialize(session.Device) == ReadbackStatus::Ready);
    const usize copiesBefore = rhi::reference::Copies;
    CHECK(readback.Poll(result) == ReadbackStatus::Idle);
    CHECK(rhi::reference::Copies == copiesBefore);
    REQUIRE(readback.Request(request) == ReadbackStatus::Pending);
    CHECK(rhi::reference::Copies == copiesBefore + 1);
    CHECK(readback.Poll(result) == ReadbackStatus::Pending);
    CompleteReadbacks();
    REQUIRE(readback.Poll(result) == ReadbackStatus::Ready);
    CHECK(result.Identity == request.Identity);
    REQUIRE(result.Values.GetSize() == fields.GetSize());
    CHECK(result.Values[0] == static_cast<float64>(ReadPower(records, SELECTED_RECORD)));
    CHECK(result.Values[1] == power.GetResult());
    CHECK(result.Values[2] == index.GetResult());
    CHECK(result.Values[3] == delta.GetResult());
    CHECK(result.CopiedBytes == BUFFER_BYTES);
    CHECK(result.PendingPolls == 1);
    // Exactly one delivery: the set is gone and nothing new is copied while idle.
    CHECK(readback.Poll(result) == ReadbackStatus::Idle);
    CHECK(rhi::reference::Copies == copiesBefore + 1);
    const renderer::ReadbackReport report = readback.GetReport();
    CHECK(report.RequestedSets == 1);
    CHECK(report.DeliveredSets == 1);
    CHECK(report.CopiedBytes == BUFFER_BYTES);
    CHECK(report.PendingPolls == 1);
    CHECK(report.ReservedBytes == 0);
    CHECK(report.OutstandingSets == 0);
    readback.Reset();
    REQUIRE(rhi::Destroy(session.Device, buffer) == rhi::RasterStatus::Ready);
}

TEST_CASE("RS3 texture readback copies only the requested rectangle", "[render-scripts][readback]")
{
    const Session session;
    StaticArray<uint8, TEXTURE_BYTES> texels{};
    for (usize i = 0; i < TEXTURE_BYTES; ++i)
    {
        texels[i] = static_cast<uint8>(i * EVERY_THIRD);
    }
    rhi::TextureDescription description;
    description.Width = TEXTURE_WIDTH;
    description.Height = TEXTURE_HEIGHT;
    rhi::TextureHandle texture;
    REQUIRE(rhi::CreateTexture(session.Device,
                               description,
                               {
                                   .Bytes = {texels.GetData(), texels.GetSize()},
                                   .RowPitch = TEXTURE_WIDTH * TEXEL_BYTES,
                               },
                               texture) == rhi::RasterStatus::Ready);
    constexpr rhi::TextureRegion REGION{ .Mip = 0, .X = 2, .Y = 1, .Width = 3, .Height = 2 };
    constexpr uint32 REGION_TEXELS = REGION.Width * REGION.Height;
    constexpr usize ALPHA_CHANNEL = 3;
    const renderer::ReadbackSource source
    {
        .Kind = renderer::ReadbackSourceKind::Texture,
        .Texture = texture,
        .Region = REGION,
    };
    const StaticArray<renderer::ReadbackField, 2> fields{{
        {
            .Element = renderer::ReadbackElement::Unorm8,
            .Reduction = renderer::ReadbackReduction::Sum,
            .Stride = TEXEL_BYTES,
            .Count = REGION_TEXELS,
        },
        {
            .Element = renderer::ReadbackElement::Unorm8,
            .Reduction = renderer::ReadbackReduction::Sum,
            .Offset = ALPHA_CHANNEL,
            .Stride = TEXEL_BYTES,
            .Count = REGION_TEXELS,
        },
    }};
    math::CompensatedSum red;
    math::CompensatedSum alpha;
    for (uint32 y = REGION.Y; y < REGION.Y + REGION.Height; ++y)
    {
        for (uint32 x = REGION.X; x < REGION.X + REGION.Width; ++x)
        {
            const usize texel = (usize{y} * TEXTURE_WIDTH + x) * TEXEL_BYTES;
            red.Add(texels[texel] / UNORM8_MAXIMUM);
            alpha.Add(texels[texel + ALPHA_CHANNEL] / UNORM8_MAXIMUM);
        }
    }
    renderer::ResultReadback readback;
    REQUIRE(readback.Initialize(session.Device) == ReadbackStatus::Ready);
    const renderer::ReadbackRequest request
    {
        .Identity = MakeIdentity(1, FIRST_FRAME, 1),
        .Sources = {&source, 1},
        .Fields = {fields.GetData(), fields.GetSize()},
    };
    REQUIRE(readback.Request(request) == ReadbackStatus::Pending);
    CompleteReadbacks();
    renderer::ReadbackResult result;
    REQUIRE(readback.Poll(result) == ReadbackStatus::Ready);
    CHECK(result.CopiedBytes == usize{REGION_TEXELS} * TEXEL_BYTES);
    CHECK(result.CopiedBytes < TEXTURE_BYTES);
    CHECK(result.Values[0] == red.GetResult());
    CHECK(result.Values[1] == alpha.GetResult());

    SECTION("A rectangle outside the mip is rejected before any copy")
    {
        renderer::ReadbackSource outside = source;
        outside.Region.X = TEXTURE_WIDTH - 1;
        const renderer::ReadbackRequest invalid
        {
            .Identity = MakeIdentity(1, SECOND_FRAME, 2),
            .Sources = {&outside, 1},
            .Fields = {fields.GetData(), 1},
        };
        const usize copies = rhi::reference::Copies;
        CHECK(readback.Request(invalid) == ReadbackStatus::InvalidRequest);
        CHECK(rhi::reference::Copies == copies);
    }
    SECTION("An RGBA16Float export is unsupported and orders no copy")
    {
        constexpr usize HALF_TEXEL_BYTES = 8;
        StaticArray<uint8, TEXTURE_BYTES * 2> halves{};
        rhi::TextureDescription hdr = description;
        hdr.Format = rhi::RasterFormat::Rgba16Float;
        rhi::TextureHandle hdrTexture;
        REQUIRE(rhi::CreateTexture(
                    session.Device,
                    hdr,
                    { .Bytes = {halves.GetData(), halves.GetSize()}, .RowPitch = TEXTURE_WIDTH * HALF_TEXEL_BYTES },
                    hdrTexture) == rhi::RasterStatus::Ready);
        renderer::ReadbackSource hdrSource = source;
        hdrSource.Texture = hdrTexture;
        const renderer::ReadbackRequest unsupported
        {
            .Identity = MakeIdentity(1, SECOND_FRAME, 2),
            .Sources = {&hdrSource, 1},
            .Fields = {fields.GetData(), 1},
        };
        const usize copies = rhi::reference::Copies;
        CHECK(readback.Request(unsupported) == ReadbackStatus::Unsupported);
        CHECK(rhi::reference::Copies == copies);
        CHECK(readback.GetReport().OutstandingSets == 0);
        REQUIRE(rhi::Destroy(session.Device, hdrTexture) == rhi::RasterStatus::Ready);
    }
    readback.Reset();
    REQUIRE(rhi::Destroy(session.Device, texture) == rhi::RasterStatus::Ready);
}

TEST_CASE("RS3 readback reserves budgets and coalesces a busy view without partial copies",
          "[render-scripts][readback]")
{
    const Session session;
    const StaticArray<uint8, BUFFER_BYTES> records = MakeRecords();
    rhi::BufferHandle buffer = MakeBuffer(session, {records.GetData(), records.GetSize()});
    renderer::ResultReadback readback;
    REQUIRE(readback.Initialize(session.Device, { .Sets = 2 }) == ReadbackStatus::Ready);
    const ScalarRequest first(buffer, MakeIdentity(1, FIRST_FRAME, 1));
    const ScalarRequest again(buffer, MakeIdentity(1, SECOND_FRAME, 2));
    const ScalarRequest second(buffer, MakeIdentity(2, FIRST_FRAME, 3));
    const ScalarRequest third(buffer, MakeIdentity(3, FIRST_FRAME, 4));
    REQUIRE(readback.Request(first.Request) == ReadbackStatus::Pending);
    CHECK(readback.HasOutstanding(OWNER, 0, 1) == true);
    CHECK(readback.Request(again.Request) == ReadbackStatus::Busy);
    REQUIRE(readback.Request(second.Request) == ReadbackStatus::Pending);
    CHECK(readback.Request(third.Request) == ReadbackStatus::Capacity);
    renderer::ReadbackReport report = readback.GetReport();
    CHECK(report.SkippedRequests == 1);
    CHECK(report.CapacityRejections == 1);
    CHECK(report.ReservedBytes == 2 * BUFFER_BYTES);
    CHECK(report.OutstandingSets == 2);

    SECTION("A byte budget smaller than the set reports Capacity")
    {
        renderer::ResultReadback small;
        REQUIRE(small.Initialize(session.Device, { .Bytes = BUFFER_BYTES - 1 }) == ReadbackStatus::Ready);
        CHECK(small.Request(third.Request) == ReadbackStatus::Capacity);
        CHECK(small.GetReport().CapacityRejections == 1);
    }
    SECTION("Exhausted RHI slices release the copies already ordered for the set")
    {
        // Two sets hold two slices; a third service takes one more, leaving one for a two-source set.
        renderer::ResultReadback other;
        REQUIRE(other.Initialize(session.Device) == ReadbackStatus::Ready);
        REQUIRE(other.Request(third.Request) == ReadbackStatus::Pending);
        renderer::ReadbackResult result;
        const StaticArray<renderer::ReadbackSource, 2> sources{{first.Source, first.Source}};
        const renderer::ReadbackRequest pair
        {
            .Identity = MakeIdentity(4, FIRST_FRAME, 5),
            .Sources = {sources.GetData(), sources.GetSize()},
            .Fields = {&first.Field, 1},
        };
        CHECK(other.Request(pair) == ReadbackStatus::Capacity);
        CHECK(other.GetReport().OutstandingSets == 1);
        CHECK(other.GetReport().ReservedBytes == BUFFER_BYTES);
        CompleteReadbacks();
        REQUIRE(other.Poll(result) == ReadbackStatus::Ready);
        CHECK(result.Identity == third.Request.Identity);
        CHECK(other.Poll(result) == ReadbackStatus::Idle);
    }
    SECTION("A source larger than one transfer slice reports Capacity with its measured bytes")
    {
        rhi::LifetimeCapabilities capabilities;
        REQUIRE(rhi::GetLifetimeCapabilities(session.Device, capabilities) == rhi::RasterStatus::Ready);
        renderer::ReadbackSource large = first.Source;
        large.Size = capabilities.TransferBytes + sizeof(uint32);
        const renderer::ReadbackRequest oversized
        {
            .Identity = MakeIdentity(4, FIRST_FRAME, 5),
            .Sources = {&large, 1},
            .Fields = {&first.Field, 1},
        };
        usize required = 0;
        REQUIRE(renderer::ResultReadback::Measure(oversized, required) == ReadbackStatus::Ready);
        CHECK(required == large.Size);
        renderer::ResultReadback wide;
        REQUIRE(wide.Initialize(session.Device) == ReadbackStatus::Ready);
        CHECK(wide.Request(oversized) == ReadbackStatus::Capacity);

        // A one-texel-wide column packs into few bytes but stages each row at the RHI's 256-byte pitch.
        constexpr usize STAGING_ROW_BYTES = 256;
        renderer::ReadbackSource column;
        column.Kind = renderer::ReadbackSourceKind::Texture;
        column.Region.Width = 1;
        column.Region.Height = static_cast<uint32>(capabilities.TransferBytes / STAGING_ROW_BYTES + 1);
        const renderer::ReadbackField red{ .Source = 0, .Element = renderer::ReadbackElement::Unorm8 };
        const renderer::ReadbackRequest tall
        {
            .Identity = MakeIdentity(4, FIRST_FRAME, 6),
            .Sources = {&column, 1},
            .Fields = {&red, 1},
        };
        REQUIRE(renderer::ResultReadback::Measure(tall, required) == ReadbackStatus::Ready);
        CHECK(required < capabilities.TransferBytes);
        const usize copiesBefore = rhi::reference::Copies;
        CHECK(wide.Request(tall) == ReadbackStatus::Capacity);
        CHECK(rhi::reference::Copies == copiesBefore);
    }
    readback.Reset();
    REQUIRE(rhi::Destroy(session.Device, buffer) == rhi::RasterStatus::Ready);
}

TEST_CASE("RS3 readback delivers each view once in completion order with its originating identity",
          "[render-scripts][readback]")
{
    const Session session;
    const StaticArray<uint8, BUFFER_BYTES> records = MakeRecords();
    rhi::BufferHandle buffer = MakeBuffer(session, {records.GetData(), records.GetSize()});
    renderer::ResultReadback readback;
    REQUIRE(readback.Initialize(session.Device) == ReadbackStatus::Ready);
    const ScalarRequest early(buffer, MakeIdentity(1, FIRST_FRAME, 1));
    const ScalarRequest late(buffer, MakeIdentity(2, SECOND_FRAME, 2));
    REQUIRE(readback.Request(early.Request) == ReadbackStatus::Pending);
    REQUIRE(readback.Request(late.Request) == ReadbackStatus::Pending);
    // Frame 42's copy finishes before frame 41's.
    rhi::reference::Transfers[1][1] = rhi::RasterStatus::Ready;
    renderer::ReadbackResult result;
    REQUIRE(readback.Poll(result) == ReadbackStatus::Ready);
    CHECK(result.Identity == late.Request.Identity);
    CHECK(readback.Poll(result) == ReadbackStatus::Pending);
    rhi::reference::Transfers[1][0] = rhi::RasterStatus::Ready;
    REQUIRE(readback.Poll(result) == ReadbackStatus::Ready);
    CHECK(result.Identity == early.Request.Identity);
    CHECK(result.Identity.Frame == FIRST_FRAME);
    CHECK(result.Identity.Revision == FIRST_REVISION);
    CHECK(result.PendingPolls == 2);
    CHECK(readback.Poll(result) == ReadbackStatus::Idle);
    CHECK(readback.GetReport().DeliveredSets == 2);
    // A duplicate request serial among outstanding sets is rejected.
    REQUIRE(readback.Request(early.Request) == ReadbackStatus::Pending);
    const ScalarRequest duplicate(buffer, { .Owner = OWNER, .View = 2, .Request = 1 });
    CHECK(readback.Request(duplicate.Request) == ReadbackStatus::InvalidRequest);
    readback.Reset();
    REQUIRE(rhi::Destroy(session.Device, buffer) == rhi::RasterStatus::Ready);
}

TEST_CASE("RS3 cancellation and retirement release sets that are never delivered", "[render-scripts][readback]")
{
    const Session session;
    const StaticArray<uint8, BUFFER_BYTES> records = MakeRecords();
    rhi::BufferHandle buffer = MakeBuffer(session, {records.GetData(), records.GetSize()});
    renderer::ResultReadback readback;
    REQUIRE(readback.Initialize(session.Device) == ReadbackStatus::Ready);
    const ScalarRequest one(buffer, MakeIdentity(1, FIRST_FRAME, 1));
    const ScalarRequest two(buffer, MakeIdentity(2, FIRST_FRAME, 2));
    REQUIRE(readback.Request(one.Request) == ReadbackStatus::Pending);
    REQUIRE(readback.Request(two.Request) == ReadbackStatus::Pending);
    // Resizing view 1, or editing its inputs, cancels its copy while view 2 continues.
    CHECK(readback.Cancel(OWNER, 1) == 1);
    CHECK(readback.Cancel(OWNER + 1) == 0);
    CompleteReadbacks();
    renderer::ReadbackResult result;
    REQUIRE(readback.Poll(result) == ReadbackStatus::Ready);
    CHECK(result.Identity == two.Request.Identity);
    CHECK(readback.Poll(result) == ReadbackStatus::Idle);
    // Retiring the owner cancels everything; a late completion is never delivered.
    REQUIRE(readback.Request(one.Request) == ReadbackStatus::Pending);
    REQUIRE(readback.Request(two.Request) == ReadbackStatus::Pending);
    CHECK(readback.Cancel(OWNER) == 2);
    CompleteReadbacks();
    CHECK(readback.Poll(result) == ReadbackStatus::Idle);
    const renderer::ReadbackReport report = readback.GetReport();
    CHECK(report.CancelledSets == 3);
    CHECK(report.DeliveredSets == 1);
    CHECK(report.ReservedBytes == 0);
    CHECK(report.OutstandingSets == 0);
    // Every slice is reusable after cancellation.
    for (uint32 view = 1; view <= rhi::internal::LIFETIME_TRANSFERS; ++view)
    {
        const ScalarRequest refill(buffer, MakeIdentity(view, SECOND_FRAME, view + EVERY_THIRD));
        CHECK(readback.Request(refill.Request) == ReadbackStatus::Pending);
    }
    readback.Reset();
    REQUIRE(rhi::Destroy(session.Device, buffer) == rhi::RasterStatus::Ready);
}

TEST_CASE("RS3 readback keeps the copied version after its source is destroyed or replaced",
          "[render-scripts][readback]")
{
    const Session session;
    const StaticArray<uint8, BUFFER_BYTES> records = MakeRecords();
    rhi::BufferHandle buffer = MakeBuffer(session, {records.GetData(), records.GetSize()});
    renderer::ResultReadback readback;
    REQUIRE(readback.Initialize(session.Device) == ReadbackStatus::Ready);
    const ScalarRequest scalar(buffer, MakeIdentity(1, FIRST_FRAME, 1));
    REQUIRE(readback.Request(scalar.Request) == ReadbackStatus::Pending);
    // The graph replaces its allocation (resize or a new generation); a new buffer may reuse the slot.
    REQUIRE(rhi::Destroy(session.Device, buffer) == rhi::RasterStatus::Ready);
    StaticArray<uint8, BUFFER_BYTES> replacement{};
    rhi::BufferHandle reused = MakeBuffer(session, {replacement.GetData(), replacement.GetSize()});
    CompleteReadbacks();
    renderer::ReadbackResult result;
    REQUIRE(readback.Poll(result) == ReadbackStatus::Ready);
    CHECK(result.Values[0] == static_cast<float64>(ReadPower(records, SELECTED_RECORD)));
    readback.Reset();
    REQUIRE(rhi::Destroy(session.Device, reused) == rhi::RasterStatus::Ready);
}

TEST_CASE("RS3 copy failure and device loss each report an outstanding set once", "[render-scripts][readback]")
{
    const Session session;
    const StaticArray<uint8, BUFFER_BYTES> records = MakeRecords();
    rhi::BufferHandle buffer = MakeBuffer(session, {records.GetData(), records.GetSize()});
    renderer::ResultReadback readback;
    REQUIRE(readback.Initialize(session.Device) == ReadbackStatus::Ready);
    const ScalarRequest scalar(buffer, MakeIdentity(1, FIRST_FRAME, 1));
    renderer::ReadbackResult result;

    REQUIRE(readback.Request(scalar.Request) == ReadbackStatus::Pending);
    CompleteReadbacks();
    rhi::reference::ReadbackCopy = rhi::RasterStatus::Failed;
    CHECK(readback.Poll(result) == ReadbackStatus::Failed);
    CHECK(result.Identity == scalar.Request.Identity);
    CHECK(result.Values.IsEmpty() == true);
    CHECK(readback.Poll(result) == ReadbackStatus::Idle);
    rhi::reference::ReadbackCopy = rhi::RasterStatus::Ready;

    REQUIRE(readback.Request(scalar.Request) == ReadbackStatus::Pending);
    rhi::internal::Fail(rhi::backend::PendingToken, rhi::StartupError::DeviceLost);
    CHECK(readback.Poll(result) == ReadbackStatus::DeviceLost);
    CHECK(result.Identity == scalar.Request.Identity);
    CHECK(readback.Poll(result) == ReadbackStatus::Idle);
    CHECK(readback.Request(scalar.Request) == ReadbackStatus::DeviceLost);
    const renderer::ReadbackReport report = readback.GetReport();
    CHECK(report.FailedSets == 2);
    CHECK(report.DeliveredSets == 0);
    CHECK(report.OutstandingSets == 0);
    CHECK(report.ReservedBytes == 0);
    readback.Reset();
}

TEST_CASE("RS3 readback resolves only completed persistent and exported graph results", "[render-scripts][readback]")
{
    const Session session;
    constexpr uint32 STORAGE_BYTES = 64;
    constexpr uint32 EXTENT = 16;
    constexpr uint32 COLOR = 0;
    constexpr uint32 DEPTH = 1;
    constexpr uint32 STORAGE = 2;
    constexpr uint32 RESOURCE_COUNT = 3;
    const StaticArray<format::Resource, RESOURCE_COUNT> resources{{
        {EXTENT, EXTENT, format::Aspect::Color, 0, 0, 1},
        {EXTENT, EXTENT, format::Aspect::Depth, 0, 0, 0},
        {STORAGE_BYTES, 1, format::Aspect::Buffer, STORAGE, 0, 0},
    }};
    const StaticArray<format::Pass, 1> passes{{{format::Technique::ColorAndDepth,
                                                0,
                                                COLOR,
                                                DEPTH,
                                                format::Load::Clear,
                                                format::Store::Store,
                                                format::Load::Clear,
                                                format::Store::Store,
                                                0}}};
    const StaticArray<format::Camera, 1> targets{{{0}}};
    const renderer::RenderGraphPlan plan{{format::VERSION, RESOURCE_COUNT, 1, 1, 0, 0, 0, 0},
                                         {resources.GetData(), resources.GetSize()},
                                         {targets.GetData(), targets.GetSize()},
                                         {passes.GetData(), passes.GetSize()},
                                         {},
                                         {},
                                         {}};
    // The reference backend accepts these placeholder stages, as in render_graph_tests.cpp's GraphFixture.
    constexpr uint32 INPUT_COUNT = 6;
    StaticArray<rhi::RasterShaderInput, INPUT_COUNT> inputs{};
    for (uint32 i = 0; i < INPUT_COUNT; ++i)
    {
        inputs[i] = {i, i == 0 ? rhi::RasterVertexFormat::Float3 : rhi::RasterVertexFormat::Float4};
    }
    const StaticArray<rhi::RasterShaderInput, 1> compositeInputs{{{0, rhi::RasterVertexFormat::Float4}}};
    const StaticArray<rhi::RasterBinding, 2> compositeBindings{
        {{0, rhi::RasterBindingKind::Texture2D, rhi::RasterVisibility::Fragment, 0},
         {1, rhi::RasterBindingKind::Sampler, rhi::RasterVisibility::Fragment, 0}}};
    renderer::RenderGraphPrograms programs;
    programs.ColorVertex.Artifact.Stage = rhi::ShaderStage::Vertex;
    programs.ColorVertex.Artifact.Wgsl = "flat vertex fixture";
    programs.ColorVertex.Artifact.WgslEntry = "VertexMain";
    programs.ColorVertex.Inputs = {inputs.GetData(), inputs.GetSize()};
    programs.ColorFragment.Artifact.Stage = rhi::ShaderStage::Fragment;
    programs.ColorFragment.Artifact.Wgsl = "flat fragment fixture";
    programs.ColorFragment.Artifact.WgslEntry = "FragmentMain";
    programs.DepthVertex = programs.ColorVertex;
    programs.DepthFragment = programs.ColorFragment;
    programs.MaskedColorVertex = programs.ColorVertex;
    programs.MaskedColorFragment = programs.ColorFragment;
    programs.MaskedColorFragment.Artifact.Wgsl = "masked color fixture";
    programs.MaskedDepthVertex = programs.ColorVertex;
    programs.MaskedDepthFragment = programs.ColorFragment;
    programs.MaskedDepthFragment.Artifact.Wgsl = "masked coverage fixture";
    programs.CompositeVertex.Artifact.Stage = rhi::ShaderStage::Vertex;
    programs.CompositeVertex.Artifact.Wgsl = "composite vertex fixture";
    programs.CompositeVertex.Artifact.WgslEntry = "VertexMain";
    programs.CompositeVertex.Inputs = {compositeInputs.GetData(), compositeInputs.GetSize()};
    programs.CompositeFragment.Artifact.Stage = rhi::ShaderStage::Fragment;
    programs.CompositeFragment.Artifact.Wgsl = "composite fragment fixture";
    programs.CompositeFragment.Artifact.WgslEntry = "FragmentMain";
    programs.CompositeFragment.Bindings = {compositeBindings.GetData(), compositeBindings.GetSize()};
    renderer::RenderGraph graph;
    REQUIRE(graph.Initialize(session.Device, plan, programs) == rhi::RasterStatus::Ready);

    renderer::ReadbackSource source;
    renderer::GraphReadbackSelection selection
    {
        .Kind = renderer::GraphReadbackKind::PersistentBuffer,
        .Index = STORAGE,
        .Offset = 0,
        .Size = STORAGE_BYTES,
    };
    REQUIRE(renderer::ResolveGraphReadback(graph, selection, source) == ReadbackStatus::Ready);
    CHECK(source.Kind == renderer::ReadbackSourceKind::Buffer);
    CHECK(source.Size == STORAGE_BYTES);
    selection.Offset = sizeof(uint32);
    CHECK(renderer::ResolveGraphReadback(graph, selection, source) == ReadbackStatus::InvalidRequest);
    selection.Index = COLOR;
    CHECK(renderer::ResolveGraphReadback(graph, selection, source) == ReadbackStatus::Unsupported);
    // No frame has completed: an export has no version to copy yet.
    selection = { .Kind = renderer::GraphReadbackKind::Export, .Index = COLOR };
    CHECK(renderer::ResolveGraphReadback(graph, selection, source) == ReadbackStatus::Pending);
    // A transient attachment can alias another resource before a copy runs: export it first.
    selection.Index = DEPTH;
    CHECK(renderer::ResolveGraphReadback(graph, selection, source) == ReadbackStatus::Unsupported);
    selection.Index = RESOURCE_COUNT;
    CHECK(renderer::ResolveGraphReadback(graph, selection, source) == ReadbackStatus::InvalidRequest);
    // Only a ray pass keeps an accumulation buffer.
    selection = { .Kind = renderer::GraphReadbackKind::Accumulation, .Index = 0, .Size = STORAGE_BYTES };
    CHECK(renderer::ResolveGraphReadback(graph, selection, source) == ReadbackStatus::Pending);
    graph.Reset();
}

TEST_CASE("RS3 schedules on demand, after accumulation and at a cadence with coalesced skips",
          "[render-scripts][readback]")
{
    renderer::ReadbackSchedule schedule;
    CHECK(schedule.ShouldRead({ .HasRendered = true }) == false);
    REQUIRE(schedule.Demand(false) == ReadbackStatus::Pending);
    CHECK(schedule.Demand(false) == ReadbackStatus::Busy);
    CHECK(schedule.ShouldRead({ .IsInFlight = true }) == false);
    CHECK(schedule.ShouldRead({}) == true);
    CHECK(schedule.ShouldRead({}) == false);
    CHECK(schedule.Demand(true) == ReadbackStatus::Busy);

    REQUIRE(schedule.Configure(renderer::ReadbackCadence::AfterAccumulation) == ReadbackStatus::Ready);
    CHECK(schedule.Demand(false) == ReadbackStatus::Unsupported);
    CHECK(schedule.ShouldRead({ .HasRendered = true, .Epoch = FIRST_EPOCH }) == false);
    // The epoch completes while a previous set is still copying: the read waits, then happens once.
    CHECK(schedule.ShouldRead({ .Epoch = FIRST_EPOCH, .IsEpochComplete = true, .IsInFlight = true }) == false);
    CHECK(schedule.ShouldRead({ .Epoch = FIRST_EPOCH, .IsEpochComplete = true }) == true);
    CHECK(schedule.ShouldRead({ .Epoch = FIRST_EPOCH, .IsEpochComplete = true }) == false);
    CHECK(schedule.ShouldRead({ .Epoch = SECOND_EPOCH, .IsEpochComplete = true }) == true);

    REQUIRE(schedule.Configure(renderer::ReadbackCadence::EveryRender) == ReadbackStatus::Ready);
    CHECK(schedule.ShouldRead({ .HasRendered = true }) == true);
    CHECK(schedule.ShouldRead({ .HasRendered = true, .IsInFlight = true }) == false);
    CHECK(schedule.ShouldRead({ .HasRendered = true, .IsInFlight = true }) == false);
    CHECK(schedule.GetSkippedReads() == 1);
    CHECK(schedule.ShouldRead({}) == true);
    CHECK(schedule.ShouldRead({}) == false);

    CHECK(schedule.Configure(renderer::ReadbackCadence::EveryNRenders, 1) == ReadbackStatus::InvalidRequest);
    CHECK(schedule.Configure(renderer::ReadbackCadence::EveryNRenders, renderer::MAX_READBACK_INTERVAL + 1) ==
          ReadbackStatus::InvalidRequest);
    REQUIRE(schedule.Configure(renderer::ReadbackCadence::EveryNRenders, EVERY_THIRD) == ReadbackStatus::Ready);
    CHECK(schedule.GetSkippedReads() == 0);
    CHECK(schedule.ShouldRead({ .HasRendered = true }) == false);
    CHECK(schedule.ShouldRead({ .HasRendered = true }) == false);
    CHECK(schedule.ShouldRead({ .HasRendered = true }) == true);
    for (uint32 render = 0; render < 2 * EVERY_THIRD; ++render)
    {
        CHECK(schedule.ShouldRead({ .HasRendered = true, .IsInFlight = true }) == false);
    }
    CHECK(schedule.GetSkippedReads() == 1);
    CHECK(schedule.ShouldRead({ .HasRendered = true }) == true);
}
