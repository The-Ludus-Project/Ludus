#pragma once

// Host/shader schema of vertex-stage foliage wind deformation (foliage_wind.luslh, src/foliage_wind.cpp, #1697).
// Shares binding 11 with skinning because foliage never combines with skinning; the RHI reserves 14 and 15.

// Per-instance foliage wind buffer: three float4 words per instance.
#define LUDUS_FOLIAGE_WIND_BINDING 11
// Number of float4 words in one FoliageWindInstance record (48 bytes).
#define LUDUS_FOLIAGE_WIND_WORDS 3
// Word offsets inside one FoliageWindInstance record.
#define LUDUS_FOLIAGE_WIND_BEND_WORD 0
#define LUDUS_FOLIAGE_WIND_DETAIL_WORD 1
#define LUDUS_FOLIAGE_WIND_WAVE_WORD 2
