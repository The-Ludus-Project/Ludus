// Texture, sampler and mesh-light bindings of the LUSL lit kernels (renderer_lit.luslh, LUSL L5d wave 2), which
// renderer_lit.luslh reaches through `extern slang`. They keep renderer_lit.slang's manual slots, which the renderer
// validates and binds by number (Renderer::prewarmProgram, lighting_layout.h, deferred_binding_slots.inc). A slot's
// resource depends on the configuration (slot 7 is the clustered surface texture, the cluster sampler, the
// Atmosphere's multiple-scattering table or the forward environment texture), and the realtime forward profile omits
// the bake texture at slot 3 (BAKE_TEXTURE_BINDING) while the later slots keep their numbers. LUSL numbers bindings in
// declaration order and can express neither. renderer_lit.luslh declares the material constant buffer at slot 0. The
// lowered module defines every configuration macro, 0 or 1, before including this file. It also declares the
// deferred_layout.h constants (deferred_layout.luslh), so this file includes only the slot macros.
#pragma once

#include "deferred_binding_slots.inc"
#include "raster_bindings.slang"

#if LUDUS_DEFERRED_MESH_LIGHTS != 0
// The resolve samples no material texture: the base-colour slot holds the mesh-light shadow atlas.
LUDUS_SHADER_BINDING(LUDUS_DEFERRED_MESH_LIGHT_SHADOW_BINDING)
Texture2D<float4> meshLightShadowAtlas LUDUS_SHADER_TEXTURE_REGISTER(LUDUS_DEFERRED_MESH_LIGHT_SHADOW_BINDING);
#else
LUDUS_SHADER_BINDING(1) Texture2D<float4> colorTexture : register(t1);
#endif
#ifndef LUDUS_FILTER_ATMOSPHERE_TABLES
LUDUS_SHADER_BINDING(2) SamplerState colorSampler : register(s2);
#endif
#if LUDUS_DEFERRED_MESH_LIGHTS != 0
LUDUS_SHADER_BINDING(LUDUS_DEFERRED_MESH_LIGHT_BINDING)
StructuredBuffer<float4> meshLightWords LUDUS_SHADER_TEXTURE_REGISTER(LUDUS_DEFERRED_MESH_LIGHT_BINDING);
#    define LUDUS_LTC_TABLE_BINDING LUDUS_DEFERRED_LTC_BINDING
#    include "ltc_table.slang"
#else
#    if LUDUS_GRAPH_REALTIME == 0
LUDUS_SHADER_BINDING(3) Texture2D<float4> bakeTexture : register(t3);
#    endif
LUDUS_SHADER_BINDING(4) Texture2D<float4> shadowTexture : register(t4);
#endif
LUDUS_SHADER_BINDING(5) SamplerState shadowSampler : register(s5);
#if LUDUS_CLUSTERED != 0
LUDUS_SHADER_BINDING(6) Texture2D<float4> clusterTexture : register(t6);
#    if LUDUS_ATMOSPHERE_SURFACE != 0
#        include "renderer_atmosphere_layout.h"
LUDUS_SHADER_BINDING(LUDUS_ATMOSPHERE_DEFERRED_MULTIPLE_SLOT)
Texture2D<float4> atmosphereMultipleTexture LUDUS_SHADER_TEXTURE_REGISTER(LUDUS_ATMOSPHERE_DEFERRED_MULTIPLE_SLOT);
#    elif LUDUS_SURFACE_FIDELITY != 0
LUDUS_SHADER_BINDING(7) Texture2D<float4> surfaceTexture : register(t7);
#    else
LUDUS_SHADER_BINDING(7) SamplerState clusterSampler : register(s7);
#    endif
#elif LUDUS_SURFACE_FIDELITY != 0
LUDUS_SHADER_BINDING(6) Texture2D<float4> surfaceTexture : register(t6);
#endif
#if LUDUS_AUTHORED_INPUTS != 0
#    if LUDUS_ATMOSPHERE_SURFACE != 0
LUDUS_SHADER_BINDING(LUDUS_ATMOSPHERE_DEFERRED_SKY_SLOT)
Texture2D<float4> atmosphereSkyTexture LUDUS_SHADER_TEXTURE_REGISTER(LUDUS_ATMOSPHERE_DEFERRED_SKY_SLOT);
LUDUS_SHADER_BINDING(LUDUS_ATMOSPHERE_DEFERRED_TRANSMITTANCE_SLOT)
Texture2D<float4>
    atmosphereTransmittanceTexture LUDUS_SHADER_TEXTURE_REGISTER(LUDUS_ATMOSPHERE_DEFERRED_TRANSMITTANCE_SLOT);
#        if LUDUS_DEFERRED_SKY_VISIBILITY_INPUT != 0
// The reduced-resolution sky lighting of the view (renderer_atmosphere_surface.slang, UpsampleSkyVisibility).
LUDUS_SHADER_BINDING(LUDUS_ATMOSPHERE_DEFERRED_SKY_VISIBILITY_SLOT)
Texture2D<float4> skyVisibilityTexture LUDUS_SHADER_TEXTURE_REGISTER(LUDUS_ATMOSPHERE_DEFERRED_SKY_VISIBILITY_SLOT);
#        else
// The published shared lighting environment, which the environment probe reads (renderer_atmosphere_surface.slang,
// SampleAtmosphereLightingEnvironment).
LUDUS_SHADER_BINDING(LUDUS_ATMOSPHERE_DEFERRED_ENVIRONMENT_SLOT)
Texture2D<float4>
    atmosphereEnvironmentTexture LUDUS_SHADER_TEXTURE_REGISTER(LUDUS_ATMOSPHERE_DEFERRED_ENVIRONMENT_SLOT);
#        endif
#    elif LUDUS_CLUSTERED != 0
LUDUS_SHADER_BINDING(8) Texture2D<float4> environmentTexture : register(t8);
LUDUS_SHADER_BINDING(9) SamplerState environmentSampler : register(s9);
LUDUS_SHADER_BINDING(10) Texture2D<float4> emissionTexture : register(t10);
#    else
LUDUS_SHADER_BINDING(7) Texture2D<float4> environmentTexture : register(t7);
LUDUS_SHADER_BINDING(8) SamplerState environmentSampler : register(s8);
LUDUS_SHADER_BINDING(9) Texture2D<float4> emissionTexture : register(t9);
#    endif
#endif
