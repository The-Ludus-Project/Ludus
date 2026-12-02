#pragma once
#include "wave_connection_layout.h"
// Complex scalar fields and wavelengths shared by the wave connection operators and by custom render-graph shaders
// (render-graph-authoring.md, "Write wave shading in a custom graph"). The CPU twins are in wave_edge_diffraction.cpp
// and wave_connection.h.
// Complex scalar fields are float2 (real, imaginary). Add and scale them with float2 arithmetic; take their power with
// dot(field, field). Phases follow the exp(-i k r) convention of the connection operators: a longer path delays the
// phase, so a path that is d metres longer than another carries MakeWavePhase(-2 pi d / wavelength) relative to it.
/// Complex product of two fields (wave_edge_diffraction.cpp MultiplyFields).
float2 MultiplyWaveField(float2 first, float2 second)
{
    return float2(first.x * second.x - first.y * second.y, first.x * second.y + first.y * second.x);
}
/// exp(i phase) for a phase in radians.
float2 MakeWavePhase(float phase)
{
    return float2(cos(phase), sin(phase));
}
/// Optical wavelength in metres of light of vacuum wavelength wavelengthNanometers when designWavelengthWorld is the
/// optical wavelength of 550 nm light (LUDUS_WAVE_SPECTRAL_REFERENCE_WAVELENGTH_NANOMETERS). The scalar wave equation
/// is unchanged when every length and the wavelength scale together, so a design wavelength above 550e-9 m renders the
/// scene's diffraction as if the scene were shrunk by 550e-9 m / designWavelengthWorld, which keeps binary32 phases
/// exact for scenes measured in metres. Pass 550e-9 for physical visible light. Matches ScaleWaveWavelengthWorld in
/// wave_connection.h.
float ScaleWaveWavelengthWorld(float designWavelengthWorld, float wavelengthNanometers)
{
    return designWavelengthWorld * (wavelengthNanometers / LUDUS_WAVE_SPECTRAL_REFERENCE_WAVELENGTH_NANOMETERS);
}
/// Complex quotient of two fields; the denominator must be nonzero (wave_edge_diffraction.cpp DivideFields).
float2 DivideWaveField(float2 numerator, float2 denominator)
{
    return MultiplyWaveField(numerator, float2(denominator.x, -denominator.y)) / dot(denominator, denominator);
}
