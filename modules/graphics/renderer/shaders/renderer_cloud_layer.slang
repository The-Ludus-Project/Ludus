#pragma once

#include "math.slang"
#include "orthonormal_basis.slang"
#include "renderer_atmosphere_layout.h"
#include "renderer_atmosphere_transport.slang"

// One bounded, homogeneous cloud slab (CloudLayerDescription), composed with the clear-sky segment along a view
// ray. See docs/architecture/world-environment.md#atmospheric-transport-and-renderer-integration.
//
// Thanks to Sébastien Hillaire, Physically Based Sky, Atmosphere and Cloud Rendering in Frostbite, SIGGRAPH 2016
// course notes, §5.9.1: clouds are marched front to back for radiance and transmittance, and aerial perspective
// applies to them. Ludus places the cloud between the clear air in front of its entry and the clear-sky result of
// the whole ray, so the air is counted once instead of applying a second camera-to-cloud haze.
// https://media.contentapi.ea.com/content/dam/eacom/frostbite/files/s2016-pbs-frostbite-sky-clouds-new.pdf
// Thanks to Arthur Schuster, Radiation Through a Foggy Atmosphere, Astrophysical Journal 21, 1905, pp. 1-22, for
// the two-stream method. Ludus's multiply scattered light in the slab is a conservative two-stream solution derived
// in docs/architecture/world-environment.md#weather-driven-cloud-layer.
// https://ui.adsabs.harvard.edu/abs/1905ApJ....21....1S
// Thanks to Louis G. Henyey and Jesse L. Greenstein, Diffuse Radiation in the Galaxy, Astrophysical Journal 93,
// 1941, pp. 70-83, for the phase function. https://doi.org/10.1086/144246
// Thanks to Andrew Schneider and Nathan Vos, The Real-time Volumetric Cloudscapes of Horizon: Zero Dawn, SIGGRAPH
// 2015 Advances in Real-Time Rendering, modeling and weather slides: a 2D coverage map thresholded by coverage, a
// cloud-type height profile and wind advection of the map. Ludus keeps only that weather-map structure, with value
// noise in place of their Perlin-Worley shapes and no erosion detail.
// https://advances.realtimerendering.com/s2015/The%20Real-time%20Volumetric%20Cloudscapes%20of%20Horizon%20-%20Zero%20Dawn%20-%20ARTR.pdf
// Thanks to Chris Wellons, Prospecting for Hash Functions (2018), for the lowbias32 integer hash of the lattice.
// https://nullprogram.com/blog/2018/07/31/

static const uint CLOUD_LAYER_STEPS = LUDUS_CLOUD_LAYER_STEPS;
static const uint CLOUD_LAYER_AIR_STEPS = LUDUS_CLOUD_LAYER_AIR_STEPS;
static const float CLOUD_WEATHER_STEPS_PER_FEATURE = LUDUS_CLOUD_WEATHER_STEPS_PER_FEATURE;
static const uint CLOUD_WEATHER_MAXIMUM_STEPS = LUDUS_CLOUD_WEATHER_MAXIMUM_STEPS;
static const float CLOUD_WEATHER_PART_OPTICAL_DEPTH = LUDUS_CLOUD_WEATHER_PART_OPTICAL_DEPTH;
static const float CLOUD_WEATHER_FINE_STEPS_PER_FEATURE = LUDUS_CLOUD_WEATHER_FINE_STEPS_PER_FEATURE;
static const float CLOUD_WEATHER_STEPS_PER_DISTANCE = LUDUS_CLOUD_WEATHER_STEPS_PER_DISTANCE;
static const uint CLOUD_WEATHER_MAXIMUM_MARCH_STEPS = LUDUS_CLOUD_WEATHER_MAXIMUM_MARCH_STEPS;
static const float CLOUD_WEATHER_PART_DENSITY_FLOOR = LUDUS_CLOUD_WEATHER_PART_DENSITY_FLOOR;
static const uint CLOUD_WEATHER_PART_BUDGET = LUDUS_CLOUD_WEATHER_PART_BUDGET;
static const float CLOUD_WEATHER_MINIMUM_TRANSMITTANCE = LUDUS_CLOUD_WEATHER_MINIMUM_TRANSMITTANCE;
static const float CLOUD_LAYER_MAXIMUM_PATH_METRES = LUDUS_CLOUD_LAYER_MAXIMUM_PATH_METRES;
static const float CLOUD_LAYER_METRES_PER_KILOMETRE = LUDUS_ATMOSPHERE_METRES_PER_KILOMETRE;
// A ray direction component below this is parallel to the slab faces normal to that axis.
static const float CLOUD_LAYER_PARALLEL_EPSILON = 0.000001;
// Conservative float32 rounding allowance for the support tests, relative to the inputs' magnitudes.
static const float CLOUD_LAYER_SUPPORT_ROUNDING_MARGIN = 0.000002;

static const uint CLOUD_LAYER_UNIFORM_ROWS = LUDUS_CLOUD_LAYER_UNIFORM_ROWS;
static const uint CLOUD_LAYER_SUN_STEPS = LUDUS_CLOUD_LAYER_SUN_STEPS;
static const uint CLOUD_LAYER_SHADOW_STEPS = LUDUS_CLOUD_LAYER_SHADOW_STEPS;
static const uint CLOUD_SHADOW_MAP_SIZE = LUDUS_CLOUD_SHADOW_MAP_SIZE;
static const int CLOUD_SHADOW_MAP_ROW = LUDUS_CLOUD_SHADOW_MAP_ROW;
static const float CLOUD_SHADOW_MAP_TEXEL_METRES = LUDUS_CLOUD_SHADOW_MAP_TEXEL_METRES;
static const float CLOUD_SHADOW_MAP_BASE_TOLERANCE_METRES = LUDUS_CLOUD_SHADOW_MAP_BASE_TOLERANCE_METRES;
static const float CLOUD_SHADOW_MAP_BELOW_BASE_METRES = LUDUS_CLOUD_SHADOW_MAP_BELOW_BASE_METRES;

static const uint CLOUD_WEATHER_NOISE_PERIOD = LUDUS_CLOUD_WEATHER_NOISE_PERIOD;
static const uint CLOUD_WEATHER_OCTAVES = LUDUS_CLOUD_WEATHER_OCTAVES;
static const float CLOUD_WEATHER_LOGISTIC_SCALE = LUDUS_CLOUD_WEATHER_LOGISTIC_SCALE;
static const float CLOUD_WEATHER_COVERAGE_EDGE = LUDUS_CLOUD_WEATHER_COVERAGE_EDGE;
static const float CLOUD_WEATHER_TOP_ROUNDING = LUDUS_CLOUD_WEATHER_TOP_ROUNDING;
// Odd multipliers that mix a lattice cell's coordinates and octave into one hash input.
static const uint CLOUD_WEATHER_HASH_X = 0x8da6b343u;
static const uint CLOUD_WEATHER_HASH_Z = 0xd8163841u;
static const uint CLOUD_WEATHER_HASH_OCTAVE = 0xcb1ab31fu;
// lowbias32 shifts and multipliers.
static const uint CLOUD_WEATHER_MIX_SHIFT_FIRST = 16;
static const uint CLOUD_WEATHER_MIX_SHIFT_SECOND = 15;
static const uint CLOUD_WEATHER_MIX_MULTIPLIER_FIRST = 0x7feb352du;
static const uint CLOUD_WEATHER_MIX_MULTIPLIER_SECOND = 0x846ca68bu;
// The top 24 bits of a hash map exactly to a float in [0, 1).
static const uint CLOUD_WEATHER_VALUE_SHIFT = 8;
static const float CLOUD_WEATHER_VALUE_SCALE = 1.0 / 16777216.0;

// Packed by TryPackCloudLayer (render_graph_atmosphere.cpp) as CLOUD_LAYER_UNIFORM_ROWS float4 rows, in this field
// order; uniforms carry the rows because browser raster uniforms admit no nested structures. A zero AxisXWorld.w
// omits the layer. A nonzero Phase.y replaces the homogeneous extinction with CloudLayerTestField's two regions; a
// positive Phase.w multiplies it by CloudLayerWeather's coverage map.
struct CloudLayerParameters
{
    float4 AxisXWorld;  // xyz: unit layer +X, w: one when the layer is drawn.
    float4 UpWorld;     // xyz: unit layer +Y, the Atmosphere anchor's up; w: base height in metres.
    float4 AxisZWorld;  // xyz: unit layer +Z; w: top height in metres.
    float4 CameraLocal; // xyz: eye in the layer frame in metres; w: edge fade in metres.
    float4 Medium;      // xy: half sizes along X and Z in metres; z: extinction and w: scattering, per metre.
    float4 Phase;       // x: Henyey-Greenstein asymmetry; y: one with the test field; z: single-scattering albedo;
                        // w: inverse weather feature size per metre, zero for a homogeneous layer.
    float4 TestSplit;   // xyz: unit split normal in the layer frame; w: plane offset in metres.
    float4 TestRegion0; // Negative side of the plane. xyz: source radiance; w: extinction per metre.
    float4 TestRegion1; // Positive side of the plane, packed as TestRegion0.
    float4 Weather;     // x: coverage threshold 1 - c (1 + edge); y: type; zw: map offset in lattice cells.
    float4 Validation;  // View steps override, smooth density, exact skipping, single scattering only.
    float4 IncidentSky; // RGB: constant incident radiance; w: atmosphere sky table weight.
    float4 ShadowWorld; // xyz: unit world direction the cloud shadow map follows; w: one toward the Moon, zero the Sun.
    float4 MoonWorld;   // xyz: unit world direction toward the Moon; w: one when the Moon lights the layer.
    float4 LunarIlluminance; // xyz: the Moon's linear RGB illuminance above the air in lux; w: unused.
};

