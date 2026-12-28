// Vertex-stage storage of the skinned lit recipes, which renderer_skinning.luslh reaches through `extern slang`.
// LUSL numbers bindings in declaration order and the lit recipes keep manual slots (renderer_lit_bindings.slang),
// so these two declare theirs here.
#pragma once

#include "raster_bindings.slang"
#include "skinning_layout.h"

LUDUS_SHADER_BINDING(LUDUS_SKIN_INFLUENCE_BINDING)
StructuredBuffer<uint4> skinInfluences LUDUS_SHADER_TEXTURE_REGISTER(LUDUS_SKIN_INFLUENCE_BINDING);
LUDUS_SHADER_BINDING(LUDUS_SKIN_PALETTE_BINDING)
StructuredBuffer<float4> skinPalette LUDUS_SHADER_TEXTURE_REGISTER(LUDUS_SKIN_PALETTE_BINDING);
