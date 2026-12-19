// Included only by the renderer-owned atmospheric deferred resolve. The three
// sampled slots hold the atmosphere tables after G-buffer material evaluation.

struct AtmosphereLocalFrame
{
    float3 UpWorld;
    float Height;
};

AtmosphereLocalFrame GetAtmosphereLocalFrame(in float3 positionWorld)
{
    float3 offsetWorld = (positionWorld - deferredView.AtmosphereCameraWorld.xyz) * ATMOSPHERE_KILOMETRES_PER_METRE;
    float height = deferredView.AtmosphereRadialUpWorld.w;
    float radius = GROUND_RADIUS + height;
    float3 radiusWorld = deferredView.AtmosphereRadialUpWorld.xyz * radius + offsetWorld;
    float localRadius = length(radiusWorld);
    AtmosphereLocalFrame frame;
    frame.UpWorld = radiusWorld / max(localRadius, DIRECTION_EPSILON);
    frame.Height = height + dot(offsetWorld, 2 * radius * deferredView.AtmosphereRadialUpWorld.xyz + offsetWorld) /
                                (localRadius + radius);
    return frame;
}

// The cloud layer's transmittance from positionWorld toward a distant body (unit lightWorld; the Moon when isMoon,
// else the Sun). The body the view's cloud shadow map follows (CloudLayerParameters::ShadowWorld) reads the map
// (SampleCloudShadowMap) in the transmittance table's texture, which the atmosphere's table passes draw from the same
// layer before this resolve; the other takes the map's mean-cover estimate. The layer frame is anchored at the view's
// camera.
float EvaluateAtmosphereCloudTransmittance(in float3 positionWorld, in float3 lightWorld, bool isMoon)
{
    CloudLayerParameters cloud = UnpackCloudLayer(deferredView.AtmosphereCloudLayer);
    if (cloud.AxisXWorld.w <= 0)
    {
        return 1;
    }
    float3 positionLocal =
        cloud.CameraLocal.xyz + ToCloudLayerLocal(cloud, positionWorld - deferredView.AtmosphereCameraWorld.xyz);
    float3 lightLocal = ToCloudLayerLocal(cloud, lightWorld);
#if defined(LUDUS_DEFERRED_SKIN) && LUDUS_DEFERRED_SKIN != 0
    // The skin resolve keeps the exact per-pixel light ray. Apple's GPU compiler service fails (its connection is
    // interrupted on every retry) building this largest resolve with the map lookup, though it builds the exact march.
    return ComputeCloudLayerSunTransmittance(cloud, positionLocal, lightLocal);
#else
    bool hasMap = (cloud.ShadowWorld.w > 0) == isMoon;
    return SampleCloudShadowMap(atmosphereTransmittanceTexture, cloud, positionLocal, lightLocal, hasMap);
#endif
}

// The matched direct light of the Atmosphere's Sun or Moon (isMoon) at positionWorld: its illuminance above the air
// along unit lightWorld, through the air (transmittance table, zero below the horizon) and through the cloud layer.
// Geometric shadowing stays with the light's shadow map, so each visibility term applies once to this one light.
float3 EvaluateAtmosphereDirectLight(in float3 positionWorld, in float3 lightWorld, in float3 illuminance, bool isMoon)
{
    AtmosphereLocalFrame frame = GetAtmosphereLocalFrame(positionWorld);
    float lightCosine = clamp(dot(frame.UpWorld, lightWorld), -1, 1);
    if (frame.Height < 0 || lightCosine < ComputeHorizonCosine(frame.Height))
    {
        return 0;
    }
    if (frame.Height > SHELL_HEIGHT)
    {
        float radius = GROUND_RADIUS + frame.Height;
        float impactSquared = radius * radius * saturate(1 - lightCosine * lightCosine);
        if (lightCosine >= 0 || impactSquared >= TOP_RADIUS * TOP_RADIUS)
        {
            return illuminance * EvaluateAtmosphereCloudTransmittance(positionWorld, lightWorld, isMoon);
        }
        lightCosine = -sqrt(saturate(1 - impactSquared / (TOP_RADIUS * TOP_RADIUS)));
        frame.Height = SHELL_HEIGHT;
    }
    return illuminance * SampleTransmittance(atmosphereTransmittanceTexture, frame.Height, lightCosine) *
           EvaluateAtmosphereCloudTransmittance(positionWorld, lightWorld, isMoon);
}

// What every environment direction of a pixel shares: the cloud layer's environment terms and the solar
// illuminance reaching it through the air down to its middle height. Prepare it once and sample many directions.
struct AtmosphereEnvironment
{
    CloudLayerEnvironment Cloud;
    float3 CloudUpWorld;
    float3 SolarAtCloud;
};