// The coefficients of the layer at one point before the edge fade: extinction per metre and the test source
// radiance, which emits extinction * source per metre.
struct CloudLayerMedium
{
    float Extinction;
    float3 Source;
};

// The slab's part of a view ray: scene-linear radiance scattered toward the camera at the entry, grey
// transmittance, and the clipped interval in metres. An empty interval (ExitMetres <= EntryMetres) is a miss.
struct CloudLayerSegment
{
    float3 Radiance;
    float Transmittance;
    float EntryMetres;
    float ExitMetres;
};

CloudLayerParameters UnpackCloudLayer(in float4 rows[CLOUD_LAYER_UNIFORM_ROWS])
{
    CloudLayerParameters cloud;
    cloud.AxisXWorld = rows[0];
    cloud.UpWorld = rows[1];
    cloud.AxisZWorld = rows[2];
    cloud.CameraLocal = rows[3];
    cloud.Medium = rows[4];
    cloud.Phase = rows[5];
    cloud.TestSplit = rows[6];
    cloud.TestRegion0 = rows[7];
    cloud.TestRegion1 = rows[8];
    cloud.Weather = rows[9];
    const uint VALIDATION_ROW = 10;
    const uint INCIDENT_SKY_ROW = 11;
    const uint SHADOW_ROW = 12;
    const uint MOON_ROW = 13;
    const uint LUNAR_ILLUMINANCE_ROW = 14;
    cloud.Validation = rows[VALIDATION_ROW];
    cloud.IncidentSky = rows[INCIDENT_SKY_ROW];
    cloud.ShadowWorld = rows[SHADOW_ROW];
    cloud.MoonWorld = rows[MOON_ROW];
    cloud.LunarIlluminance = rows[LUNAR_ILLUMINANCE_ROW];
    return cloud;
}

// The layer scatters moonlight as a second distant light only while TryPackCloudLayer admits it: an Atmosphere Moon
// with the Sun below the camera's geometric horizon. By day the Moon's few millionths of the Sun's light are left out.
bool HasCloudLayerMoon(in CloudLayerParameters cloud)
{
    return cloud.MoonWorld.w > 0;
}

bool HasCloudLayerTestField(in CloudLayerParameters cloud)
{
    return cloud.Phase.y > 0;
}

// Signed distance of positionLocal from the test field's plane, negative in TestRegion0.
float GetCloudLayerSplitSide(in CloudLayerParameters cloud, in float3 positionLocal)
{
    return dot(positionLocal, cloud.TestSplit.xyz) - cloud.TestSplit.w;
}

bool HasCloudLayerWeather(in CloudLayerParameters cloud)
{
    return cloud.Phase.w > 0;
}

// Per-metre coefficient of the drop of the planet's surface below the anchor's tangent plane, 1 / (2 R): a weather
// layer follows the planet, so its faces are paraboloids that stay within centimetres of the spheres over the
// admitted footprint and reach the horizon. Other layers are flat boxes.
float GetCloudLayerCurvature(in CloudLayerParameters cloud)
{
    const float DIAMETER_PER_RADIUS = 2;
    return HasCloudLayerWeather(cloud) == true
               ? 1 / (DIAMETER_PER_RADIUS * GROUND_RADIUS * CLOUD_LAYER_METRES_PER_KILOMETRE)
               : 0;
}

// Height of a layer point above the anchor's level surface, which bounds the layer between its base and top.
float GetCloudLayerAltitude(in CloudLayerParameters cloud, in float3 positionLocal)
{
    return positionLocal.y + GetCloudLayerCurvature(cloud) * dot(positionLocal.xz, positionLocal.xz);
}

// lowbias32's mix of one hash input to a value in [0, 1).
float MixCloudWeatherHash(uint x)
{
    x ^= x >> CLOUD_WEATHER_MIX_SHIFT_FIRST;
    x *= CLOUD_WEATHER_MIX_MULTIPLIER_FIRST;
    x ^= x >> CLOUD_WEATHER_MIX_SHIFT_SECOND;
    x *= CLOUD_WEATHER_MIX_MULTIPLIER_SECOND;
    x ^= x >> CLOUD_WEATHER_MIX_SHIFT_FIRST;
    return float(x >> CLOUD_WEATHER_VALUE_SHIFT) * CLOUD_WEATHER_VALUE_SCALE;
}

// lowbias32 of one lattice cell; the cell wraps every period cells, a power of two.
float HashCloudWeatherCell(int2 cell, uint octave, uint period)
{
    uint2 wrapped = uint2(cell) & (period - 1);
    return MixCloudWeatherHash(wrapped.x * CLOUD_WEATHER_HASH_X ^ wrapped.y * CLOUD_WEATHER_HASH_Z ^
                               octave * CLOUD_WEATHER_HASH_OCTAVE);
}

// Position in [0, 1) of a weather layer's samples within their march steps, a hash of the view direction's bits. The
// same direction always gets the same position, so a frame is deterministic; neighbouring directions get unrelated
// positions, which turns the uniform steps' contour bands across the map into fine grain.
float HashCloudWeatherStepOffset(in float3 directionLocal)
{
    uint3 bits = asuint(directionLocal);
    return MixCloudWeatherHash(bits.x * CLOUD_WEATHER_HASH_X ^ bits.y * CLOUD_WEATHER_HASH_OCTAVE ^
                               bits.z * CLOUD_WEATHER_HASH_Z);
}

// Quintic fade 6t^5 - 15t^4 + 10t^3 of the bilinear weights.
float2 FadeCloudWeatherWeights(float2 t)
{
    const float FIFTH = 6;
    const float FOURTH = 15;
    const float THIRD = 10;
    return t * t * t * (t * (t * FIFTH - FOURTH) + THIRD);
}

// Value noise in [0, 1) of one octave at a position in that octave's lattice cells.
float SampleCloudWeatherOctave(float2 positionCells, uint octave)
{
    uint period = CLOUD_WEATHER_NOISE_PERIOD << octave;
    float2 floorCells = floor(positionCells);
    int2 cell = int2(floorCells);
    float2 weight = FadeCloudWeatherWeights(positionCells - floorCells);
    float corner00 = HashCloudWeatherCell(cell, octave, period);
    float corner10 = HashCloudWeatherCell(cell + int2(1, 0), octave, period);
    float corner01 = HashCloudWeatherCell(cell + int2(0, 1), octave, period);
    float corner11 = HashCloudWeatherCell(cell + int2(1, 1), octave, period);
    float lower = lerp(corner00, corner10, weight.x);
    float upper = lerp(corner01, corner11, weight.x);
    return lerp(lower, upper, weight.y);
}

// The map's coverage density in [0, 1] at a layer point before the vertical profile. Octave k samples at 2^k times
// the first octave's frequency with weight 2^-k; a logistic remap makes the sum close to uniformly distributed, so
// thresholding it at 1 - coverage covers about that fraction of the area.
float SampleCloudWeatherCoverage(in CloudLayerParameters cloud, in float3 positionLocal)
{
    float2 positionCells = positionLocal.xz * cloud.Phase.w - cloud.Weather.zw;
    float sum = 0;
    float weightSum = 0;
    float frequency = 1;
    float amplitude = 1;
    for (uint octave = 0; octave < CLOUD_WEATHER_OCTAVES; ++octave)
    {
        sum += amplitude * SampleCloudWeatherOctave(positionCells * frequency, octave);
        weightSum += amplitude;
        frequency *= 2;
        amplitude *= 0.5;
    }
    float noise = sum / weightSum;
    float uniformNoise = 1 / (1 + exp((0.5 - noise) / CLOUD_WEATHER_LOGISTIC_SCALE));
    return saturate((uniformNoise - cloud.Weather.x) / CLOUD_WEATHER_COVERAGE_EDGE);
}

// Weather multiplier of the layer's extinction at a point: one without weather. A column of coverage density w
// reaches the fraction lerp(1, w, type) of the slab's thickness and thins out over CLOUD_WEATHER_TOP_ROUNDING above
// it. Full coverage gives exactly one at every point, so the homogeneous layer is reproduced.
float ComputeCloudWeatherFactor(in CloudLayerParameters cloud, in float3 positionLocal)
{
    if (HasCloudLayerWeather(cloud) == false)
    {
        return 1;
    }
    float coverage = SampleCloudWeatherCoverage(cloud, positionLocal);
    float columnTop = lerp(1, coverage, cloud.Weather.y);
    float height = saturate((GetCloudLayerAltitude(cloud, positionLocal) - cloud.UpWorld.w) /
                            (cloud.AxisZWorld.w - cloud.UpWorld.w));
    return coverage * saturate((columnTop - height) / CLOUD_WEATHER_TOP_ROUNDING + 1);
}

