// Generated from wave_field.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Complex scalar fields and wavelengths shared by the wave connection operators and by custom render-graph shaders
// (render-graph-authoring.md, "Write wave shading in a custom graph"). The CPU twins are in wave_edge_diffraction.cpp
// and wave_connection.h.
// Complex scalar fields are float2 (real, imaginary). Add and scale them with float2 arithmetic; take their power with
// dot(field, field). Phases follow the exp(-i k r) convention of the connection operators: a longer path delays the
// phase, so a path that is d metres longer than another carries MakeWavePhase(-2 pi d / wavelength) relative to it.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#include "wave_connection_layout.h"
#line 13 "wave_field.lusl"
Complex32 ToWaveComplex(float2 value)
{
    return MakeComplex32(value.x, value.y);
}
float2 PackWaveField(Complex32 value)
{
    return float2(value.Real, value.Imaginary);
}
#line 22 "wave_field.lusl"
float2 MultiplyWaveField(float2 first, float2 second)
{
    return PackWaveField(MultiplyComplex32(ToWaveComplex(first), ToWaveComplex(second)));
}
#line 27 "wave_field.lusl"
float2 MakeWavePhase(float phase)
{
    return PackWaveField(MakeComplexPolar32(1.0f, phase));
}
#line 37 "wave_field.lusl"
float ScaleWaveWavelengthWorld(float designWavelengthWorld, float wavelengthNanometers)
{
    return designWavelengthWorld * (wavelengthNanometers / 550.0f);
}
#line 42 "wave_field.lusl"
float2 DivideWaveField(float2 numerator, float2 denominator)
{
    return PackWaveField(DivideComplex32(ToWaveComplex(numerator), ToWaveComplex(denominator)));
}
// clang-format on