AtmosphereEnvironment PrepareAtmosphereEnvironment()
{
    AtmosphereEnvironment environment;
    CloudLayerParameters cloud = UnpackCloudLayer(deferredView.AtmosphereCloudLayer);
    float sunCosine = clamp(dot(cloud.UpWorld.xyz, deferredView.AtmosphereSunWorld.xyz), -1, 1);
    environment.Cloud = PrepareCloudLayerEnvironment(cloud, sunCosine);
    environment.CloudUpWorld = cloud.UpWorld.xyz;
    environment.SolarAtCloud = 0;
    const float HALF = 0.5;
    float layerHeight = HALF * (cloud.UpWorld.w + cloud.AxisZWorld.w) * ATMOSPHERE_KILOMETRES_PER_METRE;
    if (environment.Cloud.Cover > 0 && sunCosine >= ComputeHorizonCosine(layerHeight))
    {
        environment.SolarAtCloud = deferredView.AtmosphereIlluminance.rgb *
                                   SampleTransmittance(atmosphereTransmittanceTexture, layerHeight, sunCosine);
    }
    return environment;
}

// The environment's radiance from directionWorld: the clear sky from the sky-view table, composed with the cloud
// layer the direction crosses (EvaluateCloudLayerEnvironment). Diffuse sky light, the sky visibility pass and
// specular reflections all read it, so an overcast lights surfaces with its grey base instead of the blue sky it
// hides. Without a layer the sky is returned unchanged.
// Compose the clear sky's radiance toward directionWorld with the cloud layer that direction crosses.
float3 ComposeAtmosphereEnvironmentCloud(in float3 sky, in float3 directionWorld, in AtmosphereEnvironment environment)
{
    if (environment.Cloud.Cover <= 0)
    {
        return sky;
    }
    float radiance;
    float transmittance =
        EvaluateCloudLayerEnvironment(environment.Cloud, dot(directionWorld, environment.CloudUpWorld), radiance);
    return sky * transmittance + environment.SolarAtCloud * radiance;
}

float3 SamplePreparedAtmosphereEnvironment(in float3 directionWorld, in AtmosphereEnvironment environment)
{
    float3 sky = deferredView.AtmosphereIlluminance.rgb * SampleAtmosphereSky(atmosphereSkyTexture,
                                                                              directionWorld,
                                                                              deferredView.AtmosphereRadialUpWorld.xyz,
                                                                              deferredView.AtmosphereSunWorld.xyz,
                                                                              deferredView.AtmosphereRadialUpWorld.w);
    return ComposeAtmosphereEnvironmentCloud(sky, directionWorld, environment);
}

float3 SampleAtmosphereEnvironment(in float3 directionWorld)
{
    return SamplePreparedAtmosphereEnvironment(directionWorld, PrepareAtmosphereEnvironment());
}

// Quadrature samples of the environment integrals, successive azimuths a golden angle apart.
static const uint ATMOSPHERE_ENVIRONMENT_SAMPLES = 12;
static const float ATMOSPHERE_ENVIRONMENT_GOLDEN_ANGLE = 2.39996323;
struct AtmosphereSampleBasis
{
    float3 AxisWorld;
    float3 TangentWorld;
    float3 BitangentWorld;
};

AtmosphereSampleBasis MakeAtmosphereSampleBasis(in float3 axisWorld)
{
    const float BASIS_THRESHOLD = 0.99;
    float3 referenceWorld = abs(axisWorld.y) < BASIS_THRESHOLD ? float3(0, 1, 0) : float3(1, 0, 0);
    AtmosphereSampleBasis basis;
    basis.AxisWorld = axisWorld;
    basis.TangentWorld = normalize(cross(referenceWorld, axisWorld));
    basis.BitangentWorld = cross(axisWorld, basis.TangentWorld);
    return basis;
}

float3 OrientAtmosphereSample(in AtmosphereSampleBasis basis, float cosine, float azimuth)
{
    float sine = sqrt(saturate(1 - cosine * cosine));
    return cosine * basis.AxisWorld + sine * (cos(azimuth) * basis.TangentWorld + sin(azimuth) * basis.BitangentWorld);
}

// The shared atmospheric lighting environment (renderer_atmosphere_layout.h, LUDUS_ATMOSPHERE_ENVIRONMENT_WIDTH; ADR
// 0030). Its columns measure azimuth in MakeAtmosphereSampleBasis(upWorld), a frame fixed by the observer's radial up
// alone, so turning the camera keeps every texel; its rows repeat the sky table's elevations on each side of the
// geometric horizon at the observer's height.
static const int2 ATMOSPHERE_ENVIRONMENT_REGION_SIZE = int2(LUDUS_ATMOSPHERE_ENVIRONMENT_WIDTH, SKY_HALF_HEIGHT);
static const float ATMOSPHERE_ENVIRONMENT_TURN = 2 * PI;

