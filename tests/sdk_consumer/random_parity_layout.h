#pragma once

// Case ABI shared by random_parity_corpus.h and random_parity.slang. A case is two
// uint4 words, (kind, key low, key high, bound) then a kind-specific operand;
// the kernel writes one uint4 result per case.
#define LUDUS_RANDOM_PARITY_CASE_PHILOX 0
#define LUDUS_RANDOM_PARITY_CASE_SAMPLE 1
#define LUDUS_RANDOM_PARITY_CASE_MULTIPLY 2
#define LUDUS_RANDOM_PARITY_CASE_CONSTANTS 3
#define LUDUS_RANDOM_PARITY_CASE_FORCED_EXHAUSTION 4
#define LUDUS_RANDOM_PARITY_CASE_FORCED_LAST_ATTEMPT 5
#define LUDUS_RANDOM_PARITY_CASE_FORCED_CONSTANT 6
#define LUDUS_RANDOM_PARITY_CASE_FLOAT 7
#define LUDUS_RANDOM_PARITY_CASE_PADDING 8
// A reservoir case (header bound = candidate count, operand.x = target bits) is
// followed by that many candidate cases (operand = weight bits, ticket bits),
// which the reservoir invocation reads and which themselves return zero.
#define LUDUS_RANDOM_PARITY_CASE_RESERVOIR 9
#define LUDUS_RANDOM_PARITY_CASE_RESERVOIR_CANDIDATE 10
#define LUDUS_RANDOM_PARITY_CASE_RESERVOIR_CONSTANTS 11
#define LUDUS_RANDOM_PARITY_MAX_RESERVOIR_CANDIDATES 8
#define LUDUS_RANDOM_PARITY_WORDS_PER_CASE 2
#define LUDUS_RANDOM_PARITY_GROUP_SIZE 64
// Result word 3 of a sample case: bit 0 = bounded sample succeeded,
// bit 1 = address within layout v1.
#define LUDUS_RANDOM_PARITY_IS_SAMPLED 1
#define LUDUS_RANDOM_PARITY_IS_IN_RANGE 2
// Result of a reservoir case: (selected index, weight-sum bits, contribution
// bits, flags). Flags bits 0-7 = streamed candidate count, then the bits below,
// and bit 16 + i = candidate i reported itself selected.
#define LUDUS_RANDOM_PARITY_RESERVOIR_HAS_SELECTION 0x100
#define LUDUS_RANDOM_PARITY_RESERVOIR_IS_REJECTED 0x200
#define LUDUS_RANDOM_PARITY_RESERVOIR_HAS_CONTRIBUTION 0x400
#define LUDUS_RANDOM_PARITY_RESERVOIR_SELECTED_SHIFT 16

// Shared resampling math: MIS inputs use header.yzw for confidence and operand.xy for targets.
#define LUDUS_RANDOM_PARITY_CASE_PAIRWISE_MIS 12
#define LUDUS_RANDOM_PARITY_CASE_PAIRWISE_WEIGHT 13
#define LUDUS_RANDOM_PARITY_CASE_PAIRWISE_SHIFT 14
#define LUDUS_PAIRWISE_PARITY_FIRST_SUCCESS 1
#define LUDUS_PAIRWISE_PARITY_SECOND_SUCCESS 2
#define LUDUS_PAIRWISE_PARITY_THIRD_SUCCESS 4

// Multiple importance weights: header.yzw = sampled and two other densities, operand = (heuristic,
// exponent bits, cutoff threshold bits). The result is (two-strategy weight, three-strategy weight,
// MULTIPLE_IMPORTANCE_VERSION, rule-valid flag).
#define LUDUS_RANDOM_PARITY_CASE_MULTIPLE_IMPORTANCE 15

// Ray-triangle intersection: header.yzw = origin bits, operand.xyz = direction bits, then two vertex cases that
// return zero: the first holds position0 in header.yzw and position1 in operand.xyz, the second position2 in
// header.yzw. The result is (distance bits, barycentric x bits, barycentric y bits, hit flag).
#define LUDUS_RANDOM_PARITY_CASE_RAY_TRIANGLE 16
#define LUDUS_RANDOM_PARITY_CASE_RAY_TRIANGLE_VERTICES 17
// Point-triangle offset: header.yzw = point bits, then the same two vertex cases. The result is (offset bits, 0).
#define LUDUS_RANDOM_PARITY_CASE_TRIANGLE_OFFSET 30

// Operand holds two Cartesian pairs. Each case returns two pairs or four scalar results.
#define LUDUS_RANDOM_PARITY_CASE_COMPLEX_SUM 18
#define LUDUS_RANDOM_PARITY_CASE_COMPLEX_PRODUCT 19
#define LUDUS_RANDOM_PARITY_CASE_COMPLEX_POLAR 20
#define LUDUS_RANDOM_PARITY_CASE_COMPLEX_FUNCTIONS 21
#define LUDUS_RANDOM_PARITY_CASE_COMPLEX_SCALE 22

// Wave optics with a Complex32 relative index, through the renderer's installed wave_polarization.slang, whose Fresnel
// coefficients the wave operators and the Steinberg physical-optics template share: header.y = incident cosine bits,
// operand.xy = (real, imaginary) index bits. Transmission returns (cos_t real, cos_t imaginary, reduced T_s, reduced
// T_p); Fresnel returns (f_ss real, f_ss imaginary, f_pp real, f_pp imaginary); conductor returns the normalized
// Mueller matrix (1, m01 / m00, m22 / m00, m23 / m00).
#define LUDUS_RANDOM_PARITY_CASE_WAVE_TRANSMISSION 23
#define LUDUS_RANDOM_PARITY_CASE_WAVE_FRESNEL 24
#define LUDUS_RANDOM_PARITY_CASE_WAVE_CONDUCTOR 25

// DoubleFloat (binary32 pair) parity cases; checked bit for bit against the C++ mirror (with hardware / and sqrt
// residual words compared within tight double-float bounds).
// ADD_SUB: operand = (a.High, a.Low, b.High, b.Low) -> (Add(a,b).High, Add(a,b).Low, Sub(a,b).High, Sub(a,b).Low).
// MUL_DIV: operand = (a.High, a.Low, b.High, b.Low) -> (Mul(a,b).High, Mul(a,b).Low, Div(a,b).High, Div(a,b).Low).
// SQRT_COMPARE: operand = (a.High, a.Low, b.High, b.Low) -> (Sqrt(a).High, Sqrt(a).Low, Compare(a,b), Abs(b).High).
// PHASE: header.yzw = receiverWorld bits, operand.xyz = sourceWorld bits, operand.w = wavelengthWorld bits
//        -> (frac.High, frac.Low, phase.Real, phase.Imaginary).
#define LUDUS_RANDOM_PARITY_CASE_DOUBLE_FLOAT_ADD_SUB 26
#define LUDUS_RANDOM_PARITY_CASE_DOUBLE_FLOAT_MUL_DIV 27
#define LUDUS_RANDOM_PARITY_CASE_DOUBLE_FLOAT_SQRT_COMPARE 28
#define LUDUS_RANDOM_PARITY_CASE_DOUBLE_FLOAT_PHASE 29

// Asymmetric limb/carry pairs already in the Cartesian edge corpus.
#define LUDUS_RANDOM_PARITY_PAIR_LEFT 0x10001u
#define LUDUS_RANDOM_PARITY_PAIR_MIN_RIGHT 0xffff0001u
