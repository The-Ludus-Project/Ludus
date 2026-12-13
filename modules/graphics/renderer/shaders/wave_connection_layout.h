#pragma once
// Scalar paraxial optical-connection profile: one CPU/GPU owner for workspace and truncation limits.
#define LUDUS_WAVE_CONNECTION_AXIS 16
#define LUDUS_WAVE_CONNECTION_CELLS (LUDUS_WAVE_CONNECTION_AXIS * LUDUS_WAVE_CONNECTION_AXIS)
#define LUDUS_WAVE_CONNECTION_REGIONS 64
// Straight legs of one relayed connection: the leg from the light, then one after each of up to eight specular
// interface events (reflection or transmission). The 64 regions above are shared by all of a connection's legs.
#define LUDUS_WAVE_CONNECTION_LEGS 9
#define LUDUS_WAVE_CONNECTION_ESCAPE_ATTEMPTS 16
#define LUDUS_WAVE_CONNECTION_TAIL_DEVIATIONS 3
#define LUDUS_WAVE_CONNECTION_BALLISTIC_WAVELENGTHS 2
// Astigmatic relays: the flattest envelope cross-section, as a minor/major radius ratio. A flatter beam's cone is
// widened to it, which keeps the cone/triangle test well conditioned and still encloses the beam.
#define LUDUS_WAVE_CONNECTION_MIN_MINOR_TO_MAJOR 0.001

#define LUDUS_WAVE_CONNECTION_MASK_AXIS 2
#define LUDUS_WAVE_CONNECTION_MASK_SAMPLES (LUDUS_WAVE_CONNECTION_MASK_AXIS * LUDUS_WAVE_CONNECTION_MASK_AXIS)

#define LUDUS_WAVE_CONNECTION_MAX_BALLISTIC_WAVELENGTHS 65536
#define LUDUS_WAVE_CONNECTION_BALLISTIC_SCALE 4

// Eight binary32 epsilons per world-coordinate magnitude, shared with the float64 oracle.
#define LUDUS_WAVE_CONNECTION_ENDPOINT_ROUNDOFF_SCALE 9.5367431640625e-7

// Spectral optical profiles (ReferenceOpticalSpectrum::Visible, the wave-tracing template's WT_SPECTRAL): the
// declared optical wavelength belongs to light of this vacuum wavelength, and each sampled wavelength scales it.
#define LUDUS_WAVE_SPECTRAL_REFERENCE_WAVELENGTH_NANOMETERS 550.0

// Distant (directional and environment) sources: the virtual source plane lies this many endpoint escapes beyond the
// sphere bounding the scene, so that its endpoint escape never reaches geometry, and at least this many wavelengths
// from the receiver, inside the admitted wavelength-to-distance ratio of 1/32 in binary32.
#define LUDUS_WAVE_DISTANT_SOURCE_MARGIN_ESCAPES 4
#define LUDUS_WAVE_DISTANT_SOURCE_MIN_WAVELENGTHS 64

// Avoid denormal/overflow-dependent GPU Gaussian denominators at the admitted paraxial distance boundary.
#define LUDUS_WAVE_CONNECTION_MIN_WAVELENGTH_WORLD 1e-9

// Uniform Theory of Diffraction edge operator (wave_edge_diffraction.cpp and .slang).
// Transition-function arguments below this limit use the power series; larger ones use the continued fraction.
#define LUDUS_WAVE_UTD_SERIES_LIMIT 2.25
// Power-series terms: the next term is below 1e-14 of the largest at the limit.
#define LUDUS_WAVE_UTD_SERIES_TERMS 32
// Continued-fraction depth: relative error about 4e-9 at the series limit, decreasing with the argument.
#define LUDUS_WAVE_UTD_FRACTION_DEPTH 48
// Below this magnitude, sin(x)/x uses its two-term Taylor series.
#define LUDUS_WAVE_UTD_SINC_LIMIT 0.0001

// Multiple-edge UTD operator (ReferenceOpticalConnection::UtdMultipleEdgeDiffraction): chains of edges that diffract
// in a row along one leg, each in a later interaction region than the one before.
// Most edges in one chain. A leg whose candidate edges lie in more successive regions reports a capacity failure.
#define LUDUS_WAVE_UTD_MAX_CHAIN_EDGES 3
// Most candidate edges (manifold, not flat, crossing the envelope) one leg may hold; more report a capacity failure.
#define LUDUS_WAVE_UTD_CHAIN_CANDIDATES 8
// Newton steps that locate a chain's diffraction points, the stationary point of its convex path length.
#define LUDUS_WAVE_UTD_CHAIN_NEWTON_STEPS 16
// A chain converges when its last Newton step moves every point by less than this many wavelengths (or the
// connection's coordinate roundoff); the field is stationary there, so its phase error is second order.
#define LUDUS_WAVE_UTD_CHAIN_STEP_WAVELENGTHS 0.0625
// Below this distance from its shadow boundary (radians), an incident term's slope takes the Taylor series of its
// cotangent factor, whose direct form cancels two terms of order n / epsilon (float32 keeps 3e-5 relative error).
#define LUDUS_WAVE_UTD_SLOPE_SERIES_LIMIT 0.125
// Two faces whose in-face directions are opposite within this cosine meet flat and never diffract.
#define LUDUS_WAVE_UTD_FLAT_EDGE_COSINE 0.000001
// Most faces that meet at a UTD edge: one for a thin half-plane, two for a wedge.
#define LUDUS_WAVE_UTD_MAX_EDGE_FACES 2
// A conducting edge weights each reflection shadow-boundary term by 1 - exp(-X / this), where X = k L a is the term's
// transition-function argument: zero on its reflection boundary, where the connection lacks the faces' reflected wave,
// and above 0.993 five units away (wave_edge_diffraction.cpp, "Conducting edges").
#define LUDUS_WAVE_UTD_REFLECTION_TAPER_ARGUMENT 1.0

// Fraunhofer edge operator (wave_fraunhofer_diffraction.cpp and .slang).
// Shortest segment as a fraction of 1/sqrt(|beta|), the Gaussian-beam kernel's length scale: about 0.5% power
// error on the knife edge and rectangle checks, converging quadratically as it shrinks.
#define LUDUS_WAVE_FRAUNHOFER_SEGMENT_SCALE 0.2
// Segments lengthen in proportion to their distance from the edge's stationary point, where the field oscillates
// fastest relative to its weight, so a segment count grows logarithmically with the edge's extent.
#define LUDUS_WAVE_FRAUNHOFER_SEGMENT_GROWTH 0.1
// Segments on each side of the stationary point. The admitted 1/32 wavelength-to-distance ratio and endpoint
// escapes need at most about 120; more report a propagation capacity failure.
#define LUDUS_WAVE_FRAUNHOFER_SIDE_SEGMENTS 160
// Half-phase magnitude below which (cos(x) - sin(x)/x) / 2x uses its series; float32 keeps 1e-6 relative error.
#define LUDUS_WAVE_FRAUNHOFER_SERIES_LIMIT 0.5
// Coverage samples sit this fraction of a segment's length to either side of it.
#define LUDUS_WAVE_FRAUNHOFER_SIDE_OFFSET 0.015625
