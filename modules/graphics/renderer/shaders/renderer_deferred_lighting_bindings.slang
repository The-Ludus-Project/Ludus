// G-buffer and view bindings and Slang libraries of the LUSL deferred resolve (renderer_deferred_lighting.lusl, LUSL
// L5d wave 2), which it reaches through `extern slang`. The bindings keep renderer_deferred_lighting.slang's manual
// slots (deferred_binding_slots.inc), which the render-graph deferred program binds by number. The libraries read
// them, the lit kernel's bindings and `material` as Slang globals: renderer_mesh_lights.slang reads `meshLightWords`
// and `meshLightShadowAtlas`, and renderer_atmosphere_surface.slang reads `deferredView` and the atmosphere tables.
// The lowered module defines every configuration macro, 0 or 1, before including this file, and declares the
// deferred_layout.h constants these declarations name (deferred_layout.luslh).
#pragma once

#include "deferred_binding_slots.inc"
#include "raster_bindings.slang"
#include "renderer_mesh_lights.slang"
#if LUDUS_ATMOSPHERE_SURFACE != 0
#    include "renderer_atmosphere_layout.h"
// renderer_lit.luslh's `extern slang` block includes renderer_atmosphere_surface.slang, which calls these.
#    include "renderer_aurora_layer.slang"
#    include "renderer_cloud_layer.slang"
#    include "renderer_voxel_cloud.slang"
#endif

struct DeferredViewParameters
{
    float4 ClipToWorldRows[DEFERRED_VIEW_ROWS];
    float4 EyeWorld;
    float4 TargetSizePixel; // XY: dimensions in pixels. Z: mesh-light record count. W: culling grid word.
    // X: direct-reference flag. Y: clear depth. Z: graph ToneMap exposure; zero writes clamped linear colour.
    // W: its ToneCurve code (tone_mapping.hpp).
    float4 Options;
    // X: DeferredLightingView code. Y: one-based isolated light index or zero. Z: work light enabled.
    float4 LightingView;
    float4 RainFilm;
    float4 RoofBoundsWorld;
    float4 ReceiverMinimumWorld;
    float4 ReceiverMaximumWorld;
    float4 GroundResponse;
    float4 ReceiverResponse;
#if LUDUS_ATMOSPHERE_SURFACE != 0
    float4 AtmosphereRadialUpWorld;    // xyz: unit radial up, w: altitude in kilometres.
    float4 AtmosphereSunWorld;         // xyz: toward the Sun, w: one-based light index.
    float4 AtmosphereIlluminance;      // xyz: linear RGB illuminance at the top boundary.
    float4 AtmosphereCameraWorld;      // xyz: eye in metres, w: orthographic flag.
    float4 AtmosphereMoonWorld;        // xyz: toward the Moon, w: one-based light index.
    float4 AtmosphereLunarIlluminance; // xyz: the Moon's linear RGB illuminance at the top boundary.
    float4 AtmosphereCloudLayer[CLOUD_LAYER_UNIFORM_ROWS];
    float4 AtmosphereAuroraLayer[AURORA_LAYER_UNIFORM_ROWS];
    float4 AtmosphereVoxelCloud[VOXEL_CLOUD_UNIFORM_ROWS];
#endif
};
LUDUS_SHADER_BINDING(LUDUS_DEFERRED_NORMAL_BINDING)
Texture2D<float4> normalRoughnessTexture LUDUS_SHADER_TEXTURE_REGISTER(LUDUS_DEFERRED_NORMAL_BINDING);
LUDUS_SHADER_BINDING(LUDUS_DEFERRED_BASE_BINDING)
Texture2D<float4> baseMetallicTexture LUDUS_SHADER_TEXTURE_REGISTER(LUDUS_DEFERRED_BASE_BINDING);
LUDUS_SHADER_BINDING(LUDUS_DEFERRED_EMISSION_BINDING)
Texture2D<float4> emissionCoverageTexture LUDUS_SHADER_TEXTURE_REGISTER(LUDUS_DEFERRED_EMISSION_BINDING);
LUDUS_SHADER_BINDING(LUDUS_DEFERRED_DEPTH_BINDING)
Texture2D<float> geometryDepthTexture LUDUS_SHADER_TEXTURE_REGISTER(LUDUS_DEFERRED_DEPTH_BINDING);
LUDUS_SHADER_BINDING(LUDUS_DEFERRED_VIEW_BINDING)
ConstantBuffer<DeferredViewParameters> deferredView LUDUS_SHADER_UNIFORM_REGISTER(LUDUS_DEFERRED_VIEW_BINDING);