// Mean weather multiplier over `steps` midpoints of [0, lengthMetres] toward the Sun.
float ComputeCloudWeatherPathMean(in CloudLayerParameters cloud,
                                  in float3 positionLocal,
                                  in float3 directionLocal,
                                  float lengthMetres,
                                  uint steps)
{
    float sum = 0;
    for (uint step = 0; step < steps; ++step)
    {
        float distanceMetres = (float(step) + 0.5) * lengthMetres / float(steps);
        sum += ComputeCloudWeatherFactor(cloud, positionLocal + distanceMetres * directionLocal);
    }
    return sum / float(steps);
}

CloudLayerMedium SampleCloudLayerMedium(in CloudLayerParameters cloud, in float3 positionLocal)
{
    CloudLayerMedium medium;
    medium.Extinction = cloud.Medium.z;
    medium.Source = 0;
    if (HasCloudLayerTestField(cloud) == true)
    {
        float4 region = GetCloudLayerSplitSide(cloud, positionLocal) < 0 ? cloud.TestRegion0 : cloud.TestRegion1;
        medium.Extinction = region.w;
        medium.Source = region.xyz;
    }
    return medium;
}

// Distance along originLocal + t * directionLocal, t > 0, where the ray crosses the test field's plane, or
// fallbackMetres when it has no test field, is parallel to the plane or crosses it behind the origin.
float GetCloudLayerSplitDistance(in CloudLayerParameters cloud,
                                 in float3 originLocal,
                                 in float3 directionLocal,
                                 float fallbackMetres)
{
    float rate = dot(directionLocal, cloud.TestSplit.xyz);
    if (HasCloudLayerTestField(cloud) == false || abs(rate) < CLOUD_LAYER_PARALLEL_EPSILON)
    {
        return fallbackMetres;
    }
    float distanceMetres = -GetCloudLayerSplitSide(cloud, originLocal) / rate;
    return distanceMetres > 0 ? distanceMetres : fallbackMetres;
}

// Optical depth before the edge fade from positionLocal along directionLocal for lengthMetres, where the point's
// own extinction is extinction. A test field's path is split at its plane.
float ComputeCloudLayerPathDepth(in CloudLayerParameters cloud,
                                 in float3 positionLocal,
                                 in float3 directionLocal,
                                 float extinction,
                                 float lengthMetres)
{
    float splitMetres = GetCloudLayerSplitDistance(cloud, positionLocal, directionLocal, lengthMetres);
    if (splitMetres >= lengthMetres)
    {
        return extinction * lengthMetres;
    }
    float beyond = GetCloudLayerSplitSide(cloud, positionLocal) < 0 ? cloud.TestRegion1.w : cloud.TestRegion0.w;
    return extinction * splitMetres + beyond * (lengthMetres - splitMetres);
}

float3 ToCloudLayerLocal(in CloudLayerParameters cloud, in float3 directionWorld)
{
    return float3(dot(directionWorld, cloud.AxisXWorld.xyz),
                  dot(directionWorld, cloud.UpWorld.xyz),
                  dot(directionWorld, cloud.AxisZWorld.xyz));
}

// Clip [inoutNear, inoutFar] to one axis's slab. A ray parallel to the faces and outside them empties the interval.
void ClipCloudLayerAxis(float origin,
                        float direction,
                        float minimum,
                        float maximum,
                        inout float inoutNear,
                        inout float inoutFar)
{
    if (abs(direction) < CLOUD_LAYER_PARALLEL_EPSILON)
    {
        if (origin < minimum || origin > maximum)
        {
            inoutNear = 1;
            inoutFar = 0;
        }
        return;
    }
    float first = (minimum - origin) / direction;
    float second = (maximum - origin) / direction;
    inoutNear = max(inoutNear, min(first, second));
    inoutFar = min(inoutFar, max(first, second));
}

// The interval [outFirst, outSecond] of t where a t^2 + b t + c <= 0 for a >= 0, or false when it is empty. A
// negligible quadratic term is solved as linear, unbounded on one side up to CLOUD_LAYER_MAXIMUM_PATH_METRES. The
// roots use the cancellation-free form q = -(b + sign(b) sqrt(b^2 - 4 a c)) / 2, roots q / a and c / q.
bool SolveCloudLayerBelow(float a, float b, float c, out float outFirst, out float outSecond)
{
    const float UNBOUNDED = CLOUD_LAYER_MAXIMUM_PATH_METRES;
    // Below this, a t^2 changes the altitude by under a millimetre over the longest admitted path.
    const float NEGLIGIBLE_QUADRATIC = 1e-15;
    outFirst = -UNBOUNDED;
    outSecond = UNBOUNDED;
    if (a < NEGLIGIBLE_QUADRATIC)
    {
        if (abs(b) < CLOUD_LAYER_PARALLEL_EPSILON)
        {
            return c <= 0;
        }
        float root = -c / b;
        outFirst = b > 0 ? -UNBOUNDED : root;
        outSecond = b > 0 ? root : UNBOUNDED;
        return true;
    }
    float discriminant = b * b - 4 * a * c;
    if (discriminant < 0)
    {
        return false;
    }
    const float HALF = 0.5;
    float q = -HALF * (b + (b < 0 ? -1 : 1) * sqrt(discriminant));
    float first = q / a;
    float second = q != 0 ? c / q : first;
    outFirst = min(first, second);
    outSecond = max(first, second);
    return true;
}

// The two pieces of a view ray inside a curved layer. A straight ray that dips below the base and rises out of it
// again, as the planet's surface falls away under it, crosses the slab twice: a camera inside or above the slab
// leaves it through the base and re-enters it about a couple of hundred kilometres away, where the far deck lies
// beyond the horizon. A flat layer, and any ray that does not dip through the base, has only the Near piece.
enum CloudLayerPiece : uint
{
    Near,
    Far,
};
// Count of CloudLayerPiece values; a caller composes CloudLayerPiece(CLOUD_LAYER_PIECES - 1 - i) for i in [0, count),
// back to front.
static const uint CLOUD_LAYER_PIECES = 2;

// Clip [inoutNear, inoutFar] to one piece of the curved layer between the base and top altitudes, where the altitude
// along the ray is the quadratic a t^2 + b t + c. The part below the base splits the layer in two along a ray that
// dips through it: Near keeps the piece the ray reaches first, and Far the one after the dip, empty when there is
// none.
void ClipCloudLayerCurvedAltitude(in CloudLayerParameters cloud,
                                  in float3 originLocal,
                                  in float3 directionLocal,
                                  CloudLayerPiece piece,
                                  inout float inoutNear,
                                  inout float inoutFar)
{
    const float TWICE = 2;
    float curvature = GetCloudLayerCurvature(cloud);
    float a = curvature * dot(directionLocal.xz, directionLocal.xz);
    float b = directionLocal.y + TWICE * curvature * dot(originLocal.xz, directionLocal.xz);
    float c = GetCloudLayerAltitude(cloud, originLocal);
    float first;
    float second;
    if (SolveCloudLayerBelow(a, b, c - cloud.AxisZWorld.w, first, second) == false)
    {
        inoutNear = 1;
        inoutFar = 0;
        return;
    }
    inoutNear = max(inoutNear, first);
    inoutFar = min(inoutFar, second);
    bool isBelowBase = SolveCloudLayerBelow(a, b, c - cloud.UpWorld.w, first, second);
    bool hasDip = isBelowBase == true && inoutNear < first;
    if (piece == CloudLayerPiece::Far)
    {
        if (hasDip == true)
        {
            inoutNear = max(inoutNear, second);
        }
        else
        {
            inoutNear = 1;
            inoutFar = 0;
        }
        return;
    }
    if (hasDip == true)
    {
        inoutFar = min(inoutFar, first);
    }
    else if (isBelowBase == true)
    {
        inoutNear = max(inoutNear, second);
    }
}

// One piece (CloudLayerPiece) of [0, maximumMetres] along originLocal + t * directionLocal inside the layer: the
// footprint's box, and between the base and top altitudes, flat or following the planet (GetCloudLayerCurvature).
bool IntersectCloudLayerPiece(in CloudLayerParameters cloud,
                              in float3 originLocal,
                              in float3 directionLocal,
                              float maximumMetres,
                              CloudLayerPiece piece,
                              out float outNear,
                              out float outFar)
{
    float near = 0;
    float far = maximumMetres;
    ClipCloudLayerAxis(originLocal.x, directionLocal.x, -cloud.Medium.x, cloud.Medium.x, near, far);
    if (GetCloudLayerCurvature(cloud) > 0)
    {
        ClipCloudLayerCurvedAltitude(cloud, originLocal, directionLocal, piece, near, far);
    }
    else if (piece == CloudLayerPiece::Near)
    {
        ClipCloudLayerAxis(originLocal.y, directionLocal.y, cloud.UpWorld.w, cloud.AxisZWorld.w, near, far);
    }
    else
    {
        near = 1;
        far = 0;
    }
    ClipCloudLayerAxis(originLocal.z, directionLocal.z, -cloud.Medium.y, cloud.Medium.y, near, far);
    outNear = near;
    outFar = far;
    return near < far;
}

