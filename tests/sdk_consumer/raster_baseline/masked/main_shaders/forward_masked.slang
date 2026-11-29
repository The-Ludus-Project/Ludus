#include "coverage.slang"
#include "instance_colors.slang"

// Forward control: a masked fragment applies the authored coverage and writes its renderable's colour itself.
float4 WriteMaskedColor(RasterVarying input)
{
    ApplyCoverage(input);
    return float4(GetInstanceColor(uint(round(input.DrawInstance.y))), 1);
}
