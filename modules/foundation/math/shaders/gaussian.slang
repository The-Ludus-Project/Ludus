// Generated from gaussian.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off

#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
GaussianAxes LudusGaussianZero0()
{
    GaussianAxes value;
    value.Axis0 = float3(0.0f);
    value.Axis1 = float3(0.0f);
    value.Axis2 = float3(0.0f);
    return value;
}
#line 5 "gaussian.lusl"
struct GaussianAxes
{
    float3 Axis0;
    float3 Axis1;
    float3 Axis2;
};
#line 12 "gaussian.lusl"
bool TryComputeGaussianAxes(float3 diagonal, float3 cross, out GaussianAxes outAxes)
{
    float COVARIANCE_RELATIVE_TOLERANCE = 0.00001f;
    outAxes = LudusGaussianZero0();
    if ((IsFiniteBits(diagonal) == false) || (IsFiniteBits(cross) == false))
    {
#line 17 "gaussian.lusl"
        return false;
    }
#line 18 "gaussian.lusl"
    float tolerance = max(max(abs(diagonal.x), abs(diagonal.y)), abs(diagonal.z)) * COVARIANCE_RELATIVE_TOLERANCE;
    if (any(diagonal < float3(-tolerance)) == true)
    {
#line 20 "gaussian.lusl"
        return false;
    }
#line 21 "gaussian.lusl"
    outAxes.Axis0.x = sqrt(max(diagonal.x, 0.0f));
    if (outAxes.Axis0.x > 0.0f)
    {
#line 23 "gaussian.lusl"
        outAxes.Axis0.yz = cross.xy / outAxes.Axis0.x;
    }
    else
    {
#line 24 "gaussian.lusl"
        if (any(abs(cross.xy) > float2(tolerance)) == true)
        {
#line 25 "gaussian.lusl"
            return false;
        }
    }
#line 26 "gaussian.lusl"
    float varianceY = diagonal.y - (outAxes.Axis0.y * outAxes.Axis0.y);
    if (varianceY < (-tolerance))
    {
#line 28 "gaussian.lusl"
        return false;
    }
#line 29 "gaussian.lusl"
    outAxes.Axis1.y = sqrt(max(varianceY, 0.0f));
    float covarianceYz = cross.z - (outAxes.Axis0.y * outAxes.Axis0.z);
    if (outAxes.Axis1.y > 0.0f)
    {
#line 32 "gaussian.lusl"
        outAxes.Axis1.z = covarianceYz / outAxes.Axis1.y;
    }
    else
    {
#line 33 "gaussian.lusl"
        if (abs(covarianceYz) > tolerance)
        {
#line 34 "gaussian.lusl"
            return false;
        }
    }
#line 35 "gaussian.lusl"
    float varianceZ = (diagonal.z - (outAxes.Axis0.z * outAxes.Axis0.z)) - (outAxes.Axis1.z * outAxes.Axis1.z);
    if (varianceZ < (-tolerance))
    {
#line 37 "gaussian.lusl"
        return false;
    }
#line 38 "gaussian.lusl"
    outAxes.Axis2.z = sqrt(max(varianceZ, 0.0f));
    return ((IsFiniteBits(outAxes.Axis0) == true) && (IsFiniteBits(outAxes.Axis1) == true)) && (IsFiniteBits(outAxes.Axis2) == true);
}
// clang-format on