// One texel of the environment: SampleAtmosphereEnvironment's disk-free sky and cloud radiance toward the texel's
// direction. The sky table is read at the texel's own row on its own side of the horizon, so the horizon rows keep
// the table's ground and sky limits instead of whichever side the rounded direction falls on.
float3 EvaluateAtmosphereEnvironmentTexel(in int2 texel)
{
    float3 upWorld = deferredView.AtmosphereRadialUpWorld.xyz;
    float height = deferredView.AtmosphereRadialUpWorld.w;
    bool isGround = texel.y >= int(SKY_HALF_HEIGHT);
    float2 coordinates = float2(texel.x, texel.y - (isGround ? int(SKY_HALF_HEIGHT) : 0)) /
                         float2(ATMOSPHERE_ENVIRONMENT_REGION_SIZE - 1);
    float zenithCosine = lerp(ComputeHorizonCosine(height), isGround ? -1.0 : 1.0, coordinates.y * coordinates.y);
    float3 directionWorld = OrientAtmosphereSample(MakeAtmosphereSampleBasis(upWorld),
                                                   zenithCosine,
                                                   ATMOSPHERE_ENVIRONMENT_TURN * coordinates.x);
    float azimuth = GetAtmosphereSkyAzimuth(directionWorld, upWorld, deferredView.AtmosphereSunWorld.xyz);
    float3 sky = deferredView.AtmosphereIlluminance.rgb * SampleAtmosphereRegion(atmosphereSkyTexture,
                                                                                 float2(azimuth, coordinates.y),
                                                                                 SKY_REGION_SIZE,
                                                                                 isGround ? SKY_HALF_HEIGHT : 0);
    return ComposeAtmosphereEnvironmentCloud(sky, directionWorld, PrepareAtmosphereEnvironment());
}

// The environment's radiance toward unit directionWorld: the inverse of the texel mapping above, filtered on the
// direction's side of the horizon. upWorld and height are the generation's observer; scale is the irradiance scale
// its texels were divided by (GetSkyVisibilityIrradianceScale of a view with its illuminance).
float3 SampleAtmosphereLightingEnvironment(Texture2D<float4> environment,
                                           in float3 directionWorld,
                                           in float3 upWorld,
                                           float height,
                                           float scale)
{
    float zenithCosine = clamp(dot(directionWorld, upWorld), -1, 1);
    float horizon = ComputeHorizonCosine(height);
    bool isGround = zenithCosine < horizon;
    float range = isGround ? horizon + 1 : 1 - horizon;
    float ordinate = sqrt(saturate(abs(zenithCosine - horizon) / range));
    // The angle from the frame's tangent, through acos like the sky table: atan2 is undefined at a vertical direction
    // and Metal returns the wrong sign for a negative-zero abscissa.
    AtmosphereSampleBasis basis = MakeAtmosphereSampleBasis(upWorld);
    float3 horizontalWorld = directionWorld - zenithCosine * upWorld;
    float horizontalLength = length(horizontalWorld);
    float angle = horizontalLength > DIRECTION_EPSILON
                      ? acos(clamp(dot(horizontalWorld, basis.TangentWorld) / horizontalLength, -1, 1))
                      : 0;
    float azimuth = dot(horizontalWorld, basis.BitangentWorld) < 0 ? ATMOSPHERE_ENVIRONMENT_TURN - angle : angle;
    return scale * SampleAtmosphereRegion(environment,
                                          float2(azimuth / ATMOSPHERE_ENVIRONMENT_TURN, ordinate),
                                          ATMOSPHERE_ENVIRONMENT_REGION_SIZE,
                                          isGround ? SKY_HALF_HEIGHT : 0);
}

// The validation probe's direction of index (renderer_atmosphere_layout.h, LUDUS_ATMOSPHERE_ENVIRONMENT_PROBE_ROWS):
// rows of azimuths from the Sun's, by elevation from the geometric horizon, lowest first.
float3 GetAtmosphereEnvironmentProbeDirection(int index)
{
    const int ELEVATIONS_PER_SIDE = LUDUS_ATMOSPHERE_ENVIRONMENT_PROBE_ELEVATIONS / 2;
    float3 upWorld = deferredView.AtmosphereRadialUpWorld.xyz;
    int elevation = index / LUDUS_ATMOSPHERE_ENVIRONMENT_PROBE_AZIMUTHS;
    int azimuth = index - elevation * LUDUS_ATMOSPHERE_ENVIRONMENT_PROBE_AZIMUTHS;
    bool isBelow = elevation < ELEVATIONS_PER_SIDE;
    int power = isBelow ? ELEVATIONS_PER_SIDE - 1 - elevation : elevation - ELEVATIONS_PER_SIDE;
    float degrees =
        LUDUS_ATMOSPHERE_ENVIRONMENT_PROBE_BASE_DEGREES * pow(LUDUS_ATMOSPHERE_ENVIRONMENT_PROBE_GROWTH, float(power));
    float horizonAngle = acos(ComputeHorizonCosine(deferredView.AtmosphereRadialUpWorld.w));
    float zenithAngle = clamp(horizonAngle + radians(isBelow ? degrees : -degrees), 0, PI);
    AtmosphereSampleBasis basis = MakeAtmosphereSampleBasis(upWorld);
    float3 sunWorld = deferredView.AtmosphereSunWorld.xyz;
    float sunAzimuth =
        atan2(dot(sunWorld, basis.BitangentWorld), dot(sunWorld, basis.TangentWorld) + DIRECTION_EPSILON);
    float azimuthAngle = sunAzimuth + radians(LUDUS_ATMOSPHERE_ENVIRONMENT_PROBE_AZIMUTH_OFFSET_DEGREES) +
                         float(azimuth) * ATMOSPHERE_ENVIRONMENT_TURN / LUDUS_ATMOSPHERE_ENVIRONMENT_PROBE_AZIMUTHS;
    return OrientAtmosphereSample(basis, cos(zenithAngle), azimuthAngle);
}

