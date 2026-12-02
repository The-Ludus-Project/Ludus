#version 450

const vec2 Positions[] = vec2[](
    vec2(0.0, -0.62),
    vec2(-0.62, 0.56),
    vec2(0.62, 0.56));

void main()
{
    gl_Position = vec4(Positions[gl_VertexIndex], 0.0, 1.0);
}
