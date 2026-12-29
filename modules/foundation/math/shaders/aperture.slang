// Generated from aperture.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Uniform points of a camera aperture: a port of FoundationMath's ludus/foundation/math/aperture.hpp with the same
// arithmetic. modules/graphics/renderer/tests/aperture_gpu_tests.cpp checks it on every GPU backend against the CPU
// reference.
// Thanks to Matt Pharr, Wenzel Jakob and Greg Humphreys, "Physically Based Rendering", 4th edition, sections 5.2.3,
// "The Thin Lens Model and Depth of Field", and A.5.1, "Sampling a Unit Disk",
// https://pbr-book.org/4ed/Cameras_and_Film/Projective_Camera_Models, for the lens samples of a circular aperture. The
// regular polygon applies the same area-preserving square root to the triangle between the centre and one blade edge.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#line 13 "aperture.lusl"
static const uint UNIT_APERTURE_MIN_EDGES = 3u;
#line 17 "aperture.lusl"
float2 SampleUnitAperture(uint bladeCount, float2 unitSample)
{
    if (bladeCount < UNIT_APERTURE_MIN_EDGES)
    {
        float diskRadius = sqrt(unitSample.x);
        float diskAngle = (2.0f * PI) * unitSample.y;
        return float2(diskRadius * cos(diskAngle), diskRadius * sin(diskAngle));
    }
    float edges = float(bladeCount);
    float scaled = unitSample.x * edges;
    float edge = float(min(uint(scaled), bladeCount - 1u));
    float radius = sqrt(min(scaled - edge, 1.0f));
    float firstAngle = ((2.0f * PI) * edge) / edges;
    float secondAngle = ((2.0f * PI) * (edge + 1.0f)) / edges;
    float firstWeight = radius * (1.0f - unitSample.y);
    float secondWeight = radius * unitSample.y;
    return float2((firstWeight * cos(firstAngle)) + (secondWeight * cos(secondAngle)), (firstWeight * sin(firstAngle)) + (secondWeight * sin(secondAngle)));
}
// clang-format on
