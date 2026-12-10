#include "play_layout.h"

#include <metal_stdlib>
using namespace metal;

struct PlayDraw
{
    float4 vertices[LUDUS_MOBILE_PLAY_VERTEX_COUNT];
    uint4 texels;
};

struct PlayVarying
{
    float4 position [[position]];
    float2 uv;
};

vertex PlayVarying playVertex(uint index [[vertex_id]], constant PlayDraw& draw [[buffer(0)]])
{
    float4 value = draw.vertices[index];
    return {float4(value.x, -value.y, 0.0, 1.0), value.zw};
}

fragment float4 playFragment(PlayVarying input [[stage_in]], constant PlayDraw& draw [[buffer(0)]])
{
    uint x = input.uv.x >= 0.5 ? 1u : 0u;
    uint y = input.uv.y >= 0.5 ? 1u : 0u;
    return unpack_unorm4x8_to_float(draw.texels[x + LUDUS_MOBILE_PLAY_TEXTURE_WIDTH * y]);
}