// Split-sum GGX environment specular: half vectors sampled about the reflection axis, normalized by projected weight.
float3 EvaluateAtmosphereSpecular(in float3 normalWorld,
                                  in float3 viewDirectionWorld,
                                  float roughness,
                                  in float3 f0,
                                  float cosineView)
{
    float3 reflectionWorld = reflect(-viewDirectionWorld, normalWorld);
    float3 radiance = 0;
    float weightSum = 0;
    float alpha = roughness * roughness;
    AtmosphereEnvironment environment = PrepareAtmosphereEnvironment();
    float alphaSquared = alpha * alpha;
    AtmosphereSampleBasis basis = MakeAtmosphereSampleBasis(reflectionWorld);
    for (uint sampleIndex = 0; sampleIndex < ATMOSPHERE_ENVIRONMENT_SAMPLES; ++sampleIndex)
    {
        float quantile = (float(sampleIndex) + 0.5) / ATMOSPHERE_ENVIRONMENT_SAMPLES;
        // The reflected cosine is 2 * halfCosine squared minus one. Once nonpositive, this
        // and every later quantile have zero projected weight regardless of azimuth.
        if (quantile * (1 + alphaSquared) >= 1)
        {
            break;
        }
        float azimuth = float(sampleIndex) * ATMOSPHERE_ENVIRONMENT_GOLDEN_ANGLE;
        float halfCosine = sqrt((1 - quantile) / (1 + (alphaSquared - 1) * quantile));
        float3 halfWorld = OrientAtmosphereSample(basis, halfCosine, azimuth);
        float3 specularWorld = reflect(-reflectionWorld, halfWorld);
        float weight = max(dot(reflectionWorld, specularWorld), 0);
        radiance += weight * SamplePreparedAtmosphereEnvironment(specularWorld, environment);
        weightSum += weight;
    }
    float2 dfg = EvaluateEnvironmentDfg(roughness, cosineView);
    return radiance * (f0 * dfg.x + dfg.y) / max(weightSum, DIRECTION_EPSILON);
}

void EvaluateAtmosphereEnvironment(in float3 normalWorld,
                                   in float3 viewDirectionWorld,
                                   float roughness,
                                   in float3 f0,
                                   float cosineView,
                                   out float3 outIrradiance,
                                   out float3 outSpecular)
{
    // Cosine quadrature for diffuse, used when the scene has no sky visibility maps.
    float3 irradiance = 0;
    AtmosphereEnvironment environment = PrepareAtmosphereEnvironment();
    AtmosphereSampleBasis basis = MakeAtmosphereSampleBasis(normalWorld);
    for (uint sampleIndex = 0; sampleIndex < ATMOSPHERE_ENVIRONMENT_SAMPLES; ++sampleIndex)
    {
        float quantile = (float(sampleIndex) + 0.5) / ATMOSPHERE_ENVIRONMENT_SAMPLES;
        float azimuth = float(sampleIndex) * ATMOSPHERE_ENVIRONMENT_GOLDEN_ANGLE;
        irradiance += SamplePreparedAtmosphereEnvironment(OrientAtmosphereSample(basis, sqrt(1 - quantile), azimuth),
                                                          environment);
    }
    outIrradiance = irradiance * (PI / ATMOSPHERE_ENVIRONMENT_SAMPLES);
    outSpecular = EvaluateAtmosphereSpecular(normalWorld, viewDirectionWorld, roughness, f0, cosineView);
}

// Sky irradiance where the sky visibility maps say the receiver sees the sky. Each fixed direction carries an equal
// solid angle, so the sum over them integrates the upper hemisphere with continuous cosine weights: unlike the
// quadrature about the normal above, no sample jumps across the horizon as normals vary, which drew stepped bands
// and lines on curved and normal-mapped surfaces. Below the horizon the sky table's ground half is integrated as one
// radiance over the projected solid angle, scaled by how open the receiver is. visibleRadiance and ground come from
// the sky visibility pass (renderer_lit.slang, EvaluateSkyVisibility).
float3 ComposeVisibleAtmosphereIrradiance(in float3 normalWorld, in float3 visibleRadiance, float ground)
{
    float3 upWorld = deferredView.AtmosphereRadialUpWorld.xyz;
    return visibleRadiance +
           SampleAtmosphereEnvironment(-upWorld) * (ground * PI * saturate(0.5 - 0.5 * dot(normalWorld, upWorld)));
}

