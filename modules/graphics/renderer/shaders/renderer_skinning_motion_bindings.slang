// The previously presented pose's palette, bound by the skinned motion recipe only (renderer_motion.lusl).
#pragma once

#include "raster_bindings.slang"
#include "skinning_layout.h"

LUDUS_SHADER_BINDING(LUDUS_SKIN_PREVIOUS_PALETTE_BINDING)
StructuredBuffer<float4> skinPreviousPalette LUDUS_SHADER_TEXTURE_REGISTER(LUDUS_SKIN_PREVIOUS_PALETTE_BINDING);
