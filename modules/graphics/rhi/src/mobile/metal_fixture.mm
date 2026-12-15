#include "metal_fixture.h"

#include <ludus/foundation/time/time.hpp>

#import <Metal/Metal.h>
#import <TargetConditionals.h>

namespace
{
using namespace ludus::graphics::rhi::mobile;
constexpr NSUInteger TRIANGLE_VERTICES = 3;
constexpr ludus::foundation::float64 CLEAR_RED = 0.04;
constexpr ludus::foundation::float64 CLEAR_GREEN = 0.13;
constexpr ludus::foundation::float64 CLEAR_BLUE = 0.23;
} // namespace

@implementation LudusMetalFixture {
    CAMetalLayer* _layer;
    id<MTLCommandQueue> _queue;
    id<MTLRenderPipelineState> _pipeline;
    id<MTLRenderPipelineState> _playPipeline;
    uint64 _lastPlayRevision;
    id<MTLCommandBuffer> _pending;
    ReportGraphics _report;
    CGSize _extent;
    uint64 _generation;
    uint64 _drawableGeneration;
    bool mIsMeasuring;
    uint64 _submission;
    bool mHasPresentedClear;
    bool mHasPresentedTriangle;
    bool mShouldDrawTriangle;
    bool mShouldDrawPlay;
    bool mHasFailed;
    bool mShouldRestartFixture;
}

- (instancetype)initWithLayer:(CAMetalLayer*)layer generation:(uint64)generation report:(ReportGraphics)report
{
    self = [super init];
    if (self == nil)
    {
        return nil;
    }
    _layer = layer;
    mIsMeasuring = [NSUserDefaults.standardUserDefaults boolForKey:@"LudusQualify"] == YES;
    _report = report;
    _generation = generation;
#if TARGET_OS_SIMULATOR
    if (mIsMeasuring == true)
    {
        _report({"display-unavailable", generation, 0, "Use a physical device to capture Metal presentation times."});
    }
#endif
    _layer.device = MTLCreateSystemDefaultDevice();
    _layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
    _layer.framebufferOnly = YES;
    _layer.allowsNextDrawableTimeout = YES;
    _queue = [_layer.device newCommandQueue];
    _report({"lease-acquired", _generation});
    if (_queue == nil)
    {
        _report({"unsupported", _generation, 0, "Metal device or command queue"});
        mHasFailed = true;
    }
    if constexpr (LUDUS_MOBILE_CLEAR_ONLY == 0)
    {
        if (mHasFailed == false)
        {
            [self prepareTriangle];
        }
    }
    return self;
}

- (void)prepareTriangle
{
    NSString* source = @"#include <metal_stdlib>\n"
                       @"using namespace metal;\n"
                       @"vertex float4 fixtureVertex(uint index [[vertex_id]]) {\n"
                       @"  const float2 positions[] = { {0.0, 0.62}, {-0.62, -0.56}, {0.62, -0.56} };\n"
                       @"  return float4(positions[index], 0.0, 1.0);\n"
                       @"}\n"
                       @"fragment float4 fixtureFragment() { return float4(1.0, 0.71, 0.25, 1.0); }\n";
    NSError* errorOrNull = nil;
    id<MTLLibrary> library = [_layer.device newLibraryWithSource:source options:nil error:&errorOrNull];
    if (library != nil)
    {
        MTLRenderPipelineDescriptor* description = [[MTLRenderPipelineDescriptor alloc] init];
        description.vertexFunction = [library newFunctionWithName:@"fixtureVertex"];
        description.fragmentFunction = [library newFunctionWithName:@"fixtureFragment"];
        description.colorAttachments[0].pixelFormat = _layer.pixelFormat;
        _pipeline = [_layer.device newRenderPipelineStateWithDescriptor:description error:&errorOrNull];
    }
    if (_pipeline == nil)
    {
        const char* messageOrNull = errorOrNull.localizedDescription.UTF8String;
        _report({"unsupported", _generation, 0, messageOrNull == nullptr ? "Metal triangle pipeline" : messageOrNull});
        mHasFailed = true;
    }
}