// The part of [0, maximumMetres] along originLocal + t * directionLocal inside the layer that the ray reaches first
// (CloudLayerPiece::Near).
bool IntersectCloudLayer(in CloudLayerParameters cloud,
                         in float3 originLocal,
                         in float3 directionLocal,
                         float maximumMetres,
                         out float outNear,
                         out float outFar)
{
    return IntersectCloudLayerPiece(cloud,
                                    originLocal,
                                    directionLocal,
                                    maximumMetres,
                                    CloudLayerPiece::Near,
                                    outNear,
                                    outFar);
}

// Density multiplier: one inside the footprint, falling smoothly to zero over the edge fade at each side.
float ComputeCloudLayerFade(in CloudLayerParameters cloud, in float3 positionLocal)
{
    float inset = min(cloud.Medium.x - abs(positionLocal.x), cloud.Medium.y - abs(positionLocal.z));
    return cloud.CameraLocal.w > 0 ? smoothstep(0, cloud.CameraLocal.w, inset) : 1;
}

// Thanks to Ken Perlin and Eric M. Hoffert, Hypertexture, SIGGRAPH 1989, §2, for multiplying a bounded
// shape density by a spatial modulation. This fixture uses a separable C1 envelope and a deterministic
// polynomial modulation so an independent quadrature can resolve its boundaries.
// https://mrl.cs.nyu.edu/publications/hypertexture/hypertexture.pdf
float3 GetCloudDensityHalfExtent(in CloudLayerParameters cloud)
{
    const float SUPPORT_FRACTION = 0.75;
    return SUPPORT_FRACTION * float3(cloud.Medium.x, (cloud.AxisZWorld.w - cloud.UpWorld.w) * 0.5, cloud.Medium.y);
}

float3 GetCloudDensityCenter(in CloudLayerParameters cloud)
{
    return float3(0, (cloud.UpWorld.w + cloud.AxisZWorld.w) * 0.5, 0);
}

float EvaluateCloudDensityProfile(in CloudLayerParameters cloud, in float3 positionLocal)
{
    float3 normalizedLocal = (positionLocal - GetCloudDensityCenter(cloud)) / GetCloudDensityHalfExtent(cloud);
    if (any(abs(normalizedLocal) >= 1))
    {
        return 0;
    }
    float3 envelope = 1 - normalizedLocal * normalizedLocal;
    float modulation = 0.5 + 0.5 * normalizedLocal.x * normalizedLocal.y * normalizedLocal.z;
    float shape = envelope.x * envelope.y * envelope.z;
    return shape * shape * modulation;
}

float IntegrateCloudDensityPath(in CloudLayerParameters cloud,
                                in float3 positionLocal,
                                in float3 directionLocal,
                                float lengthMetres,
                                uint stepCount)
{
    float sum = 0;
    for (uint step = 0; step < stepCount; ++step)
    {
        float distanceMetres = (float(step) + 0.5) * lengthMetres / float(stepCount);
        sum += EvaluateCloudDensityProfile(cloud, positionLocal + distanceMetres * directionLocal);
    }
    return sum * lengthMetres / float(stepCount);
}

// Thanks to Gunter Knittel, TriangleCaster, Graphics Hardware 1999, §5, for skipping provably empty
// intervals during front-to-back compositing. Keep every original step intersecting the support box.
// Round outward by one additional step to protect the support boundary against float32 cancellation.
// https://diglib.eg.org/handle/10.2312/EGGH.EGGH99.025-034
void GetCloudDensityStepRange(in CloudLayerParameters cloud,
                              in float3 directionLocal,
                              float entryMetres,
                              float exitMetres,
                              float stepLength,
                              uint stepCount,
                              out uint outBegin,
                              out uint outEnd)
{
    float near = 0;
    float far = exitMetres - entryMetres;
    float3 originLocal = cloud.CameraLocal.xyz - GetCloudDensityCenter(cloud);
    float3 halfExtentLocal = GetCloudDensityHalfExtent(cloud);
    // This acceleration bound must be conservative even for a near-parallel ray over a long path.
    float3 atEntryLocal = originLocal + directionLocal * entryMetres;
    float3 atExitLocal = originLocal + directionLocal * exitMetres;
    float3 absoluteExtentLocal = max(abs(atEntryLocal), abs(atExitLocal));
    halfExtentLocal += CLOUD_LAYER_SUPPORT_ROUNDING_MARGIN * (abs(originLocal) + absoluteExtentLocal + halfExtentLocal);
    halfExtentLocal += (exitMetres - entryMetres) * CLOUD_LAYER_PARALLEL_EPSILON;
    ClipCloudLayerAxis(atEntryLocal.x, directionLocal.x, -halfExtentLocal.x, halfExtentLocal.x, near, far);
    ClipCloudLayerAxis(atEntryLocal.y, directionLocal.y, -halfExtentLocal.y, halfExtentLocal.y, near, far);
    ClipCloudLayerAxis(atEntryLocal.z, directionLocal.z, -halfExtentLocal.z, halfExtentLocal.z, near, far);
    if (far < near)
    {
        outBegin = 0;
        outEnd = 0;
        return;
    }
    outBegin = uint(max(floor(near / stepLength) - 1, 0));
    outEnd = uint(min(ceil(far / stepLength) + 1, float(stepCount)));
}

// Keep the full step straddling the split and its neighbours. The ordinary split and sampling rules
// still handle the boundary parts. Near-parallel and exterior crossings retain the full step range.
void GetCloudRegionStepRange(in CloudLayerParameters cloud,
                             in float3 directionLocal,
                             float entryMetres,
                             float exitMetres,
                             float splitMetres,
                             float stepLength,
                             uint stepCount,
                             inout uint inoutBegin,
                             inout uint inoutEnd)
{
    if (splitMetres <= entryMetres || splitMetres >= exitMetres)
    {
        return;
    }
    float rate = dot(directionLocal, cloud.TestSplit.xyz);
    bool isNegativeFirst = rate > 0;
    float firstExtinction = isNegativeFirst == true ? cloud.TestRegion0.w : cloud.TestRegion1.w;
    float lastExtinction = isNegativeFirst == true ? cloud.TestRegion1.w : cloud.TestRegion0.w;
    if (firstExtinction > 0 && lastExtinction > 0)
    {
        return;
    }
    // Keep any step whose classification could differ due to the shader's float32 plane evaluation.
    float scale = abs(cloud.TestSplit.w) +
                  dot(abs(cloud.TestSplit.xyz), abs(cloud.CameraLocal.xyz) + abs(directionLocal) * exitMetres);
    float marginSteps = max(1, ceil(CLOUD_LAYER_SUPPORT_ROUNDING_MARGIN * scale / (abs(rate) * stepLength)));
    if (isfinite(marginSteps) == false || marginSteps >= float(stepCount))
    {
        return;
    }
    float splitStep = (splitMetres - entryMetres) / stepLength;
    if (firstExtinction == 0)
    {
        inoutBegin = uint(max(floor(splitStep) - marginSteps, 0));
    }
    if (lastExtinction == 0)
    {
        inoutEnd = uint(min(ceil(splitStep) + marginSteps, float(stepCount)));
    }
}

// Normalized over the sphere, in inverse steradians. The cosine is between the view direction and the direction
// toward the Sun, so positive asymmetry brightens the cloud around the Sun.
float EvaluateCloudLayerPhase(float asymmetry, float cosine)
{
    const float SPHERE_SOLID_ANGLE_PER_PI = 4;
    float asymmetrySquared = asymmetry * asymmetry;
    float base = 1 + asymmetrySquared - 2 * asymmetry * cosine;
    return (1 - asymmetrySquared) / (SPHERE_SOLID_ANGLE_PER_PI * PI * base * sqrt(base));
}

