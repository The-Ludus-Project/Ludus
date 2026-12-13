#pragma once
#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/vector.hpp>

// Polarimetric wave tracing: the camera path's Stokes measurement covector and the Mueller matrices of its scattering
// events. See wave_polarization.cpp for the attribution and render-graph-authoring.md, "Polarimetric wave tracing",
// for the declared representation. wave_polarization.slang is the binary32 GPU twin, with the same operation order.
namespace ludus::graphics::renderer::internal
{
namespace math = foundation::math;
using namespace foundation;
/// The measurement of one camera path: the Stokes covector Covector (X = S0 weight, ..., W = S3 weight) in the frame
/// (AxisWorld, Cross(PropagationWorld, AxisWorld), PropagationWorld), where PropagationWorld is the direction in which
/// the measured light travels.
struct WavePolarization final
{
    math::Vector4 Covector{1, 0, 0, 0};
    math::Vector3 AxisWorld{1, 0, 0};
    math::Vector3 PropagationWorld{0, 0, 1};
};
/// A unit axis across directionWorld: axisWorld projected across it, or a fixed helper's projection when axisWorld is
/// (anti)parallel to it.
[[nodiscard]] math::Vector3 MakeWavePolarizationAxis(math::Vector3 directionWorld, math::Vector3 axisWorld) noexcept;
/// Express a Stokes vector (or covector) in the frame whose x axis is (axis.X, axis.Y), a unit vector, in the current
/// frame.
[[nodiscard]] math::Vector4 RotateWaveStokesToAxis(math::Vector4 stokes, math::Vector2 axis) noexcept;
/// The Fresnel amplitude coefficients of an interface of complex relative index eta (X = n, Y = kappa) at the
/// clamped incident cosine; outPerpendicular is f_ss and outParallel f_pp, complex (X real, Y imaginary).
void ComputeWaveFresnelCoefficients(float32 cosine,
                                    math::Vector2 eta,
                                    math::Vector2& outPerpendicular,
                                    math::Vector2& outParallel) noexcept;
/// The normalized (1, b, c, d) Mueller matrix of a conductor of complex relative index eta at `cosine`.
[[nodiscard]] math::Vector4 MakeWaveConductorMueller(float32 cosine, math::Vector2 eta) noexcept;
/// The normalized Mueller matrix of a smooth solid (isThin false) or thin glass event; see wave_polarization.slang.
[[nodiscard]] math::Vector4
MakeWaveDielectricMueller(float32 cosine, float32 eta, bool isThin, bool isViewerInside, bool isReflected) noexcept;
/// Gulbrandsen's (n, kappa) of normal reflectance `reflectance`, with edge tint g = r.
[[nodiscard]] math::Vector2 ConvertWaveReflectanceToIndex(float32 reflectance) noexcept;
/// The camera ray's measurement for light travelling along propagationWorld: an ideal analyzer along
/// analyzerAxisWorld when hasAnalyzer, otherwise the unpolarized sensor.
[[nodiscard]] WavePolarization
MakeWaveSensorPolarization(math::Vector3 propagationWorld, math::Vector3 analyzerAxisWorld, bool hasAnalyzer) noexcept;
/// Scatter the measurement backward through an event at which light arriving along incidentWorld leaves along the
/// state's propagation; see ScatterWavePolarization in wave_polarization.slang.
void ScatterWavePolarization(WavePolarization& inoutState,
                             math::Vector3 incidentWorld,
                             math::Vector3 normalWorld,
                             math::Vector4 mueller,
                             float32 polarizingWeight) noexcept;
/// A connection's coherent Jones matrix [[Isotropic + Linear, Diagonal + Rotation], [Diagonal - Rotation, Isotropic -
/// Linear]] relative to its unobstructed field, with complex entries (X real, Y imaginary) in the edge operators'
/// exp(-i k r) convention (WaveJonesAnisotropy in wave_edge_diffraction.h).
struct WaveJonesMatrix final
{
    math::Vector2 Isotropic{};
    math::Vector2 Linear{};
    math::Vector2 Diagonal{};
    math::Vector2 Rotation{};
};
/// Carry the measurement backward through a connection whose Jones matrix `jones` acts in the transverse frame
/// (axisXWorld, Cross(PropagationWorld, axisXWorld)) about the state's propagation, which the connection keeps.
/// Returns the matrix's unpolarized transmission |Isotropic|^2 + |Linear|^2 + |Diagonal|^2 + |Rotation|^2 and leaves
/// the covector divided by it, so that the scalar throughput keeps that transmission as it keeps a scalar
/// connection's power. A zero or non-finite transmission returns zero and leaves the state unchanged.
[[nodiscard]] float32 ScatterWaveJonesPolarization(WavePolarization& inoutState,
                                                   const WaveJonesMatrix& jones,
                                                   math::Vector3 axisXWorld) noexcept;
/// The measured fraction of unpolarized unit light arriving along the state's propagation.
[[nodiscard]] float32 MeasureWaveUnpolarized(const WavePolarization& state) noexcept;
/// The measured fraction of unpolarized unit light that passed an ideal linear polarizer along axisWorld.
[[nodiscard]] float32 MeasureWaveLinearPolarizer(const WavePolarization& state, math::Vector3 axisWorld) noexcept;
} // namespace ludus::graphics::renderer::internal
