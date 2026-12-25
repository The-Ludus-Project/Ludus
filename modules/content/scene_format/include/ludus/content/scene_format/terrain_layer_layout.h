#pragma once

// Texel layout of a layered terrain material's three RGBA8 images, shared by the Editor composer, the cooked scene
// decoder, the renderer and its lit shader (renderer_lit.luslh, SampleTerrainLayers). terrain_layers.h describes the
// images and holds the C++ codec. docs/architecture/terrain.md ("Layered materials in World") owns the contract.
//
// The colour and surface images are tile atlases. A tile keeps LUDUS_TERRAIN_LAYER_TILE_TEXELS texels per repeat inside
// a gutter that wraps around the tile, so bilinear reads stay inside a slot from level zero through
// LUDUS_TERRAIN_LAYER_MAX_LEVEL of the box-filtered chain. The control image holds, from its first row: the header, the
// layer records, one palette texel per patch, the patch weights and the macro tint.

#define LUDUS_TERRAIN_LAYER_TILE_TEXELS 256
#define LUDUS_TERRAIN_LAYER_GUTTER_TEXELS 32
#define LUDUS_TERRAIN_LAYER_SLOT_TEXELS (LUDUS_TERRAIN_LAYER_TILE_TEXELS + 2 * LUDUS_TERRAIN_LAYER_GUTTER_TEXELS)
#define LUDUS_TERRAIN_LAYER_ATLAS_COLUMNS 4
#define LUDUS_TERRAIN_LAYER_ATLAS_WIDTH (LUDUS_TERRAIN_LAYER_ATLAS_COLUMNS * LUDUS_TERRAIN_LAYER_SLOT_TEXELS)
// Most layers one terrain blends. A patch blends at most LUDUS_TERRAIN_LAYER_CHANNELS of them.
#define LUDUS_TERRAIN_LAYER_MAX_COUNT 8
#define LUDUS_TERRAIN_LAYER_CHANNELS 4
// Last level whose gutter still covers a bilinear footprint: the gutter is one texel wide there.
#define LUDUS_TERRAIN_LAYER_MAX_LEVEL 5
// Levels after LUDUS_TERRAIN_LAYER_MAX_LEVEL over which a tile fades to its stored mean.
#define LUDUS_TERRAIN_LAYER_FADE_LEVELS 3

// Control image rows.
#define LUDUS_TERRAIN_CONTROL_HEADER_ROW 0
#define LUDUS_TERRAIN_CONTROL_LAYER_ROW 1
#define LUDUS_TERRAIN_CONTROL_PALETTE_ROW 2
#define LUDUS_TERRAIN_CONTROL_WEIGHT_ROW 3
#define LUDUS_TERRAIN_CONTROL_HEADER_TEXELS 4
// Layer record texels: (repeat low, repeat high, normal scale, projection), (mean sRGB, mean roughness) and
// (mean metallic, zero, zero, zero).
#define LUDUS_TERRAIN_CONTROL_LAYER_TEXELS 3
// The bed colour (sRGB, roughness) follows the last layer record. The macro alpha blends from it to the layers.
#define LUDUS_TERRAIN_CONTROL_BED_TEXEL (LUDUS_TERRAIN_LAYER_MAX_COUNT * LUDUS_TERRAIN_CONTROL_LAYER_TEXELS)
#define LUDUS_TERRAIN_CONTROL_MIN_WIDTH (LUDUS_TERRAIN_CONTROL_BED_TEXEL + 1)

// Sixteen-bit repeats count steps of 1/128 metre.
#define LUDUS_TERRAIN_LAYER_REPEAT_STEPS_PER_METRE 128
// The byte value one normal scale unit occupies, so scales reach 255/64.
#define LUDUS_TERRAIN_LAYER_NORMAL_SCALE_STEPS 64
#define LUDUS_TERRAIN_LAYER_PROJECTION_PLANAR 0
#define LUDUS_TERRAIN_LAYER_PROJECTION_CLIFF 1
// A macro tint byte of 128 multiplies by one.
#define LUDUS_TERRAIN_MACRO_NEUTRAL 128