// Thanks to Tomoyuki Nishita, Yoshinori Dobashi and Eihachiro Nakamae, Display of Clouds Taking into
// Account Multiple Anisotropic Scattering and Sky Light, SIGGRAPH 1996, for separating the sky source
// from higher scattering orders. This bounded probe uses the camera's atmospheric sky table at every
// point in the slab, with no cloud attenuation on incoming sky paths. Solar disk light stays in the Sun term.
// https://cgl.ethz.ch/Downloads/Seminar_Arbeiten/2002_03/nishitaSiggraph96clouds.pdf
float3 EvaluateCloudIncidentSky(Texture2D<float4> skyTable,
                                in CloudLayerParameters cloud,
                                in float3 directionWorld,
                                in float3 upWorld,
                                in float3 sunWorld,
                                in float3 solarIlluminance,
                                float height)
{
    if (cloud.IncidentSky.w <= 0 || all(solarIlluminance == 0))
    {
        return cloud.IncidentSky.xyz;
    }
    const uint ZENITH_COUNT = 4;
    const uint AZIMUTH_COUNT = 8;
    float3 tangentWorld;
    float3 bitangentWorld;
    MakeOrthonormalBasis(upWorld, tangentWorld, bitangentWorld);
    float horizon = ComputeHorizonCosine(height);
    float3 incident = 0;
    float phaseSum = 0;
    for (uint row = 0; row < ZENITH_COUNT; ++row)
    {
        float cosine = 2 * (float(row) + 0.5) / ZENITH_COUNT - 1;
        float radial = sqrt(1 - cosine * cosine);
        for (uint column = 0; column < AZIMUTH_COUNT; ++column)
        {
            float azimuth = 2 * PI * (float(column) + 0.5) / AZIMUTH_COUNT;
            float3 incomingWorld =
                cosine * upWorld + radial * (cos(azimuth) * tangentWorld + sin(azimuth) * bitangentWorld);
            float phase = EvaluateCloudLayerPhase(cloud.Phase.x, clamp(dot(directionWorld, incomingWorld), -1, 1));
            phaseSum += phase;
            if (cosine >= horizon)
            {
                incident += phase * SampleAtmosphereSky(skyTable, incomingWorld, upWorld, sunWorld, height);
            }
        }
    }
    // All directions have equal solid angle. Normalizing the discrete phase preserves a uniform incident field.
    return cloud.IncidentSky.xyz + cloud.IncidentSky.w * (incident / phaseSum) * solarIlluminance;
}

// Mean radiance, per unit solar illuminance above the slab, of the light scattered at least once at a point of the
// slab, from a conservative two-stream solution for a horizontally homogeneous slab with the point's extinction. The
// Sun's horizontal flux F0 = sunCosine enters the top; the bottom is black. With k = 1 - g, the slab's vertical optical
// depth tau and t from the top, the net flux is N = F0 / (1 + k tau) and the mean intensity of both streams is
// J = N (1 + 2 k (tau - t)) / (2 pi). Removing the unscattered beam's share, sunTransmittance / (4 pi), leaves the
// light whose next scattering is second order or higher; single scattering stays exact in the Sun term.
float ComputeCloudLayerDiffuseRadiance(in CloudLayerParameters cloud,
                                       in float3 positionLocal,
                                       float extinction,
                                       float sunCosine,
                                       float sunTransmittance)
{
    if (sunCosine <= 0 || extinction <= 0)
    {
        return 0;
    }
    const float STREAM_SOLID_ANGLE_PER_PI = 2;
    const float SPHERE_SOLID_ANGLE_PER_PI = 4;
    float k = 1 - cloud.Phase.x;
    float thickness = cloud.AxisZWorld.w - cloud.UpWorld.w;
    // tau - t is the optical depth between the point and the bottom.
    float depthToBottom =
        extinction * clamp(GetCloudLayerAltitude(cloud, positionLocal) - cloud.UpWorld.w, 0, thickness);
    float netFlux = sunCosine / (1 + k * extinction * thickness);
    float meanIntensity = netFlux * (1 + 2 * k * depthToBottom) / (STREAM_SOLID_ANGLE_PER_PI * PI);
    return max(meanIntensity - sunTransmittance / (SPHERE_SOLID_ANGLE_PER_PI * PI), 0);
}

// Optical depth of the layer along [0, lengthMetres] from startLocal in directionLocal, a path toward the Sun inside
// the layer. Apply the edge fade to the selected field: split the two-region field at its plane and sample
// procedural density at stepCount midpoints.
float ComputeCloudLayerLightDepth(in CloudLayerParameters cloud,
                                  in float3 startLocal,
                                  in float3 directionLocal,
                                  float lengthMetres,
                                  float fade,
                                  uint stepCount)
{
    if (cloud.Validation.y > 0)
    {
        return fade * cloud.Medium.z *
               IntegrateCloudDensityPath(cloud, startLocal, directionLocal, lengthMetres, stepCount);
    }
    CloudLayerMedium medium = SampleCloudLayerMedium(cloud, startLocal);
    return HasCloudLayerWeather(cloud) == true
               ? fade * (medium.Extinction *
                         ComputeCloudWeatherPathMean(cloud, startLocal, directionLocal, lengthMetres, stepCount) *
                         lengthMetres)
               : fade * ComputeCloudLayerPathDepth(cloud, startLocal, directionLocal, medium.Extinction, lengthMetres);
}

// Transmittance of the layer from a receiver at positionLocal toward the Sun (unit sunLocal), the cloud's share of
// the matched direct Sun's visibility. The light ray is clipped to the layer like a view ray, so a receiver below,
// inside, above or beside the footprint takes exactly the part of the layer the ray crosses; the edge fade is the
// one at the crossed part's midpoint. A disabled layer, or a ray that misses it, transmits everything.
float ComputeCloudLayerSunTransmittance(in CloudLayerParameters cloud, in float3 positionLocal, in float3 sunLocal)
{
    float near;
    float far;
    if (cloud.AxisXWorld.w <= 0 ||
        IntersectCloudLayer(cloud, positionLocal, sunLocal, CLOUD_LAYER_MAXIMUM_PATH_METRES, near, far) == false)
    {
        return 1;
    }
    const float HALF = 0.5;
    float3 startLocal = positionLocal + near * sunLocal;
    float fade = ComputeCloudLayerFade(cloud, positionLocal + HALF * (near + far) * sunLocal);
    return exp(-ComputeCloudLayerLightDepth(cloud, startLocal, sunLocal, far - near, fade, CLOUD_LAYER_SHADOW_STEPS));
}

// The layer in the environment light, seen from the view's camera: what every environment direction shares, prepared
// once per pixel. Environment light is low frequency, so the layer counts at its mean cover (one for a homogeneous
// layer, the weather coverage otherwise) instead of its map, and a direction's crossed length is the layer's vertical
// span on its side of the camera divided by the direction's up cosine: the footprint's edges and the curvature only
// change near-horizon paths, which cross opaque cloud either way. The cloud's radiance per unit solar illuminance at
// the layer comes from the same conservative two-stream deck as ComputeCloudLayerDiffuseRadiance: with k = 1 - g, tau
// the deck's vertical optical depth and mu0 the Sun's cosine, N = mu0 / (1 + k tau). Looking up, the base sends the
// light the deck transmitted diffusely, (N - mu0 exp(-tau / mu0)) / pi; looking down, the top sends the light it
// reflected, N k tau / pi.
struct CloudLayerEnvironment
{
    float Cover;        // Mean cover in [0, 1]; zero without a drawn layer.
    float Extinction;   // Per metre.
    float SpanAbove;    // Metres of the layer above the camera.
    float SpanBelow;    // Metres of the layer below the camera.
    float BaseRadiance; // Per unit solar illuminance at the layer.
    float TopRadiance;  // Per unit solar illuminance at the layer.
};

CloudLayerEnvironment PrepareCloudLayerEnvironment(in CloudLayerParameters cloud, float sunCosine)
{
    CloudLayerEnvironment environment;
    environment.Cover = 0;
    environment.Extinction = 0;
    environment.SpanAbove = 0;
    environment.SpanBelow = 0;
    environment.BaseRadiance = 0;
    environment.TopRadiance = 0;
    if (cloud.AxisXWorld.w <= 0)
    {
        return environment;
    }
    float base = cloud.UpWorld.w;
    float top = cloud.AxisZWorld.w;
    float altitude = GetCloudLayerAltitude(cloud, cloud.CameraLocal.xyz);
    environment.Cover =
        HasCloudLayerWeather(cloud) == true ? saturate((1 - cloud.Weather.x) / (1 + CLOUD_WEATHER_COVERAGE_EDGE)) : 1;
    environment.Extinction = cloud.Medium.z;
    environment.SpanAbove = max(top - max(altitude, base), 0);
    environment.SpanBelow = max(min(altitude, top) - base, 0);
    if (sunCosine > 0)
    {
        float k = 1 - cloud.Phase.x;
        float depth = cloud.Medium.z * (top - base);
        float netFlux = sunCosine / (1 + k * depth);
        environment.BaseRadiance = max(netFlux - sunCosine * exp(-depth / sunCosine), 0) / PI;
        environment.TopRadiance = netFlux * k * depth / PI;
    }
    return environment;
}

// The fraction of the clear sky that shows through the layer along a direction whose cosine to the layer's up is
// upCosine, and in outRadiance the cloud's radiance in that direction, already weighted by the cloud's share.
float EvaluateCloudLayerEnvironment(in CloudLayerEnvironment environment, float upCosine, out float outRadiance)
{
    const float SMALLEST_COSINE = 0.0001;
    float span = upCosine >= 0 ? environment.SpanAbove : environment.SpanBelow;
    float crossed = span / max(abs(upCosine), SMALLEST_COSINE);
    float opacity = span > 0 ? environment.Cover * (1 - exp(-environment.Extinction * crossed)) : 0;
    outRadiance = opacity * (upCosine >= 0 ? environment.BaseRadiance : environment.TopRadiance);
    return 1 - opacity;
}

