#include "instance_colors.slang"

// Forward control: an opaque fragment writes its renderable's colour itself, with no visibility split.
float4 WriteOpaqueColor(RasterVarying input)
{
    return float4(GetInstanceColor(uint(round(input.DrawInstance.y))), 1);
}
