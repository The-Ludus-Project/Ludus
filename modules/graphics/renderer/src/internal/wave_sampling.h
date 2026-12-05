#pragma once
#include <ludus/foundation/base/core.h>

#include "../../shaders/wave_sampling_layout.h"
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/wave_tracing.hpp>

// Wave-aware importance sampling of a light segment's direction: the rejection procedure of Steinberg and Pharr,
// "Wave Tracing", Section 5.2.1, applied to next-event estimation's light point. See wave_sampling.cpp.
namespace ludus::graphics::renderer::internal
{
namespace math = foundation::math;
using namespace foundation;
/// Coherent terms of one light segment's proposal model.
inline constexpr usize WAVE_SAMPLING_TERMS = LUDUS_WAVE_SAMPLING_TERMS;
/// Rejection trials of one light point; the last is taken without an acceptance test.
inline constexpr uint32 WAVE_SAMPLING_TRIALS = LUDUS_WAVE_SAMPLING_TRIALS;
/// Random dimensions of one rejection trial after the first: a barycentric pair, then its acceptance draw.
inline constexpr uint32 WAVE_SAMPLING_TRIAL_DIMENSIONS = LUDUS_WAVE_SAMPLING_TRIAL_DIMENSIONS;
/// Random dimensions that one sampled light point draws after its classical proposal's.
inline constexpr uint32 WAVE_SAMPLING_DIMENSIONS = LUDUS_WAVE_SAMPLING_DIMENSIONS;
/// One coherent contribution to a light segment's field: its complex amplitude at the receiver, relative to the
/// unobstructed field, for a source at the model's reference point, and the first point its path visits after the
/// source (the receiver for the ballistic term, the diffraction point for an edge).
struct WaveSamplingTerm final
{
    WaveField Field{};
    math::Vector3d PointWorld{};
};
/// The terms of one light segment, at most WAVE_SAMPLING_TERMS. A full list keeps the strongest terms.
struct WaveSamplingTerms final
{
    StaticArray<WaveSamplingTerm, WAVE_SAMPLING_TERMS> Terms{};
    uint32 Count = 0;
};
/// Add a term to `inoutTerms`. When the list is full, the term replaces the weakest one if it is stronger; ties keep
/// the earlier term, so the list depends only on the order of the additions. A zero or nonfinite field adds nothing.
void AddWaveSamplingTerm(WaveSamplingTerms& inoutTerms, WaveField field, math::Vector3d pointWorld) noexcept;
/// Mean over the unit simplex (u, v >= 0, u + v <= 1) of exp(i (alpha u + beta v)): a triangle's normalized
/// characteristic function in its barycentric coordinates. Accurate to about 1e-13 for every finite argument.
[[nodiscard]] WaveField EvaluateWaveTriangleCharacteristic(float64 alpha, float64 beta) noexcept;
/// Steinberg and Pharr's interfering sum over one emitter triangle: each term's amplitude carries its phase across the
/// triangle, linear in the source position, a_l(b1, b2) = A_l exp(i (Alpha_l b1 + Beta_l b2)) in the barycentric
/// coordinates of the triangle's second and third corners.
struct WaveSamplingModel final
{
    StaticArray<WaveField, WAVE_SAMPLING_TERMS> Amplitudes{};
    StaticArray<float64, WAVE_SAMPLING_TERMS> Alpha{};
    StaticArray<float64, WAVE_SAMPLING_TERMS> Beta{};
    uint32 Count = 0;
    /// The acceptance bound B = (sum |A_l|)^2, which bounds |sum a_l|^2 everywhere and is at most N sum |A_l|^2
    /// (Steinberg and Pharr's Eq. 16).
    float64 Bound = 0;
    /// P = mean over the triangle of |sum a_l|^2 / B: one trial's acceptance probability, in (0, 1].
    float64 Acceptance = 1;
    /// The model has at least two terms and draws through rejection; otherwise every draw is the classical point.
    bool IsRejecting = false;
};
/// The model of `terms` for an emitter triangle with corners corner0World, corner1World and corner2World at the
/// wavelength wavelengthWorld, in metres. A term's phase follows the distance from the source to its point, linearized
/// about the triangle's centroid. Fewer than two terms, a zero bound or a nonfinite value give a model that is not
/// rejecting.
[[nodiscard]] WaveSamplingModel MakeWaveSamplingModel(const WaveSamplingTerms& terms,
                                                      math::Vector3d corner0World,
                                                      math::Vector3d corner1World,
                                                      math::Vector3d corner2World,
                                                      float64 wavelengthWorld) noexcept;
/// Acceptance probability |sum a_l(b1, b2)|^2 / B of the barycentric point (b1, b2); one when the model is not
/// rejecting.
[[nodiscard]] float64 EvaluateWaveSamplingAcceptance(const WaveSamplingModel& model, float64 b1, float64 b2) noexcept;
/// Density of the sampled point relative to the uniform density on the triangle:
/// a (1 - (1 - P)^(K - 1)) / P + (1 - P)^(K - 1), with a the point's acceptance probability and K the trial cap.
/// One when the model is not rejecting.
[[nodiscard]] float64 EvaluateWaveSamplingDensityRatio(const WaveSamplingModel& model, float64 b1, float64 b2) noexcept;
/// Barycentric coordinates of a point on an emitter triangle: the weights of its second and third corners.
struct WaveSamplingPoint final
{
    float64 B1 = 0;
    float64 B2 = 0;
};
/// Barycentric point (b1, b2) of the area-uniform draw of two unit values: (sqrt(first) (1 - second),
/// sqrt(first) second), the classical triangle proposal.
[[nodiscard]] WaveSamplingPoint SampleWaveTriangleBarycentric(float64 first, float64 second) noexcept;
/// The unit values of one sampled light point. Trial 0's point is the classical proposal's; Draws[3 k - 2] and
/// Draws[3 k - 1] place trial k >= 1, and Draws[0] and Draws[3 k] test trials 0 and k.
struct WaveSamplingDraws final
{
    StaticArray<float64, WAVE_SAMPLING_DIMENSIONS> Draws{};
};
/// Section 5.2.1's rejection procedure over the triangle: trials propose area-uniform points, the first being
/// `classical`, and accept with EvaluateWaveSamplingAcceptance; the K-th trial is taken without a test. Returns the
/// accepted barycentric point.
[[nodiscard]] WaveSamplingPoint SampleWaveSamplingPoint(const WaveSamplingModel& model,
                                                        WaveSamplingPoint classical,
                                                        const WaveSamplingDraws& draws) noexcept;
} // namespace ludus::graphics::renderer::internal