// At maximum roughness the GGX distribution is constant. Use the cosine-weighted mean of the visible
// hemisphere for that broad lobe. Scaling a separate sky lookup by scalar visibility lets an open patch
// overhead tint a rough wall with a blocked horizon. The irradiance already includes directional visibility
// and ground, so only the narrower reflection needs the lobe visibility. Blend by squared GGX alpha to
// retain the directional reflection for polished surfaces.
float3 EvaluateVisibleAtmosphereSpecular(in float3 normalWorld,
                                         in float3 viewDirectionWorld,
                                         float roughness,
                                         in float3 f0,
                                         float cosineView,
                                         in float3 visibleIrradiance,
                                         float specularVisibility)
{
    float2 dfg = EvaluateEnvironmentDfg(roughness, cosineView);
    float3 broad = (visibleIrradiance / PI) * (f0 * dfg.x + dfg.y);
    if (roughness >= 1)
    {
        return broad;
    }
    float3 directional =
        EvaluateAtmosphereSpecular(normalWorld, viewDirectionWorld, roughness, f0, cosineView) * specularVisibility;
    float alpha = roughness * roughness;
    return lerp(directional, broad, alpha * alpha);
}

// Reduced-resolution sky lighting (render-graph-authoring.md, "Sky visibility"). An Atmosphere-lit view evaluates its
// sky visibility once per SKY_VISIBILITY_RESOLUTION_DIVISOR x SKY_VISIBILITY_RESOLUTION_DIVISOR block of pixels, at
// the block's first pixel (renderer_deferred_lighting.lusl, DeferredSkyVisibilityMain), and stores the visible sky
// irradiance in RGB and the reflection lobe's visibility in alpha. The irradiance is proportional to the illuminance
// at the top of the atmosphere, which can exceed the half-float range, so the target holds it divided by this scale.
// Alpha holds the lobe visibility plus SKY_VISIBILITY_COVERED_ALPHA: the pass clears the target to zero, so a texel
// below half of it marks a pixel the G-buffer does not cover.
static const float SKY_VISIBILITY_COVERED_ALPHA = 1;
static const float SKY_VISIBILITY_MINIMUM_IRRADIANCE_SCALE = 1e-6;
float GetSkyVisibilityIrradianceScale()
{
    float3 illuminance = deferredView.AtmosphereIlluminance.rgb;
    return max(max(illuminance.r, illuminance.g), max(illuminance.b, SKY_VISIBILITY_MINIMUM_IRRADIANCE_SCALE));
}

#if defined(LUDUS_DEFERRED_SKY_VISIBILITY_INPUT) && LUDUS_DEFERRED_SKY_VISIBILITY_INPUT != 0
// The four target texels around a pixel are weighted bilinearly, but never below this share, so a pixel whose nearest
// texels lie on another surface can still use a farther one on its own.
static const float SKY_VISIBILITY_MINIMUM_BILINEAR_WEIGHT = 1.0 / 64;
// A texel counts as the same surface while its pixel's position stays this close to the pixel's tangent plane, as a
// fraction of the distance between the two positions (the sine of the angle the offset makes with the plane, here 30
// degrees). Interpolated shading normals tilt away from a coarse mesh's facets, so a tighter bound rejected the
// neighbours of most terrain pixels; across a silhouette the offset runs nearly along the view ray and still fails.
static const float SKY_VISIBILITY_PLANE_SINE_TOLERANCE = 0.5;
// Cosine-power exponent of the normal similarity: about a 30 degree difference halves a texel's weight.
static const float SKY_VISIBILITY_NORMAL_EXPONENT = 8;
// Positions this close together, in metres, are the same point; a pixel always lies on its own surface.
static const float SKY_VISIBILITY_SAME_POSITION_METRES = 1e-6;
// Largest disagreement between the texels a pixel interpolates: the spread of their irradiance luminance relative to
// the brightest, or of their lobe visibility. Beyond it the texels straddle an edge in the sky visibility itself, such
// as the floor at a roof's edge, which the G-buffer guide cannot see, so the pixel evaluates its own.
static const float SKY_VISIBILITY_MAXIMUM_CONTRAST = 0.1;
// Rec. 709 luminance of linear RGB, which compares the texels' irradiance.
// Largest finite value of the target's half-float channels, above every texel it stores.
static const float SKY_VISIBILITY_HALF_FLOAT_MAXIMUM = 65504;
static const float3 SKY_VISIBILITY_LUMINANCE_WEIGHTS = float3(0.2126, 0.7152, 0.0722);
static const int SKY_VISIBILITY_UPSAMPLE_TAP_COUNT = 4;

