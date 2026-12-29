#pragma once

// Float4 rows for the aurora layer in both atmosphere view uniforms.
#define LUDUS_AURORA_LAYER_UNIFORM_ROWS 2

// A0 Earth shell dimensions in kilometres, from Hillaire's SetupEarthAtmosphere.
#define LUDUS_ATMOSPHERE_GROUND_KILOMETRES 6360.0
#define LUDUS_ATMOSPHERE_HEIGHT_KILOMETRES 100.0
// Surfaces at most this many metres below the ground count as lying on it (GetAtmosphereLocalFrame). A resolve rebuilds
// heights from depth, so a floor at the ground's height lands on both sides of it: by micrometres in reverse-Z, and by
// up to about a third of a metre at 120 m in conventional depth with a centimetre near plane.
#define LUDUS_ATMOSPHERE_GROUND_TOLERANCE_METRES 0.5
#define LUDUS_ATMOSPHERE_TRANSMITTANCE_WIDTH 256
#define LUDUS_ATMOSPHERE_TRANSMITTANCE_HEIGHT 64
#define LUDUS_ATMOSPHERE_SKY_WIDTH 192
// Each side of the geometric horizon occupies its own filter domain.
#define LUDUS_ATMOSPHERE_SKY_HALF_HEIGHT 64

#define LUDUS_ATMOSPHERE_MULTIPLE_SIZE 32

// Earth clear-sky profile from Hillaire's SetupEarthAtmosphere: scale heights in kilometres,
// coefficients per kilometre. Shared by the GPU tables and the CPU reference sky.
#define LUDUS_ATMOSPHERE_RAYLEIGH_SCALE_HEIGHT_KILOMETRES 8.0
#define LUDUS_ATMOSPHERE_AEROSOL_SCALE_HEIGHT_KILOMETRES 1.2
#define LUDUS_ATMOSPHERE_OZONE_PEAK_HEIGHT_KILOMETRES 25.0
#define LUDUS_ATMOSPHERE_OZONE_HALF_WIDTH_KILOMETRES 15.0
#define LUDUS_ATMOSPHERE_RAYLEIGH_SCATTERING_RED 0.005802
#define LUDUS_ATMOSPHERE_RAYLEIGH_SCATTERING_GREEN 0.013558
#define LUDUS_ATMOSPHERE_RAYLEIGH_SCATTERING_BLUE 0.033100
#define LUDUS_ATMOSPHERE_AEROSOL_SCATTERING 0.003996
#define LUDUS_ATMOSPHERE_AEROSOL_EXTINCTION 0.004440
#define LUDUS_ATMOSPHERE_OZONE_ABSORPTION_RED 0.000650
#define LUDUS_ATMOSPHERE_OZONE_ABSORPTION_GREEN 0.001881
#define LUDUS_ATMOSPHERE_OZONE_ABSORPTION_BLUE 0.000085
// Cornette-Shanks asymmetry of the aerosol phase function.
#define LUDUS_ATMOSPHERE_AEROSOL_ASYMMETRY 0.8

// Quadrature of the transmittance, sky and multiple-scattering tables.
#define LUDUS_ATMOSPHERE_TRANSMITTANCE_STEPS 96
#define LUDUS_ATMOSPHERE_SKY_STEPS 80
#define LUDUS_ATMOSPHERE_MULTIPLE_ZENITH_SAMPLES 4
#define LUDUS_ATMOSPHERE_MULTIPLE_AZIMUTH_SAMPLES 8
#define LUDUS_ATMOSPHERE_MULTIPLE_STEPS 24
// Smallest escaping fraction in the multiple-scattering series, bounding its geometric sum.
#define LUDUS_ATMOSPHERE_MULTIPLE_MINIMUM_ESCAPE 0.01
// Step optical depth below which (1 - exp(-d)) / d uses its first-order expansion.
#define LUDUS_ATMOSPHERE_OPTICAL_DEPTH_LINEAR_THRESHOLD 0.001

