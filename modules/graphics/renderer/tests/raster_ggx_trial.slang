#include "math.slang"

#if LUDUS_RASTER_GGX_TRIAL != 0
#    define LUDUS_GGX_ALBEDO_TABLE_BINDING 0
#    include "ggx_albedo_table.slang"
#endif

struct TrialVarying
{
    float4 PositionClip : SV_Position;
    float2 MaterialCoordinates : TEXCOORD0;
};

[shader("vertex")] TrialVarying VertexMain(uint vertexIndex : SV_VertexID) {
    TrialVarying result;
    const float2 corner = float2((vertexIndex << 1) & 2, vertexIndex & 2);
    result.PositionClip = float4(corner * 2 - 1, 0, 1);
    result.MaterialCoordinates = corner;
    return result;
}

float ComputeFifthPower(float value)
{
    const float squared = value * value;
    return squared * squared * value;
}

[shader("fragment")] float4 FragmentMain(in TrialVarying input) : SV_Target0
{
    static const float MINIMUM_ROUGHNESS = 0.06;
    static const float MINIMUM_VIEW_COSINE = 0.00436331;
    static const float LIGHT_COSINE = 0.70710678;
    static const float MINIMUM_SMITH_DENOMINATOR = 1e-6;
    const float roughness = lerp(MINIMUM_ROUGHNESS, 1, saturate(input.MaterialCoordinates.x));
    const float cosineView = lerp(MINIMUM_VIEW_COSINE, 1, saturate(input.MaterialCoordinates.y));
    const float alpha = roughness * roughness;
    const float squaredAlpha = alpha * alpha;
    const float3 viewWorld = float3(sqrt(1 - cosineView * cosineView), 0, cosineView);
    const float3 lightWorld = float3(-LIGHT_COSINE, 0, LIGHT_COSINE);
    const float3 halfWorld = normalize(viewWorld + lightWorld);
    static const float3 COLORED_REFLECTANCE = float3(0.95, 0.65, 0.24);
    const float denominator = dot(halfWorld.xy, halfWorld.xy) + squaredAlpha * halfWorld.z * halfWorld.z;
    const float distribution = squaredAlpha / (PI * denominator * denominator);
    const float lambdaView = sqrt(cosineView * cosineView * (1 - squaredAlpha) + squaredAlpha);
    const float lambdaLight = sqrt(LIGHT_COSINE * LIGHT_COSINE * (1 - squaredAlpha) + squaredAlpha);
    const float visibility = 0.5 / max(LIGHT_COSINE * lambdaView + cosineView * lambdaLight, MINIMUM_SMITH_DENOMINATOR);
    const float3 fresnel =
        COLORED_REFLECTANCE + (1 - COLORED_REFLECTANCE) * ComputeFifthPower(1 - saturate(dot(viewWorld, halfWorld)));
    float3 radiance = fresnel * (distribution * visibility * LIGHT_COSINE);
#if LUDUS_RASTER_GGX_TRIAL != 0
    // Kulla and Conty, Revisiting Physically Based Shading at Imageworks, SIGGRAPH 2017, slides 9–14 and revised
    // appendix. Use the reciprocal term for one directional light and a cosine term for a broad light. The
    // broad term receives a precomputed projected irradiance; timing excludes integration of either light source.
    // https://blog.selfshadow.com/publications/s2017-shading-course/imageworks/s2017_pbs_imageworks_slides_v2.pdf
    static const float BROAD_IRRADIANCE = 0.25;
    static const float SCHLICK_COSINE_AVERAGE_DIVISOR = 21;
    const float averageDeficit = LookupGgxAverageDeficit(alpha);
    if (averageDeficit > LUDUS_GGX_MINIMUM_AVERAGE_DEFICIT)
    {
        const float viewDeficit = 1 - LookupGgxDirectionalAlbedo(alpha, cosineView);
        const float lightDeficit = 1 - LookupGgxDirectionalAlbedo(alpha, LIGHT_COSINE);
        const float3 averageFresnel = COLORED_REFLECTANCE + (1 - COLORED_REFLECTANCE) / SCHLICK_COSINE_AVERAGE_DIVISOR;
        const float3 albedo = viewDeficit * averageFresnel * averageFresnel * (1 - averageDeficit) /
                              (1 - averageFresnel * averageDeficit);
        radiance += albedo * ((LIGHT_COSINE * lightDeficit / averageDeficit + BROAD_IRRADIANCE) / PI);
    }
#endif
    return float4(radiance, 1);
}