// Joint bilateral upsampling of the reduced-resolution sky lighting, after Johannes Kopf, Michael F. Cohen, Dani
// Lischinski and Matt Uyttendaele, "Joint Bilateral Upsampling", ACM Transactions on Graphics 26(3), SIGGRAPH 2007,
// https://doi.org/10.1145/1276377.1276497: the low-resolution solution is interpolated with bilinear weights times a
// range term from the full-resolution guide, here the G-buffer's position and normal. Thanks to the authors. Returns
// the weighted irradiance (RGB, scaled back to scene-linear units) and lobe visibility (A) of the full-resolution
// pixel at positionPixel, and the total weight in outWeight: zero when no texel lies on the pixel's surface or the
// texels straddle an edge in the sky visibility (SKY_VISIBILITY_MAXIMUM_CONTRAST), and the caller then evaluates the
// pixel's sky visibility itself.
float4 UpsampleSkyVisibility(int2 positionPixel, in float3 positionWorld, in float3 normalWorld, out float outWeight)
{
    int divisor = int(SKY_VISIBILITY_RESOLUTION_DIVISOR);
    int2 targetPixels = int2(deferredView.TargetSizePixel.xy);
    int2 sampleTexels = (targetPixels + divisor - 1) / divisor;
    // Texel t holds pixel t * divisor, so the pixel lies at positionPixel / divisor in texel units.
    float2 texelPosition = float2(positionPixel) / float(divisor);
    int2 lowerTexel = int2(floor(texelPosition));
    float2 fraction = texelPosition - float2(lowerTexel);
    float4 sum = 0;
    float2 lowest = float2(SKY_VISIBILITY_HALF_FLOAT_MAXIMUM, SKY_VISIBILITY_HALF_FLOAT_MAXIMUM);
    float2 highest = float2(0, 0);
    outWeight = 0;
    for (int tap = 0; tap < SKY_VISIBILITY_UPSAMPLE_TAP_COUNT; ++tap)
    {
        int2 corner = int2(tap & 1, (tap >> 1) & 1);
        int2 texel = lowerTexel + corner;
        if (any(texel >= sampleTexels))
        {
            continue;
        }
        float4 encoded = skyVisibilityTexture.Load(int3(texel, 0));
        if (encoded.a < 0.5 * SKY_VISIBILITY_COVERED_ALPHA)
        {
            continue;
        }
        encoded.a -= SKY_VISIBILITY_COVERED_ALPHA;
        int2 representativePixel = min(texel * divisor, targetPixels - 1);
        float depth = geometryDepthTexture.Load(int3(representativePixel, 0));
        float2 positionClip =
            (float2(representativePixel) + 0.5) / deferredView.TargetSizePixel.xy * float2(2, -2) + float2(-1, 1);
        float4 positionHomogeneousClip = float4(positionClip, depth, 1);
        float4 positionHomogeneousWorld = float4(dot(deferredView.ClipToWorldRows[0], positionHomogeneousClip),
                                                 dot(deferredView.ClipToWorldRows[1], positionHomogeneousClip),
                                                 dot(deferredView.ClipToWorldRows[2], positionHomogeneousClip),
                                                 dot(deferredView.ClipToWorldRows[3], positionHomogeneousClip));
        float3 offsetWorld = positionHomogeneousWorld.xyz / positionHomogeneousWorld.w - positionWorld;
        float offsetMetres = length(offsetWorld);
        float plane = offsetMetres > SKY_VISIBILITY_SAME_POSITION_METRES
                          ? saturate(1 - abs(dot(normalWorld, offsetWorld)) /
                                             (offsetMetres * SKY_VISIBILITY_PLANE_SINE_TOLERANCE))
                          : 1;
        float3 representativeNormal = normalRoughnessTexture.Load(int3(representativePixel, 0)).xyz;
        float normalLengthSquared = dot(representativeNormal, representativeNormal);
        float facing =
            normalLengthSquared > 0 ? dot(normalWorld, representativeNormal) * rsqrt(normalLengthSquared) : 0;
        // Metal compiles render stages with fast math, where pow(0, y) may read log2(0); never take it.
        float similarity = facing > 0 ? plane * pow(facing, SKY_VISIBILITY_NORMAL_EXPONENT) : 0;
        float2 axisWeight = lerp(1 - fraction, fraction, float2(corner));
        float weight = max(axisWeight.x * axisWeight.y, SKY_VISIBILITY_MINIMUM_BILINEAR_WEIGHT) * similarity;
        sum += weight * encoded;
        if (weight > 0)
        {
            float2 measure = float2(dot(encoded.rgb, SKY_VISIBILITY_LUMINANCE_WEIGHTS), encoded.a);
            lowest = min(lowest, measure);
            highest = max(highest, measure);
        }
        outWeight += weight;
    }
    bool isEdge = highest.x - lowest.x > SKY_VISIBILITY_MAXIMUM_CONTRAST * highest.x ||
                  highest.y - lowest.y > SKY_VISIBILITY_MAXIMUM_CONTRAST;
    if (outWeight <= 0 || isEdge == true)
    {
        outWeight = 0;
        return 0;
    }
    float4 lighting = sum / outWeight;
    lighting.rgb *= GetSkyVisibilityIrradianceScale();
    return lighting;
}
#endif