// The layer's shade on the air for IntegrateShadedAtmosphere: the environment model's mean cover and extinction
// (PrepareCloudLayerEnvironment), the base and top in kilometres above the anchor's ground, and the base's two-stream
// radiance lit by the Sun through the air down to the layer's middle height, per unit solar illuminance at the top of
// the atmosphere. Only a weather layer, the World's clouds, shades the air: a disabled layer and the homogeneous
// validation slab leave it clear, so the slab's analytic transport tests keep their clear-air reference.
AtmosphereCloudShade
PrepareAtmosphereCloudShade(in CloudLayerParameters cloud, Texture2D<float4> transmittanceTable, in float3 sunWorld)
{
    AtmosphereCloudShade shade = GetClearAtmosphereShade();
    if (cloud.AxisXWorld.w <= 0 || HasCloudLayerWeather(cloud) == false)
    {
        return shade;
    }
    float sunCosine = clamp(dot(cloud.UpWorld.xyz, sunWorld), -1, 1);
    CloudLayerEnvironment environment = PrepareCloudLayerEnvironment(cloud, sunCosine);
    shade.Cover = environment.Cover;
    shade.Extinction = environment.Extinction * CLOUD_LAYER_METRES_PER_KILOMETRE;
    shade.BaseHeight = cloud.UpWorld.w / CLOUD_LAYER_METRES_PER_KILOMETRE;
    shade.TopHeight = cloud.AxisZWorld.w / CLOUD_LAYER_METRES_PER_KILOMETRE;
    const float HALF = 0.5;
    float middleHeight = HALF * (shade.BaseHeight + shade.TopHeight);
    if (environment.BaseRadiance > 0 && sunCosine >= ComputeHorizonCosine(middleHeight))
    {
        shade.BaseRadiance =
            SampleTransmittance(transmittanceTable, middleHeight, sunCosine) * environment.BaseRadiance;
    }
    return shade;
}

// Layer-frame X and Z of the cloud shadow map's first texel corner. The map is centred on the view's camera, snapped
// to whole texels, so its texels stay put under a moving camera and the map pass and the resolve agree on them.
float2 GetCloudShadowMapCorner(in CloudLayerParameters cloud)
{
    const float HALF = 0.5;
    return (floor(cloud.CameraLocal.xz / CLOUD_SHADOW_MAP_TEXEL_METRES) - HALF * float(CLOUD_SHADOW_MAP_SIZE)) *
           CLOUD_SHADOW_MAP_TEXEL_METRES;
}

// One texel of the cloud shadow map: the layer's transmittance toward the light it follows (cloud.ShadowWorld, the Sun
// or the Moon) from just below the base, flat or curved, under the texel's centre (ComputeCloudLayerSunTransmittance).
// A receiver below the base whose light ray enters through the base sees the same transmittance as that base point.
float ComputeCloudShadowMapTexel(in CloudLayerParameters cloud, in uint2 texel)
{
    const float HALF = 0.5;
    float2 positionXz = GetCloudShadowMapCorner(cloud) + (float2(texel) + HALF) * CLOUD_SHADOW_MAP_TEXEL_METRES;
    float positionY = cloud.UpWorld.w - GetCloudLayerCurvature(cloud) * dot(positionXz, positionXz) -
                      CLOUD_SHADOW_MAP_BELOW_BASE_METRES;
    return ComputeCloudLayerSunTransmittance(cloud,
                                             float3(positionXz.x, positionY, positionXz.y),
                                             ToCloudLayerLocal(cloud, cloud.ShadowWorld.xyz));
}

// The cloud layer's transmittance from a receiver at positionLocal toward a distant light (unit lightLocal), read from
// the cloud shadow map (ComputeCloudShadowMapTexel) in the rows of tableTexture from CLOUD_SHADOW_MAP_ROW when the map
// follows that light (hasMap). A light ray that misses the layer transmits everything. A receiver below the base whose
// ray enters through the base inside the map takes the map bilinearly at the entry point. Any other receiver (inside
// or beside the layer, or entering beyond the map), and every receiver of a light the map does not follow, uses the
// layer at its mean cover over the span above it, the environment's low-frequency estimate.
float SampleCloudShadowMap(Texture2D<float4> tableTexture,
                           in CloudLayerParameters cloud,
                           in float3 positionLocal,
                           in float3 lightLocal,
                           bool hasMap)
{
    float near;
    float far;
    if (cloud.AxisXWorld.w <= 0 ||
        IntersectCloudLayer(cloud, positionLocal, lightLocal, CLOUD_LAYER_MAXIMUM_PATH_METRES, near, far) == false)
    {
        return 1;
    }
    const float HALF = 0.5;
    float base = cloud.UpWorld.w;
    float3 entryLocal = positionLocal + near * lightLocal;
    if (hasMap == true && near > 0 &&
        GetCloudLayerAltitude(cloud, entryLocal) <= base + CLOUD_SHADOW_MAP_BASE_TOLERANCE_METRES)
    {
        float2 texel = (entryLocal.xz - GetCloudShadowMapCorner(cloud)) / CLOUD_SHADOW_MAP_TEXEL_METRES - HALF;
        float last = float(CLOUD_SHADOW_MAP_SIZE - 1);
        if (all(texel >= 0) && all(texel <= last))
        {
            // The table's own bilinear region read (SampleAtmosphereRegion), at the map's rows.
            return SampleAtmosphereRegion(tableTexture,
                                          texel / last,
                                          int2(CLOUD_SHADOW_MAP_SIZE, CLOUD_SHADOW_MAP_SIZE),
                                          CLOUD_SHADOW_MAP_ROW)
                .r;
        }
    }
    const float SMALLEST_COSINE = 0.0001;
    float cover =
        HasCloudLayerWeather(cloud) == true ? saturate((1 - cloud.Weather.x) / (1 + CLOUD_WEATHER_COVERAGE_EDGE)) : 1;
    float thickness = cloud.AxisZWorld.w - base;
    float span = clamp(cloud.AxisZWorld.w - max(GetCloudLayerAltitude(cloud, positionLocal), base), 0, thickness);
    return 1 - cover * (1 - exp(-cloud.Medium.z * span / max(lightLocal.y, SMALLEST_COSINE)));
}

// The per-ray inputs of IntegrateCloudLayer shared by every part of its march.
struct CloudLayerRay
{
    float3 RayLocal; // Unit view ray in the layer frame (+X, +Y up, +Z).
    float3 SunLocal; // Unit direction toward the Sun in the layer frame.
    float3 SolarIlluminance;
    float3 IncidentSkyRadiance;
    float Phase;
    float ScatteringCosine;
    float Height;
    float ZenithCosine;
    float SolarZenithCosine;
    float SampleOffset; // Position of each part's sample within the part: one half (the midpoint) or a hash.
    // The Moon's counterparts of the Sun's fields, read only when HasCloudLayerMoon.
    float3 MoonLocal;
    float3 LunarIlluminance;
    float LunarPhase;
    float LunarScatteringCosine;
    float LunarZenithCosine;
};

// One distant light (the Sun or the Moon) at a sample of the view march, at altitude kilometres and distance
// kilometres from the camera. lightLocal, illuminance (above the air), phase, scatteringCosine (view to light) and
// zenithCosine (the light's at the camera) describe the light. Returns in w the scattered radiance per unit
// scattering coefficient and unit illuminance at the sample, phase * T + diffuse, where T is the layer's
// transmittance toward the light and diffuse the slab's multiply scattered light (ComputeCloudLayerDiffuseRadiance),
// and in xyz the light's illuminance through the air at the sample. All zero when the light is below the sample's
// horizon, has no illuminance or misses the layer.
float4 EvaluateCloudLayerLight(Texture2D<float4> transmittanceTable,
                               in CloudLayerParameters cloud,
                               in CloudLayerRay ray,
                               in float3 positionLocal,
                               float extinction,
                               float fade,
                               float altitude,
                               float distance,
                               in float3 lightLocal,
                               in float3 illuminance,
                               float phase,
                               float scatteringCosine,
                               float zenithCosine)
{
    float radius = GROUND_RADIUS + ray.Height;
    float sampleCosine =
        clamp((radius * zenithCosine + distance * scatteringCosine) / (GROUND_RADIUS + altitude), -1, 1);
    float lightNear;
    float lightFar;
    if (any(illuminance > 0) == false || sampleCosine < ComputeHorizonCosine(altitude) ||
        IntersectCloudLayer(cloud, positionLocal, lightLocal, CLOUD_LAYER_MAXIMUM_PATH_METRES, lightNear, lightFar) ==
            false)
    {
        return 0;
    }
    float lightDepth =
        ComputeCloudLayerLightDepth(cloud, positionLocal, lightLocal, lightFar, fade, CLOUD_LAYER_SUN_STEPS);
    float3 air = illuminance * SampleTransmittance(transmittanceTable, altitude, sampleCosine);
    float lightTransmittance = exp(-lightDepth);
    float diffuse =
        cloud.Validation.w > 0
            ? 0
            : ComputeCloudLayerDiffuseRadiance(cloud, positionLocal, extinction, lightLocal.y, lightTransmittance);
    return float4(air, phase * lightTransmittance + diffuse);
}