// Bounded cloud layer (CloudLayerDescription): uniform midpoint steps through the slab along a view ray, and the
// quadrature of the clear air between the camera and the slab's entry.
#define LUDUS_CLOUD_LAYER_STEPS 32
#define LUDUS_CLOUD_LAYER_AIR_STEPS 16
// A weather layer's view march takes more than LUDUS_CLOUD_LAYER_STEPS along a long path: enough that each step is at
// most the map's feature size over this count (two steps per lattice cell of its finest octave), up to the maximum.
// The maximum equals CloudLayerValidation::MAXIMUM_VIEW_STEPS, so a validation march can select the same count.
#define LUDUS_CLOUD_WEATHER_STEPS_PER_FEATURE 8
#define LUDUS_CLOUD_WEATHER_MAXIMUM_STEPS 128
// A weather layer's view march without a validation step count takes steps that grow with the distance from the
// camera: each the longer of the map's feature size over the first count and the distance over the second, so a near
// cloud is sampled alike however far the path runs on behind it, but no longer than a LUDUS_CLOUD_LAYER_STEPS share of
// a short path. From the camera, 160 steps reach about 50 feature sizes and 256 about 1000; the last of the at most
// LUDUS_CLOUD_WEATHER_MAXIMUM_MARCH_STEPS steps reaches the end of a longer path.
#define LUDUS_CLOUD_WEATHER_FINE_STEPS_PER_FEATURE 32
#define LUDUS_CLOUD_WEATHER_STEPS_PER_DISTANCE 32
#define LUDUS_CLOUD_WEATHER_MAXIMUM_MARCH_STEPS 256
// A weather layer's step that reaches a cloud is marched in parts of this optical depth at the densest of its own,
// its neighbours' and the previous part's samples, or at the floor's density where that is thinner, so each sample's
// Sun lighting stands for a fraction of a mean free path while thin cloud takes few parts. A ray marches at most the
// budget's parts in all; the last takes the rest of its step, and any later step that reaches a cloud is one part.
#define LUDUS_CLOUD_WEATHER_PART_OPTICAL_DEPTH 0.5
#define LUDUS_CLOUD_WEATHER_PART_DENSITY_FLOOR 0.125
#define LUDUS_CLOUD_WEATHER_PART_BUDGET 128
// A weather layer's view march stops once the transmittance falls below this and counts the rest of the piece as
// opaque: what lies behind would add under a thousandth, except the Sun's disk, which a cloud must hide.
#define LUDUS_CLOUD_WEATHER_MINIMUM_TRANSMITTANCE 0.001
// float4 rows of the packed layer in the sky and deferred uniforms (CloudLayerUniform).
#define LUDUS_CLOUD_LAYER_UNIFORM_ROWS 37
#define LUDUS_CLOUD_MAP_SIDE 3
#define LUDUS_CLOUD_MAP_CELLS 9
// Midpoint samples of procedural density along a ray toward the Sun, or the Moon. A receiver's shadow ray can cross
// more of the layer than a ray from a scattering point, so it uses a larger step budget.
#define LUDUS_CLOUD_LAYER_SUN_STEPS 3
#define LUDUS_CLOUD_LAYER_SHADOW_STEPS 16
// Weather coverage map (CloudLayerWeather): lattice cells per period of the first octave, octave count, the
// logistic scale that makes the noise's distribution close to uniform, the coverage threshold's transition width
// and the fraction of the slab's thickness over which a cumuliform column's top thins out.
#define LUDUS_CLOUD_WEATHER_NOISE_PERIOD 64
#define LUDUS_CLOUD_WEATHER_OCTAVES 3
#define LUDUS_CLOUD_WEATHER_LOGISTIC_SCALE 0.092
#define LUDUS_CLOUD_WEATHER_COVERAGE_EDGE 0.15
#define LUDUS_CLOUD_WEATHER_TOP_ROUNDING 0.1
// Cloud shadow map (renderer_cloud_layer.slang, ComputeCloudShadowMapTexel): texels per side and metres per texel of
// the square, camera-centred map of the layer's transmittance from its base toward the light the layer's uniform
// names (the Sun, or the Moon while the Sun is below the camera's horizon), the base tolerance in
// metres within which a light ray counts as entering through the base, and how far below the base a texel's light
// ray starts. The map occupies the rows of the transmittance table's texture after the table itself, from
// LUDUS_CLOUD_SHADOW_MAP_ROW, so every pass that reads the table can read the map without another binding.
#define LUDUS_CLOUD_SHADOW_MAP_SIZE 512
#define LUDUS_CLOUD_SHADOW_MAP_ROW LUDUS_ATMOSPHERE_TRANSMITTANCE_HEIGHT
#define LUDUS_CLOUD_SHADOW_MAP_TEXEL_METRES 100.0
#define LUDUS_CLOUD_SHADOW_MAP_BASE_TOLERANCE_METRES 1.0
#define LUDUS_CLOUD_SHADOW_MAP_BELOW_BASE_METRES 0.5
// Voxel cloud prototype (VoxelCloudDescription, renderer_voxel_cloud.slang): float4 rows of its uniform in the sky
// and deferred uniforms (VoxelCloudUniform); the voxel counts of its field (voxel_cloud.hpp); the atlas of the field in
// the transmittance table's texture below the cloud shadow map, one 64 x 64 X-Z slice per Y layer, eight slices per
// atlas row, with density in red and the distance to the nearest occupied voxel, in voxels, in green; the most view
// steps of one march; and the march toward the Sun: its sample count, its first step in voxels (each later step
// doubles) and the octaves of the multiple-scattering approximation, each halving the weight, the optical depth and
// the phase asymmetry of the last.
#define LUDUS_VOXEL_CLOUD_UNIFORM_ROWS 5
#define LUDUS_VOXEL_CLOUD_COUNT_X 64
#define LUDUS_VOXEL_CLOUD_COUNT_Y 32
#define LUDUS_VOXEL_CLOUD_COUNT_Z 64
#define LUDUS_VOXEL_CLOUD_ATLAS_SLICES_PER_ROW 8
#define LUDUS_VOXEL_CLOUD_ATLAS_ROW 576
#define LUDUS_VOXEL_CLOUD_ATLAS_HEIGHT 256
#define LUDUS_VOXEL_CLOUD_MAXIMUM_DISTANCE_VOXELS 64.0
#define LUDUS_VOXEL_CLOUD_MAXIMUM_STEPS 256
#define LUDUS_VOXEL_CLOUD_SUN_STEPS 6
#define LUDUS_VOXEL_CLOUD_SUN_FIRST_STEP_VOXELS 0.5
#define LUDUS_VOXEL_CLOUD_SCATTERING_OCTAVES 3
#define LUDUS_VOXEL_CLOUD_OCTAVE_FACTOR 0.5
// Upper bound in metres of any path through an admitted slab, used to clip rays toward the Sun.
#define LUDUS_CLOUD_LAYER_MAXIMUM_PATH_METRES 1000000.0