// In daylight a short ray through nearly level clear air sees slowly varying density and sunlight.
// Bound the altitude excursion by the radial displacement plus the curvature of a grazing ray.
// Retain the full quadrature near the solar terminator, across cloud shade and for long or steep rays.
uint GetAerialStepCount(float distanceKilometres, float zenithCosine, float solarZenithCosine, float cloudCover)
{
    const uint FULL_STEPS = 16;
    const uint LOCAL_STEPS = 4;
    const float MINIMUM_DAYLIGHT_COSINE = 0.1;
    const float LOCAL_RANGE_KILOMETRES = 4;
    if (cloudCover > 0 || solarZenithCosine < MINIMUM_DAYLIGHT_COSINE || distanceKilometres > LOCAL_RANGE_KILOMETRES)
    {
        return FULL_STEPS;
    }
    float excursion = distanceKilometres * (abs(zenithCosine) + distanceKilometres / (2 * GROUND_RADIUS));
    if (excursion > AEROSOL_SCALE_HEIGHT)
    {
        return FULL_STEPS;
    }
    return excursion <= AEROSOL_SCALE_HEIGHT / LOCAL_STEPS ? 2 : LOCAL_STEPS;
}

// The clear-air view segment from the camera to positionWorld: its transmittance and the radiance it scatters toward
// the camera. Outside the shell the segment is empty (transmittance one, nothing scattered).
void IntegrateClearAtmosphereViewSegment(in float3 positionWorld,
                                         out float3 outTransmittance,
                                         out float3 outInscattered)
{
    outTransmittance = float3(1);
    outInscattered = float3(0);
    float3 originWorld = deferredView.AtmosphereCameraWorld.xyz;
    float3 offsetWorld = positionWorld - originWorld;
    float distanceMetres = length(offsetWorld);
    float3 rayWorld = offsetWorld / max(distanceMetres, DIRECTION_EPSILON);
    if (deferredView.AtmosphereCameraWorld.w > 0)
    {
        rayWorld = -deferredView.EyeWorld.xyz;
        distanceMetres = max(dot(offsetWorld, rayWorld), 0);
        originWorld = positionWorld - distanceMetres * rayWorld;
    }
    AtmosphereLocalFrame frame = GetAtmosphereLocalFrame(originWorld);
    if (distanceMetres <= 0 || frame.Height < 0 || frame.Height > SHELL_HEIGHT)
    {
        return;
    }
    float zenithCosine = clamp(dot(rayWorld, frame.UpWorld), -1, 1);
    float3 sunWorld = deferredView.AtmosphereSunWorld.xyz;
    float solarZenithCosine = clamp(dot(sunWorld, frame.UpWorld), -1, 1);
    float scatteringCosine = clamp(dot(rayWorld, sunWorld), -1, 1);
    bool hitsGround = zenithCosine < ComputeHorizonCosine(frame.Height);
    float exitDistance =
        hitsGround ? GetDistanceToGround(frame.Height, zenithCosine) : GetDistanceToTop(frame.Height, zenithCosine);
    float distance = min(distanceMetres * ATMOSPHERE_KILOMETRES_PER_METRE, exitDistance);
    // The air in the cloud layer's shade (IntegrateShadedAtmosphere), as in the sky-view table and the sky draw.
    AtmosphereCloudShade shade = PrepareAtmosphereCloudShade(UnpackCloudLayer(deferredView.AtmosphereCloudLayer),
                                                             atmosphereTransmittanceTexture,
                                                             sunWorld);
    uint stepCount = GetAerialStepCount(distance, zenithCosine, solarZenithCosine, shade.Cover);
    // Only short daylight rays without cloud shade qualify for two steps. Give the compiler
    // a fixed trip count and a clear medium while retaining the same quadrature and tables.
    AtmosphereSegment segment;
    if (stepCount == 2)
    {
        segment = IntegrateAtmosphere(atmosphereTransmittanceTexture,
                                      atmosphereMultipleTexture,
                                      frame.Height,
                                      zenithCosine,
                                      solarZenithCosine,
                                      scatteringCosine,
                                      distance,
                                      2,
                                      true);
    }
    else
    {
        segment = IntegrateShadedAtmosphere(atmosphereTransmittanceTexture,
                                            atmosphereMultipleTexture,
                                            frame.Height,
                                            zenithCosine,
                                            solarZenithCosine,
                                            scatteringCosine,
                                            distance,
                                            stepCount,
                                            true,
                                            shade);
    }
    outTransmittance = segment.Transmittance;
    outInscattered = deferredView.AtmosphereIlluminance.rgb * segment.Radiance;
}
// Composes one cloud segment along the view segment: the air in front of the cloud's entry, then the cloud, then the
// rest of the segment composed so far, which keeps the composition affine in the surface radiance (ComposeCloudLayer).
void ComposeAtmosphereCloudSegment(in CloudLayerSegment segment,
                                   in float3 originWorld,
                                   in float3 rayWorld,
                                   inout float3 inoutTransmittance,
                                   inout float3 inoutInscattered)
{
    if (segment.ExitMetres <= segment.EntryMetres)
    {
        return;
    }
    float3 airTransmittance;
    float3 airInscattered;
    IntegrateClearAtmosphereViewSegment(originWorld + rayWorld * segment.EntryMetres, airTransmittance, airInscattered);
    inoutInscattered = airInscattered + airTransmittance * segment.Radiance +
                       segment.Transmittance * (inoutInscattered - airInscattered);
    inoutTransmittance *= segment.Transmittance;
}

