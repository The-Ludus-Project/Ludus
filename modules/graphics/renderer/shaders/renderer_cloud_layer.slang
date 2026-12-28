// Generated from renderer_cloud_layer.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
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
// cloud-type height profile, wind advection and separate fine erosion. Ludus uses periodic value noise for both
// scales and gates erosion at a sample without inferring that the surrounding interval is empty.
// https://advances.realtimerendering.com/s2015/The%20Real-time%20Volumetric%20Cloudscapes%20of%20Horizon%20-%20Zero%20Dawn%20-%20ARTR.pdf
// Thanks to Chris Wellons, Prospecting for Hash Functions (2018), for the lowbias32 integer hash of the lattice.
// https://nullprogram.com/blog/2018/07/31/
// A ray direction component below this is parallel to the slab faces normal to that axis.
// Conservative float32 rounding allowance for the support tests, relative to the inputs' magnitudes.
// Odd multipliers that mix a lattice cell's coordinates and octave into one hash input.
// lowbias32 shifts and multipliers.
// The top 24 bits of a hash map exactly to a float in [0, 1).
// Packed by TryPackCloudLayer (render_graph_atmosphere.cpp) as CLOUD_LAYER_UNIFORM_ROWS float4 rows, in this field
// order; uniforms carry the rows because browser raster uniforms admit no nested structures. A zero AxisXWorld.w
// omits the layer. A nonzero Phase.y replaces the homogeneous extinction with CloudLayerTestField's two regions; a
// positive Phase.w multiplies it by CloudLayerWeather's coverage map.
// The coefficients of the layer at one point before the edge fade: extinction per metre and the test source
// radiance, which emits extinction * source per metre.
// The slab's part of a view ray: scene-linear radiance scattered toward the camera at the entry, grey
// transmittance, and the clipped interval in metres. An empty interval (ExitMetres <= EntryMetres) is a miss.
// The layer scatters moonlight as a second distant light only while TryPackCloudLayer admits it: an Atmosphere Moon
// with the Sun below the camera's geometric horizon. By day the Moon's few millionths of the Sun's light are left out.
// Signed distance of positionLocal from the test field's plane, negative in TestRegion0.
// Per-metre coefficient of the drop of the planet's surface below the anchor's tangent plane, 1 / (2 R): a weather
// layer follows the planet, so its faces are paraboloids that stay within centimetres of the spheres over the
// admitted footprint and reach the horizon. Other layers are flat boxes.
// Height of a layer point above the anchor's level surface, which bounds the layer between its base and top.
// lowbias32's mix of one hash input to a value in [0, 1).
// lowbias32 of one lattice cell; the cell wraps every period cells, a power of two.
// Position in [0, 1) of a weather layer's samples within their march steps, a hash of the view direction's bits. The
// same direction always gets the same position, so a frame is deterministic; neighbouring directions get unrelated
// positions, which turns the uniform steps' contour bands across the map into fine grain.
// Quintic fade 6t^5 - 15t^4 + 10t^3 of the bilinear weights.
// Value noise in [0, 1) of one octave at a position in that octave's lattice cells.
// The map's coverage density in [0, 1] at a layer point before the vertical profile. Octave k samples at 2^k times
// the first octave's frequency with weight 2^-k; a logistic remap makes the sum close to uniformly distributed, so
// thresholding it at 1 - coverage covers about that fraction of the area.
// Interpolate the two cells on either side of the middle sample. Both halves meet at the same centre value.
// Trilinear filtering of a periodic lattice. Use the wrapped height as the hash's third input and the same
// horizontal coordinates as the base field. Eight samples per feature make the tile repeat every two features.
// Weather multiplier of the layer's extinction at a point: one without weather. A column of coverage density w
// reaches the fraction lerp(1, w, type) of the slab's thickness and thins out over CLOUD_WEATHER_TOP_ROUNDING above
// it. Full coverage gives exactly one at every point, so the homogeneous layer is reproduced.
// Mean weather multiplier over `steps` midpoints of [0, lengthMetres] toward the Sun.
// Distance along originLocal + t * directionLocal, t > 0, where the ray crosses the test field's plane, or
// fallbackMetres when it has no test field, is parallel to the plane or crosses it behind the origin.
// Optical depth before the edge fade from positionLocal along directionLocal for lengthMetres, where the point's
// own extinction is extinction. A test field's path is split at its plane.
// Clip [inoutNear, inoutFar] to one axis's slab. A ray parallel to the faces and outside them empties the interval.
// The interval [outFirst, outSecond] of t where a t^2 + b t + c <= 0 for a >= 0, or false when it is empty. A
// negligible quadratic term is solved as linear, unbounded on one side up to CLOUD_LAYER_MAXIMUM_PATH_METRES. The
// roots use the cancellation-free form q = -(b + sign(b) sqrt(b^2 - 4 a c)) / 2, roots q / a and c / q.
// The two pieces of a view ray inside a curved layer. A straight ray that dips below the base and rises out of it
// again, as the planet's surface falls away under it, crosses the slab twice: a camera inside or above the slab
// leaves it through the base and re-enters it about a couple of hundred kilometres away, where the far deck lies
// beyond the horizon. A flat layer, and any ray that does not dip through the base, has only the Near piece.
// Count of CloudLayerPiece values; a caller composes CloudLayerPiece(CLOUD_LAYER_PIECES - 1 - i) for i in [0, count),
// back to front.
// Clip [inoutNear, inoutFar] to one piece of the curved layer between the base and top altitudes, where the altitude
// along the ray is the quadratic a t^2 + b t + c. The part below the base splits the layer in two along a ray that
// dips through it: Near keeps the piece the ray reaches first, and Far the one after the dip, empty when there is
// none.
// One piece (CloudLayerPiece) of [0, maximumMetres] along originLocal + t * directionLocal inside the layer: the
// footprint's box, and between the base and top altitudes, flat or following the planet (GetCloudLayerCurvature).
// The part of [0, maximumMetres] along originLocal + t * directionLocal inside the layer that the ray reaches first
// (CloudLayerPiece::Near).
// Density multiplier: one inside the footprint, falling smoothly to zero over the edge fade at each side.
// Thanks to Ken Perlin and Eric M. Hoffert, Hypertexture, SIGGRAPH 1989, §2, for multiplying a bounded
// shape density by a spatial modulation. This fixture uses a separable C1 envelope and a deterministic
// polynomial modulation so an independent quadrature can resolve its boundaries.
// https://mrl.cs.nyu.edu/publications/hypertexture/hypertexture.pdf
// Thanks to Gunter Knittel, TriangleCaster, Graphics Hardware 1999, §5, for skipping provably empty
// intervals during front-to-back compositing. Keep every original step intersecting the support box.
// Round outward by one additional step to protect the support boundary against float32 cancellation.
// https://diglib.eg.org/handle/10.2312/EGGH.EGGH99.025-034
// Keep the full step straddling the split and its neighbours. The ordinary split and sampling rules
// still handle the boundary parts. Near-parallel and exterior crossings retain the full step range.
// Normalized over the sphere, in inverse steradians. The cosine is between the view direction and the direction
// toward the Sun, so positive asymmetry brightens the cloud around the Sun.
// Thanks to Tomoyuki Nishita, Yoshinori Dobashi and Eihachiro Nakamae, Display of Clouds Taking into
// Account Multiple Anisotropic Scattering and Sky Light, SIGGRAPH 1996, for separating the sky source
// from higher scattering orders. This bounded probe uses the camera's atmospheric sky table at every
// point in the slab, with no cloud attenuation on incoming sky paths. Solar disk light stays in the Sun term.
// https://cgl.ethz.ch/Downloads/Seminar_Arbeiten/2002_03/nishitaSiggraph96clouds.pdf
// Mean radiance, per unit solar illuminance above the slab, of the light scattered at least once at a point of the
// slab, from a conservative two-stream solution for a horizontally homogeneous slab with the point's extinction. The
// Sun's horizontal flux F0 = sunCosine enters the top; the bottom is black. With k = 1 - g, the slab's vertical optical
// depth tau and t from the top, the net flux is N = F0 / (1 + k tau) and the mean intensity of both streams is
// J = N (1 + 2 k (tau - t)) / (2 pi). Removing the unscattered beam's share, sunTransmittance / (4 pi), leaves the
// light whose next scattering is second order or higher; single scattering stays exact in the Sun term.
// Optical depth of the layer along [0, lengthMetres] from startLocal in directionLocal, a path toward the Sun inside
// the layer. Apply the edge fade to the selected field: split the two-region field at its plane and sample
// procedural density at stepCount midpoints.
// Transmittance of the layer from a receiver at positionLocal toward the Sun (unit sunLocal), the cloud's share of
// the matched direct Sun's visibility. The light ray is clipped to the layer like a view ray, so a receiver below,
// inside, above or beside the footprint takes exactly the part of the layer the ray crosses; the edge fade is the
// one at the crossed part's midpoint. A disabled layer, or a ray that misses it, transmits everything.
// The layer in the environment light, seen from the view's camera: what every environment direction shares, prepared
// once per pixel. Environment light is low frequency, so the layer counts at its mean cover (one for a homogeneous
// layer, the weather coverage otherwise) instead of its map, and a direction's crossed length is the layer's vertical
// span on its side of the camera divided by the direction's up cosine: the footprint's edges and the curvature only
// change near-horizon paths, which cross opaque cloud either way. The cloud's radiance per unit solar illuminance at
// the layer comes from the same conservative two-stream deck as ComputeCloudLayerDiffuseRadiance: with k = 1 - g, tau
// the deck's vertical optical depth and mu0 the Sun's cosine, N = mu0 / (1 + k tau). Looking up, the base sends the
// light the deck transmitted diffusely, (N - mu0 exp(-tau / mu0)) / pi; looking down, the top sends the light it
// reflected, N k tau / pi.
// The fraction of the clear sky that shows through the layer along a direction whose cosine to the layer's up is
// upCosine, and in outRadiance the cloud's radiance in that direction, already weighted by the cloud's share.
// The layer's shade on the air for IntegrateShadedAtmosphere: the environment model's mean cover and extinction
// (PrepareCloudLayerEnvironment), the base and top in kilometres above the anchor's ground, and the base's two-stream
// radiance lit by the Sun through the air down to the layer's middle height, per unit solar illuminance at the top of
// the atmosphere. Only a weather layer, the World's clouds, shades the air: a disabled layer and the homogeneous
// validation slab leave it clear, so the slab's analytic transport tests keep their clear-air reference.
// Layer-frame X and Z of the cloud shadow map's first texel corner. The map is centred on the view's camera, snapped
// to whole texels, so its texels stay put under a moving camera and the map pass and the resolve agree on them.
// One texel of the cloud shadow map: the layer's transmittance toward the light it follows (cloud.ShadowWorld, the Sun
// or the Moon) from just below the base, flat or curved, under the texel's centre (ComputeCloudLayerSunTransmittance).
// A receiver below the base whose light ray enters through the base sees the same transmittance as that base point.
// The cloud layer's transmittance from a receiver at positionLocal toward a distant light (unit lightLocal), read from
// the cloud shadow map (ComputeCloudShadowMapTexel) in the rows of tableTexture from CLOUD_SHADOW_MAP_ROW when the map
// follows that light (hasMap). A light ray that misses the layer transmits everything. A receiver below the base whose
// ray enters through the base inside the map takes the map bilinearly at the entry point. Any other receiver (inside
// or beside the layer, or entering beyond the map), and every receiver of a light the map does not follow, uses the
// layer at its mean cover over the span above it, the environment's low-frequency estimate.
// The per-ray inputs of IntegrateCloudLayer shared by every part of its march.
// One distant light (the Sun or the Moon) at a sample of the view march, at altitude kilometres and distance
// kilometres from the camera. lightLocal, illuminance (above the air), phase, scatteringCosine (view to light) and
// zenithCosine (the light's at the camera) describe the light. Returns in w the scattered radiance per unit
// scattering coefficient and unit illuminance at the sample, phase * T + diffuse, where T is the layer's
// transmittance toward the light and diffuse the slab's multiply scattered light (ComputeCloudLayerDiffuseRadiance),
// and in xyz the light's illuminance through the air at the sample. All zero when the light is below the sample's
// horizon, has no illuminance or misses the layer.
// Add one homogeneous part [startMetres, endMetres] of the view ray, sampled at ray.SampleOffset, to inoutSegment. Its
// transmittance is exact for the part's constant density. The source can include test emission, single scattering
// of the optional incident sky, direct Sun scattering attenuated by the air and the slab, and the slab's
// multiply scattered solar light (ComputeCloudLayerDiffuseRadiance); with HasCloudLayerMoon, the same two terms of
// the Moon (EvaluateCloudLayerLight).
// Steps of the view march over a clipped path of pathMetres: the validation override, or CLOUD_LAYER_STEPS. A weather
// layer's grazing path can run for over a hundred kilometres through the slab, where 32 steps would each span several
// of the map's features and leave its clouds as hashed grain, so it takes enough steps that none is longer than the
// feature size over CLOUD_WEATHER_STEPS_PER_FEATURE, up to CLOUD_WEATHER_MAXIMUM_STEPS.
// Weather and fade multiplier of the extinction at the sample of the view-march step [startMetres, startMetres +
// stepLength]: zero where the step's sample is in clear air.
// Length of a weather layer's view-march step that starts distanceMetres from the camera, on a piece that ends at
// exitMetres after pathMetres: the longer of the map's feature size over CLOUD_WEATHER_FINE_STEPS_PER_FEATURE and the
// distance over CLOUD_WEATHER_STEPS_PER_DISTANCE, so a step depends on where it is and not on how far the path runs on
// behind it, but no longer than the path over CLOUD_LAYER_STEPS, so a short path keeps the homogeneous layer's
// resolution. The last step, and a step that would pass exitMetres, ends there.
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
// The cloud layer along a camera ray up to maximumMetres, in the piece the ray reaches first
// (IntegrateCloudLayerPiece).
// The clear-sky segment of the whole ray (clearRadiance) contains the air in front of the cloud's entry
// (airRadiance, airTransmittance). Compose air, cloud and the rest of the ray front to back:
// L = L_air + T_air * L_cloud + T_cloud * (L_clear - L_air). An empty cloud returns clearRadiance. The air inside
// the slab stays behind the cloud, attenuated by its full transmittance.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#include "orthonormal_basis.slang"
#include "renderer_atmosphere_layout.h"
#include "renderer_atmosphere_transport.slang"
int2 LudusRendererCloudLayerWrap0(int2 a, int2 b)
{
    __target_switch
    {
    case metal:
        return asint(asuint(a) + asuint(b));
    default:
        return a + b;
    }
}
#line 58 "renderer_cloud_layer.lusl"
static const uint CLOUD_LAYER_STEPS = 32u;
static const uint CLOUD_LAYER_AIR_STEPS = 16u;
static const float CLOUD_WEATHER_STEPS_PER_FEATURE = 8.0f;
static const uint CLOUD_WEATHER_MAXIMUM_STEPS = 128u;
static const float CLOUD_WEATHER_PART_OPTICAL_DEPTH = 0.5f;
static const float CLOUD_WEATHER_FINE_STEPS_PER_FEATURE = 32.0f;
static const float CLOUD_WEATHER_STEPS_PER_DISTANCE = 32.0f;
static const uint CLOUD_WEATHER_MAXIMUM_MARCH_STEPS = 256u;
static const float CLOUD_WEATHER_PART_DENSITY_FLOOR = 0.125f;
static const uint CLOUD_WEATHER_PART_BUDGET = 128u;
static const float CLOUD_WEATHER_MINIMUM_TRANSMITTANCE = 0.001f;
static const float CLOUD_LAYER_MAXIMUM_PATH_METRES = 1000000.0f;
static const float CLOUD_LAYER_METRES_PER_KILOMETRE = 1000.0f;
#line 72 "renderer_cloud_layer.lusl"
static const float CLOUD_LAYER_PARALLEL_EPSILON = 0.000001f;
#line 74 "renderer_cloud_layer.lusl"
static const float CLOUD_LAYER_SUPPORT_ROUNDING_MARGIN = 0.000002f;
#line 76 "renderer_cloud_layer.lusl"
static const uint CLOUD_LAYER_UNIFORM_ROWS = 26u;
static const uint CLOUD_MAP_CELLS = 9u;
static const uint CLOUD_LAYER_SUN_STEPS = 3u;
static const uint CLOUD_LAYER_SHADOW_STEPS = 16u;
static const uint CLOUD_SHADOW_MAP_SIZE = 512u;
static const int CLOUD_SHADOW_MAP_ROW = 64;
static const float CLOUD_SHADOW_MAP_TEXEL_METRES = 100.0f;
static const float CLOUD_SHADOW_MAP_BASE_TOLERANCE_METRES = 1.0f;
static const float CLOUD_SHADOW_MAP_BELOW_BASE_METRES = 0.5f;
#line 86 "renderer_cloud_layer.lusl"
static const uint CLOUD_WEATHER_NOISE_PERIOD = 64u;
static const uint CLOUD_WEATHER_OCTAVES = 3u;
static const float CLOUD_WEATHER_LOGISTIC_SCALE = 0.092f;
static const float CLOUD_WEATHER_COVERAGE_EDGE = 0.15f;
static const float CLOUD_WEATHER_TOP_ROUNDING = 0.1f;
#line 92 "renderer_cloud_layer.lusl"
static const uint CLOUD_WEATHER_HASH_X = 2376512323u;
static const uint CLOUD_WEATHER_HASH_Z = 3625334849u;
static const uint CLOUD_WEATHER_HASH_OCTAVE = 3407524639u;
#line 96 "renderer_cloud_layer.lusl"
static const uint CLOUD_WEATHER_MIX_SHIFT_FIRST = 16u;
static const uint CLOUD_WEATHER_MIX_SHIFT_SECOND = 15u;
static const uint CLOUD_WEATHER_MIX_MULTIPLIER_FIRST = 2146121005u;
static const uint CLOUD_WEATHER_MIX_MULTIPLIER_SECOND = 2221713035u;
#line 101 "renderer_cloud_layer.lusl"
static const uint CLOUD_WEATHER_VALUE_SHIFT = 8u;
static const float CLOUD_WEATHER_VALUE_SCALE = 1.0f / 16777216.0f;
#line 108 "renderer_cloud_layer.lusl"
struct CloudLayerParameters
{
    float4 AxisXWorld;
    float4 UpWorld;
    float4 AxisZWorld;
    float4 CameraLocal;
    float4 Medium;
    float4 Phase;
#line 117 "renderer_cloud_layer.lusl"
    float4 TestSplit;
    float4 TestRegion0;
    float4 TestRegion1;
    float4 Weather;
    float4 Validation;
    float4 IncidentSky;
    float4 ShadowWorld;
    float4 MoonWorld;
    float4 LunarIlluminance;
    float4 Detail;
    float4 MapTransform;
    float4 MapCells[9];
};
#line 133 "renderer_cloud_layer.lusl"
struct CloudLayerMedium
{
    float Extinction;
    float3 Source;
};
#line 141 "renderer_cloud_layer.lusl"
struct CloudLayerSegment
{
    float3 Radiance;
    float Transmittance;
    float EntryMetres;
    float ExitMetres;
};
#line 149 "renderer_cloud_layer.lusl"
CloudLayerParameters UnpackCloudLayer(float4 rows[26])
{
    CloudLayerParameters cloud;
    cloud.AxisXWorld = rows[0u];
    cloud.UpWorld = rows[1u];
    cloud.AxisZWorld = rows[2u];
    cloud.CameraLocal = rows[3u];
    cloud.Medium = rows[4u];
    cloud.Phase = rows[5u];
    cloud.TestSplit = rows[6u];
    cloud.TestRegion0 = rows[7u];
    cloud.TestRegion1 = rows[8u];
    cloud.Weather = rows[9u];
    uint VALIDATION_ROW = 10u;
    uint INCIDENT_SKY_ROW = 11u;
    uint SHADOW_ROW = 12u;
    uint MOON_ROW = 13u;
    uint LUNAR_ILLUMINANCE_ROW = 14u;
    cloud.Validation = rows[VALIDATION_ROW];
    cloud.IncidentSky = rows[INCIDENT_SKY_ROW];
    cloud.ShadowWorld = rows[SHADOW_ROW];
    cloud.MoonWorld = rows[MOON_ROW];
    cloud.LunarIlluminance = rows[LUNAR_ILLUMINANCE_ROW];
    uint DETAIL_ROW = 15u;
    uint MAP_TRANSFORM_ROW = 16u;
    uint FIRST_CELL_ROW = 17u;
    cloud.Detail = rows[DETAIL_ROW];
    cloud.MapTransform = rows[MAP_TRANSFORM_ROW];
    for (uint i = 0u; i < CLOUD_MAP_CELLS; i++)
    {
        cloud.MapCells[i] = rows[FIRST_CELL_ROW + i];
    }
    return cloud;
}
#line 186 "renderer_cloud_layer.lusl"
bool HasCloudLayerMoon(CloudLayerParameters cloud)
{
    return cloud.MoonWorld.w > 0.0f;
}
#line 191 "renderer_cloud_layer.lusl"
bool HasCloudLayerTestField(CloudLayerParameters cloud)
{
    return cloud.Phase.y > 0.0f;
}
#line 197 "renderer_cloud_layer.lusl"
float GetCloudLayerSplitSide(CloudLayerParameters cloud, float3 positionLocal)
{
    return dot(positionLocal, cloud.TestSplit.xyz) - cloud.TestSplit.w;
}
#line 202 "renderer_cloud_layer.lusl"
bool HasCloudLayerWeather(CloudLayerParameters cloud)
{
    return cloud.Phase.w > 0.0f;
}
#line 210 "renderer_cloud_layer.lusl"
float GetCloudLayerCurvature(CloudLayerParameters cloud)
{
    float DIAMETER_PER_RADIUS = 2.0f;
    return (HasCloudLayerWeather(cloud) == true) ? (1.0f / ((DIAMETER_PER_RADIUS * GROUND_RADIUS) * CLOUD_LAYER_METRES_PER_KILOMETRE)) : 0.0f;
}
#line 219 "renderer_cloud_layer.lusl"
float GetCloudLayerAltitude(CloudLayerParameters cloud, float3 positionLocal)
{
    return positionLocal.y + (GetCloudLayerCurvature(cloud) * dot(positionLocal.xz, positionLocal.xz));
}
#line 225 "renderer_cloud_layer.lusl"
float MixCloudWeatherHash(uint x)
{
    x ^= x >> CLOUD_WEATHER_MIX_SHIFT_FIRST;
    x *= CLOUD_WEATHER_MIX_MULTIPLIER_FIRST;
    x ^= x >> CLOUD_WEATHER_MIX_SHIFT_SECOND;
    x *= CLOUD_WEATHER_MIX_MULTIPLIER_SECOND;
    x ^= x >> CLOUD_WEATHER_MIX_SHIFT_FIRST;
    return float(x >> CLOUD_WEATHER_VALUE_SHIFT) * CLOUD_WEATHER_VALUE_SCALE;
}
#line 236 "renderer_cloud_layer.lusl"
float HashCloudWeatherCell(int2 cell, uint octave, uint period)
{
    uint2 wrapped = uint2(cell) & (period - 1u);
    return MixCloudWeatherHash(((wrapped.x * CLOUD_WEATHER_HASH_X) ^ (wrapped.y * CLOUD_WEATHER_HASH_Z)) ^ (octave * CLOUD_WEATHER_HASH_OCTAVE));
}
#line 246 "renderer_cloud_layer.lusl"
float HashCloudWeatherStepOffset(float3 directionLocal)
{
    uint3 bits = asuint(directionLocal);
    return MixCloudWeatherHash(((bits.x * CLOUD_WEATHER_HASH_X) ^ (bits.y * CLOUD_WEATHER_HASH_OCTAVE)) ^ (bits.z * CLOUD_WEATHER_HASH_Z));
}
#line 254 "renderer_cloud_layer.lusl"
float2 FadeCloudWeatherWeights(float2 t)
{
    float FIFTH = 6.0f;
    float FOURTH = 15.0f;
    float THIRD = 10.0f;
    return ((t * t) * t) * ((t * ((t * FIFTH) - FOURTH)) + THIRD);
}
#line 263 "renderer_cloud_layer.lusl"
float SampleCloudWeatherOctave(float2 positionCells, uint octave)
{
    uint period = CLOUD_WEATHER_NOISE_PERIOD << (octave & 31u);
    float2 floorCells = floor(positionCells);
    int2 cell = int2(floorCells);
    float2 weight = FadeCloudWeatherWeights(positionCells - floorCells);
    float corner00 = HashCloudWeatherCell(cell, octave, period);
    float corner10 = HashCloudWeatherCell(LudusRendererCloudLayerWrap0(cell, int2(1, 0)), octave, period);
    float corner01 = HashCloudWeatherCell(LudusRendererCloudLayerWrap0(cell, int2(0, 1)), octave, period);
    float corner11 = HashCloudWeatherCell(LudusRendererCloudLayerWrap0(cell, int2(1, 1)), octave, period);
    float lower = lerp(corner00, corner10, weight.x);
    float upper = lerp(corner01, corner11, weight.x);
    return lerp(lower, upper, weight.y);
}
#line 281 "renderer_cloud_layer.lusl"
float SampleCloudWeatherCoverage(float2 positionCells, float threshold)
{
    float sum = 0.0f;
    float weightSum = 0.0f;
    float frequency = 1.0f;
    float amplitude = 1.0f;
    for (uint octave = 0u; octave < CLOUD_WEATHER_OCTAVES; octave++)
    {
        sum += amplitude * SampleCloudWeatherOctave(positionCells * frequency, octave);
        weightSum += amplitude;
        frequency *= 2.0f;
        amplitude *= 0.5f;
    }
    float noise = sum / weightSum;
    float uniformNoise = 1.0f / (1.0f + exp((0.5f - noise) / CLOUD_WEATHER_LOGISTIC_SCALE));
    return saturate((uniformNoise - threshold) / CLOUD_WEATHER_COVERAGE_EDGE);
}
#line 300 "renderer_cloud_layer.lusl"
float3 InterpolateCloudRow(float3 first, float3 middle, float3 last, float coordinate)
{
    return lerp(middle, (coordinate < 0.0f) ? first : last, saturate(abs(coordinate)));
}
#line 305 "renderer_cloud_layer.lusl"
float3 SampleCloudMap(CloudLayerParameters cloud, float3 positionLocal)
{
    if (cloud.MapTransform.z == 0.0f)
    {
        return float3(cloud.Weather.xy, 1.0f);
    }
    float2 offsetWorld = ((positionLocal.x * cloud.AxisXWorld.xz) + (positionLocal.y * cloud.UpWorld.xz)) + (positionLocal.z * cloud.AxisZWorld.xz);
    float2 grid = (offsetWorld - cloud.MapTransform.xy) * cloud.MapTransform.zw;
    uint MIDDLE = 3u;
    uint LAST = 6u;
    float3 north = InterpolateCloudRow(cloud.MapCells[0u].xyz, cloud.MapCells[1u].xyz, cloud.MapCells[2u].xyz, grid.x);
    float3 center = InterpolateCloudRow(cloud.MapCells[MIDDLE].xyz, cloud.MapCells[4u].xyz, cloud.MapCells[5u].xyz, grid.x);
#line 318 "renderer_cloud_layer.lusl"
    float3 south = InterpolateCloudRow(cloud.MapCells[LAST].xyz, cloud.MapCells[7u].xyz, cloud.MapCells[8u].xyz, grid.x);
#line 320 "renderer_cloud_layer.lusl"
    return InterpolateCloudRow(north, center, south, grid.y);
}
#line 325 "renderer_cloud_layer.lusl"
float SampleCloudDetailPlane(int2 cell, uint slice, float2 weight)
{
    uint PERIOD = 16u;
    uint wrapped = slice & 15u;
    float north = lerp(HashCloudWeatherCell(cell, wrapped, PERIOD), HashCloudWeatherCell(LudusRendererCloudLayerWrap0(cell, int2(1, 0)), wrapped, PERIOD), weight.x);
#line 331 "renderer_cloud_layer.lusl"
    float south = lerp(HashCloudWeatherCell(LudusRendererCloudLayerWrap0(cell, int2(0, 1)), wrapped, PERIOD), HashCloudWeatherCell(LudusRendererCloudLayerWrap0(cell, int2(1, 1)), wrapped, PERIOD), weight.x);
#line 333 "renderer_cloud_layer.lusl"
    return lerp(north, south, weight.y);
}
#line 336 "renderer_cloud_layer.lusl"
float SampleCloudDetail(float2 positionCells, float altitudeCells)
{
    float FREQUENCY = 8.0f;
    float3 positionDetail = float3(positionCells, altitudeCells) * FREQUENCY;
    float3 lower = floor(positionDetail);
    float3 weight = positionDetail - lower;
    int2 cell = int2(lower.xy);
    uint slice = uint(int(lower.z));
    return lerp(SampleCloudDetailPlane(cell, slice, weight.xy), SampleCloudDetailPlane(cell, slice + 1u, weight.xy), weight.z);
}
#line 351 "renderer_cloud_layer.lusl"
float ComputeCloudWeatherFactor(CloudLayerParameters cloud, float3 positionLocal)
{
    if (HasCloudLayerWeather(cloud) == false)
    {
        return 1.0f;
    }
    float3 weather = SampleCloudMap(cloud, positionLocal);
    float2 positionCells = (positionLocal.xz * cloud.Phase.w) - cloud.Weather.zw;
    float coverage = SampleCloudWeatherCoverage(positionCells, weather.x);
    float columnTop = lerp(1.0f, coverage, weather.y);
    float altitude = GetCloudLayerAltitude(cloud, positionLocal) - cloud.UpWorld.w;
    float height = saturate(altitude / (cloud.AxisZWorld.w - cloud.UpWorld.w));
    float base = coverage * saturate(((columnTop - height) / CLOUD_WEATHER_TOP_ROUNDING) + 1.0f);
    if ((cloud.Detail.x == 0.0f) || ((cloud.Detail.y == 0.0f) && ((base == 0.0f) || (base == 1.0f))))
    {
        return weather.z * base;
    }
    float erosion = cloud.Detail.x * SampleCloudDetail(positionCells, altitude * cloud.Phase.w);
    return (weather.z * base) * (1.0f - (erosion * (1.0f - base)));
}
#line 373 "renderer_cloud_layer.lusl"
float ComputeCloudWeatherPathMean(CloudLayerParameters cloud, float3 positionLocal, float3 directionLocal, float lengthMetres, uint steps)
{
#line 379 "renderer_cloud_layer.lusl"
    float sum = 0.0f;
    for (uint step = 0u; step < steps; step++)
    {
        float distanceMetres = ((float(step) + 0.5f) * lengthMetres) / float(steps);
        sum += ComputeCloudWeatherFactor(cloud, positionLocal + (distanceMetres * directionLocal));
    }
    return sum / float(steps);
}
#line 388 "renderer_cloud_layer.lusl"
CloudLayerMedium SampleCloudLayerMedium(CloudLayerParameters cloud, float3 positionLocal)
{
    CloudLayerMedium medium;
    medium.Extinction = cloud.Medium.z;
    medium.Source = float3(0.0f);
    if (HasCloudLayerTestField(cloud) == true)
    {
        float4 region = (GetCloudLayerSplitSide(cloud, positionLocal) < 0.0f) ? cloud.TestRegion0 : cloud.TestRegion1;
        medium.Extinction = region.w;
        medium.Source = region.xyz;
    }
    return medium;
}
#line 404 "renderer_cloud_layer.lusl"
float GetCloudLayerSplitDistance(CloudLayerParameters cloud, float3 originLocal, float3 directionLocal, float fallbackMetres)
{
#line 409 "renderer_cloud_layer.lusl"
    float rate = dot(directionLocal, cloud.TestSplit.xyz);
    if ((HasCloudLayerTestField(cloud) == false) || (abs(rate) < CLOUD_LAYER_PARALLEL_EPSILON))
    {
        return fallbackMetres;
    }
    float distanceMetres = (-GetCloudLayerSplitSide(cloud, originLocal)) / rate;
    return (distanceMetres > 0.0f) ? distanceMetres : fallbackMetres;
}
#line 420 "renderer_cloud_layer.lusl"
float ComputeCloudLayerPathDepth(CloudLayerParameters cloud, float3 positionLocal, float3 directionLocal, float extinction, float lengthMetres)
{
#line 426 "renderer_cloud_layer.lusl"
    float splitMetres = GetCloudLayerSplitDistance(cloud, positionLocal, directionLocal, lengthMetres);
    if (splitMetres >= lengthMetres)
    {
        return extinction * lengthMetres;
    }
    float beyond = (GetCloudLayerSplitSide(cloud, positionLocal) < 0.0f) ? cloud.TestRegion1.w : cloud.TestRegion0.w;
    return (extinction * splitMetres) + (beyond * (lengthMetres - splitMetres));
}
#line 435 "renderer_cloud_layer.lusl"
float3 ToCloudLayerLocal(CloudLayerParameters cloud, float3 directionWorld)
{
    return float3(dot(directionWorld, cloud.AxisXWorld.xyz), dot(directionWorld, cloud.UpWorld.xyz), dot(directionWorld, cloud.AxisZWorld.xyz));
}
#line 443 "renderer_cloud_layer.lusl"
void ClipCloudLayerAxis(float origin, float direction, float minimum, float maximum, inout float inoutNear, inout float inoutFar)
{
#line 450 "renderer_cloud_layer.lusl"
    if (abs(direction) < CLOUD_LAYER_PARALLEL_EPSILON)
    {
        if ((origin < minimum) || (origin > maximum))
        {
            inoutNear = 1.0f;
            inoutFar = 0.0f;
        }
        return;
    }
    float first = (minimum - origin) / direction;
    float second = (maximum - origin) / direction;
    inoutNear = max(inoutNear, min(first, second));
    inoutFar = min(inoutFar, max(first, second));
}
#line 468 "renderer_cloud_layer.lusl"
bool SolveCloudLayerBelow(float a, float b, float c, out float outFirst, out float outSecond)
{
    float UNBOUNDED = CLOUD_LAYER_MAXIMUM_PATH_METRES;
#line 472 "renderer_cloud_layer.lusl"
    float NEGLIGIBLE_QUADRATIC = 1e-15f;
    outFirst = -UNBOUNDED;
    outSecond = UNBOUNDED;
    if (a < NEGLIGIBLE_QUADRATIC)
    {
        if (abs(b) < CLOUD_LAYER_PARALLEL_EPSILON)
        {
            return c <= 0.0f;
        }
        float root = (-c) / b;
        outFirst = (b > 0.0f) ? (-UNBOUNDED) : root;
        outSecond = (b > 0.0f) ? root : UNBOUNDED;
        return true;
    }
    float discriminant = (b * b) - ((4.0f * a) * c);
    if (discriminant < 0.0f)
    {
        return false;
    }
    float HALF = 0.5f;
    float q = (-HALF) * (b + (((b < 0.0f) ? (-1.0f) : 1.0f) * sqrt(discriminant)));
    float firstRoot = q / a;
    float secondRoot = (q != 0.0f) ? (c / q) : firstRoot;
    outFirst = min(firstRoot, secondRoot);
    outSecond = max(firstRoot, secondRoot);
    return true;
}
#line 504 "renderer_cloud_layer.lusl"
enum class CloudLayerPiece : uint
{
    Near = 0u,
    Far = 1u,
};
#line 511 "renderer_cloud_layer.lusl"
static const uint CLOUD_LAYER_PIECES = 2u;
#line 517 "renderer_cloud_layer.lusl"
void ClipCloudLayerCurvedAltitude(CloudLayerParameters cloud, float3 originLocal, float3 directionLocal, CloudLayerPiece piece, inout float inoutNear, inout float inoutFar)
{
#line 524 "renderer_cloud_layer.lusl"
    float TWICE = 2.0f;
    float curvature = GetCloudLayerCurvature(cloud);
    float a = curvature * dot(directionLocal.xz, directionLocal.xz);
    float b = directionLocal.y + ((TWICE * curvature) * dot(originLocal.xz, directionLocal.xz));
    float c = GetCloudLayerAltitude(cloud, originLocal);
    float first;
    float second;
    if (SolveCloudLayerBelow(a, b, c - cloud.AxisZWorld.w, first, second) == false)
    {
        inoutNear = 1.0f;
        inoutFar = 0.0f;
        return;
    }
    inoutNear = max(inoutNear, first);
    inoutFar = min(inoutFar, second);
    bool isBelowBase = SolveCloudLayerBelow(a, b, c - cloud.UpWorld.w, first, second);
    bool hasDip = (isBelowBase == true) && (inoutNear < first);
    if (piece == CloudLayerPiece::Far)
    {
        if (hasDip == true)
        {
            inoutNear = max(inoutNear, second);
        }
        else
        {
            inoutNear = 1.0f;
            inoutFar = 0.0f;
        }
        return;
    }
    if (hasDip == true)
    {
        inoutFar = min(inoutFar, first);
    }
    else
    {
#line 558 "renderer_cloud_layer.lusl"
        if (isBelowBase == true)
        {
            inoutNear = max(inoutNear, second);
        }
    }
}
#line 566 "renderer_cloud_layer.lusl"
bool IntersectCloudLayerPiece(CloudLayerParameters cloud, float3 originLocal, float3 directionLocal, float maximumMetres, CloudLayerPiece piece, out float outNear, out float outFar)
{
#line 574 "renderer_cloud_layer.lusl"
    float clippedNear = 0.0f;
    float clippedFar = maximumMetres;
    ClipCloudLayerAxis(originLocal.x, directionLocal.x, -cloud.Medium.x, cloud.Medium.x, clippedNear, clippedFar);
    if (GetCloudLayerCurvature(cloud) > 0.0f)
    {
        ClipCloudLayerCurvedAltitude(cloud, originLocal, directionLocal, piece, clippedNear, clippedFar);
    }
    else
    {
#line 581 "renderer_cloud_layer.lusl"
        if (piece == CloudLayerPiece::Near)
        {
            ClipCloudLayerAxis(originLocal.y, directionLocal.y, cloud.UpWorld.w, cloud.AxisZWorld.w, clippedNear, clippedFar);
        }
        else
        {
            clippedNear = 1.0f;
            clippedFar = 0.0f;
        }
    }
#line 590 "renderer_cloud_layer.lusl"
    ClipCloudLayerAxis(originLocal.z, directionLocal.z, -cloud.Medium.y, cloud.Medium.y, clippedNear, clippedFar);
    outNear = clippedNear;
    outFar = clippedFar;
    return clippedNear < clippedFar;
}
#line 598 "renderer_cloud_layer.lusl"
bool IntersectCloudLayer(CloudLayerParameters cloud, float3 originLocal, float3 directionLocal, float maximumMetres, out float outNear, out float outFar)
{
#line 605 "renderer_cloud_layer.lusl"
    return IntersectCloudLayerPiece(cloud, originLocal, directionLocal, maximumMetres, CloudLayerPiece::Near, outNear, outFar);
}
#line 615 "renderer_cloud_layer.lusl"
float ComputeCloudLayerFade(CloudLayerParameters cloud, float3 positionLocal)
{
    float inset = min(cloud.Medium.x - abs(positionLocal.x), cloud.Medium.y - abs(positionLocal.z));
    return (cloud.CameraLocal.w > 0.0f) ? smoothstep(0.0f, cloud.CameraLocal.w, inset) : 1.0f;
}
#line 625 "renderer_cloud_layer.lusl"
float3 GetCloudDensityHalfExtent(CloudLayerParameters cloud)
{
    float SUPPORT_FRACTION = 0.75f;
    return SUPPORT_FRACTION * float3(cloud.Medium.x, (cloud.AxisZWorld.w - cloud.UpWorld.w) * 0.5f, cloud.Medium.y);
}
#line 631 "renderer_cloud_layer.lusl"
float3 GetCloudDensityCenter(CloudLayerParameters cloud)
{
    return float3(0.0f, (cloud.UpWorld.w + cloud.AxisZWorld.w) * 0.5f, 0.0f);
}
#line 636 "renderer_cloud_layer.lusl"
float EvaluateCloudDensityProfile(CloudLayerParameters cloud, float3 positionLocal)
{
    float3 normalizedLocal = (positionLocal - GetCloudDensityCenter(cloud)) / GetCloudDensityHalfExtent(cloud);
    if (any(abs(normalizedLocal) >= float3(1.0f)) == true)
    {
        return 0.0f;
    }
    float3 envelope = 1.0f - (normalizedLocal * normalizedLocal);
    float modulation = 0.5f + (((0.5f * normalizedLocal.x) * normalizedLocal.y) * normalizedLocal.z);
    float shape = (envelope.x * envelope.y) * envelope.z;
    return (shape * shape) * modulation;
}
#line 649 "renderer_cloud_layer.lusl"
float IntegrateCloudDensityPath(CloudLayerParameters cloud, float3 positionLocal, float3 directionLocal, float lengthMetres, uint stepCount)
{
#line 655 "renderer_cloud_layer.lusl"
    float sum = 0.0f;
    for (uint step = 0u; step < stepCount; step++)
    {
        float distanceMetres = ((float(step) + 0.5f) * lengthMetres) / float(stepCount);
        sum += EvaluateCloudDensityProfile(cloud, positionLocal + (distanceMetres * directionLocal));
    }
    return (sum * lengthMetres) / float(stepCount);
}
#line 668 "renderer_cloud_layer.lusl"
void GetCloudDensityStepRange(CloudLayerParameters cloud, float3 directionLocal, float entryMetres, float exitMetres, float stepLength, uint stepCount, out uint outBegin, out uint outEnd)
{
#line 677 "renderer_cloud_layer.lusl"
    float near = 0.0f;
    float far = exitMetres - entryMetres;
    float3 originLocal = cloud.CameraLocal.xyz - GetCloudDensityCenter(cloud);
    float3 halfExtentLocal = GetCloudDensityHalfExtent(cloud);
#line 682 "renderer_cloud_layer.lusl"
    float3 atEntryLocal = originLocal + (directionLocal * entryMetres);
    float3 atExitLocal = originLocal + (directionLocal * exitMetres);
    float3 absoluteExtentLocal = max(abs(atEntryLocal), abs(atExitLocal));
    halfExtentLocal += CLOUD_LAYER_SUPPORT_ROUNDING_MARGIN * ((abs(originLocal) + absoluteExtentLocal) + halfExtentLocal);
    halfExtentLocal += (exitMetres - entryMetres) * CLOUD_LAYER_PARALLEL_EPSILON;
    ClipCloudLayerAxis(atEntryLocal.x, directionLocal.x, -halfExtentLocal.x, halfExtentLocal.x, near, far);
    ClipCloudLayerAxis(atEntryLocal.y, directionLocal.y, -halfExtentLocal.y, halfExtentLocal.y, near, far);
    ClipCloudLayerAxis(atEntryLocal.z, directionLocal.z, -halfExtentLocal.z, halfExtentLocal.z, near, far);
    if (far < near)
    {
        outBegin = 0u;
        outEnd = 0u;
        return;
    }
    outBegin = uint(max(floor(near / stepLength) - 1.0f, 0.0f));
    outEnd = uint(min(ceil(far / stepLength) + 1.0f, float(stepCount)));
}
#line 702 "renderer_cloud_layer.lusl"
void GetCloudRegionStepRange(CloudLayerParameters cloud, float3 directionLocal, float entryMetres, float exitMetres, float splitMetres, float stepLength, uint stepCount, inout uint inoutBegin, inout uint inoutEnd)
{
#line 712 "renderer_cloud_layer.lusl"
    if ((splitMetres <= entryMetres) || (splitMetres >= exitMetres))
    {
        return;
    }
    float rate = dot(directionLocal, cloud.TestSplit.xyz);
    bool isNegativeFirst = rate > 0.0f;
    float firstExtinction = (isNegativeFirst == true) ? cloud.TestRegion0.w : cloud.TestRegion1.w;
    float lastExtinction = (isNegativeFirst == true) ? cloud.TestRegion1.w : cloud.TestRegion0.w;
    if ((firstExtinction > 0.0f) && (lastExtinction > 0.0f))
    {
        return;
    }
#line 725 "renderer_cloud_layer.lusl"
    float scale = abs(cloud.TestSplit.w) + dot(abs(cloud.TestSplit.xyz), abs(cloud.CameraLocal.xyz) + (abs(directionLocal) * exitMetres));
#line 727 "renderer_cloud_layer.lusl"
    float marginSteps = max(1.0f, ceil((CLOUD_LAYER_SUPPORT_ROUNDING_MARGIN * scale) / (abs(rate) * stepLength)));
    if ((IsFiniteBits(marginSteps) == false) || (marginSteps >= float(stepCount)))
    {
        return;
    }
    float splitStep = (splitMetres - entryMetres) / stepLength;
    if (firstExtinction == 0.0f)
    {
        inoutBegin = uint(max(floor(splitStep) - marginSteps, 0.0f));
    }
    if (lastExtinction == 0.0f)
    {
        inoutEnd = uint(min(ceil(splitStep) + marginSteps, float(stepCount)));
    }
}
#line 745 "renderer_cloud_layer.lusl"
float EvaluateCloudLayerPhase(float asymmetry, float cosine)
{
    float SPHERE_SOLID_ANGLE_PER_PI = 4.0f;
    float asymmetrySquared = asymmetry * asymmetry;
    float base = (1.0f + asymmetrySquared) - ((2.0f * asymmetry) * cosine);
    return (1.0f - asymmetrySquared) / (((SPHERE_SOLID_ANGLE_PER_PI * PI) * base) * sqrt(base));
}
#line 758 "renderer_cloud_layer.lusl"
float3 EvaluateCloudIncidentSky(Texture2D<float4> skyTable, CloudLayerParameters cloud, float3 directionWorld, float3 upWorld, float3 sunWorld, float3 solarIlluminance, float height)
{
#line 766 "renderer_cloud_layer.lusl"
    if ((cloud.IncidentSky.w <= 0.0f) || (all(solarIlluminance == float3(0.0f)) == true))
    {
        return cloud.IncidentSky.xyz;
    }
    uint ZENITH_COUNT = 4u;
    uint AZIMUTH_COUNT = 8u;
    float3 tangentWorld;
    float3 bitangentWorld;
    MakeOrthonormalBasis(upWorld, tangentWorld, bitangentWorld);
    float horizon = ComputeHorizonCosine(height);
    float3 incident = float3(0.0f);
    float phaseSum = 0.0f;
    for (uint row = 0u; row < ZENITH_COUNT; row++)
    {
        float cosine = ((2.0f * (float(row) + 0.5f)) / float(ZENITH_COUNT)) - 1.0f;
        float radial = sqrt(1.0f - (cosine * cosine));
        for (uint column = 0u; column < AZIMUTH_COUNT; column++)
        {
            float azimuth = ((2.0f * PI) * (float(column) + 0.5f)) / float(AZIMUTH_COUNT);
            float3 incomingWorld = (cosine * upWorld) + (radial * ((cos(azimuth) * tangentWorld) + (sin(azimuth) * bitangentWorld)));
#line 787 "renderer_cloud_layer.lusl"
            float phase = EvaluateCloudLayerPhase(cloud.Phase.x, clamp(dot(directionWorld, incomingWorld), (-1.0f), 1.0f));
            phaseSum += phase;
            if (cosine >= horizon)
            {
                incident += phase * SampleAtmosphereSky(skyTable, incomingWorld, upWorld, sunWorld, height);
            }
        }
    }
#line 796 "renderer_cloud_layer.lusl"
    return cloud.IncidentSky.xyz + ((cloud.IncidentSky.w * (incident / phaseSum)) * solarIlluminance);
}
#line 805 "renderer_cloud_layer.lusl"
float ComputeCloudLayerDiffuseRadiance(CloudLayerParameters cloud, float3 positionLocal, float extinction, float sunCosine, float sunTransmittance)
{
#line 811 "renderer_cloud_layer.lusl"
    if ((sunCosine <= 0.0f) || (extinction <= 0.0f))
    {
        return 0.0f;
    }
    float STREAM_SOLID_ANGLE_PER_PI = 2.0f;
    float SPHERE_SOLID_ANGLE_PER_PI = 4.0f;
    float k = 1.0f - cloud.Phase.x;
    float thickness = cloud.AxisZWorld.w - cloud.UpWorld.w;
#line 820 "renderer_cloud_layer.lusl"
    float depthToBottom = extinction * clamp(GetCloudLayerAltitude(cloud, positionLocal) - cloud.UpWorld.w, 0.0f, thickness);
#line 822 "renderer_cloud_layer.lusl"
    float netFlux = sunCosine / (1.0f + ((k * extinction) * thickness));
    float meanIntensity = (netFlux * (1.0f + ((2.0f * k) * depthToBottom))) / (STREAM_SOLID_ANGLE_PER_PI * PI);
    return max(meanIntensity - (sunTransmittance / (SPHERE_SOLID_ANGLE_PER_PI * PI)), 0.0f);
}
#line 830 "renderer_cloud_layer.lusl"
float ComputeCloudLayerLightDepth(CloudLayerParameters cloud, float3 startLocal, float3 directionLocal, float lengthMetres, float fade, uint stepCount)
{
#line 837 "renderer_cloud_layer.lusl"
    if (cloud.Validation.y > 0.0f)
    {
        return (fade * cloud.Medium.z) * IntegrateCloudDensityPath(cloud, startLocal, directionLocal, lengthMetres, stepCount);
    }
#line 842 "renderer_cloud_layer.lusl"
    CloudLayerMedium medium = SampleCloudLayerMedium(cloud, startLocal);
    return (HasCloudLayerWeather(cloud) == true) ? (fade * ((medium.Extinction * ComputeCloudWeatherPathMean(cloud, startLocal, directionLocal, lengthMetres, stepCount)) * lengthMetres)) : (fade * ComputeCloudLayerPathDepth(cloud, startLocal, directionLocal, medium.Extinction, lengthMetres));
}
#line 854 "renderer_cloud_layer.lusl"
float ComputeCloudLayerSunTransmittance(CloudLayerParameters cloud, float3 positionLocal, float3 sunLocal)
{
    float near;
    float far;
    if ((cloud.AxisXWorld.w <= 0.0f) || (IntersectCloudLayer(cloud, positionLocal, sunLocal, CLOUD_LAYER_MAXIMUM_PATH_METRES, near, far) == false))
    {
#line 861 "renderer_cloud_layer.lusl"
        return 1.0f;
    }
    float HALF = 0.5f;
    float3 startLocal = positionLocal + (near * sunLocal);
    float fade = ComputeCloudLayerFade(cloud, positionLocal + ((HALF * (near + far)) * sunLocal));
    return exp(-ComputeCloudLayerLightDepth(cloud, startLocal, sunLocal, far - near, fade, CLOUD_LAYER_SHADOW_STEPS));
}
#line 878 "renderer_cloud_layer.lusl"
struct CloudLayerEnvironment
{
    float Cover;
    float Extinction;
    float SpanAbove;
    float SpanBelow;
    float BaseRadiance;
    float TopRadiance;
};
#line 888 "renderer_cloud_layer.lusl"
CloudLayerEnvironment PrepareCloudLayerEnvironment(CloudLayerParameters cloud, float sunCosine)
{
    CloudLayerEnvironment environment;
    environment.Cover = 0.0f;
    environment.Extinction = 0.0f;
    environment.SpanAbove = 0.0f;
    environment.SpanBelow = 0.0f;
    environment.BaseRadiance = 0.0f;
    environment.TopRadiance = 0.0f;
    if (cloud.AxisXWorld.w <= 0.0f)
    {
        return environment;
    }
    float base = cloud.UpWorld.w;
    float top = cloud.AxisZWorld.w;
    float altitude = GetCloudLayerAltitude(cloud, cloud.CameraLocal.xyz);
    environment.Cover = (HasCloudLayerWeather(cloud) == true) ? saturate((1.0f - cloud.Weather.x) / (1.0f + CLOUD_WEATHER_COVERAGE_EDGE)) : 1.0f;
#line 906 "renderer_cloud_layer.lusl"
    environment.Extinction = cloud.Medium.z;
    environment.SpanAbove = max(top - max(altitude, base), 0.0f);
    environment.SpanBelow = max(min(altitude, top) - base, 0.0f);
    if (sunCosine > 0.0f)
    {
        float k = 1.0f - cloud.Phase.x;
        float depth = cloud.Medium.z * (top - base);
        float netFlux = sunCosine / (1.0f + (k * depth));
        environment.BaseRadiance = max(netFlux - (sunCosine * exp((-depth) / sunCosine)), 0.0f) / PI;
        environment.TopRadiance = ((netFlux * k) * depth) / PI;
    }
    return environment;
}
#line 922 "renderer_cloud_layer.lusl"
float EvaluateCloudLayerEnvironment(CloudLayerEnvironment environment, float upCosine, out float outRadiance)
{
    float SMALLEST_COSINE = 0.0001f;
    float span = (upCosine >= 0.0f) ? environment.SpanAbove : environment.SpanBelow;
    float crossed = span / max(abs(upCosine), SMALLEST_COSINE);
    float opacity = (span > 0.0f) ? (environment.Cover * (1.0f - exp((-environment.Extinction) * crossed))) : 0.0f;
    outRadiance = opacity * ((upCosine >= 0.0f) ? environment.BaseRadiance : environment.TopRadiance);
    return 1.0f - opacity;
}
#line 937 "renderer_cloud_layer.lusl"
AtmosphereCloudShade PrepareAtmosphereCloudShade(CloudLayerParameters cloud, Texture2D<float4> transmittanceTable, float3 sunWorld)
{
#line 940 "renderer_cloud_layer.lusl"
    AtmosphereCloudShade shade = GetClearAtmosphereShade();
    if ((cloud.AxisXWorld.w <= 0.0f) || (HasCloudLayerWeather(cloud) == false))
    {
        return shade;
    }
    float sunCosine = clamp(dot(cloud.UpWorld.xyz, sunWorld), (-1.0f), 1.0f);
    CloudLayerEnvironment environment = PrepareCloudLayerEnvironment(cloud, sunCosine);
    shade.Cover = environment.Cover;
    shade.Extinction = environment.Extinction * CLOUD_LAYER_METRES_PER_KILOMETRE;
    shade.BaseHeight = cloud.UpWorld.w / CLOUD_LAYER_METRES_PER_KILOMETRE;
    shade.TopHeight = cloud.AxisZWorld.w / CLOUD_LAYER_METRES_PER_KILOMETRE;
    float HALF = 0.5f;
    float middleHeight = HALF * (shade.BaseHeight + shade.TopHeight);
    if ((environment.BaseRadiance > 0.0f) && (sunCosine >= ComputeHorizonCosine(middleHeight)))
    {
        shade.BaseRadiance = SampleTransmittance(transmittanceTable, middleHeight, sunCosine) * environment.BaseRadiance;
    }
#line 958 "renderer_cloud_layer.lusl"
    return shade;
}
#line 963 "renderer_cloud_layer.lusl"
float2 GetCloudShadowMapCorner(CloudLayerParameters cloud)
{
    float HALF = 0.5f;
    return (floor(cloud.CameraLocal.xz / CLOUD_SHADOW_MAP_TEXEL_METRES) - (HALF * float(CLOUD_SHADOW_MAP_SIZE))) * CLOUD_SHADOW_MAP_TEXEL_METRES;
}
#line 973 "renderer_cloud_layer.lusl"
float ComputeCloudShadowMapTexel(CloudLayerParameters cloud, uint2 texel)
{
    float HALF = 0.5f;
    float2 positionXz = GetCloudShadowMapCorner(cloud) + ((float2(texel) + HALF) * CLOUD_SHADOW_MAP_TEXEL_METRES);
    float positionY = (cloud.UpWorld.w - (GetCloudLayerCurvature(cloud) * dot(positionXz, positionXz))) - CLOUD_SHADOW_MAP_BELOW_BASE_METRES;
#line 979 "renderer_cloud_layer.lusl"
    return ComputeCloudLayerSunTransmittance(cloud, float3(positionXz.x, positionY, positionXz.y), ToCloudLayerLocal(cloud, cloud.ShadowWorld.xyz));
}
#line 990 "renderer_cloud_layer.lusl"
float SampleCloudShadowMap(Texture2D<float4> tableTexture, CloudLayerParameters cloud, float3 positionLocal, float3 lightLocal, bool hasMap)
{
#line 996 "renderer_cloud_layer.lusl"
    float near;
    float far;
    if ((cloud.AxisXWorld.w <= 0.0f) || (IntersectCloudLayer(cloud, positionLocal, lightLocal, CLOUD_LAYER_MAXIMUM_PATH_METRES, near, far) == false))
    {
#line 1001 "renderer_cloud_layer.lusl"
        return 1.0f;
    }
    float HALF = 0.5f;
    float base = cloud.UpWorld.w;
    float3 entryLocal = positionLocal + (near * lightLocal);
    if (((hasMap == true) && (near > 0.0f)) && (GetCloudLayerAltitude(cloud, entryLocal) <= (base + CLOUD_SHADOW_MAP_BASE_TOLERANCE_METRES)))
    {
#line 1009 "renderer_cloud_layer.lusl"
        float2 texel = ((entryLocal.xz - GetCloudShadowMapCorner(cloud)) / CLOUD_SHADOW_MAP_TEXEL_METRES) - HALF;
        float last = float(511u);
        if ((all(texel >= float2(0.0f)) == true) && (all(texel <= float2(last)) == true))
        {
#line 1014 "renderer_cloud_layer.lusl"
            return SampleAtmosphereRegion(tableTexture, texel / last, int2(512), CLOUD_SHADOW_MAP_ROW).r;
        }
    }
#line 1021 "renderer_cloud_layer.lusl"
    float SMALLEST_COSINE = 0.0001f;
    float cover = (HasCloudLayerWeather(cloud) == true) ? saturate((1.0f - cloud.Weather.x) / (1.0f + CLOUD_WEATHER_COVERAGE_EDGE)) : 1.0f;
#line 1024 "renderer_cloud_layer.lusl"
    float thickness = cloud.AxisZWorld.w - base;
    float span = clamp(cloud.AxisZWorld.w - max(GetCloudLayerAltitude(cloud, positionLocal), base), 0.0f, thickness);
    return 1.0f - (cover * (1.0f - exp(((-cloud.Medium.z) * span) / max(lightLocal.y, SMALLEST_COSINE))));
}
#line 1030 "renderer_cloud_layer.lusl"
struct CloudLayerRay
{
    float3 RayLocal;
    float3 SunLocal;
    float3 SolarIlluminance;
    float3 IncidentSkyRadiance;
    float Phase;
    float ScatteringCosine;
    float Height;
    float ZenithCosine;
    float SolarZenithCosine;
    float SampleOffset;
#line 1043 "renderer_cloud_layer.lusl"
    float3 MoonLocal;
    float3 LunarIlluminance;
    float LunarPhase;
    float LunarScatteringCosine;
    float LunarZenithCosine;
};
#line 1057 "renderer_cloud_layer.lusl"
float4 EvaluateCloudLayerLight(Texture2D<float4> transmittanceTable, CloudLayerParameters cloud, CloudLayerRay ray, float3 positionLocal, float extinction, float fade, float altitude, float distance, float3 lightLocal, float3 illuminance, float phase, float scatteringCosine, float zenithCosine)
{
#line 1071 "renderer_cloud_layer.lusl"
    float radius = GROUND_RADIUS + ray.Height;
    float sampleCosine = clamp(((radius * zenithCosine) + (distance * scatteringCosine)) / (GROUND_RADIUS + altitude), (-1.0f), 1.0f);
#line 1074 "renderer_cloud_layer.lusl"
    float lightNear;
    float lightFar;
    if (((any(illuminance > float3(0.0f)) == false) || (sampleCosine < ComputeHorizonCosine(altitude))) || (IntersectCloudLayer(cloud, positionLocal, lightLocal, CLOUD_LAYER_MAXIMUM_PATH_METRES, lightNear, lightFar) == false))
    {
#line 1080 "renderer_cloud_layer.lusl"
        return float4(0.0f);
    }
    float lightDepth = ComputeCloudLayerLightDepth(cloud, positionLocal, lightLocal, lightFar, fade, CLOUD_LAYER_SUN_STEPS);
#line 1084 "renderer_cloud_layer.lusl"
    float3 air = illuminance * SampleTransmittance(transmittanceTable, altitude, sampleCosine);
    float lightTransmittance = exp(-lightDepth);
    float diffuse = (cloud.Validation.w > 0.0f) ? 0.0f : ComputeCloudLayerDiffuseRadiance(cloud, positionLocal, extinction, lightLocal.y, lightTransmittance);
#line 1090 "renderer_cloud_layer.lusl"
    return float4(air, (phase * lightTransmittance) + diffuse);
}
#line 1098 "renderer_cloud_layer.lusl"
void AccumulateCloudLayerPart(Texture2D<float4> transmittanceTable, CloudLayerParameters cloud, CloudLayerRay ray, float startMetres, float endMetres, inout CloudLayerSegment inoutSegment)
{
#line 1105 "renderer_cloud_layer.lusl"
    float partLength = endMetres - startMetres;
    if (partLength <= 0.0f)
    {
        return;
    }
    float distanceMetres = startMetres + (ray.SampleOffset * partLength);
    float3 positionLocal = cloud.CameraLocal.xyz + (distanceMetres * ray.RayLocal);
    CloudLayerMedium medium = SampleCloudLayerMedium(cloud, positionLocal);
    bool hasTestField = HasCloudLayerTestField(cloud);
    if (((cloud.Validation.z > 0.0f) && (hasTestField == true)) && (medium.Extinction == 0.0f))
    {
        return;
    }
    float fade = ComputeCloudLayerFade(cloud, positionLocal);
    float weather = ComputeCloudWeatherFactor(cloud, positionLocal);
    float profile = (cloud.Validation.y > 0.0f) ? EvaluateCloudDensityProfile(cloud, positionLocal) : 1.0f;
    float extinction = ((fade * medium.Extinction) * weather) * profile;
    float scattering = (hasTestField == true) ? (extinction * cloud.Phase.z) : (((fade * cloud.Medium.w) * weather) * profile);
    float opticalDepth = extinction * partLength;
    float partTransmittance = exp(-opticalDepth);
    float integrated = (opticalDepth < OPTICAL_DEPTH_LINEAR_THRESHOLD) ? (1.0f - (opticalDepth * 0.5f)) : ((1.0f - partTransmittance) / opticalDepth);
#line 1128 "renderer_cloud_layer.lusl"
    float viewWeight = (inoutSegment.Transmittance * integrated) * partLength;
    inoutSegment.Radiance += (((inoutSegment.Transmittance * integrated) * opticalDepth) * medium.Source) + ((viewWeight * scattering) * ray.IncidentSkyRadiance);
#line 1131 "renderer_cloud_layer.lusl"
    float distance = distanceMetres / CLOUD_LAYER_METRES_PER_KILOMETRE;
    float altitude = ComputeAltitude(ray.Height, ray.ZenithCosine, distance);
    if (scattering > 0.0f)
    {
        float4 sun = EvaluateCloudLayerLight(transmittanceTable, cloud, ray, positionLocal, extinction, fade, altitude, distance, ray.SunLocal, ray.SolarIlluminance, ray.Phase, ray.ScatteringCosine, ray.SolarZenithCosine);
#line 1148 "renderer_cloud_layer.lusl"
        inoutSegment.Radiance += ((viewWeight * scattering) * sun.w) * sun.xyz;
        if (HasCloudLayerMoon(cloud) == true)
        {
            float4 moon = EvaluateCloudLayerLight(transmittanceTable, cloud, ray, positionLocal, extinction, fade, altitude, distance, ray.MoonLocal, ray.LunarIlluminance, ray.LunarPhase, ray.LunarScatteringCosine, ray.LunarZenithCosine);
#line 1164 "renderer_cloud_layer.lusl"
            inoutSegment.Radiance += ((viewWeight * scattering) * moon.w) * moon.xyz;
        }
    }
    inoutSegment.Transmittance *= partTransmittance;
}
#line 1174 "renderer_cloud_layer.lusl"
uint GetCloudLayerViewStepCount(CloudLayerParameters cloud, float pathMetres)
{
    if (cloud.Validation.x > 0.0f)
    {
        return uint(cloud.Validation.x);
    }
    if (HasCloudLayerWeather(cloud) == false)
    {
        return CLOUD_LAYER_STEPS;
    }
    float steps = ceil((pathMetres * cloud.Phase.w) * CLOUD_WEATHER_STEPS_PER_FEATURE);
    return (IsFiniteBits(steps) == true) ? uint(clamp(steps, float(CLOUD_LAYER_STEPS), float(CLOUD_WEATHER_MAXIMUM_STEPS))) : CLOUD_LAYER_STEPS;
}
#line 1191 "renderer_cloud_layer.lusl"
float SampleCloudLayerStepDensity(CloudLayerParameters cloud, CloudLayerRay ray, float startMetres, float stepLength)
{
#line 1196 "renderer_cloud_layer.lusl"
    float3 positionLocal = cloud.CameraLocal.xyz + ((startMetres + (ray.SampleOffset * stepLength)) * ray.RayLocal);
    float profile = (cloud.Validation.y > 0.0f) ? EvaluateCloudDensityProfile(cloud, positionLocal) : 1.0f;
    return (ComputeCloudLayerFade(cloud, positionLocal) * ComputeCloudWeatherFactor(cloud, positionLocal)) * profile;
}
#line 1206 "renderer_cloud_layer.lusl"
float GetCloudWeatherStepLength(CloudLayerParameters cloud, float distanceMetres, float exitMetres, float pathMetres, bool isLast)
{
#line 1212 "renderer_cloud_layer.lusl"
    float remainingMetres = exitMetres - distanceMetres;
    float length = min(max(1.0f / (cloud.Phase.w * CLOUD_WEATHER_FINE_STEPS_PER_FEATURE), distanceMetres / CLOUD_WEATHER_STEPS_PER_DISTANCE), pathMetres / float(CLOUD_LAYER_STEPS));
#line 1216 "renderer_cloud_layer.lusl"
    return (((isLast == true) || (IsFiniteBits(length) == false)) || (length <= 0.0f)) ? remainingMetres : min(length, remainingMetres);
}
#line 1229 "renderer_cloud_layer.lusl"
void MarchCloudWeatherPiece(Texture2D<float4> transmittanceTable, CloudLayerParameters cloud, CloudLayerRay ray, float entryMetres, float exitMetres, inout CloudLayerSegment inoutSegment)
{
#line 1236 "renderer_cloud_layer.lusl"
    uint partBudget = CLOUD_WEATHER_PART_BUDGET;
    float startMetres = entryMetres;
    float pathMetres = exitMetres - entryMetres;
    float stepLength = GetCloudWeatherStepLength(cloud, startMetres, exitMetres, pathMetres, false);
    float previousDensity = 0.0f;
    float density = SampleCloudLayerStepDensity(cloud, ray, startMetres, stepLength);
    for (uint step = 0u; (step < CLOUD_WEATHER_MAXIMUM_MARCH_STEPS) && (startMetres < exitMetres); step++)
    {
        float endMetres = startMetres + stepLength;
        float nextLength = 0.0f;
        float nextDensity = 0.0f;
        if (endMetres < exitMetres)
        {
            nextLength = GetCloudWeatherStepLength(cloud, endMetres, exitMetres, pathMetres, (step + 2u) == CLOUD_WEATHER_MAXIMUM_MARCH_STEPS);
#line 1254 "renderer_cloud_layer.lusl"
            nextDensity = SampleCloudLayerStepDensity(cloud, ray, endMetres, nextLength);
        }
        float densityBound = max(previousDensity, max(density, nextDensity));
        float densityEstimate = densityBound;
        float partStartMetres = startMetres;
        while ((densityBound > 0.0f) && (partStartMetres < endMetres))
        {
            float partLength = CLOUD_WEATHER_PART_OPTICAL_DEPTH / (cloud.Medium.z * max(densityEstimate, CLOUD_WEATHER_PART_DENSITY_FLOOR));
#line 1263 "renderer_cloud_layer.lusl"
            float partEndMetres = ((partBudget <= 1u) || (IsFiniteBits(partLength) == false)) ? endMetres : min(partStartMetres + partLength, endMetres);
#line 1266 "renderer_cloud_layer.lusl"
            float transmittanceBefore = inoutSegment.Transmittance;
            AccumulateCloudLayerPart(transmittanceTable, cloud, ray, partStartMetres, partEndMetres, inoutSegment);
            if (inoutSegment.Transmittance < CLOUD_WEATHER_MINIMUM_TRANSMITTANCE)
            {
                inoutSegment.Transmittance = 0.0f;
                return;
            }
            float partDensity = (-log(inoutSegment.Transmittance / transmittanceBefore)) / (cloud.Medium.z * (partEndMetres - partStartMetres));
#line 1275 "renderer_cloud_layer.lusl"
            densityEstimate = (IsFiniteBits(partDensity) == true) ? max(densityBound, partDensity) : densityBound;
            partBudget -= (partBudget > 0u) ? 1u : 0u;
            partStartMetres = partEndMetres;
        }
        previousDensity = density;
        density = nextDensity;
        startMetres = endMetres;
        stepLength = nextLength;
    }
}
#line 1296 "renderer_cloud_layer.lusl"
CloudLayerSegment IntegrateCloudLayerPiece(Texture2D<float4> transmittanceTable, Texture2D<float4> skyTable, CloudLayerParameters cloud, float3 directionWorld, float3 upWorld, float3 sunWorld, float3 solarIlluminance, float height, float zenithCosine, float solarZenithCosine, float maximumMetres, uint pieceIndex)
{
#line 1309 "renderer_cloud_layer.lusl"
    CloudLayerPiece piece = CloudLayerPiece(pieceIndex);
    CloudLayerSegment segment;
    segment.Radiance = float3(0.0f);
    segment.Transmittance = 1.0f;
    segment.EntryMetres = 0.0f;
    segment.ExitMetres = 0.0f;
    CloudLayerRay ray;
    ray.RayLocal = ToCloudLayerLocal(cloud, directionWorld);
    float entryMetres;
    float exitMetres;
    if ((cloud.AxisXWorld.w <= 0.0f) || (IntersectCloudLayerPiece(cloud, cloud.CameraLocal.xyz, ray.RayLocal, maximumMetres, piece, entryMetres, exitMetres) == false))
    {
#line 1327 "renderer_cloud_layer.lusl"
        return segment;
    }
    segment.EntryMetres = entryMetres;
    segment.ExitMetres = exitMetres;
    ray.SunLocal = ToCloudLayerLocal(cloud, sunWorld);
    ray.SolarIlluminance = solarIlluminance;
    ray.IncidentSkyRadiance = EvaluateCloudIncidentSky(skyTable, cloud, directionWorld, upWorld, sunWorld, solarIlluminance, height);
#line 1335 "renderer_cloud_layer.lusl"
    ray.ScatteringCosine = clamp(dot(directionWorld, sunWorld), (-1.0f), 1.0f);
    ray.Phase = EvaluateCloudLayerPhase(cloud.Phase.x, ray.ScatteringCosine);
    ray.Height = height;
    ray.ZenithCosine = zenithCosine;
    ray.SolarZenithCosine = solarZenithCosine;
    ray.MoonLocal = float3(0.0f);
    ray.LunarIlluminance = float3(0.0f);
    ray.LunarPhase = 0.0f;
    ray.LunarScatteringCosine = 0.0f;
    ray.LunarZenithCosine = 0.0f;
    if (HasCloudLayerMoon(cloud) == true)
    {
        float3 moonWorld = cloud.MoonWorld.xyz;
        ray.MoonLocal = ToCloudLayerLocal(cloud, moonWorld);
        ray.LunarIlluminance = cloud.LunarIlluminance.xyz;
        ray.LunarScatteringCosine = clamp(dot(directionWorld, moonWorld), (-1.0f), 1.0f);
        ray.LunarPhase = EvaluateCloudLayerPhase(cloud.Phase.x, ray.LunarScatteringCosine);
        ray.LunarZenithCosine = clamp(dot(moonWorld, upWorld), (-1.0f), 1.0f);
    }
    float MIDPOINT = 0.5f;
    ray.SampleOffset = (HasCloudLayerWeather(cloud) == true) ? HashCloudWeatherStepOffset(ray.RayLocal) : MIDPOINT;
    float splitMetres = GetCloudLayerSplitDistance(cloud, cloud.CameraLocal.xyz, ray.RayLocal, exitMetres);
    uint stepCount = GetCloudLayerViewStepCount(cloud, exitMetres - entryMetres);
    float stepLength = (exitMetres - entryMetres) / float(stepCount);
    uint beginStep = 0u;
    uint endStep = stepCount;
    if (((cloud.Validation.y > 0.0f) && (cloud.Validation.z > 0.0f)) && (stepLength > 0.0f))
    {
        GetCloudDensityStepRange(cloud, ray.RayLocal, entryMetres, exitMetres, stepLength, stepCount, beginStep, endStep);
    }
#line 1372 "renderer_cloud_layer.lusl"
    if (((HasCloudLayerTestField(cloud) == true) && (cloud.Validation.z > 0.0f)) && (stepLength > 0.0f))
    {
        GetCloudRegionStepRange(cloud, ray.RayLocal, entryMetres, exitMetres, splitMetres, stepLength, stepCount, beginStep, endStep);
    }
#line 1384 "renderer_cloud_layer.lusl"
    if (((HasCloudLayerWeather(cloud) == true) && (HasCloudLayerTestField(cloud) == false)) && (cloud.Validation.x <= 0.0f))
    {
        MarchCloudWeatherPiece(transmittanceTable, cloud, ray, entryMetres, exitMetres, segment);
    }
    else
    {
        for (uint step = beginStep; step < endStep; step++)
        {
            float startMetres = entryMetres + (float(step) * stepLength);
            float endMetres = ((step + 1u) == stepCount) ? exitMetres : (startMetres + stepLength);
            float middleMetres = clamp(splitMetres, startMetres, endMetres);
            AccumulateCloudLayerPart(transmittanceTable, cloud, ray, startMetres, middleMetres, segment);
            AccumulateCloudLayerPart(transmittanceTable, cloud, ray, middleMetres, endMetres, segment);
        }
    }
    if ((segment.Transmittance == 1.0f) && (all(segment.Radiance == float3(0.0f)) == true))
    {
        segment.ExitMetres = segment.EntryMetres;
    }
    return segment;
}
#line 1408 "renderer_cloud_layer.lusl"
CloudLayerSegment IntegrateCloudLayer(Texture2D<float4> transmittanceTable, Texture2D<float4> skyTable, CloudLayerParameters cloud, float3 directionWorld, float3 upWorld, float3 sunWorld, float3 solarIlluminance, float height, float zenithCosine, float solarZenithCosine, float maximumMetres)
{
#line 1420 "renderer_cloud_layer.lusl"
    return IntegrateCloudLayerPiece(transmittanceTable, skyTable, cloud, directionWorld, upWorld, sunWorld, solarIlluminance, height, zenithCosine, solarZenithCosine, maximumMetres, 0u);
}
#line 1438 "renderer_cloud_layer.lusl"
float3 ComposeCloudLayer(CloudLayerSegment cloud, float3 airRadiance, float3 airTransmittance, float3 clearRadiance)
{
#line 1443 "renderer_cloud_layer.lusl"
    return (airRadiance + (airTransmittance * cloud.Radiance)) + (cloud.Transmittance * max(clearRadiance - airRadiance, float3(0.0f)));
}
// clang-format on
