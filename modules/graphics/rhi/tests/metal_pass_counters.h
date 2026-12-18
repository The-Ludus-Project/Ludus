#pragma once

#include <ludus/graphics/rhi/device.h>

namespace ludus::graphics::rhi::testing
{
// Independent inventory for the layered fixture. A failed allocation of an advertised
// counter must not silently turn a qualification run into a timestamps-only pass.
struct MetalPassCounters final
{
    bool HasStageSampling = false;
    bool HasTimestamps = false;
    bool HasVertexInvocations = false;
    bool HasFragmentInvocations = false;
    bool HasFragmentsPassed = false;
};
MetalPassCounters ReadMetalPassCounters(DeviceHandle device);
} // namespace ludus::graphics::rhi::testing
