// Vertex-stage storage for foliage wind deformation, which foliage_wind.luslh reaches through `extern slang`.
// Shares binding 11 with skinning (foliage does not combine with skinning) so manual lit slots 0-10 stay untouched.
#pragma once

#include "foliage_wind_layout.h"
#include "raster_bindings.slang"

LUDUS_SHADER_BINDING(LUDUS_FOLIAGE_WIND_BINDING)
StructuredBuffer<float4> foliageWindInstances LUDUS_SHADER_TEXTURE_REGISTER(LUDUS_FOLIAGE_WIND_BINDING);