// The view segment from the camera to positionWorld, through the clear air, the optional cloud layer and the optional
// voxel cloud. A surface's radiance L reaches the camera as L * outTransmittance + outInscattered. Each cloud sits
// between the air in front of its entry and the rest of the segment (ComposeAtmosphereCloudSegment); the voxel cloud
// is composed in front of the layer. The skin resolves omit the voxel cloud: its march is too large for the Metal
// compiler service on that recipe, like the exact cloud shadow march.
void IntegrateAtmosphereViewSegment(in float3 positionWorld, out float3 outTransmittance, out float3 outInscattered)
{
    IntegrateClearAtmosphereViewSegment(positionWorld, outTransmittance, outInscattered);
    CloudLayerParameters cloud = UnpackCloudLayer(deferredView.AtmosphereCloudLayer);
    AuroraLayerParameters aurora = UnpackAuroraLayer(deferredView.AtmosphereAuroraLayer);
#if defined(LUDUS_DEFERRED_SKIN) && LUDUS_DEFERRED_SKIN != 0
    bool hasVoxelCloud = false;
#else
    VoxelCloudParameters voxelCloud = UnpackVoxelCloud(deferredView.AtmosphereVoxelCloud);
    bool hasVoxelCloud = voxelCloud.AxisXWorld.w > 0;
#endif
    if (cloud.AxisXWorld.w <= 0 && aurora.AxisXWorld.w <= 0 && hasVoxelCloud == false)
    {
        return;
    }
    float3 originWorld = deferredView.AtmosphereCameraWorld.xyz;
    float3 offsetWorld = positionWorld - originWorld;
    float distanceMetres = length(offsetWorld);
    float3 rayWorld = offsetWorld / max(distanceMetres, DIRECTION_EPSILON);
    float3 upWorld = deferredView.AtmosphereRadialUpWorld.xyz;
    float3 sunWorld = deferredView.AtmosphereSunWorld.xyz;
    if (aurora.AxisXWorld.w > 0 && distanceMetres > 0)
    {
        float height = deferredView.AtmosphereRadialUpWorld.w;
        float3 emission =
            IntegrateAuroraLayer(aurora, upWorld, rayWorld, height, distanceMetres * ATMOSPHERE_KILOMETRES_PER_METRE);
        if (any(emission > 0))
        {
            outInscattered +=
                emission * SampleTransmittance(atmosphereTransmittanceTexture, height, dot(upWorld, rayWorld));
        }
    }
    if (cloud.AxisXWorld.w > 0)
    {
        // The pieces compose back to front, so a far deck beyond a dip below the base sits behind the piece the ray
        // reaches first.
        [loop] for (uint order = 0; order < CLOUD_LAYER_PIECES; ++order)
        {
            CloudLayerSegment segment = IntegrateCloudLayerPiece(atmosphereTransmittanceTexture,
                                                                 atmosphereSkyTexture,
                                                                 cloud,
                                                                 rayWorld,
                                                                 upWorld,
                                                                 sunWorld,
                                                                 deferredView.AtmosphereIlluminance.rgb,
                                                                 deferredView.AtmosphereRadialUpWorld.w,
                                                                 clamp(dot(rayWorld, upWorld), -1, 1),
                                                                 clamp(dot(sunWorld, upWorld), -1, 1),
                                                                 distanceMetres,
                                                                 CLOUD_LAYER_PIECES - 1 - order);
            ComposeAtmosphereCloudSegment(segment, originWorld, rayWorld, outTransmittance, outInscattered);
        }
    }
#if !defined(LUDUS_DEFERRED_SKIN) || LUDUS_DEFERRED_SKIN == 0
    if (hasVoxelCloud == true)
    {
        CloudLayerSegment segment = IntegrateVoxelCloud(atmosphereTransmittanceTexture,
                                                        atmosphereSkyTexture,
                                                        voxelCloud,
                                                        rayWorld,
                                                        upWorld,
                                                        sunWorld,
                                                        deferredView.AtmosphereIlluminance.rgb,
                                                        deferredView.AtmosphereRadialUpWorld.w,
                                                        distanceMetres);
        ComposeAtmosphereCloudSegment(segment, originWorld, rayWorld, outTransmittance, outInscattered);
    }
#endif
}

float3 ComposeAtmosphereSegment(in float3 surfaceRadiance, in float3 positionWorld)
{
    float3 transmittance;
    float3 inscattered;
    IntegrateAtmosphereViewSegment(positionWorld, transmittance, inscattered);
    return surfaceRadiance * transmittance + inscattered;
}
