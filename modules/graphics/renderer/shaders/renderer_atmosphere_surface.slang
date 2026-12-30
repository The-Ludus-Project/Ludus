// Generated from renderer_atmosphere_surface.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Included only by the renderer-owned atmospheric deferred resolve. The three
// sampled slots hold the atmosphere tables after G-buffer material evaluation.
// The local up and height of positionWorld, which a resolve usually rebuilds from depth. Rounding scatters the heights
// of a floor at the ground over both sides of it, so a height at most the ground tolerance below zero is zero. A
// height that stays negative is under the ground, which blocks the light.
// The cloud layer's transmittance from positionWorld toward a distant body (unit lightWorld; the Moon when isMoon,
// else the Sun). The body the view's cloud shadow map follows (CloudLayerParameters::ShadowWorld) reads the map
// (SampleCloudShadowMap) in the transmittance table's texture, which the atmosphere's table passes draw from the same
// layer before this resolve; the other takes the map's mean-cover estimate. The layer frame is anchored at the view's
// camera.
// The matched direct light of the Atmosphere's Sun or Moon (isMoon) at positionWorld: its illuminance above the air
// along unit lightWorld, through the air (transmittance table, zero below the horizon or under the ground) and through
// the cloud layer.
// Geometric shadowing stays with the light's shadow map, so each visibility term applies once to this one light.
// What every environment direction of a pixel shares: the cloud layer's environment terms and the solar
// illuminance reaching it through the air down to its middle height. Prepare it once and sample many directions.
// The environment's radiance from directionWorld: the clear sky from the sky-view table, composed with the cloud
// layer the direction crosses (EvaluateCloudLayerEnvironment). Diffuse sky light, the sky visibility pass and
// specular reflections all read it, so an overcast lights surfaces with its grey base instead of the blue sky it
// hides. Without a layer the sky is returned unchanged.
// Compose the clear sky's radiance toward directionWorld with the cloud layer that direction crosses.
// Quadrature samples of the environment integrals, successive azimuths a golden angle apart.
// The shared atmospheric lighting environment (renderer_atmosphere_layout.h, LUDUS_ATMOSPHERE_ENVIRONMENT_WIDTH; ADR
// 0030). Its columns measure azimuth in MakeAtmosphereSampleBasis(upWorld), a frame fixed by the observer's radial up
// alone, so turning the camera keeps every texel; its rows repeat the sky table's elevations on each side of the
// geometric horizon at the observer's height.
// One texel of the environment: SampleAtmosphereEnvironment's disk-free sky and cloud radiance toward the texel's
// direction. The sky table is read at the texel's own row on its own side of the horizon, so the horizon rows keep
// the table's ground and sky limits instead of whichever side the rounded direction falls on.
// The environment's radiance toward unit directionWorld: the inverse of the texel mapping above, filtered on the
// direction's side of the horizon. upWorld and height are the generation's observer; scale is the irradiance scale
// its texels were divided by (GetSkyVisibilityIrradianceScale of a view with its illuminance).
// The validation probe's direction of index (renderer_atmosphere_layout.h, LUDUS_ATMOSPHERE_ENVIRONMENT_PROBE_ROWS):
// rows of azimuths from the Sun's, by elevation from the geometric horizon, lowest first.
// Split-sum GGX environment specular: half vectors sampled about the reflection axis, normalized by projected weight.
// Sky irradiance where the sky visibility maps say the receiver sees the sky. Each fixed direction carries an equal
// solid angle, so the sum over them integrates the upper hemisphere with continuous cosine weights: unlike the
// quadrature about the normal above, no sample jumps across the horizon as normals vary, which drew stepped bands
// and lines on curved and normal-mapped surfaces. Below the horizon the sky table's ground half is integrated as one
// radiance over the projected solid angle, scaled by how open the receiver is. visibleRadiance and ground come from
// the sky visibility pass (renderer_lit.slang, EvaluateSkyVisibility).
// At maximum roughness the GGX distribution is constant. Use the cosine-weighted mean of the visible
// hemisphere for that broad lobe. Scaling a separate sky lookup by scalar visibility lets an open patch
// overhead tint a rough wall with a blocked horizon. The irradiance already includes directional visibility
// and ground, so only the narrower reflection needs the lobe visibility. Blend by squared GGX alpha to
// retain the directional reflection for polished surfaces.
// Reduced-resolution sky lighting (render-graph-authoring.md, "Sky visibility"). An Atmosphere-lit view evaluates its
// sky visibility once per SKY_VISIBILITY_RESOLUTION_DIVISOR x SKY_VISIBILITY_RESOLUTION_DIVISOR block of pixels, at
// the block's first pixel (renderer_deferred_lighting.lusl, DeferredSkyVisibilityMain), and stores the visible sky
// irradiance in RGB and the reflection lobe's visibility in alpha. The irradiance is proportional to the illuminance
// at the top of the atmosphere, which can exceed the half-float range, so the target holds it divided by this scale.
// Alpha holds the lobe visibility plus SKY_VISIBILITY_COVERED_ALPHA: the pass clears the target to zero, so a texel
// below half of it marks a pixel the G-buffer does not cover.
// The four target texels around a pixel are weighted bilinearly, but never below this share, so a pixel whose nearest
// texels lie on another surface can still use a farther one on its own.
// A texel counts as the same surface while its pixel's position stays this close to the pixel's tangent plane, as a
// fraction of the distance between the two positions (the sine of the angle the offset makes with the plane, here 30
// degrees). Interpolated shading normals tilt away from a coarse mesh's facets, so a tighter bound rejected the
// neighbours of most terrain pixels; across a silhouette the offset runs nearly along the view ray and still fails.
// Cosine-power exponent of the normal similarity: about a 30 degree difference halves a texel's weight.
// Positions this close together, in metres, are the same point; a pixel always lies on its own surface.
// Largest disagreement between the texels a pixel interpolates: the spread of their irradiance luminance relative to
// the brightest, or of their lobe visibility. Beyond it the texels straddle an edge in the sky visibility itself, such
// as the floor at a roof's edge, which the G-buffer guide cannot see, so the pixel evaluates its own.
// Rec. 709 luminance of linear RGB, which compares the texels' irradiance.
// Largest finite value of the target's half-float channels, above every texel it stores.
// Joint bilateral upsampling of the reduced-resolution sky lighting, after Johannes Kopf, Michael F. Cohen, Dani
// Lischinski and Matt Uyttendaele, "Joint Bilateral Upsampling", ACM Transactions on Graphics 26(3), SIGGRAPH 2007,
// https://doi.org/10.1145/1276377.1276497: the low-resolution solution is interpolated with bilinear weights times a
// range term from the full-resolution guide, here the G-buffer's position and normal. Thanks to the authors. Returns
// the weighted irradiance (RGB, scaled back to scene-linear units) and lobe visibility (A) of the full-resolution
// pixel at positionPixel, and the total weight in outWeight: zero when no texel lies on the pixel's surface or the
// texels straddle an edge in the sky visibility (SKY_VISIBILITY_MAXIMUM_CONTRAST), and the caller then evaluates the
// pixel's sky visibility itself.
// In daylight a short ray through nearly level clear air sees slowly varying density and sunlight.
// Bound the altitude excursion by the radial displacement plus the curvature of a grazing ray.
// Retain the full quadrature near the solar terminator, across cloud shade and for long or steep rays.
// The clear-air view segment from the camera to positionWorld: its transmittance and the radiance it scatters toward
// the camera. Outside the shell the segment is empty (transmittance one, nothing scattered).
// Share the clear-air integration across the surface and both cloud paths. Inlining all three copies puts the
// wrapped SPIR-V fragment over the graph stage budget. DXC requires this vector signature to be inlined.
// Composes one cloud segment along the view segment: the air in front of the cloud's entry, then the cloud, then the
// rest of the segment composed so far, which keeps the composition affine in the surface radiance (ComposeCloudLayer).
// The view segment from the camera to positionWorld, through the clear air, the optional cloud layer and the optional
// voxel cloud. A surface's radiance L reaches the camera as L * outTransmittance + outInscattered. Each cloud sits
// between the air in front of its entry and the rest of the segment (ComposeAtmosphereCloudSegment); the voxel cloud
// is composed in front of the layer. The skin resolves omit the voxel cloud: its march is too large for the Metal
// compiler service on that recipe, like the exact cloud shadow march.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
int LudusRendererAtmosphereSurfaceWrap0(int a, int b)
{
    __target_switch
    {
    case metal:
        return asint(asuint(a) - asuint(b));
    default:
        return a - b;
    }
}
int2 LudusRendererAtmosphereSurfaceWrap1(int2 a, int b)
{
    __target_switch
    {
    case metal:
        return asint(asuint(a) - asuint(b));
    default:
        return a - b;
    }
}
int LudusRendererAtmosphereSurfaceWrap2(int a, int b)
{
    __target_switch
    {
    case metal:
        return asint(asuint(a) + asuint(b));
    default:
        return a + b;
    }
}
int LudusRendererAtmosphereSurfaceWrap3(int a, int b)
#if defined(LUDUS_DEFERRED_SKY_VISIBILITY_INPUT) && LUDUS_DEFERRED_SKY_VISIBILITY_INPUT != 0
{
    __target_switch
    {
    case metal:
        return asint(asuint(a) * asuint(b));
    default:
        return a * b;
    }
}
int2 LudusRendererAtmosphereSurfaceWrap4(int2 a, int b)
{
    __target_switch
    {
    case metal:
        return asint(asuint(a) + asuint(b));
    default:
        return a + b;
    }
}
void LudusRendererAtmosphereSurfaceWrap5(inout int target)
{
    __target_switch
    {
    case metal:
        target = asint(asuint(target) + 1u);
        return;
    default:
        target = target + 1;
        return;
    }
}
int2 LudusRendererAtmosphereSurfaceWrap6(int2 a, int2 b)
{
    __target_switch
    {
    case metal:
        return asint(asuint(a) + asuint(b));
    default:
        return a + b;
    }
}
int2 LudusRendererAtmosphereSurfaceWrap7(int2 a, int b)
#endif
{
    __target_switch
    {
    case metal:
        return asint(asuint(a) * asuint(b));
    default:
        return a * b;
    }
}
#line 6 "renderer_atmosphere_surface.lusl"
static const uint ATMOSPHERE_CLIP_ROWS = 4u;
static const uint SURFACE_CLOUD_LAYER_UNIFORM_ROWS = 37u;
static const uint SURFACE_CLOUD_MAP_CELLS = 9u;
static const uint SURFACE_AURORA_LAYER_UNIFORM_ROWS = 2u;
static const uint SURFACE_VOXEL_CLOUD_UNIFORM_ROWS = 5u;
#line 168 "renderer_atmosphere_surface.lusl"
struct AtmosphereLocalFrame
{
    float3 UpWorld;
    float Height;
};
#line 177 "renderer_atmosphere_surface.lusl"
AtmosphereLocalFrame GetAtmosphereLocalFrame(float3 positionWorld)
{
    float GROUND_TOLERANCE_KILOMETRES = 0.5f * ATMOSPHERE_KILOMETRES_PER_METRE;
#line 181 "renderer_atmosphere_surface.lusl"
    float3 offsetWorld = (positionWorld - deferredView.AtmosphereCameraWorld.xyz) * ATMOSPHERE_KILOMETRES_PER_METRE;
    float height = deferredView.AtmosphereRadialUpWorld.w;
    float radius = GROUND_RADIUS + height;
    float3 radiusWorld = (deferredView.AtmosphereRadialUpWorld.xyz * radius) + offsetWorld;
    float localRadius = length(radiusWorld);
    AtmosphereLocalFrame frame;
    frame.UpWorld = radiusWorld / max(localRadius, DIRECTION_EPSILON);
    frame.Height = height + (dot(offsetWorld, ((2.0f * radius) * deferredView.AtmosphereRadialUpWorld.xyz) + offsetWorld) / (localRadius + radius));
#line 190 "renderer_atmosphere_surface.lusl"
    if ((frame.Height < 0.0f) && (frame.Height >= (-GROUND_TOLERANCE_KILOMETRES)))
    {
        frame.Height = 0.0f;
    }
    return frame;
}
#line 202 "renderer_atmosphere_surface.lusl"
float EvaluateAtmosphereCloudTransmittance(float3 positionWorld, float3 lightWorld, bool isMoon)
{
    CloudLayerParameters cloud = UnpackCloudLayer(deferredView.AtmosphereCloudLayer);
    if (cloud.AxisXWorld.w <= 0.0f)
    {
        return 1.0f;
    }
    float3 positionLocal = cloud.CameraLocal.xyz + ToCloudLayerLocal(cloud, positionWorld - deferredView.AtmosphereCameraWorld.xyz);
#line 211 "renderer_atmosphere_surface.lusl"
    float3 lightLocal = ToCloudLayerLocal(cloud, lightWorld);
#if defined(LUDUS_DEFERRED_SKIN) && LUDUS_DEFERRED_SKIN != 0
#line 215 "renderer_atmosphere_surface.lusl"
    return ComputeCloudLayerSunTransmittance(cloud, positionLocal, lightLocal);
#else
#line 217 "renderer_atmosphere_surface.lusl"
    bool hasMap = (cloud.ShadowWorld.w > 0.0f) == isMoon;
    return SampleCloudShadowMap(atmosphereTransmittanceTexture, cloud, positionLocal, lightLocal, hasMap);
#endif
}
#line 226 "renderer_atmosphere_surface.lusl"
float3 EvaluateAtmosphereDirectLight(float3 positionWorld, float3 lightWorld, float3 illuminance, bool isMoon)
{
    AtmosphereLocalFrame frame = GetAtmosphereLocalFrame(positionWorld);
    float lightCosine = clamp(dot(frame.UpWorld, lightWorld), (-1.0f), 1.0f);
    if ((frame.Height < 0.0f) || (lightCosine < ComputeHorizonCosine(frame.Height)))
    {
        return float3(0.0f);
    }
    if (frame.Height > SHELL_HEIGHT)
    {
        float radius = GROUND_RADIUS + frame.Height;
        float impactSquared = (radius * radius) * saturate(1.0f - (lightCosine * lightCosine));
        if ((lightCosine >= 0.0f) || (impactSquared >= (TOP_RADIUS * TOP_RADIUS)))
        {
            return illuminance * EvaluateAtmosphereCloudTransmittance(positionWorld, lightWorld, isMoon);
        }
        lightCosine = -sqrt(saturate(1.0f - (impactSquared / (TOP_RADIUS * TOP_RADIUS))));
        frame.Height = SHELL_HEIGHT;
    }
    return (illuminance * SampleTransmittance(atmosphereTransmittanceTexture, frame.Height, lightCosine)) * EvaluateAtmosphereCloudTransmittance(positionWorld, lightWorld, isMoon);
}
#line 251 "renderer_atmosphere_surface.lusl"
struct AtmosphereEnvironment
{
    CloudLayerEnvironment Cloud;
    float3 CloudUpWorld;
    float3 SolarAtCloud;
};
#line 258 "renderer_atmosphere_surface.lusl"
AtmosphereEnvironment PrepareAtmosphereEnvironment()
{
    AtmosphereEnvironment environment;
    CloudLayerParameters cloud = UnpackCloudLayer(deferredView.AtmosphereCloudLayer);
    float sunCosine = clamp(dot(cloud.UpWorld.xyz, deferredView.AtmosphereSunWorld.xyz), (-1.0f), 1.0f);
    environment.Cloud = PrepareCloudLayerEnvironment(cloud, sunCosine);
    environment.CloudUpWorld = cloud.UpWorld.xyz;
    environment.SolarAtCloud = float3(0.0f);
    float HALF = 0.5f;
    float layerHeight = (HALF * (cloud.UpWorld.w + cloud.AxisZWorld.w)) * ATMOSPHERE_KILOMETRES_PER_METRE;
    if ((environment.Cloud.Cover > 0.0f) && (sunCosine >= ComputeHorizonCosine(layerHeight)))
    {
        environment.SolarAtCloud = deferredView.AtmosphereIlluminance.rgb * SampleTransmittance(atmosphereTransmittanceTexture, layerHeight, sunCosine);
    }
#line 273 "renderer_atmosphere_surface.lusl"
    return environment;
}
#line 281 "renderer_atmosphere_surface.lusl"
float3 ComposeAtmosphereEnvironmentCloud(float3 sky, float3 directionWorld, AtmosphereEnvironment environment)
{
    if (environment.Cloud.Cover <= 0.0f)
    {
        return sky;
    }
    float radiance;
    float transmittance = EvaluateCloudLayerEnvironment(environment.Cloud, dot(directionWorld, environment.CloudUpWorld), radiance);
#line 290 "renderer_atmosphere_surface.lusl"
    return (sky * transmittance) + (environment.SolarAtCloud * radiance);
}
#line 293 "renderer_atmosphere_surface.lusl"
float3 SamplePreparedAtmosphereEnvironment(float3 directionWorld, AtmosphereEnvironment environment)
{
    float3 sky = deferredView.AtmosphereIlluminance.rgb * SampleAtmosphereSky(atmosphereSkyTexture, directionWorld, deferredView.AtmosphereRadialUpWorld.xyz, deferredView.AtmosphereSunWorld.xyz, deferredView.AtmosphereRadialUpWorld.w);
#line 300 "renderer_atmosphere_surface.lusl"
    CloudLayerParameters cloud = UnpackCloudLayer(deferredView.AtmosphereCloudLayer);
    if (cloud.MoonWorld.w > 0.0f)
    {
        sky += cloud.LunarIlluminance.xyz * SampleAtmosphereSkyRegion(atmosphereSkyTexture, directionWorld, deferredView.AtmosphereRadialUpWorld.xyz, cloud.MoonWorld.xyz, deferredView.AtmosphereRadialUpWorld.w, LUNAR_SKY_ROW);
    }
#line 310 "renderer_atmosphere_surface.lusl"
    return ComposeAtmosphereEnvironmentCloud(sky, directionWorld, environment);
}
#line 313 "renderer_atmosphere_surface.lusl"
float3 SampleAtmosphereEnvironment(float3 directionWorld)
{
    return SamplePreparedAtmosphereEnvironment(directionWorld, PrepareAtmosphereEnvironment());
}
#line 319 "renderer_atmosphere_surface.lusl"
static const uint ATMOSPHERE_ENVIRONMENT_SAMPLES = 12u;
static const float ATMOSPHERE_ENVIRONMENT_GOLDEN_ANGLE = 2.39996323f;
struct AtmosphereSampleBasis
{
    float3 AxisWorld;
    float3 TangentWorld;
    float3 BitangentWorld;
};
#line 328 "renderer_atmosphere_surface.lusl"
AtmosphereSampleBasis MakeAtmosphereSampleBasis(float3 axisWorld)
{
    float BASIS_THRESHOLD = 0.99f;
    float3 referenceWorld = (abs(axisWorld.y) < BASIS_THRESHOLD) ? float3(0.0f, 1.0f, 0.0f) : float3(1.0f, 0.0f, 0.0f);
    AtmosphereSampleBasis basis;
    basis.AxisWorld = axisWorld;
    basis.TangentWorld = normalize(cross(referenceWorld, axisWorld));
    basis.BitangentWorld = cross(axisWorld, basis.TangentWorld);
    return basis;
}
#line 339 "renderer_atmosphere_surface.lusl"
float3 OrientAtmosphereSample(AtmosphereSampleBasis basis, float cosine, float azimuth)
{
    float sine = sqrt(saturate(1.0f - (cosine * cosine)));
    return (cosine * basis.AxisWorld) + (sine * ((cos(azimuth) * basis.TangentWorld) + (sin(azimuth) * basis.BitangentWorld)));
}
#line 349 "renderer_atmosphere_surface.lusl"
static const int2 ATMOSPHERE_ENVIRONMENT_REGION_SIZE = int2(257, int(SKY_HALF_HEIGHT));
static const float ATMOSPHERE_ENVIRONMENT_TURN = 2.0f * PI;
#line 355 "renderer_atmosphere_surface.lusl"
float3 EvaluateAtmosphereEnvironmentTexel(int2 texel)
{
    float3 upWorld = deferredView.AtmosphereRadialUpWorld.xyz;
    float height = deferredView.AtmosphereRadialUpWorld.w;
    bool isGround = texel.y >= int(SKY_HALF_HEIGHT);
    float2 coordinates = float2(int2(texel.x, LudusRendererAtmosphereSurfaceWrap0(texel.y, (isGround == true) ? int(SKY_HALF_HEIGHT) : 0))) / float2(LudusRendererAtmosphereSurfaceWrap1(ATMOSPHERE_ENVIRONMENT_REGION_SIZE, 1));
#line 362 "renderer_atmosphere_surface.lusl"
    float zenithCosine = lerp(ComputeHorizonCosine(height), (isGround == true) ? (-1.0f) : 1.0f, coordinates.y * coordinates.y);
    float3 directionWorld = OrientAtmosphereSample(MakeAtmosphereSampleBasis(upWorld), zenithCosine, ATMOSPHERE_ENVIRONMENT_TURN * coordinates.x);
#line 366 "renderer_atmosphere_surface.lusl"
    float azimuth = GetAtmosphereSkyAzimuth(directionWorld, upWorld, deferredView.AtmosphereSunWorld.xyz);
    float3 sky = deferredView.AtmosphereIlluminance.rgb * SampleAtmosphereRegion(atmosphereSkyTexture, float2(azimuth, coordinates.y), SKY_REGION_SIZE, (isGround == true) ? int(SKY_HALF_HEIGHT) : 0);
#line 371 "renderer_atmosphere_surface.lusl"
    CloudLayerParameters cloud = UnpackCloudLayer(deferredView.AtmosphereCloudLayer);
    if (cloud.MoonWorld.w > 0.0f)
    {
        float lunarAzimuth = GetAtmosphereSkyAzimuth(directionWorld, upWorld, cloud.MoonWorld.xyz);
        int row = LudusRendererAtmosphereSurfaceWrap2(LUNAR_SKY_ROW, (isGround == true) ? int(SKY_HALF_HEIGHT) : 0);
        sky += cloud.LunarIlluminance.xyz * SampleAtmosphereRegion(atmosphereSkyTexture, float2(lunarAzimuth, coordinates.y), SKY_REGION_SIZE, row);
    }
#line 381 "renderer_atmosphere_surface.lusl"
    return ComposeAtmosphereEnvironmentCloud(sky, directionWorld, PrepareAtmosphereEnvironment());
}
#line 387 "renderer_atmosphere_surface.lusl"
float3 SampleAtmosphereLightingEnvironment(Texture2D<float4> environment, float3 directionWorld, float3 upWorld, float height, float scale)
{
#line 393 "renderer_atmosphere_surface.lusl"
    float zenithCosine = clamp(dot(directionWorld, upWorld), (-1.0f), 1.0f);
    float horizon = ComputeHorizonCosine(height);
    bool isGround = zenithCosine < horizon;
    float range = (isGround == true) ? (horizon + 1.0f) : (1.0f - horizon);
    float ordinate = sqrt(saturate(abs(zenithCosine - horizon) / range));
#line 400 "renderer_atmosphere_surface.lusl"
    AtmosphereSampleBasis basis = MakeAtmosphereSampleBasis(upWorld);
    float3 horizontalWorld = directionWorld - (zenithCosine * upWorld);
    float horizontalLength = length(horizontalWorld);
    float angle = (horizontalLength > DIRECTION_EPSILON) ? acos(clamp(dot(horizontalWorld, basis.TangentWorld) / horizontalLength, (-1.0f), 1.0f)) : 0.0f;
#line 406 "renderer_atmosphere_surface.lusl"
    float azimuth = (dot(horizontalWorld, basis.BitangentWorld) < 0.0f) ? (ATMOSPHERE_ENVIRONMENT_TURN - angle) : angle;
    return scale * SampleAtmosphereRegion(environment, float2(azimuth / ATMOSPHERE_ENVIRONMENT_TURN, ordinate), ATMOSPHERE_ENVIRONMENT_REGION_SIZE, (isGround == true) ? int(SKY_HALF_HEIGHT) : 0);
}
#line 415 "renderer_atmosphere_surface.lusl"
float3 GetAtmosphereEnvironmentProbeDirection(int index)
{
    int ELEVATIONS_PER_SIDE = 4;
    float3 upWorld = deferredView.AtmosphereRadialUpWorld.xyz;
    int elevation = index / 8;
    int azimuth = LudusRendererAtmosphereSurfaceWrap0(index, LudusRendererAtmosphereSurfaceWrap3(elevation, 8));
    bool isBelow = elevation < ELEVATIONS_PER_SIDE;
    int power = (isBelow == true) ? LudusRendererAtmosphereSurfaceWrap0(3, elevation) : LudusRendererAtmosphereSurfaceWrap0(elevation, ELEVATIONS_PER_SIDE);
    float degrees = 0.25f * pow(6.0f, float(power));
#line 425 "renderer_atmosphere_surface.lusl"
    float horizonAngle = acos(ComputeHorizonCosine(deferredView.AtmosphereRadialUpWorld.w));
    float zenithAngle = clamp(horizonAngle + (DEGREES_TO_RADIANS * ((isBelow == true) ? degrees : (-degrees))), 0.0f, PI);
    AtmosphereSampleBasis basis = MakeAtmosphereSampleBasis(upWorld);
    float3 sunWorld = deferredView.AtmosphereSunWorld.xyz;
    float sunAzimuth = atan2(dot(sunWorld, basis.BitangentWorld), dot(sunWorld, basis.TangentWorld) + DIRECTION_EPSILON);
#line 431 "renderer_atmosphere_surface.lusl"
    float azimuthAngle = (sunAzimuth + (DEGREES_TO_RADIANS * 3.0f)) + ((float(azimuth) * ATMOSPHERE_ENVIRONMENT_TURN) / 8.0f);
#line 433 "renderer_atmosphere_surface.lusl"
    return OrientAtmosphereSample(basis, cos(zenithAngle), azimuthAngle);
}
#line 437 "renderer_atmosphere_surface.lusl"
float3 EvaluateAtmosphereSpecular(float3 normalWorld, float3 viewDirectionWorld, float roughness, float3 f0, float cosineView)
{
#line 443 "renderer_atmosphere_surface.lusl"
    float3 reflectionWorld = reflect(-viewDirectionWorld, normalWorld);
    float3 radiance = float3(0.0f);
    float weightSum = 0.0f;
    float alpha = roughness * roughness;
    AtmosphereEnvironment environment = PrepareAtmosphereEnvironment();
    float alphaSquared = alpha * alpha;
    AtmosphereSampleBasis basis = MakeAtmosphereSampleBasis(reflectionWorld);
    for (uint sampleIndex = 0u; sampleIndex < ATMOSPHERE_ENVIRONMENT_SAMPLES; sampleIndex++)
    {
        float quantile = (float(sampleIndex) + 0.5f) / float(ATMOSPHERE_ENVIRONMENT_SAMPLES);
#line 455 "renderer_atmosphere_surface.lusl"
        if ((quantile * (1.0f + alphaSquared)) >= 1.0f)
        {
            break;
        }
        float azimuth = float(sampleIndex) * ATMOSPHERE_ENVIRONMENT_GOLDEN_ANGLE;
        float halfCosine = sqrt((1.0f - quantile) / (1.0f + ((alphaSquared - 1.0f) * quantile)));
        float3 halfWorld = OrientAtmosphereSample(basis, halfCosine, azimuth);
        float3 specularWorld = reflect(-reflectionWorld, halfWorld);
        float weight = max(dot(reflectionWorld, specularWorld), 0.0f);
        radiance += weight * SamplePreparedAtmosphereEnvironment(specularWorld, environment);
        weightSum += weight;
    }
    float2 dfg = EvaluateEnvironmentDfg(roughness, cosineView);
    return (radiance * ((f0 * dfg.x) + dfg.y)) / max(weightSum, DIRECTION_EPSILON);
}
#line 471 "renderer_atmosphere_surface.lusl"
void EvaluateAtmosphereEnvironment(float3 normalWorld, float3 viewDirectionWorld, float roughness, float3 f0, float cosineView, out float3 outIrradiance, out float3 outSpecular)
{
#line 480 "renderer_atmosphere_surface.lusl"
    float3 irradianceSum = float3(0.0f);
    AtmosphereEnvironment environment = PrepareAtmosphereEnvironment();
    AtmosphereSampleBasis basis = MakeAtmosphereSampleBasis(normalWorld);
    for (uint sampleIndex = 0u; sampleIndex < ATMOSPHERE_ENVIRONMENT_SAMPLES; sampleIndex++)
    {
        float quantile = (float(sampleIndex) + 0.5f) / float(ATMOSPHERE_ENVIRONMENT_SAMPLES);
        float azimuth = float(sampleIndex) * ATMOSPHERE_ENVIRONMENT_GOLDEN_ANGLE;
        irradianceSum += SamplePreparedAtmosphereEnvironment(OrientAtmosphereSample(basis, sqrt(1.0f - quantile), azimuth), environment);
    }
#line 490 "renderer_atmosphere_surface.lusl"
    outIrradiance = irradianceSum * (PI / float(ATMOSPHERE_ENVIRONMENT_SAMPLES));
    outSpecular = EvaluateAtmosphereSpecular(normalWorld, viewDirectionWorld, roughness, f0, cosineView);
}
#line 500 "renderer_atmosphere_surface.lusl"
float3 ComposeVisibleAtmosphereIrradiance(float3 normalWorld, float3 visibleRadiance, float ground)
{
    float3 upWorld = deferredView.AtmosphereRadialUpWorld.xyz;
    return visibleRadiance + (SampleAtmosphereEnvironment(-upWorld) * ((ground * PI) * saturate(0.5f - (0.5f * dot(normalWorld, upWorld)))));
}
#line 512 "renderer_atmosphere_surface.lusl"
float3 EvaluateVisibleAtmosphereSpecular(float3 normalWorld, float3 viewDirectionWorld, float roughness, float3 f0, float cosineView, float3 visibleIrradiance, float specularVisibility)
{
#line 520 "renderer_atmosphere_surface.lusl"
    float2 dfg = EvaluateEnvironmentDfg(roughness, cosineView);
    float3 broad = (visibleIrradiance / PI) * ((f0 * dfg.x) + dfg.y);
    if (roughness >= 1.0f)
    {
        return broad;
    }
    float3 directional = EvaluateAtmosphereSpecular(normalWorld, viewDirectionWorld, roughness, f0, cosineView) * specularVisibility;
#line 528 "renderer_atmosphere_surface.lusl"
    float alpha = roughness * roughness;
    return lerp(directional, broad, alpha * alpha);
}
#line 539 "renderer_atmosphere_surface.lusl"
static const float SKY_VISIBILITY_COVERED_ALPHA = 1.0f;
static const float SKY_VISIBILITY_MINIMUM_IRRADIANCE_SCALE = 1e-6f;
float GetSkyVisibilityIrradianceScale()
{
    CloudLayerParameters cloud = UnpackCloudLayer(deferredView.AtmosphereCloudLayer);
    float3 illuminance = deferredView.AtmosphereIlluminance.rgb;
    if (cloud.MoonWorld.w > 0.0f)
    {
#line 550 "renderer_atmosphere_surface.lusl"
        float NIGHT_SOLAR_SCALE = 1.0f / 16384.0f;
        illuminance = max(illuminance * NIGHT_SOLAR_SCALE, cloud.LunarIlluminance.xyz);
    }
    return max(max(illuminance.r, illuminance.g), max(illuminance.b, SKY_VISIBILITY_MINIMUM_IRRADIANCE_SCALE));
}
#if defined(LUDUS_DEFERRED_SKY_VISIBILITY_INPUT) && LUDUS_DEFERRED_SKY_VISIBILITY_INPUT != 0
#line 559 "renderer_atmosphere_surface.lusl"
static const float SKY_VISIBILITY_MINIMUM_BILINEAR_WEIGHT = 1.0f / 64.0f;
#line 564 "renderer_atmosphere_surface.lusl"
static const float SKY_VISIBILITY_PLANE_SINE_TOLERANCE = 0.5f;
#line 566 "renderer_atmosphere_surface.lusl"
static const float SKY_VISIBILITY_NORMAL_EXPONENT = 8.0f;
#line 568 "renderer_atmosphere_surface.lusl"
static const float SKY_VISIBILITY_SAME_POSITION_METRES = 1e-6f;
#line 572 "renderer_atmosphere_surface.lusl"
static const float SKY_VISIBILITY_MAXIMUM_CONTRAST = 0.1f;
#line 575 "renderer_atmosphere_surface.lusl"
static const float SKY_VISIBILITY_HALF_FLOAT_MAXIMUM = 65504.0f;
static const float3 SKY_VISIBILITY_LUMINANCE_WEIGHTS = float3(0.2126f, 0.7152f, 0.0722f);
static const int SKY_VISIBILITY_UPSAMPLE_TAP_COUNT = 4;
#line 587 "renderer_atmosphere_surface.lusl"
float4 UpsampleSkyVisibility(int2 positionPixel, float3 positionWorld, float3 normalWorld, out float outWeight)
{
    int divisor = int(SKY_VISIBILITY_RESOLUTION_DIVISOR);
    int2 targetPixels = int2(deferredView.TargetSizePixel.xy);
    int2 sampleTexels = LudusRendererAtmosphereSurfaceWrap1(LudusRendererAtmosphereSurfaceWrap4(targetPixels, divisor), 1) / divisor;
#line 593 "renderer_atmosphere_surface.lusl"
    float2 texelPosition = float2(positionPixel) / float(divisor);
    int2 lowerTexel = int2(floor(texelPosition));
    float2 fraction = texelPosition - float2(lowerTexel);
    float4 sum = float4(0.0f);
    float2 lowest = float2(SKY_VISIBILITY_HALF_FLOAT_MAXIMUM, SKY_VISIBILITY_HALF_FLOAT_MAXIMUM);
    float2 highest = float2(0.0f, 0.0f);
    outWeight = 0.0f;
    for (int tap = 0; tap < SKY_VISIBILITY_UPSAMPLE_TAP_COUNT; LudusRendererAtmosphereSurfaceWrap5(tap))
    {
        int2 corner = int2(tap & 1, (tap >> 1) & 1);
        int2 texel = LudusRendererAtmosphereSurfaceWrap6(lowerTexel, corner);
        if (any(texel >= sampleTexels) == true)
        {
            continue;
        }
        float4 encoded = skyVisibilityTexture.Load(int3(texel, 0));
        if (encoded.a < (0.5f * SKY_VISIBILITY_COVERED_ALPHA))
        {
            continue;
        }
        encoded.a -= SKY_VISIBILITY_COVERED_ALPHA;
        int2 representativePixel = min(LudusRendererAtmosphereSurfaceWrap7(texel, divisor), LudusRendererAtmosphereSurfaceWrap1(targetPixels, 1));
        float depth = geometryDepthTexture.Load(int3(representativePixel, 0));
        float2 positionClip = (((float2(representativePixel) + 0.5f) / deferredView.TargetSizePixel.xy) * float2(2.0f, (-2.0f))) + float2((-1.0f), 1.0f);
#line 618 "renderer_atmosphere_surface.lusl"
        float4 positionHomogeneousClip = float4(positionClip, depth, 1.0f);
        float4 positionHomogeneousWorld = float4(dot(deferredView.ClipToWorldRows[0u], positionHomogeneousClip), dot(deferredView.ClipToWorldRows[1u], positionHomogeneousClip), dot(deferredView.ClipToWorldRows[2u], positionHomogeneousClip), dot(deferredView.ClipToWorldRows[3u], positionHomogeneousClip));
#line 623 "renderer_atmosphere_surface.lusl"
        float3 offsetWorld = (positionHomogeneousWorld.xyz / positionHomogeneousWorld.w) - positionWorld;
        float offsetMetres = length(offsetWorld);
        float plane = (offsetMetres > SKY_VISIBILITY_SAME_POSITION_METRES) ? saturate(1.0f - (abs(dot(normalWorld, offsetWorld)) / (offsetMetres * SKY_VISIBILITY_PLANE_SINE_TOLERANCE))) : 1.0f;
#line 629 "renderer_atmosphere_surface.lusl"
        float3 representativeNormal = normalRoughnessTexture.Load(int3(representativePixel, 0)).xyz;
        float normalLengthSquared = dot(representativeNormal, representativeNormal);
        float facing = (normalLengthSquared > 0.0f) ? (dot(normalWorld, representativeNormal) * rsqrt(normalLengthSquared)) : 0.0f;
#line 634 "renderer_atmosphere_surface.lusl"
        float similarity = (facing > 0.0f) ? (plane * pow(facing, SKY_VISIBILITY_NORMAL_EXPONENT)) : 0.0f;
        float2 axisWeight = lerp(1.0f - fraction, fraction, float2(corner));
        float sampleWeight = max(axisWeight.x * axisWeight.y, SKY_VISIBILITY_MINIMUM_BILINEAR_WEIGHT) * similarity;
        sum += sampleWeight * encoded;
        if (sampleWeight > 0.0f)
        {
            float2 measure = float2(dot(encoded.rgb, SKY_VISIBILITY_LUMINANCE_WEIGHTS), encoded.a);
            lowest = min(lowest, measure);
            highest = max(highest, measure);
        }
        outWeight += sampleWeight;
    }
    bool isEdge = ((highest.x - lowest.x) > (SKY_VISIBILITY_MAXIMUM_CONTRAST * highest.x)) || ((highest.y - lowest.y) > SKY_VISIBILITY_MAXIMUM_CONTRAST);
#line 648 "renderer_atmosphere_surface.lusl"
    if ((outWeight <= 0.0f) || (isEdge == true))
    {
        outWeight = 0.0f;
        return float4(0.0f);
    }
    float4 lighting = sum / outWeight;
    lighting.rgb *= GetSkyVisibilityIrradianceScale();
    return lighting;
}
#endif
#line 662 "renderer_atmosphere_surface.lusl"
uint GetAerialStepCount(float distanceKilometres, float zenithCosine, float solarZenithCosine, float cloudCover)
{
    uint FULL_STEPS = 16u;
    uint LOCAL_STEPS = 4u;
    float MINIMUM_DAYLIGHT_COSINE = 0.1f;
    float LOCAL_RANGE_KILOMETRES = 4.0f;
    if (((cloudCover > 0.0f) || (solarZenithCosine < MINIMUM_DAYLIGHT_COSINE)) || (distanceKilometres > LOCAL_RANGE_KILOMETRES))
    {
        return FULL_STEPS;
    }
    float excursion = distanceKilometres * (abs(zenithCosine) + (distanceKilometres / (2.0f * GROUND_RADIUS)));
    if (excursion > AEROSOL_SCALE_HEIGHT)
    {
        return FULL_STEPS;
    }
    return (excursion <= (AEROSOL_SCALE_HEIGHT / float(LOCAL_STEPS))) ? 2u : LOCAL_STEPS;
}
#if defined(LUDUS_DXIL) && LUDUS_DXIL != 0
#line 687 "renderer_atmosphere_surface.lusl"
#else
#line 685 "renderer_atmosphere_surface.lusl"
[noinline]
#endif
void IntegrateClearAtmosphereViewSegment(float3 positionWorld, out float3 outTransmittance, out float3 outInscattered)
{
#line 691 "renderer_atmosphere_surface.lusl"
    outTransmittance = float3(1.0f);
    outInscattered = float3(0.0f);
    float3 originWorld = deferredView.AtmosphereCameraWorld.xyz;
    float3 offsetWorld = positionWorld - originWorld;
    float distanceMetres = length(offsetWorld);
    float3 rayWorld = offsetWorld / max(distanceMetres, DIRECTION_EPSILON);
    if (deferredView.AtmosphereCameraWorld.w > 0.0f)
    {
        rayWorld = -deferredView.EyeWorld.xyz;
        distanceMetres = max(dot(offsetWorld, rayWorld), 0.0f);
        originWorld = positionWorld - (distanceMetres * rayWorld);
    }
    AtmosphereLocalFrame frame = GetAtmosphereLocalFrame(originWorld);
    if (((distanceMetres <= 0.0f) || (frame.Height < 0.0f)) || (frame.Height > SHELL_HEIGHT))
    {
        return;
    }
    float zenithCosine = clamp(dot(rayWorld, frame.UpWorld), (-1.0f), 1.0f);
    float3 sunWorld = deferredView.AtmosphereSunWorld.xyz;
    float solarZenithCosine = clamp(dot(sunWorld, frame.UpWorld), (-1.0f), 1.0f);
    float scatteringCosine = clamp(dot(rayWorld, sunWorld), (-1.0f), 1.0f);
    bool isGroundHit = zenithCosine < ComputeHorizonCosine(frame.Height);
    float exitDistance = (isGroundHit == true) ? GetDistanceToGround(frame.Height, zenithCosine) : GetDistanceToTop(frame.Height, zenithCosine);
#line 715 "renderer_atmosphere_surface.lusl"
    float distance = min(distanceMetres * ATMOSPHERE_KILOMETRES_PER_METRE, exitDistance);
#line 717 "renderer_atmosphere_surface.lusl"
    AtmosphereCloudShade shade = PrepareAtmosphereCloudShade(UnpackCloudLayer(deferredView.AtmosphereCloudLayer), atmosphereTransmittanceTexture, sunWorld);
#line 720 "renderer_atmosphere_surface.lusl"
    uint stepCount = GetAerialStepCount(distance, zenithCosine, solarZenithCosine, shade.Cover);
#line 723 "renderer_atmosphere_surface.lusl"
    AtmosphereSegment segment;
    if (stepCount == 2u)
    {
        segment = IntegrateAtmosphere(atmosphereTransmittanceTexture, atmosphereMultipleTexture, frame.Height, zenithCosine, solarZenithCosine, scatteringCosine, distance, 2u, true);
    }
    else
    {
#line 738 "renderer_atmosphere_surface.lusl"
        segment = IntegrateShadedAtmosphere(atmosphereTransmittanceTexture, atmosphereMultipleTexture, frame.Height, zenithCosine, solarZenithCosine, scatteringCosine, distance, stepCount, true, shade);
    }
#line 749 "renderer_atmosphere_surface.lusl"
    outTransmittance = segment.Transmittance;
    outInscattered = deferredView.AtmosphereIlluminance.rgb * segment.Radiance;
    CloudLayerParameters cloud = UnpackCloudLayer(deferredView.AtmosphereCloudLayer);
    if (cloud.MoonWorld.w > 0.0f)
    {
        AtmosphereCloudShade lunarShade = PrepareAtmosphereCloudShade(cloud, atmosphereTransmittanceTexture, cloud.MoonWorld.xyz);
#line 756 "renderer_atmosphere_surface.lusl"
        outInscattered += cloud.LunarIlluminance.xyz * IntegrateLunarAir(atmosphereTransmittanceTexture, frame.UpWorld, rayWorld, cloud.MoonWorld.xyz, frame.Height, zenithCosine, distance, stepCount, lunarShade);
    }
}
#line 769 "renderer_atmosphere_surface.lusl"
void ComposeAtmosphereCloudSegment(CloudLayerSegment segment, float3 originWorld, float3 rayWorld, inout float3 inoutTransmittance, inout float3 inoutInscattered)
{
#line 775 "renderer_atmosphere_surface.lusl"
    if (segment.ExitMetres <= segment.EntryMetres)
    {
        return;
    }
    float3 airTransmittance;
    float3 airInscattered;
    IntegrateClearAtmosphereViewSegment(originWorld + (rayWorld * segment.EntryMetres), airTransmittance, airInscattered);
    inoutInscattered = (airInscattered + (airTransmittance * segment.Radiance)) + (segment.Transmittance * (inoutInscattered - airInscattered));
#line 784 "renderer_atmosphere_surface.lusl"
    inoutTransmittance *= segment.Transmittance;
}
#line 792 "renderer_atmosphere_surface.lusl"
void IntegrateAtmosphereViewSegment(float3 positionWorld, out float3 outTransmittance, out float3 outInscattered)
{
    IntegrateClearAtmosphereViewSegment(positionWorld, outTransmittance, outInscattered);
    CloudLayerParameters cloud = UnpackCloudLayer(deferredView.AtmosphereCloudLayer);
    AuroraLayerParameters aurora = UnpackAuroraLayer(deferredView.AtmosphereAuroraLayer);
#if defined(LUDUS_DEFERRED_SKIN) && LUDUS_DEFERRED_SKIN != 0
#line 798 "renderer_atmosphere_surface.lusl"
    bool hasVoxelCloud = false;
#else
#line 800 "renderer_atmosphere_surface.lusl"
    VoxelCloudParameters voxelCloud = UnpackVoxelCloud(deferredView.AtmosphereVoxelCloud);
    bool hasVoxelCloud = voxelCloud.AxisXWorld.w > 0.0f;
#endif
#line 803 "renderer_atmosphere_surface.lusl"
    if ((((cloud.AxisXWorld.w <= 0.0f) && (aurora.AxisXWorld.w <= 0.0f)) && (hasVoxelCloud == false)) && (HasFog(cloud) == false))
    {
        return;
    }
    float3 originWorld = deferredView.AtmosphereCameraWorld.xyz;
    float3 offsetWorld = positionWorld - originWorld;
    float distanceMetres = length(offsetWorld);
    float3 rayWorld = offsetWorld / max(distanceMetres, DIRECTION_EPSILON);
    float3 upWorld = deferredView.AtmosphereRadialUpWorld.xyz;
    float3 sunWorld = deferredView.AtmosphereSunWorld.xyz;
    if ((aurora.AxisXWorld.w > 0.0f) && (distanceMetres > 0.0f))
    {
        float height = deferredView.AtmosphereRadialUpWorld.w;
        float3 emission = IntegrateAuroraLayer(aurora, upWorld, rayWorld, height, distanceMetres * ATMOSPHERE_KILOMETRES_PER_METRE);
#line 818 "renderer_atmosphere_surface.lusl"
        if (any(emission > float3(0.0f)) == true)
        {
            outInscattered += emission * SampleTransmittance(atmosphereTransmittanceTexture, height, dot(upWorld, rayWorld));
        }
    }
#line 824 "renderer_atmosphere_surface.lusl"
    if (cloud.AxisXWorld.w > 0.0f)
    {
#line 828 "renderer_atmosphere_surface.lusl"
        [loop]
        for (uint order = 0u; order < CLOUD_LAYER_PIECES; order++)
        {
#line 830 "renderer_atmosphere_surface.lusl"
            CloudLayerSegment segment = IntegrateCloudLayerPiece(atmosphereTransmittanceTexture, atmosphereSkyTexture, cloud, rayWorld, upWorld, sunWorld, deferredView.AtmosphereIlluminance.rgb, deferredView.AtmosphereRadialUpWorld.w, clamp(dot(rayWorld, upWorld), (-1.0f), 1.0f), clamp(dot(sunWorld, upWorld), (-1.0f), 1.0f), distanceMetres, (CLOUD_LAYER_PIECES - 1u) - order);
#line 842 "renderer_atmosphere_surface.lusl"
            ComposeAtmosphereCloudSegment(segment, originWorld, rayWorld, outTransmittance, outInscattered);
        }
    }
    if (HasFog(cloud) == true)
    {
        float height = deferredView.AtmosphereRadialUpWorld.w;
        float cosine = clamp(dot(rayWorld, upWorld), (-1.0f), 1.0f);
        float boundary = (cosine < ComputeHorizonCosine(height)) ? GetDistanceToGround(height, cosine) : GetDistanceToTop(height, cosine);
        ComposeFog(atmosphereTransmittanceTexture, atmosphereMultipleTexture, atmosphereSkyTexture, cloud, rayWorld, upWorld, sunWorld, deferredView.AtmosphereIlluminance.rgb, height, min(distanceMetres, boundary / ATMOSPHERE_KILOMETRES_PER_METRE), outInscattered, outTransmittance);
    }
#if defined(LUDUS_DEFERRED_SKIN) && LUDUS_DEFERRED_SKIN != 0
#else
#line 857 "renderer_atmosphere_surface.lusl"
    if (hasVoxelCloud == true)
    {
        CloudLayerSegment segment = IntegrateVoxelCloud(atmosphereTransmittanceTexture, atmosphereSkyTexture, voxelCloud, rayWorld, upWorld, sunWorld, deferredView.AtmosphereIlluminance.rgb, deferredView.AtmosphereRadialUpWorld.w, distanceMetres);
#line 868 "renderer_atmosphere_surface.lusl"
        ComposeAtmosphereCloudSegment(segment, originWorld, rayWorld, outTransmittance, outInscattered);
    }
#endif
}
#line 873 "renderer_atmosphere_surface.lusl"
float3 ComposeAtmosphereSegment(float3 surfaceRadiance, float3 positionWorld)
{
    float3 transmittance;
    float3 inscattered;
    IntegrateAtmosphereViewSegment(positionWorld, transmittance, inscattered);
    return (surfaceRadiance * transmittance) + inscattered;
}
// clang-format on
