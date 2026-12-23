LUDUS_SHADER_BINDING(0) cbuffer Parameters
{
    column_major float4x4 ClipToEye; // clip to eye-relative world: world axes, origin at CameraPositionWorld.xyz
    float4 CameraPositionWorld;      // w: orthographic flag
    uint4 Dimensions;                // width, height, depth, roulette
    uint4 Offsets;                   // nodes, order, emitters, surfaces
    uint4 Counts;                    // triangles, nodes, emitters, analytic lights
    uint4 Sampling;                  // key lo, key hi, flags (reverse/infinite/center), target
    float4 Environment;
    float4
        Options; // secondary range, exposure (zero bypasses graph ToneMap), material count bits, scene data group bits
    float4 BoundsMinimumWorld;
    float4 BoundsMaximumWorld;
    uint4 SurfaceLayout; // surface stride, analytic offset, private kernel ABI, see renderer_gpu_preview_layout.h,
                         // reserved
    uint4 Tile;          // dispatched pixel region: origin x, y, then exclusive end x, y within Dimensions.xy
};
LUDUS_SHADER_BINDING(LUDUS_GPU_PREVIEW_SCENE_BINDING)
StructuredBuffer<uint4> sceneWords LUDUS_SHADER_DXIL_TEXTURE_REGISTER(LUDUS_GPU_PREVIEW_SCENE_BINDING);
LUDUS_SHADER_BINDING(2)
RWStructuredBuffer<float4> accumulation LUDUS_SHADER_DXIL_STORAGE_REGISTER(2); // sum/count, compensation/error
#if defined(LUDUS_RENDER_GRAPH_RAY_PIPELINE)
// An authored weighted estimator owns its numerator/denominator in persistent storage.
// Its resolved image replaces the previous estimate, rather than averaging ratios.
static bool graphRadianceIsResolved = false;
#endif
LUDUS_SHADER_BINDING(LUDUS_GPU_PREVIEW_COLORS_BINDING)
RWStructuredBuffer<float4> colors
    LUDUS_SHADER_DXIL_STORAGE_REGISTER(LUDUS_GPU_PREVIEW_COLORS_BINDING); // Encoded RGB and binary32-exact pixel index.
LUDUS_SHADER_BINDING(LUDUS_GPU_PREVIEW_TEXELS_BINDING)
StructuredBuffer<uint4> textureWords LUDUS_SHADER_DXIL_TEXTURE_REGISTER(LUDUS_GPU_PREVIEW_TEXELS_BINDING);
#ifndef LUDUS_SOFTWARE_RAY_TRAVERSAL
LUDUS_SHADER_BINDING(LUDUS_GPU_PREVIEW_RAY_SCENE_BINDING) RaytracingAccelerationStructure rayScene;
#endif
