#pragma once
// One owner for the CPU/GPU interaction region capacity. Overflow rejects a query; no triangle is dropped.
#define LUDUS_WAVE_REGION_TRIANGLES 256

// WaveQuery outcomes written by wave scene queries and connections; host parity tests read them back.
#define LUDUS_WAVE_QUERY_READY 0    // Finished; a region query may report a miss.
#define LUDUS_WAVE_QUERY_INVALID 1  // Invalid geometry, cone or hierarchy input.
#define LUDUS_WAVE_QUERY_CAPACITY 2 // A region exceeded LUDUS_WAVE_REGION_TRIANGLES, or a leg its chain edges.
#define LUDUS_WAVE_QUERY_PROPAGATION_CAPACITY 3 // Too many successive optical interaction regions.
#define LUDUS_WAVE_QUERY_ESCAPE_CAPACITY 4      // Escaping a connection endpoint needed too many attempts.
#define LUDUS_WAVE_QUERY_UNSUPPORTED 5          // The caller's settings exclude the selected connection operator.

// Wave-profile diagnostics, mirrored by the public RenderGraphFailureReason enum.
#define LUDUS_SCENE_FAILURE_WAVE_DIRECTION 22            // The aperture plane needs a nonzero propagation direction.
#define LUDUS_SCENE_FAILURE_WAVE_RESOLUTION 23           // Fresnel quadrature cannot resolve the phase gradient.
#define LUDUS_SCENE_FAILURE_WAVE_CAPACITY 24             // An optical region exceeds its triangle or edge workspace.
#define LUDUS_SCENE_FAILURE_WAVE_CONNECTION 25           // Invalid scalar paraxial geometry or wavelength.
#define LUDUS_SCENE_FAILURE_WAVE_PROPAGATION_CAPACITY 26 // Too many successive optical interaction regions.
#define LUDUS_SCENE_FAILURE_WAVE_INTERFACE 29 // A relayed connection's dielectric media disagree or exceed its legs.
// The wave-tracing template's WT_OPTICAL_CONNECTION 3 (multiple-edge UTD) with WT_BIDIRECTIONAL 1, whose merged ray
// kernel would exceed the 2 MiB package limit.
#define LUDUS_SCENE_FAILURE_WAVE_OPERATOR_SETTINGS 30
