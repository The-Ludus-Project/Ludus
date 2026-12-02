#include "internal/native_ray_metal.h"

#include <ludus/foundation/base/core.h>

// Thanks to Apple, “Discover ray tracing with Metal”, WWDC20 session 10012,
// https://developer.apple.com/videos/play/wwdc2020/10012/ and “Get to know Metal function
// pointers”, session 10013, https://developer.apple.com/videos/play/wwdc2020/10013/.
// Stage tables are immutable; intersection tables are created per dispatch so
// queued jobs never observe later edits to alpha-test resource bindings.
namespace ludus::graphics::rhi::backend
{
static_assert(LUDUS_METAL_RAY_GENERATION_INDEX < LUDUS_METAL_RAY_CLOSEST_HIT_INDEX &&
              LUDUS_METAL_RAY_CLOSEST_HIT_INDEX < LUDUS_METAL_RAY_MISS_INDEX &&
              LUDUS_METAL_RAY_MISS_INDEX < LUDUS_METAL_RAY_STAGE_COUNT);
static_assert(LUDUS_METAL_RAY_INTERSECTION_INDEX < LUDUS_METAL_RAY_INTERSECTION_COUNT);

bool LoadMetalRayFunctions(id<MTLLibrary> library, MetalRayFunctions& outFunctions) noexcept
{
    MetalRayFunctions candidate;
    candidate.Stages[LUDUS_METAL_RAY_GENERATION_INDEX] = [library newFunctionWithName:@LUDUS_METAL_RAY_GENERATION];
    candidate.Stages[LUDUS_METAL_RAY_CLOSEST_HIT_INDEX] = [library newFunctionWithName:@LUDUS_METAL_RAY_CLOSEST_HIT];
    candidate.Stages[LUDUS_METAL_RAY_MISS_INDEX] = [library newFunctionWithName:@LUDUS_METAL_RAY_MISS];
    candidate.IntersectionOrNull = [library newFunctionWithName:@LUDUS_METAL_RAY_INTERSECTION];
    for (id<MTLFunction> stageOrNull : candidate.Stages)
    {
        if (stageOrNull == nil || stageOrNull.functionType != MTLFunctionTypeVisible)
        {
            return false;
        }
    }
    if (candidate.IntersectionOrNull == nil || candidate.IntersectionOrNull.functionType != MTLFunctionTypeIntersection)
    {
        return false;
    }
    outFunctions = foundation::Move(candidate);
    return true;
}
bool CreateMetalRayPipeline(id<MTLComputePipelineState> pipeline,
                            const MetalRayFunctions& functions,
                            MetalRayPipeline& outPipeline) noexcept
{
    MTLVisibleFunctionTableDescriptor* description = [MTLVisibleFunctionTableDescriptor visibleFunctionTableDescriptor];
    description.functionCount = LUDUS_METAL_RAY_STAGE_COUNT;
    MetalRayPipeline candidate;
    candidate.StagesOrNull = [pipeline newVisibleFunctionTableWithDescriptor:description];
    candidate.IntersectionOrNull = [pipeline functionHandleWithFunction:functions.IntersectionOrNull];
    if (candidate.StagesOrNull == nil || candidate.IntersectionOrNull == nil)
    {
        return false;
    }
    for (foundation::usize index = 0; index < functions.Stages.GetSize(); ++index)
    {
        id<MTLFunctionHandle> handleOrNull = [pipeline functionHandleWithFunction:functions.Stages[index]];
        if (handleOrNull == nil)
        {
            return false;
        }
        [candidate.StagesOrNull setFunction:handleOrNull atIndex:index];
    }
    outPipeline = foundation::Move(candidate);
    return true;
}
MetalRayIntersectionTable CreateMetalRayIntersections(id<MTLComputePipelineState> pipeline,
                                                      const MetalRayPipeline& functions) noexcept
{
    MTLIntersectionFunctionTableDescriptor* description =
        [MTLIntersectionFunctionTableDescriptor intersectionFunctionTableDescriptor];
    description.functionCount = LUDUS_METAL_RAY_INTERSECTION_COUNT;
    id<MTLIntersectionFunctionTable> tableOrNull = [pipeline newIntersectionFunctionTableWithDescriptor:description];
    [tableOrNull setFunction:functions.IntersectionOrNull atIndex:LUDUS_METAL_RAY_INTERSECTION_INDEX];
    return tableOrNull;
}
} // namespace ludus::graphics::rhi::backend
