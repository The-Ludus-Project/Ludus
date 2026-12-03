#include "elliptical_cone.slang"
#include "math.slang"
#include "raster_bindings.slang"
#include "spectral_sensor.slang"
#include "wave.slang"
#include "wave_tracing_parity_layout.h"
LUDUS_SHADER_BINDING(0) RWStructuredBuffer<uint4> Cases;
LUDUS_SHADER_BINDING(1) RWStructuredBuffer<uint4> Results;
#include "wave_scene_query_fixture.slang"

[shader("compute")][numthreads(LUDUS_WAVE_PARITY_CASE_COUNT, 1, 1)] void
WaveTracingParityMain(uint3 dispatchThreadId : SV_DispatchThreadID) {
    uint index = dispatchThreadId.x;
    if (index >= LUDUS_WAVE_PARITY_CASE_COUNT)
        return;
    if (Cases[0].w == LUDUS_WAVE_PARITY_SPECTRUM_TAG)
    {
        float4 spectrumCase = asfloat(Cases[1 + index]);
        uint spectrumDestination = index * LUDUS_WAVE_PARITY_RESULT_RECORDS;
        Results[spectrumDestination] = asuint(float4(EvaluateSensorSensitivity(spectrumCase.x),
                                                     EvaluateUpliftedSpectrum(spectrumCase.yzw, spectrumCase.x)));
        Results[spectrumDestination + 1] =
            asuint(float4(EvaluateCieXyz1931(spectrumCase.x), SampleWavelengthNanometers(spectrumCase.y, 0)));
        Results[spectrumDestination + 2] =
            asuint(float4(ScaleWaveWavelengthWorld(LUDUS_WAVE_PARITY_SPECTRUM_DESIGN_WAVELENGTH_WORLD, spectrumCase.x),
                          0,
                          0,
                          0));
        return;
    }
    if (Cases[0].w == LUDUS_WAVE_PARITY_REGION_TAG || Cases[0].w == LUDUS_WAVE_PARITY_CONNECTION_TAG ||
        Cases[0].w == LUDUS_WAVE_PARITY_UTD_CONNECTION_TAG ||
        Cases[0].w == LUDUS_WAVE_PARITY_FRAUNHOFER_CONNECTION_TAG || Cases[0].w == LUDUS_WAVE_PARITY_CHAIN_TAG ||
        Cases[0].w == LUDUS_WAVE_PARITY_DISTANT_TAG || Cases[0].w == LUDUS_WAVE_PARITY_UTD_EDGE_TAG)
    {
        EvaluateWaveSceneQueryFixture(index);
        return;
    }
    uint base = index * LUDUS_WAVE_PARITY_CASE_RECORDS;
    if (Cases[base + 2].w == LUDUS_WAVE_PARITY_CONE_TAG)
    {
        float4 origin = asfloat(Cases[base]);
        float4 direction = asfloat(Cases[base + 1]);
        float4 axis = asfloat(Cases[base + 2]);
        float4 limits = asfloat(Cases[base + 3]);
        EllipticalCone cone;
        cone.OriginWorld = origin.xyz;
        cone.RadiusWorld = origin.w;
        cone.DirectionWorld = direction.xyz;
        cone.Slope = direction.w;
        cone.AxisXWorld = axis.xyz;
        cone.MinorToMajor = limits.x;
        cone.NearWorld = limits.y;
        cone.FarWorld = limits.z;
        ConeTriangle triangle;
        triangle.FirstWorld = asfloat(Cases[base + 4]).xyz;
        triangle.SecondWorld = asfloat(Cases[base + 5]).xyz;
        triangle.ThirdWorld = asfloat(Cases[base + 6]).xyz;
        ConeTriangleIntersection intersection = (ConeTriangleIntersection)0;
        bool isValid = TryIntersectEllipticalConeTriangle(cone, triangle, intersection);
        uint destination = index * LUDUS_WAVE_PARITY_RESULT_RECORDS;
        Results[destination] = asuint(float4(intersection.NearWorld,
                                             intersection.FarWorld,
                                             intersection.IsHit == true ? 1 : 0,
                                             isValid == true ? 1 : 0));
        Results[destination + 1] = asuint(float4(intersection.NearBarycentric, 0));
        return;
    }
    float4 first = asfloat(Cases[base]);
    float4 second = asfloat(Cases[base + 1]);
    float4 third = asfloat(Cases[base + 2]);
    ScalarWaveAperture aperture;
    aperture.WavelengthWorld = first.x;
    aperture.SigmaWorldSquared = first.yz;
    aperture.HalfExtentWorld = float2(first.w, second.x);
    aperture.Resolution = Cases[base + 1].y;
    float3 receiverApertureWorld = float3(second.zw, third.x);
    float2 field = float2(0);
    for (uint y = 0; y < aperture.Resolution; ++y)
    {
        for (uint x = 0; x < aperture.Resolution; ++x)
        {
            uint cell = y * aperture.Resolution + x;
            float transmission =
                asfloat(Cases[base + LUDUS_WAVE_PARITY_HEADER_RECORDS + cell / LUDUS_WAVE_PARITY_COMPONENTS]
                             [cell % LUDUS_WAVE_PARITY_COMPONENTS]);
            field += transmission *
                     EvaluateWaveCell(aperture, GetWaveCellPosition(aperture, uint2(x, y)), receiverApertureWorld);
        }
    }
    uint destination = index * LUDUS_WAVE_PARITY_RESULT_RECORDS;
    Results[destination] =
        asuint(float4(field, dot(field, field), CanResolveWavePhase(aperture, receiverApertureWorld) == true ? 1 : 0));
    float rho = third.y + third.z * aperture.WavelengthWorld / (2 * PI);
    Results[destination + 1] = asuint(ComputeWaveMoments(aperture.SigmaWorldSquared, rho));
}

