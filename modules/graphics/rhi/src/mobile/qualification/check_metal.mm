#include "check.hpp"

#import <Metal/Metal.h>

namespace ludus::graphics::rhi::mobile::qualification
{
namespace
{
bool CheckRaster(id<MTLDevice> device,
                 id<MTLCommandQueue> queue,
                 id<MTLLibrary> library,
                 NSString* function,
                 const char* label,
                 ReportGraphics report) noexcept
{
    report({"driver-case", 0, 0, label});
    MTLRenderPipelineDescriptor* description = [[MTLRenderPipelineDescriptor alloc] init];
    description.vertexFunction = [library newFunctionWithName:@"VertexMain"];
    description.fragmentFunction = [library newFunctionWithName:function];
    description.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
    if (description.vertexFunction == nil || description.fragmentFunction == nil)
    {
        return false;
    }
    id<MTLRenderPipelineState> pipeline = [device newRenderPipelineStateWithDescriptor:description error:nullptr];
    MTLTextureDescriptor* target = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                      width:SIDE
                                                                                     height:SIDE
                                                                                  mipmapped:NO];
    target.storageMode = MTLStorageModeShared;
    target.usage = MTLTextureUsageRenderTarget;
    id<MTLTexture> image = [device newTextureWithDescriptor:target];
    if (pipeline == nil)
    {
        report({"driver-pipeline-error", 0, 0, label});
        return true;
    }
    if (image == nil)
    {
        return false;
    }
    MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = image;
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLCommandBuffer> command = [queue commandBuffer];
    id<MTLRenderCommandEncoder> encoder = [command renderCommandEncoderWithDescriptor:pass];
    if (encoder == nil)
    {
        return false;
    }
    [encoder setRenderPipelineState:pipeline];
    [encoder setFragmentBytes:MATERIAL length:sizeof(MATERIAL) atIndex:0];
    constexpr NSUInteger TRIANGLE_VERTICES = 3;
    [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:TRIANGLE_VERTICES];
    [encoder endEncoding];
    [command commit];
    [command waitUntilCompleted];
    if (command.status != MTLCommandBufferStatusCompleted)
    {
        report({"driver-execution-error", 0, 0, label});
        return true;
    }
    Result result{};
    [image getBytes:result.GetData()
        bytesPerRow:SIDE * sizeof(uint32)
         fromRegion:MTLRegionMake2D(0, 0, SIDE, SIDE)
        mipmapLevel:0];
    Compare(report, label, result, REFERENCE);
    return true;
}

bool CheckCompute(id<MTLDevice> device,
                  id<MTLCommandQueue> queue,
                  id<MTLLibrary> library,
                  ReportGraphics report) noexcept
{
    report({"driver-case", 0, 0, "integer"});
    id<MTLFunction> function = [library newFunctionWithName:@"IntegerMain"];
    if (function == nil)
    {
        return false;
    }
    id<MTLComputePipelineState> pipeline = [device newComputePipelineStateWithFunction:function error:nullptr];
    id<MTLBuffer> output = [device newBufferWithLength:BYTES options:MTLResourceStorageModeShared];
    if (pipeline == nil)
    {
        report({"driver-pipeline-error", 0, 0, "integer"});
        return true;
    }
    if (output == nil)
    {
        return false;
    }
    id<MTLCommandBuffer> command = [queue commandBuffer];
    id<MTLComputeCommandEncoder> encoder = [command computeCommandEncoder];
    if (encoder == nil)
    {
        return false;
    }
    [encoder setComputePipelineState:pipeline];
    [encoder setBuffer:output offset:0 atIndex:0];
    [encoder dispatchThreadgroups:MTLSizeMake(WORDS, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
    [encoder endEncoding];
    [command commit];
    [command waitUntilCompleted];
    if (command.status != MTLCommandBufferStatusCompleted)
    {
        report({"driver-execution-error", 0, 0, "integer"});
        return true;
    }
    Result result{};
    const uint32* wordsOrNull = static_cast<const uint32*>(output.contents);
    if (wordsOrNull == nullptr)
    {
        return false;
    }
    for (usize index = 0; index < WORDS; ++index)
    {
        result[index] = wordsOrNull[index];
    }
    Compare(report, "integer", result, INTEGERS);
    return true;
}
} // namespace

void CheckMetalDriver(id<MTLDevice> device, ReportGraphics report) noexcept
{
    const char* nameOrNull = device.name.UTF8String;
    report({"driver-start", 0, 0, nameOrNull == nullptr ? "Metal" : nameOrNull});
    dispatch_data_t data = dispatch_data_create(LIBRARY, sizeof(LIBRARY), nullptr, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    id<MTLLibrary> library = [device newLibraryWithData:data error:nullptr];
    id<MTLCommandQueue> queue = [device newCommandQueue];
    if (library == nil || queue == nil)
    {
        report({"driver-setup-error", 0, 0, "Metal library or queue"});
        return;
    }
    if (CheckRaster(device, queue, library, @"OriginalMain", "original", report) == false)
    {
        report({"driver-setup-error", 0, 0, "original"});
    }
    if (CheckRaster(device, queue, library, @"VariantMain", "variant", report) == false)
    {
        report({"driver-setup-error", 0, 0, "variant"});
    }
    if (CheckCompute(device, queue, library, report) == false)
    {
        report({"driver-setup-error", 0, 0, "integer"});
    }
}
} // namespace ludus::graphics::rhi::mobile::qualification
