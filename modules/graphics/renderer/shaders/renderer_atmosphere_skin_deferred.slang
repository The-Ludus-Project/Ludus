// renderer_skin_deferred.slang with the atmosphere's aerial perspective (renderer_atmosphere_deferred.slang).
#define LUDUS_ATMOSPHERE_SURFACE 1
#define LUDUS_DEFERRED_SKIN 1
// The resolve reads the view's reduced-resolution sky lighting (renderer_atmosphere_surface.slang).
#define LUDUS_DEFERRED_SKY_VISIBILITY_INPUT 1
#include "renderer_deferred_lighting.slang"