// Separate entry so the direct-DFT probe does not increase the fixture's scene-query shader cost.
#include "wave_fft_parity_layout.h"
    [shader("compute")][numthreads(1, 1, 1)] void WaveFftParityMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    uint fixture = dispatchThreadId.x / LUDUS_WAVE_FFT_OPERATION_COUNT;
    uint operation = dispatchThreadId.x % LUDUS_WAVE_FFT_OPERATION_COUNT;
    uint inputBase = LUDUS_WAVE_FFT_SETTINGS_RECORDS + fixture * LUDUS_WAVE_CONNECTION_CELLS;
    WaveConnectionGrid grid;
    for (uint cell = 0; cell < LUDUS_WAVE_CONNECTION_CELLS; ++cell)
        grid.Values[cell] = asfloat(Cases[inputBase + cell].xy);
    float4 settings = asfloat(Cases[0]);
    float wavelengthWorld = settings.z;
    float2 halfWidthWorld = float2(settings.w);
    switch (operation)
    {
        case LUDUS_WAVE_FFT_FORWARD:
            TransformWaveGrid(grid, false);
            break;
        case LUDUS_WAVE_FFT_IDENTITY:
            PropagateWaveGrid(grid, 0, wavelengthWorld, halfWidthWorld, float3(0), false);
            break;
        case LUDUS_WAVE_FFT_PROPAGATE:
            PropagateWaveGrid(grid, settings.x + settings.y, wavelengthWorld, halfWidthWorld, float3(0), false);
            break;
        case LUDUS_WAVE_FFT_COMPOSE:
            PropagateWaveGrid(grid, settings.x, wavelengthWorld, halfWidthWorld, float3(0), false);
            PropagateWaveGrid(grid, settings.y, wavelengthWorld, halfWidthWorld, float3(0), false);
            break;
    }
    uint outputBase = dispatchThreadId.x * LUDUS_WAVE_CONNECTION_CELLS;
    for (uint cell = 0; cell < LUDUS_WAVE_CONNECTION_CELLS; ++cell)
        Results[outputBase + cell] = uint4(asuint(grid.Values[cell]), 0, 0);
}
