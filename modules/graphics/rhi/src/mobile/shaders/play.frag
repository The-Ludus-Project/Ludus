#version 450
#extension GL_GOOGLE_include_directive : require
#include "play_layout.h"

layout(push_constant) uniform Draw
{
    vec4 vertices[LUDUS_MOBILE_PLAY_VERTEX_COUNT];
    uvec4 texels;
} draw;

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 color;

void main()
{
    uint x = uv.x >= 0.5 ? 1u : 0u;
    uint y = uv.y >= 0.5 ? 1u : 0u;
    color = unpackUnorm4x8(draw.texels[x + LUDUS_MOBILE_PLAY_TEXTURE_WIDTH * y]);
}