// Add one homogeneous part [startMetres, endMetres] of the view ray, sampled at ray.SampleOffset, to inoutSegment. Its
// transmittance is exact for the part's constant density. The source can include test emission, single scattering
// of the optional incident sky, direct Sun scattering attenuated by the air and the slab, and the slab's
// multiply scattered solar light (ComputeCloudLayerDiffuseRadiance); with HasCloudLayerMoon, the same two terms of
// the Moon (EvaluateCloudLayerLight).
void AccumulateCloudLayerPart(Texture2D<float4> transmittanceTable,
                              in CloudLayerParameters cloud,
                              in CloudLayerRay ray,
                              float startMetres,
                              float endMetres,
                              inout CloudLayerSegment inoutSegment)
{
    float partLength = endMetres - startMetres;
    if (partLength <= 0)
    {
        return;
    }
    float distanceMetres = startMetres + ray.SampleOffset * partLength;
    float3 positionLocal = cloud.CameraLocal.xyz + distanceMetres * ray.RayLocal;
    CloudLayerMedium medium = SampleCloudLayerMedium(cloud, positionLocal);
    bool hasTestField = HasCloudLayerTestField(cloud);
    if (cloud.Validation.z > 0 && hasTestField == true && medium.Extinction == 0)
    {
        return;
    }
    float fade = ComputeCloudLayerFade(cloud, positionLocal);
    float weather = ComputeCloudWeatherFactor(cloud, positionLocal);
    float profile = cloud.Validation.y > 0 ? EvaluateCloudDensityProfile(cloud, positionLocal) : 1;
    float extinction = fade * medium.Extinction * weather * profile;
    float scattering = hasTestField == true ? extinction * cloud.Phase.z : fade * cloud.Medium.w * weather * profile;
    float opticalDepth = extinction * partLength;
    float partTransmittance = exp(-opticalDepth);
    float integrated =
        opticalDepth < OPTICAL_DEPTH_LINEAR_THRESHOLD ? 1 - opticalDepth * 0.5 : (1 - partTransmittance) / opticalDepth;
    // The emission integrates to source * (1 - partTransmittance).
    float viewWeight = inoutSegment.Transmittance * integrated * partLength;
    inoutSegment.Radiance += (inoutSegment.Transmittance * integrated * opticalDepth) * medium.Source +
                             (viewWeight * scattering) * ray.IncidentSkyRadiance;
    float distance = distanceMetres / CLOUD_LAYER_METRES_PER_KILOMETRE;
    float altitude = ComputeAltitude(ray.Height, ray.ZenithCosine, distance);
    if (scattering > 0)
    {
        float4 sun = EvaluateCloudLayerLight(transmittanceTable,
                                             cloud,
                                             ray,
                                             positionLocal,
                                             extinction,
                                             fade,
                                             altitude,
                                             distance,
                                             ray.SunLocal,
                                             ray.SolarIlluminance,
                                             ray.Phase,
                                             ray.ScatteringCosine,
                                             ray.SolarZenithCosine);
        inoutSegment.Radiance += (viewWeight * scattering * sun.w) * sun.xyz;
        if (HasCloudLayerMoon(cloud) == true)
        {
            float4 moon = EvaluateCloudLayerLight(transmittanceTable,
                                                  cloud,
                                                  ray,
                                                  positionLocal,
                                                  extinction,
                                                  fade,
                                                  altitude,
                                                  distance,
                                                  ray.MoonLocal,
                                                  ray.LunarIlluminance,
                                                  ray.LunarPhase,
                                                  ray.LunarScatteringCosine,
                                                  ray.LunarZenithCosine);
            inoutSegment.Radiance += (viewWeight * scattering * moon.w) * moon.xyz;
        }
    }
    inoutSegment.Transmittance *= partTransmittance;
}

// Steps of the view march over a clipped path of pathMetres: the validation override, or CLOUD_LAYER_STEPS. A weather
// layer's grazing path can run for over a hundred kilometres through the slab, where 32 steps would each span several
// of the map's features and leave its clouds as hashed grain, so it takes enough steps that none is longer than the
// feature size over CLOUD_WEATHER_STEPS_PER_FEATURE, up to CLOUD_WEATHER_MAXIMUM_STEPS.
uint GetCloudLayerViewStepCount(in CloudLayerParameters cloud, float pathMetres)
{
    if (cloud.Validation.x > 0)
    {
        return uint(cloud.Validation.x);
    }
    if (HasCloudLayerWeather(cloud) == false)
    {
        return CLOUD_LAYER_STEPS;
    }
    float steps = ceil(pathMetres * cloud.Phase.w * CLOUD_WEATHER_STEPS_PER_FEATURE);
    return isfinite(steps) == true ? uint(clamp(steps, float(CLOUD_LAYER_STEPS), float(CLOUD_WEATHER_MAXIMUM_STEPS)))
                                   : CLOUD_LAYER_STEPS;
}

// Weather and fade multiplier of the extinction at the sample of the view-march step [startMetres, startMetres +
// stepLength]: zero where the step's sample is in clear air.
float SampleCloudLayerStepDensity(in CloudLayerParameters cloud,
                                  in CloudLayerRay ray,
                                  float startMetres,
                                  float stepLength)
{
    float3 positionLocal = cloud.CameraLocal.xyz + (startMetres + ray.SampleOffset * stepLength) * ray.RayLocal;
    float profile = cloud.Validation.y > 0 ? EvaluateCloudDensityProfile(cloud, positionLocal) : 1;
    return ComputeCloudLayerFade(cloud, positionLocal) * ComputeCloudWeatherFactor(cloud, positionLocal) * profile;
}

// Length of a weather layer's view-march step that starts distanceMetres from the camera, on a piece that ends at
// exitMetres after pathMetres: the longer of the map's feature size over CLOUD_WEATHER_FINE_STEPS_PER_FEATURE and the
// distance over CLOUD_WEATHER_STEPS_PER_DISTANCE, so a step depends on where it is and not on how far the path runs on
// behind it, but no longer than the path over CLOUD_LAYER_STEPS, so a short path keeps the homogeneous layer's
// resolution. The last step, and a step that would pass exitMetres, ends there.
float GetCloudWeatherStepLength(in CloudLayerParameters cloud,
                                float distanceMetres,
                                float exitMetres,
                                float pathMetres,
                                bool isLast)
{
    float remainingMetres = exitMetres - distanceMetres;
    float length = min(max(1 / (cloud.Phase.w * CLOUD_WEATHER_FINE_STEPS_PER_FEATURE),
                           distanceMetres / CLOUD_WEATHER_STEPS_PER_DISTANCE),
                       pathMetres / float(CLOUD_LAYER_STEPS));
    return isLast == true || isfinite(length) == false || length <= 0 ? remainingMetres : min(length, remainingMetres);
}

// March a weather layer's piece [entryMetres, exitMetres] in two levels into inoutSegment. Steps grow with the distance
// (GetCloudWeatherStepLength). A step whose three samples (its own and its neighbours') are in clear air adds nothing;
// one that reaches a cloud is marched in parts of CLOUD_WEATHER_PART_OPTICAL_DEPTH at the densest of those samples and
// the previous part's (from its transmittance), or at CLOUD_WEATHER_PART_DENSITY_FLOOR where that is thinner. A cloud
// is opaque within a few tens of metres, and one sample per long step would light each pixel from a hashed depth in it
// and leave grain; parts of a fixed length would spend the ray's parts in the thin edges of the clouds in front. The
// ray marches at most CLOUD_WEATHER_PART_BUDGET parts; the last takes the rest of its step, and a later step that
// reaches a cloud is one part. The march stops once the transmittance falls below CLOUD_WEATHER_MINIMUM_TRANSMITTANCE
// and counts the rest of the piece as opaque: the Sun's disk is about 10^4 times brighter than the sky, so the
// thousandth left would show it through a cloud whose true transmittance is far smaller.
void MarchCloudWeatherPiece(Texture2D<float4> transmittanceTable,
                            in CloudLayerParameters cloud,
                            in CloudLayerRay ray,
                            float entryMetres,
                            float exitMetres,
                            inout CloudLayerSegment inoutSegment)
{
    uint partBudget = CLOUD_WEATHER_PART_BUDGET;
    float startMetres = entryMetres;
    float pathMetres = exitMetres - entryMetres;
    float stepLength = GetCloudWeatherStepLength(cloud, startMetres, exitMetres, pathMetres, false);
    float previousDensity = 0;
    float density = SampleCloudLayerStepDensity(cloud, ray, startMetres, stepLength);
    for (uint step = 0; step < CLOUD_WEATHER_MAXIMUM_MARCH_STEPS && startMetres < exitMetres; ++step)
    {
        float endMetres = startMetres + stepLength;
        float nextLength = 0;
        float nextDensity = 0;
        if (endMetres < exitMetres)
        {
            nextLength = GetCloudWeatherStepLength(cloud,
                                                   endMetres,
                                                   exitMetres,
                                                   pathMetres,
                                                   step + 2 == CLOUD_WEATHER_MAXIMUM_MARCH_STEPS);
            nextDensity = SampleCloudLayerStepDensity(cloud, ray, endMetres, nextLength);
        }
        float densityBound = max(previousDensity, max(density, nextDensity));
        float densityEstimate = densityBound;
        float partStartMetres = startMetres;
        while (densityBound > 0 && partStartMetres < endMetres)
        {
            float partLength = CLOUD_WEATHER_PART_OPTICAL_DEPTH /
                               (cloud.Medium.z * max(densityEstimate, CLOUD_WEATHER_PART_DENSITY_FLOOR));
            float partEndMetres = partBudget <= 1 || isfinite(partLength) == false
                                      ? endMetres
                                      : min(partStartMetres + partLength, endMetres);
            float transmittanceBefore = inoutSegment.Transmittance;
            AccumulateCloudLayerPart(transmittanceTable, cloud, ray, partStartMetres, partEndMetres, inoutSegment);
            if (inoutSegment.Transmittance < CLOUD_WEATHER_MINIMUM_TRANSMITTANCE)
            {
                inoutSegment.Transmittance = 0;
                return;
            }
            float partDensity = -log(inoutSegment.Transmittance / transmittanceBefore) /
                                (cloud.Medium.z * (partEndMetres - partStartMetres));
            densityEstimate = isfinite(partDensity) == true ? max(densityBound, partDensity) : densityBound;
            partBudget -= partBudget > 0 ? 1 : 0;
            partStartMetres = partEndMetres;
        }
        previousDensity = density;
        density = nextDensity;
        startMetres = endMetres;
        stepLength = nextLength;
    }
}