#define LUDUS_ATMOSPHERE_METRES_PER_KILOMETRE 1000
// The atmosphere resolve reuses the material colour sampler slot after G-buffer evaluation.
#define LUDUS_ATMOSPHERE_DEFERRED_SAMPLER_SLOT 2
#define LUDUS_ATMOSPHERE_DEFERRED_MULTIPLE_SLOT 7
#define LUDUS_ATMOSPHERE_DEFERRED_SKY_SLOT 8
#define LUDUS_ATMOSPHERE_DEFERRED_TRANSMITTANCE_SLOT 10
// Atmosphere-lit resolves read their sky lighting from the reduced-resolution sky visibility target here: the slot
// the non-atmosphere resolve gives its environment sampler, which the atmosphere configuration leaves unused.
#define LUDUS_ATMOSPHERE_DEFERRED_SKY_VISIBILITY_SLOT 9

// The shared atmospheric lighting environment (docs/decisions/0030-atmospheric-lighting.md): the disk-free sky and
// cloud radiance per world direction that SampleAtmosphereEnvironment evaluates, divided by the view's sky visibility
// irradiance scale, in an RGBA16F texture. Columns span the azimuth about the observer's radial up in a frame fixed
// by that up, over a closed [0, 2 pi]: the last column repeats the first. Rows repeat the sky table's two halves and
// their elevations (LUDUS_ATMOSPHERE_SKY_HALF_HEIGHT each), so the geometric horizon stays a filter boundary.
#define LUDUS_ATMOSPHERE_ENVIRONMENT_WIDTH 257
#define LUDUS_ATMOSPHERE_ENVIRONMENT_HEIGHT 128
// The environment and its probe read the published environment here. Only resolves that read the reduced-resolution
// sky visibility target bind that slot, and neither pass does.
#define LUDUS_ATMOSPHERE_DEFERRED_ENVIRONMENT_SLOT 9
// Bump when the environment's parameterization or filtering changes; part of every generation's key.
#define LUDUS_ATMOSPHERE_ENVIRONMENT_VERSION 1
// The environment validation probe (renderer_atmosphere_environment_probe) evaluates
// LUDUS_ATMOSPHERE_ENVIRONMENT_PROBE_ELEVATIONS elevations by LUDUS_ATMOSPHERE_ENVIRONMENT_PROBE_AZIMUTHS azimuths.
// Elevations above and below the geometric horizon are plus and minus BASE times GROWTH to the power 0, 1, ...;
// azimuths start OFFSET degrees from the Sun's and step a whole turn over the azimuth count.
#define LUDUS_ATMOSPHERE_ENVIRONMENT_PROBE_ELEVATIONS 8
#define LUDUS_ATMOSPHERE_ENVIRONMENT_PROBE_AZIMUTHS 8
#define LUDUS_ATMOSPHERE_ENVIRONMENT_PROBE_BASE_DEGREES 0.25
#define LUDUS_ATMOSPHERE_ENVIRONMENT_PROBE_GROWTH 6.0
#define LUDUS_ATMOSPHERE_ENVIRONMENT_PROBE_AZIMUTH_OFFSET_DEGREES 3.0
// Rows of the probe's RGBA8 target: the environment lookup's red, green and blue float32 bits, then the evaluator's,
// one little-endian float per texel.
#define LUDUS_ATMOSPHERE_ENVIRONMENT_PROBE_ROWS 6
