#pragma once
// Colours of the visible World renderables, shared by the split resolve and the forward control so that both
// calculations of one surface write the same bytes: the first renderable red, the second green, the third
// yellow and any other magenta. verify.py predicts them independently (RESOLVED_COLORS).
float3 GetInstanceColor(uint instanceIndex)
{
    if (instanceIndex == 0)
        return float3(1, 0, 0);
    if (instanceIndex == 1)
        return float3(0, 1, 0);
    if (instanceIndex == 2)
        return float3(1, 1, 0);
    return float3(1, 0, 1);
}
