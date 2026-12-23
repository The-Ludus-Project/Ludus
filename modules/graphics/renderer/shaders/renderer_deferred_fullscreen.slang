// Generated from renderer_deferred_fullscreen.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off

#include "raster_bindings.slang"
DeferredVarying LudusRendererDeferredFullscreenInit0(float4 luslParameter0)
{
    DeferredVarying value;
    value.PositionClip = luslParameter0;
    return value;
}
#line 6 "renderer_deferred_fullscreen.luslh"
struct DeferredInput
{
    LUDUS_SHADER_LOCATION(0) float4 PositionUv : POSITION;
};
#line 11 "renderer_deferred_fullscreen.luslh"
struct DeferredVarying
{
    float4 PositionClip : SV_Position;
};
#line 16 "renderer_deferred_fullscreen.luslh"
[shader("vertex")]
DeferredVarying DeferredVertexMain(DeferredInput input)
{
    DeferredVarying output = LudusRendererDeferredFullscreenInit0(float4(input.PositionUv.xy, 0.0f, 1.0f));
    return output;
}
// clang-format on