- (bool)collect
{
    if (_pending == nil)
    {
        return true;
    }
    const MTLCommandBufferStatus status = _pending.status;
    if (status == MTLCommandBufferStatusError)
    {
        _report({"metal-error",
                 _generation,
                 _drawableGeneration,
                 "command buffer",
                 0,
                 0,
                 0,
                 0,
                 static_cast<ludus::foundation::int32>(_pending.error.code)});
        mHasFailed = true;
    }
    else if (status == MTLCommandBufferStatusCompleted)
    {
        if (mHasPresentedClear == false || (mShouldDrawTriangle == true && mHasPresentedTriangle == false))
        {
            _report({"first-present",
                     _generation,
                     _drawableGeneration,
                     mShouldDrawPlay == true ? "play" : (mShouldDrawTriangle == true ? "triangle" : "clear")});
        }
        mHasPresentedClear = true;
        mHasPresentedTriangle = mHasPresentedTriangle == true || mShouldDrawTriangle == true;
    }
    else
    {
        return false;
    }
    _pending = nil;
    return true;
}

- (void)preparePlay
{
    NSURL* libraryUrl = [NSBundle.mainBundle URLForResource:@"mobile-play" withExtension:@"metallib"];
    NSError* errorOrNull = nil;
    id<MTLLibrary> library = libraryUrl == nil ? nil : [_layer.device newLibraryWithURL:libraryUrl error:&errorOrNull];
    if (library != nil)
    {
        MTLRenderPipelineDescriptor* description = [[MTLRenderPipelineDescriptor alloc] init];
        description.vertexFunction = [library newFunctionWithName:@"playVertex"];
        description.fragmentFunction = [library newFunctionWithName:@"playFragment"];
        description.colorAttachments[0].pixelFormat = _layer.pixelFormat;
        _playPipeline = [_layer.device newRenderPipelineStateWithDescriptor:description error:&errorOrNull];
    }
    if (_playPipeline == nil)
    {
        _report({"unsupported", _generation, 0, "Play shader pipeline. Rebuild and reinstall the complete M3 bundle."});
        mHasFailed = true;
    }
}

