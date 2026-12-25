#include "coverage.slang"

// Masked visibility producer: writes identity only where coverage keeps the fragment.
float4 WriteMaskedVisibility(RasterVarying input)
{
    ApplyCoverage(input);
    return EncodeVisibility(uint(round(input.DrawInstance.y)), GetRasterPrimitiveIndex(input.Primitive));
}

void WriteMaskedDepth(RasterVarying value)
{
    ApplyCoverage(value);
}
