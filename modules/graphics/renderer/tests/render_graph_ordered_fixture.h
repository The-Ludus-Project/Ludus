#pragma once

// Readback helpers of the ordered-graph suites (the RG2 pilot and RG4b pass merging): whole RGBA8 exports
// copied through the RHI after completion, and byte comparison against a serial control. Test-only.

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>

#include "render_graph_gpu_fixture.h"

#include <catch2/catch_test_macros.hpp>

namespace ludus::graphics::renderer::testing
{
/// Seconds a suite waits for one completion or readback before failing.
inline constexpr uint64 ORDERED_TIMEOUT_SECONDS = 20;
inline bool IsAccepted(rhi::RasterStatus status) noexcept
{
    return status == rhi::RasterStatus::Ready || status == rhi::RasterStatus::Pending;
}
inline bool HasTimedOut(uint64 start) noexcept
{
    return time::NowTicks() - start > ORDERED_TIMEOUT_SECONDS * time::NANOSECONDS_PER_SECOND;
}
/// Wait for the graph's producer and copy every byte of one RGBA8 texture through the RHI.
inline void
ReadColor(rhi::DeviceHandle device, rhi::TextureHandle texture, uint32 width, uint32 height, Array<uint8>& outPixels)
{
    const uint64 start = time::NowTicks();
    rhi::ReadbackTicket ticket;
    const usize rowPitch = usize{width} * TEXEL_BYTES;
    REQUIRE(IsAccepted(
                rhi::RequestTextureReadback(device, texture, { .Width = width, .Height = height }, rowPitch, ticket)) ==
            true);
    Array<uint8> pixels;
    REQUIRE(pixels.TryResize(rowPitch * height) == true);
    rhi::RasterStatus copied = rhi::RasterStatus::Pending;
    while (copied == rhi::RasterStatus::Pending || copied == rhi::RasterStatus::NotReady)
    {
        REQUIRE(HasTimedOut(start) == false);
        static_cast<void>(rhi::PollLifetime(device));
        copied = rhi::CopyReadback(device, ticket, pixels.GetData(), pixels.GetSize());
    }
    REQUIRE(copied == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Release(device, ticket) == rhi::RasterStatus::Ready);
    outPixels = Move(pixels);
}
/// Wait for the completed export of one logical resource (a plan resource index) and read its color bytes.
inline void ReadExport(rhi::DeviceHandle device,
                       const RenderGraph& graph,
                       uint32 width,
                       uint32 height,
                       Array<uint8>& outPixels,
                       uint32 resource = 0)
{
    rhi::TextureHandle texture;
    rhi::TextureAspect aspect = rhi::TextureAspect::Depth;
    const uint64 start = time::NowTicks();
    while (graph.GetExport(resource, texture, aspect) != rhi::RasterStatus::Ready)
    {
        REQUIRE(HasTimedOut(start) == false);
        static_cast<void>(rhi::PollLifetime(device));
    }
    REQUIRE(aspect == rhi::TextureAspect::Color);
    ReadColor(device, texture, width, height, outPixels);
}
/// Count differing bytes, and require some pixel to differ from the clear color so a drawn image is compared.
inline usize CountMismatches(const Array<uint8>& expected, const Array<uint8>& actual)
{
    REQUIRE(expected.GetSize() == actual.GetSize());
    usize mismatches = 0;
    bool hasCoverage = false;
    for (usize i = 0; i < expected.GetSize(); ++i)
    {
        mismatches += expected[i] != actual[i] ? 1U : 0U;
        hasCoverage = hasCoverage == true || expected[i] != expected[i % TEXEL_BYTES];
    }
    CHECK(hasCoverage == true);
    return mismatches;
}
} // namespace ludus::graphics::renderer::testing
