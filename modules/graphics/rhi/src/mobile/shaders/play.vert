#version 450
#extension GL_GOOGLE_include_directive : require
#include "play_layout.h"

layout(push_constant) uniform Draw
{
    vec4 vertices[LUDUS_MOBILE_PLAY_VERTEX_COUNT];
    uvec4 texels;
} draw;

layout(location = 0) out vec2 uv;

void main()
{
    vec4 vertex = draw.vertices[gl_VertexIndex];
    gl_Position = vec4(vertex.xy, 0.0, 1.0);
    uv = vertex.zw;
}
