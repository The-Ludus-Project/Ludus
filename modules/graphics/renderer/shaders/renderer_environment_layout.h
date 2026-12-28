#pragma once

// Private host/shader schema: parameter words are four binary32 values.
#define LUDUS_ENVIRONMENT_SH_COEFFICIENTS 9
// HairStrand and HairHighlights follow the irradiance coefficients (renderer_lit.slang, hair_card.hpp).
#define LUDUS_HAIR_CARD_PARAMETER_WORDS 2
// SkinScattering follows them (renderer_lit.slang, renderer_deferred_material.slang).
#define LUDUS_SKIN_PARAMETER_WORDS 1
#define LUDUS_AUTHORED_PARAMETER_WORDS                                                                                 \
    (1 + LUDUS_ENVIRONMENT_SH_COEFFICIENTS + LUDUS_HAIR_CARD_PARAMETER_WORDS + LUDUS_SKIN_PARAMETER_WORDS)
#define LUDUS_AUTHORED_VERTEX_BYTES 80
#define LUDUS_AUTHORED_TANGENT_OFFSET 40
#define LUDUS_AUTHORED_COLOR_OFFSET 56
#define LUDUS_AUTHORED_UV1_OFFSET 72

// Cubic in the view cosine for A(n.v), the cosine-weighted mean over incident directions l of the Schlick transmission
// 1 - (1 - l.h)^5, h being the half vector: the environment weight of the declared Fresnel-weighted Lambert is
// (1 - F0) A(n.v). Minimax fit; its largest error over [0, 1] is 7.2e-5 (lit_diffuse_transmission_tests.cpp integrates
// A independently). CPU twin: ComputeLitDiffuseTransmission in lighting.cpp.
// Thanks to Yoshiharu Gotanda (tri-Ace), "Practical Physically Based Rendering in Real-time", GDC 2012, slides 34-36,
// http://research.tri-ace.com/, for weighting ambient diffuse by a precomputed hemispherical transmission instead of
// the Fresnel term at the view angle. That table holds the complement of the specular lobe's albedo; Ludus integrates
// its own diffuse lobe instead, so that the raster profile and the reference estimate one integral.
#define LUDUS_LIT_DIFFUSE_TRANSMISSION_CONSTANT 0.97191377F
#define LUDUS_LIT_DIFFUSE_TRANSMISSION_LINEAR 0.07753632F
#define LUDUS_LIT_DIFFUSE_TRANSMISSION_QUADRATIC (-0.07509306F)
#define LUDUS_LIT_DIFFUSE_TRANSMISSION_CUBIC 0.02563037F