- (void)draw:(const PlayFrame*)frameOrNull
{
    if ([self collect] == false || mHasFailed == true || _layer == nil || _layer.drawableSize.width <= 0 ||
        _layer.drawableSize.height <= 0)
    {
        return;
    }
    const bool shouldDrawPlay = frameOrNull != nullptr && frameOrNull->DrawCount != 0;
    if (shouldDrawPlay == true && _playPipeline == nil)
    {
        [self preparePlay];
        if (mHasFailed == true)
        {
            return;
        }
    }
    @autoreleasepool
    {
        id<CAMetalDrawable> drawable = [_layer nextDrawable];
        if (drawable == nil)
        {
            return;
        }
        const CGSize extent =
            CGSizeMake(static_cast<CGFloat>(drawable.texture.width), static_cast<CGFloat>(drawable.texture.height));
        if (CGSizeEqualToSize(_extent, extent) == false)
        {
            if (_drawableGeneration != 0)
            {
                _report({"swapchain-retired", _generation, _drawableGeneration, "resize-gpu-complete"});
            }
            _extent = extent;
            ++_drawableGeneration;
            mHasPresentedClear = false;
            mHasPresentedTriangle = false;
            _report({"geometry",
                     _generation,
                     _drawableGeneration,
                     "Metal drawable",
                     drawable.texture.width,
                     drawable.texture.height});
        }
        if (mShouldRestartFixture == true)
        {
            mHasPresentedClear = false;
            mHasPresentedTriangle = false;
            mShouldRestartFixture = false;
        }
        id<MTLCommandBuffer> command = [_queue commandBuffer];
        MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
        MTLRenderPassColorAttachmentDescriptor* color = pass.colorAttachments[0];
        color.texture = drawable.texture;
        color.loadAction = MTLLoadActionClear;
        color.storeAction = MTLStoreActionStore;
        color.clearColor = MTLClearColorMake(CLEAR_RED, CLEAR_GREEN, CLEAR_BLUE, 1.0);
        id<MTLRenderCommandEncoder> encoder = [command renderCommandEncoderWithDescriptor:pass];
        if (encoder == nil)
        {
            _report({"metal-error", _generation, _drawableGeneration, "render encoder"});
            mHasFailed = true;
            return;
        }
        mShouldDrawPlay = shouldDrawPlay;
        mShouldDrawTriangle = shouldDrawPlay == false && _pipeline != nil && mHasPresentedClear == true;
        if (shouldDrawPlay == true)
        {
            [encoder setRenderPipelineState:_playPipeline];
            for (usize index = 0; index < frameOrNull->DrawCount; ++index)
            {
                const PlayDraw& draw = frameOrNull->Draws[index];
                [encoder setVertexBytes:&draw.Constants length:sizeof(draw.Constants) atIndex:0];
                [encoder setFragmentBytes:&draw.Constants length:sizeof(draw.Constants) atIndex:0];
                [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:draw.VertexCount];
            }
        }
        else if (mShouldDrawTriangle == true)
        {
            [encoder setRenderPipelineState:_pipeline];
            [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:TRIANGLE_VERTICES];
        }
        [encoder endEncoding];
        if (mIsMeasuring == true)
        {
            // Command completion alone does not establish display cadence.
            const uint64 submission = ++_submission;
            const uint64 generation = _generation;
            const uint64 swapchain = _drawableGeneration;
            const ReportGraphics report = _report;
            const uint64 draws =
                shouldDrawPlay == true ? frameOrNull->DrawCount : (mShouldDrawTriangle == true ? 1 : 0);
#if TARGET_OS_SIMULATOR == 0
            [drawable addPresentedHandler:^(id<MTLDrawable> presented) {
              const uint64 presentation =
                  static_cast<uint64>(presented.presentedTime * ludus::foundation::time::NANOSECONDS_PER_SECOND);
              dispatch_async(dispatch_get_main_queue(),
                             ^{ report({"display", generation, swapchain, "Metal", submission, presentation}); });
            }];
#endif
            [command addCompletedHandler:^(id<MTLCommandBuffer> completed) {
              const uint64 elapsed =
                  completed.status == MTLCommandBufferStatusCompleted && completed.GPUEndTime > completed.GPUStartTime
                      ? static_cast<uint64>((completed.GPUEndTime - completed.GPUStartTime) *
                                            ludus::foundation::time::NANOSECONDS_PER_SECOND)
                      : 0;
              dispatch_async(dispatch_get_main_queue(),
                             ^{ report({"gpu", generation, swapchain, "Metal", submission, elapsed, draws}); });
            }];
        }
        [command presentDrawable:drawable];
        _pending = command;
        [command commit];
        if (shouldDrawPlay == true && frameOrNull->Revision > _lastPlayRevision)
        {
            _lastPlayRevision = frameOrNull->Revision;
            _report({"play-submit", _generation, _drawableGeneration, "Metal command committed", _lastPlayRevision});
        }
    }
}

- (void)suspend
{
    // UIKit backgrounds us on this same thread. No command is committed after
    // suspension; the last commit must be scheduled before returning to UIKit.
    [_pending waitUntilScheduled];
    mShouldRestartFixture = true;
    _report({"suspend", _generation, _drawableGeneration, "Metal scheduled"});
}

- (void)retire
{
    if (_layer == nil)
    {
        return;
    }
    _report({"retire-begin", _generation, _drawableGeneration, _pending == nil ? "idle" : "Metal command buffer"});
    [_pending waitUntilCompleted];
    (void)[self collect];
    _layer = nil;
    _report({"lease-released", _generation, _drawableGeneration, mHasFailed == true ? "Metal error" : "gpu-complete"});
}
@end
