#include "raster_bindings.slang"
#include "reference_fiber.slang"
#include "reference_fiber_bundle_fixture.slang"
#include "reference_fiber_parity_layout.h"

LUDUS_SHADER_BINDING(0) RWStructuredBuffer<float4> Records;

float EvaluateAngularFixtureLight(float sine, bool isDome)
{
    return isDome == true || sine >= LUDUS_FIBER_PARITY_ELEVATION_SPLIT ? 1 : LUDUS_FIBER_PARITY_DARK_ELEVATION;
}

void IntegrateAngularFixture(in ReferenceFiberParameters parameters,
                             float signedOffset,
                             in float3 viewTangent,
                             uint seed,
                             uint offset)
{
    const float SOLID_ANGLE_PDF = 0.25 / PI;
    bool isDome = Records[offset + LUDUS_FIBER_PARITY_ANGULAR_WORD].w == 0;
    float3 fiberMean = 0;
    float3 lightMean = 0;
    float3 misMean = 0;
    uint2 key = uint2(LUDUS_FIBER_PARITY_KEY_LOW, LUDUS_FIBER_PARITY_KEY_HIGH);
    for (uint i = 0; i < LUDUS_FIBER_PARITY_ANGULAR_SAMPLES; ++i)
    {
        RandomAddress address = MakeRandomAddress(uint2(seed, 0), i, 0);
        uint4 block = Philox4x32(PackRandomCounter(address, 0), key);
        float4 draws =
            float4(RandomFloat01(block.x), RandomFloat01(block.y), RandomFloat01(block.z), RandomFloat01(block.w));
        ReferenceFiberSample fiberSample = SampleReferenceFiber(parameters, signedOffset, viewTangent, draws);
        float3 fiberValue = fiberSample.Weight * EvaluateAngularFixtureLight(fiberSample.DirectionTangent.x, isDome);
        fiberMean += fiberValue;

        address = MakeRandomAddress(uint2(seed, 0), i, 4);
        uint4 lightBlock = Philox4x32(PackRandomCounter(address, 0), key);
        float sine = 2 * RandomFloat01(lightBlock.x) - 1;
        float phi = 2 * PI * RandomFloat01(lightBlock.y);
        float cosine = ComputeFiberCosine(sine);
        float3 lightTangent = float3(sine, cosine * cos(phi), cosine * sin(phi));
        ReferenceFiberEvaluation lightSample =
            EvaluateReferenceFiber(parameters, signedOffset, viewTangent, lightTangent);
        float3 lightValue = lightSample.Value * EvaluateAngularFixtureLight(sine, isDome);
        lightMean += lightValue / SOLID_ANGLE_PDF;
        misMean += fiberValue * (fiberSample.Pdf / (fiberSample.Pdf + SOLID_ANGLE_PDF));
        misMean += lightValue / (lightSample.Pdf + SOLID_ANGLE_PDF);
    }
    Records[offset + LUDUS_FIBER_PARITY_FIBER_MEAN_WORD] = float4(fiberMean / LUDUS_FIBER_PARITY_ANGULAR_SAMPLES, 0);
    Records[offset + LUDUS_FIBER_PARITY_LIGHT_MEAN_WORD] = float4(lightMean / LUDUS_FIBER_PARITY_ANGULAR_SAMPLES, 0);
    Records[offset + LUDUS_FIBER_PARITY_MIS_MEAN_WORD] = float4(misMean / LUDUS_FIBER_PARITY_ANGULAR_SAMPLES, 0);
}

[shader("compute")][numthreads(LUDUS_FIBER_PARITY_THREADS, 1, 1)] void
ComputeMain(uint3 invocation : SV_DispatchThreadID) {
    uint offset = invocation.x * LUDUS_FIBER_PARITY_WORDS;
    float4 material = Records[offset + LUDUS_FIBER_PARITY_MATERIAL_WORD];
    float4 optics = Records[offset + LUDUS_FIBER_PARITY_OPTICS_WORD];
    float3 viewTangent = Records[offset + LUDUS_FIBER_PARITY_VIEW_WORD].xyz;
    float3 lightTangent = Records[offset + LUDUS_FIBER_PARITY_LIGHT_WORD].xyz;
    ReferenceFiberParameters parameters;
    parameters.Absorption = material.xyz;
    parameters.Index = material.w;
    parameters.Variance = optics.x;
    parameters.AzimuthalScale = optics.y;
    parameters.TiltRadians = optics.z;
    ReferenceFiberEvaluation evaluation = EvaluateReferenceFiber(parameters, optics.w, viewTangent, lightTangent);
    ReferenceFiberSample sample =
        SampleReferenceFiber(parameters, optics.w, viewTangent, Records[offset + LUDUS_FIBER_PARITY_DRAWS_WORD]);
    Records[offset + LUDUS_FIBER_PARITY_EVALUATION_WORD] = float4(evaluation.Value, evaluation.Pdf);
    for (uint i = 0; i < LUDUS_FIBER_LOBE_COUNT; ++i)
    {
        Records[offset + LUDUS_FIBER_PARITY_LOBES_WORD + i] = float4(evaluation.Lobes[i], 0);
    }
    Records[offset + LUDUS_FIBER_PARITY_SAMPLE_WORD] = float4(sample.DirectionTangent, sample.Pdf);
    Records[offset + LUDUS_FIBER_PARITY_WEIGHT_WORD] = float4(sample.Weight, 0);
    float4 angularFixture = Records[offset + LUDUS_FIBER_PARITY_ANGULAR_WORD];
    IntegrateAngularFixture(parameters, angularFixture.z, float3(angularFixture.xy, 0), invocation.x, offset);
    uint scenario = (invocation.x / LUDUS_FIBER_BUNDLE_PIXELS) % LUDUS_FIBER_BUNDLE_SCENARIOS;
    uint pixel = invocation.x % LUDUS_FIBER_BUNDLE_PIXELS;
    FiberBundleCapture capture = RenderFiberBundle(scenario, pixel, invocation.x);
    Records[offset + LUDUS_FIBER_PARITY_BUNDLE_WORD] = float4(capture.Radiance, 0);
    Records[offset + LUDUS_FIBER_PARITY_CROSS_STRAND_WORD] = float4(capture.CrossStrand, 0);
    if (invocation.x < LUDUS_FIBER_BUNDLE_CYLINDER_PROBES)
        Records[offset + LUDUS_FIBER_PARITY_CYLINDER_WORD] = ReadFiberBundleCylinderProbe(invocation.x);
}
