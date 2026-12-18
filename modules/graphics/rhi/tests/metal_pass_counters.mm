#include "metal_pass_counters.h"

#include <ludus/graphics/rhi/native_interop.h>

#import <Metal/Metal.h>

#include <catch2/catch_test_macros.hpp>

namespace ludus::graphics::rhi::testing
{
namespace
{
bool HasCounter(id<MTLCounterSet> counterSet, NSString* name)
{
    for (id<MTLCounter> counter in counterSet.counters)
    {
        if ([counter.name isEqualToString:name] == YES)
        {
            return true;
        }
    }
    return false;
}
} // namespace

MetalPassCounters ReadMetalPassCounters(DeviceHandle device)
{
    MetalPassCounters result;
    @autoreleasepool
    {
        NativeDeviceLease lease;
        REQUIRE(AcquireNativeDevice(device, lease) == RasterStatus::Ready);
        NativeDeviceInfo native;
        const RasterStatus status = GetNativeDeviceInfo(lease, native);
        id<MTLDevice> metalOrNull = (__bridge id<MTLDevice>)native.Identity.Device.GetObject();
        const bool hasDevice = metalOrNull != nil;
        if (hasDevice == true)
        {
            result.HasStageSampling =
                [metalOrNull supportsCounterSampling:MTLCounterSamplingPointAtStageBoundary] == YES;
            UNSCOPED_INFO("Metal adapter " << metalOrNull.name.UTF8String << ", stage sampling "
                                           << result.HasStageSampling);
            for (id<MTLCounterSet> counterSet in metalOrNull.counterSets)
            {
                UNSCOPED_INFO("Counter set " << counterSet.name.UTF8String);
                for (id<MTLCounter> counter in counterSet.counters)
                {
                    UNSCOPED_INFO("  " << counter.name.UTF8String);
                }
                if ([counterSet.name isEqualToString:MTLCommonCounterSetTimestamp] == YES)
                {
                    result.HasTimestamps = true;
                }
                else if ([counterSet.name isEqualToString:MTLCommonCounterSetStatistic] == YES)
                {
                    result.HasVertexInvocations = HasCounter(counterSet, MTLCommonCounterVertexInvocations);
                    result.HasFragmentInvocations = HasCounter(counterSet, MTLCommonCounterFragmentInvocations);
                    result.HasFragmentsPassed = HasCounter(counterSet, MTLCommonCounterFragmentsPassed);
                }
            }
        }
        REQUIRE(ReleaseNativeDevice(lease) == RasterStatus::Ready);
        REQUIRE(status == RasterStatus::Ready);
        REQUIRE(hasDevice == true);
    }
    return result;
}
} // namespace ludus::graphics::rhi::testing
