#pragma once

#include "play_draw.hpp"

#import <Metal/Metal.h>

namespace ludus::graphics::rhi::mobile
{
// The native Editor reference frame and iOS surface use the same pass and draws.
inline void ConfigurePlayAttachment(MTLRenderPassColorAttachmentDescriptor* color, id<MTLTexture> texture) noexcept
{
    constexpr ludus::foundation::float64 CLEAR_RED = 0.04;
    constexpr ludus::foundation::float64 CLEAR_GREEN = 0.13;
    constexpr ludus::foundation::float64 CLEAR_BLUE = 0.23;
    color.texture = texture;
    color.loadAction = MTLLoadActionClear;
    color.storeAction = MTLStoreActionStore;
    color.clearColor = MTLClearColorMake(CLEAR_RED, CLEAR_GREEN, CLEAR_BLUE, 1.0);
}

inline void EncodePlayFrame(id<MTLRenderCommandEncoder> encoder,
                            id<MTLRenderPipelineState> pipeline,
                            const PlayFrame& frame) noexcept
{
    [encoder setRenderPipelineState:pipeline];
    for (usize index = 0; index < frame.DrawCount; ++index)
    {
        const PlayDraw& draw = frame.Draws[index];
        [encoder setVertexBytes:&draw.Constants length:sizeof(draw.Constants) atIndex:0];
        [encoder setFragmentBytes:&draw.Constants length:sizeof(draw.Constants) atIndex:0];
        [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:draw.VertexCount];
    }
}
} // namespace ludus::graphics::rhi::mobile
