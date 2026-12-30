#pragma once

#ifdef __cplusplus
#    include <ludus/foundation/base/types.h>
namespace ludus::graphics::renderer
{
/// Exact unsigned 32-bit scalar for host/shader layout constants.
using LightingLayoutValue = foundation::uint32;
#else
/// Unsigned 32-bit scalar for the shader declarations of layout constants.
typedef uint LightingLayoutValue;
#endif

/// Maximum shadow atlas regions, shared verbatim by host and shader layouts.
static const LightingLayoutValue SHADOW_REGION_CAPACITY = 80;
/// Float4 words per shadow projection: four matrix rows, rectangle and settings.
static const LightingLayoutValue SHADOW_REGION_WORDS = 6;
/// Total Float4 words in the shadow uniform array.
static const LightingLayoutValue SHADOW_DATA_WORDS = SHADOW_REGION_CAPACITY * SHADOW_REGION_WORDS;
/// Float4 words preceding the direct-light array in the portable material ABI.
static const LightingLayoutValue FORWARD_HEADER_WORDS = 9;
/// Sampled surface chart in the forward material interface.
static const LightingLayoutValue BAKE_TEXTURE_BINDING = 3;
/// Maximum selected direct lights in the portable forward profile.
static const LightingLayoutValue FORWARD_LIGHT_COUNT = 8;
/// Maximum distant planet points in the atmosphere display uniform.
static const LightingLayoutValue ATMOSPHERE_PLANET_CAPACITY = 8;
/// Float4 words encoding one direct light.
static const LightingLayoutValue FORWARD_LIGHT_WORDS = 4;
/// Byte offset of the shadow projections after selected direct lights.
static const LightingLayoutValue FORWARD_SHADOW_OFFSET =
    (FORWARD_HEADER_WORDS + FORWARD_LIGHT_COUNT * FORWARD_LIGHT_WORDS) * 16;
/// Byte offset of surface-map controls after the shadow projections.
static const LightingLayoutValue FORWARD_SURFACE_OFFSET = FORWARD_SHADOW_OFFSET + SHADOW_DATA_WORDS * 16;
/// Maximum direct lights retained by the clustered material ABI.
static const LightingLayoutValue CLUSTERED_LIGHT_COUNT = 128;
/// Cells along each axis of the clustered light grid.
static const LightingLayoutValue CLUSTER_GRID_EXTENT = 8;
/// Width and height of the nearest-sampled RGBA8 cluster lookup texture in texels.
static const LightingLayoutValue CLUSTER_TEXTURE_EXTENT = 64;
/// Bytes per RGBA8 texel in the cluster lookup texture.
static const LightingLayoutValue CLUSTER_TEXEL_BYTES = 4;
/// Bytes per cluster cell. A plain cell can store one light index per byte.
static const LightingLayoutValue CLUSTER_CELL_BYTES = 32;
/// First-byte sentinel for a cell with more than CLUSTER_CELL_BYTES candidates.
static const LightingLayoutValue CLUSTER_OVERFLOW_TAG = 255;
/// Second byte of an overflow cell when the next texel starts a packed light mask.
/// Legacy cells store an index in this byte, at most CLUSTERED_LIGHT_COUNT.
static const LightingLayoutValue CLUSTER_OVERFLOW_MASK_TAG = 255;
/// Bits per byte in the packed mask, one per light in ascending SourceId order.
static const LightingLayoutValue CLUSTER_MASK_BYTE_BITS = 8;
/// Bits per little-endian mask word stored in one RGBA8 texel.
static const LightingLayoutValue CLUSTER_MASK_WORD_BITS = CLUSTER_TEXEL_BYTES * CLUSTER_MASK_BYTE_BITS;
/// Number of mask words covering every admissible clustered light index.
static const LightingLayoutValue CLUSTER_MASK_WORDS = CLUSTERED_LIGHT_COUNT / CLUSTER_MASK_WORD_BITS;
/// Float4 rows of the rigid world-to-grid transform.
static const LightingLayoutValue CLUSTERED_GRID_ROWS = 3;
/// Grid transform rows, minimum and reciprocal cell extents.
static const LightingLayoutValue CLUSTERED_GRID_WORDS = CLUSTERED_GRID_ROWS + 2;
/// Group-zero entries in the authored clustered material layout.
static const LightingLayoutValue CLUSTERED_AUTHORED_BINDING_COUNT = 11;
/// Byte offset of clustered shadow projections after the complete light list.
static const LightingLayoutValue CLUSTERED_SHADOW_OFFSET =
    (FORWARD_HEADER_WORDS + CLUSTERED_LIGHT_COUNT * FORWARD_LIGHT_WORDS) * 16;
/// Byte offset of the clustered grid transform.
static const LightingLayoutValue CLUSTERED_GRID_OFFSET = CLUSTERED_SHADOW_OFFSET + SHADOW_DATA_WORDS * 16;
/// Byte offset of clustered surface-map controls after the grid transform.
static const LightingLayoutValue CLUSTERED_SURFACE_OFFSET = CLUSTERED_GRID_OFFSET + CLUSTERED_GRID_WORDS * 16;
/// CPU/compute transport profile; version 6 adds non-scattering layered coated-diffuse reflection, and version 7
/// orients geometric normals by shading normals and reflects on both sides of a surface, as pbrt-v4 does, and
/// version 8 adds smooth and thin dielectrics: specular reflection and transmission through their delta lobes, and
/// version 9 carries directional, point, spot and analytic area lights straight through thin dielectric panes.
static const LightingLayoutValue LIGHTING_PROFILE_VERSION = 9;

/// MaterialDebugView value for ordinary shading; debug-view programs then match their base program.
static const LightingLayoutValue MATERIAL_DEBUG_VIEW_NONE = 0;
/// Shaded world-space normal (after surface-map perturbation), mapped from [-1,1] to [0,1] RGB.
static const LightingLayoutValue MATERIAL_DEBUG_VIEW_NORMAL_WORLD = 1;
/// Camera distance mapped linearly between ViewDescription::DebugDepthRange near (black) and far (white).
static const LightingLayoutValue MATERIAL_DEBUG_VIEW_LINEAR_DEPTH = 2;
/// Perceptual roughness after surface-map scaling, as grey.
static const LightingLayoutValue MATERIAL_DEBUG_VIEW_ROUGHNESS = 3;
/// Metallic fraction after surface-map scaling, as grey.
static const LightingLayoutValue MATERIAL_DEBUG_VIEW_METALLIC = 4;
/// Fractional mesh UV0 as red/green.
static const LightingLayoutValue MATERIAL_DEBUG_VIEW_TEXCOORD_UV = 5;
/// Count of direct lights with a nonzero (shadowed) contribution, as a viridis ramp.
static const LightingLayoutValue MATERIAL_DEBUG_VIEW_LIGHT_COUNT = 6;
/// Triangle edges shaded by how directly they face the camera; drawn by a program prewarmed with line fill.
static const LightingLayoutValue MATERIAL_DEBUG_VIEW_WIREFRAME = 7;
/// Filled triangle debug view with visible edges marked by barycentric coordinates.
static const LightingLayoutValue MATERIAL_DEBUG_VIEW_OPAQUE_WIREFRAME = 8;
/// Linear base colour after textures, tint and vertex colour, before lighting.
static const LightingLayoutValue MATERIAL_DEBUG_VIEW_BASE_COLOR = 9;
/// Display-sRGB 8-bit red of wireframe edges on surfaces facing the camera.
static const LightingLayoutValue MATERIAL_DEBUG_WIREFRAME_RED = 219;
/// Display-sRGB 8-bit green of wireframe edges on surfaces facing the camera.
static const LightingLayoutValue MATERIAL_DEBUG_WIREFRAME_GREEN = 224;
/// Display-sRGB 8-bit blue of wireframe edges on surfaces facing the camera.
static const LightingLayoutValue MATERIAL_DEBUG_WIREFRAME_BLUE = 235;
/// Percentage of the wireframe colour kept on surfaces seen exactly edge-on; facing ones keep all of it.
static const LightingLayoutValue MATERIAL_DEBUG_WIREFRAME_EDGE_ON_PERCENT = 35;
/// Light count at which the debug viridis ramp saturates to its brightest colour.
static const LightingLayoutValue MATERIAL_DEBUG_LIGHT_COUNT_SATURATION = 16;

#ifdef __cplusplus
} // namespace ludus::graphics::renderer
#endif