// Integrate one piece of the slab along a camera ray, pieceIndex holding a CloudLayerPiece. A caller composes the
// CLOUD_LAYER_PIECES pieces back to front, each with the air in front of its own entry, so the far deck beyond a dip
// below the base does not vanish when the camera rises through the base height. height is the camera's altitude in
// kilometres and the cosines are measured at the camera against its radial up; maximumMetres clips the ray at the first
// opaque surface or ground. A weather layer without a validation step count or test field marches in two levels
// (MarchCloudWeatherPiece). Otherwise the clipped interval uses uniform steps, as many as GetCloudLayerViewStepCount
// selects; a test field's plane splits the step it crosses into two homogeneous parts, so a piecewise-constant field is
// integrated exactly along the view, and skipping preserves these step locations. Thanks to Andrew Schneider and Nathan
// Vos (cited above), whose ray march takes long steps until a sample finds a cloud and shorter ones inside it; Ludus
// decides per step from its own and its neighbours' samples.
CloudLayerSegment IntegrateCloudLayerPiece(Texture2D<float4> transmittanceTable,
                                           Texture2D<float4> skyTable,
                                           in CloudLayerParameters cloud,
                                           in float3 directionWorld,
                                           in float3 upWorld,
                                           in float3 sunWorld,
                                           in float3 solarIlluminance,
                                           float height,
                                           float zenithCosine,
                                           float solarZenithCosine,
                                           float maximumMetres,
                                           uint pieceIndex)
{
    CloudLayerPiece piece = CloudLayerPiece(pieceIndex);
    CloudLayerSegment segment;
    segment.Radiance = 0;
    segment.Transmittance = 1;
    segment.EntryMetres = 0;
    segment.ExitMetres = 0;
    CloudLayerRay ray;
    ray.RayLocal = ToCloudLayerLocal(cloud, directionWorld);
    float entryMetres;
    float exitMetres;
    if (cloud.AxisXWorld.w <= 0 || IntersectCloudLayerPiece(cloud,
                                                            cloud.CameraLocal.xyz,
                                                            ray.RayLocal,
                                                            maximumMetres,
                                                            piece,
                                                            entryMetres,
                                                            exitMetres) == false)
    {
        return segment;
    }
    segment.EntryMetres = entryMetres;
    segment.ExitMetres = exitMetres;
    ray.SunLocal = ToCloudLayerLocal(cloud, sunWorld);
    ray.SolarIlluminance = solarIlluminance;
    ray.IncidentSkyRadiance =
        EvaluateCloudIncidentSky(skyTable, cloud, directionWorld, upWorld, sunWorld, solarIlluminance, height);
    ray.ScatteringCosine = clamp(dot(directionWorld, sunWorld), -1, 1);
    ray.Phase = EvaluateCloudLayerPhase(cloud.Phase.x, ray.ScatteringCosine);
    ray.Height = height;
    ray.ZenithCosine = zenithCosine;
    ray.SolarZenithCosine = solarZenithCosine;
    ray.MoonLocal = 0;
    ray.LunarIlluminance = 0;
    ray.LunarPhase = 0;
    ray.LunarScatteringCosine = 0;
    ray.LunarZenithCosine = 0;
    if (HasCloudLayerMoon(cloud) == true)
    {
        float3 moonWorld = cloud.MoonWorld.xyz;
        ray.MoonLocal = ToCloudLayerLocal(cloud, moonWorld);
        ray.LunarIlluminance = cloud.LunarIlluminance.xyz;
        ray.LunarScatteringCosine = clamp(dot(directionWorld, moonWorld), -1, 1);
        ray.LunarPhase = EvaluateCloudLayerPhase(cloud.Phase.x, ray.LunarScatteringCosine);
        ray.LunarZenithCosine = clamp(dot(moonWorld, upWorld), -1, 1);
    }
    const float MIDPOINT = 0.5;
    ray.SampleOffset = HasCloudLayerWeather(cloud) == true ? HashCloudWeatherStepOffset(ray.RayLocal) : MIDPOINT;
    float splitMetres = GetCloudLayerSplitDistance(cloud, cloud.CameraLocal.xyz, ray.RayLocal, exitMetres);
    uint stepCount = GetCloudLayerViewStepCount(cloud, exitMetres - entryMetres);
    float stepLength = (exitMetres - entryMetres) / stepCount;
    uint beginStep = 0;
    uint endStep = stepCount;
    if (cloud.Validation.y > 0 && cloud.Validation.z > 0 && stepLength > 0)
    {
        GetCloudDensityStepRange(cloud,
                                 ray.RayLocal,
                                 entryMetres,
                                 exitMetres,
                                 stepLength,
                                 stepCount,
                                 beginStep,
                                 endStep);
    }
    if (HasCloudLayerTestField(cloud) == true && cloud.Validation.z > 0 && stepLength > 0)
    {
        GetCloudRegionStepRange(cloud,
                                ray.RayLocal,
                                entryMetres,
                                exitMetres,
                                splitMetres,
                                stepLength,
                                stepCount,
                                beginStep,
                                endStep);
    }
    if (HasCloudLayerWeather(cloud) == true && HasCloudLayerTestField(cloud) == false && cloud.Validation.x <= 0)
    {
        MarchCloudWeatherPiece(transmittanceTable, cloud, ray, entryMetres, exitMetres, segment);
    }
    else
    {
        for (uint step = beginStep; step < endStep; ++step)
        {
            float startMetres = entryMetres + float(step) * stepLength;
            float endMetres = step + 1 == stepCount ? exitMetres : startMetres + stepLength;
            float middleMetres = clamp(splitMetres, startMetres, endMetres);
            AccumulateCloudLayerPart(transmittanceTable, cloud, ray, startMetres, middleMetres, segment);
            AccumulateCloudLayerPart(transmittanceTable, cloud, ray, middleMetres, endMetres, segment);
        }
    }
    if (segment.Transmittance == 1 && all(segment.Radiance == 0))
    {
        segment.ExitMetres = segment.EntryMetres;
    }
    return segment;
}

// The cloud layer along a camera ray up to maximumMetres, in the piece the ray reaches first
// (IntegrateCloudLayerPiece).
CloudLayerSegment IntegrateCloudLayer(Texture2D<float4> transmittanceTable,
                                      Texture2D<float4> skyTable,
                                      in CloudLayerParameters cloud,
                                      in float3 directionWorld,
                                      in float3 upWorld,
                                      in float3 sunWorld,
                                      in float3 solarIlluminance,
                                      float height,
                                      float zenithCosine,
                                      float solarZenithCosine,
                                      float maximumMetres)
{
    return IntegrateCloudLayerPiece(transmittanceTable,
                                    skyTable,
                                    cloud,
                                    directionWorld,
                                    upWorld,
                                    sunWorld,
                                    solarIlluminance,
                                    height,
                                    zenithCosine,
                                    solarZenithCosine,
                                    maximumMetres,
                                    uint(CloudLayerPiece::Near));
}

// The clear-sky segment of the whole ray (clearRadiance) contains the air in front of the cloud's entry
// (airRadiance, airTransmittance). Compose air, cloud and the rest of the ray front to back:
// L = L_air + T_air * L_cloud + T_cloud * (L_clear - L_air). An empty cloud returns clearRadiance. The air inside
// the slab stays behind the cloud, attenuated by its full transmittance.
float3 ComposeCloudLayer(in CloudLayerSegment cloud,
                         in float3 airRadiance,
                         in float3 airTransmittance,
                         in float3 clearRadiance)
{
    return airRadiance + airTransmittance * cloud.Radiance +
           cloud.Transmittance * max(clearRadiance - airRadiance, float3(0));
}
