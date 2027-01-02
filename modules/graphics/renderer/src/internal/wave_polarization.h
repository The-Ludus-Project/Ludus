#pragma once
#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/vector.hpp>

#include "../../shaders/wave_polarization_layout.h"

// Polarimetric wave tracing: the camera path's Stokes measurement covector and the Mueller matrices of its scattering
// events. See wave_polarization.cpp for the attribution and polarimetric-wave-tracing.md, "Polarimetric wave tracing",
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
/// Transmission reaches its limit at grazing incidence; one without a transmitted wave is the identity.
[[nodiscard]] math::Vector4
MakeWaveDielectricMueller(float32 cosine, float32 eta, bool isThin, bool isViewerInside, bool isReflected) noexcept;
/// Gulbrandsen's (n, kappa) of normal reflectance `reflectance`, with edge tint g = r.
[[nodiscard]] math::Vector2 ConvertWaveReflectanceToIndex(float32 reflectance) noexcept;
/// Whether `ellipticity` is a finite ellipticity angle within [-pi/4, pi/4] radians (binary32 pi/4 included).
[[nodiscard]] bool IsWaveEllipticityValid(float32 ellipticity) noexcept;
/// The unit fully polarized Stokes vector (1, cos 2chi, 0, sin 2chi) of ellipticity angle `ellipticity` radians in
/// [-pi/4, pi/4], whose major axis is the frame's x; positive angles are right-handed (wave_polarization.slang).
[[nodiscard]] math::Vector4 MakeWaveEllipticalStokes(float32 ellipticity) noexcept;
/// `stokes` behind an ideal quarter-wave retarder whose fast axis is the frame's x: (S0, S1, S3, -S2).
[[nodiscard]] math::Vector4 ApplyWaveQuarterWaveRetarder(math::Vector4 stokes) noexcept;
/// A measurement covector carried backward through ApplyWaveQuarterWaveRetarder's retarder: (c0, c1, -c3, c2).
[[nodiscard]] math::Vector4 ApplyWaveQuarterWaveRetarderToCovector(math::Vector4 covector) noexcept;
/// The camera ray's measurement behind an ideal elliptical analyzer: a quarter-wave retarder whose fast axis is
/// analyzerAxisWorld projected across propagationWorld, then a linear polarizer turned by `ellipticity` radians from
/// it. It transmits MakeWaveEllipticalStokes(ellipticity) in that axis's frame; +-pi/4 are circular analyzers. An axis
/// along the propagation measures the average over the analyzer's orientations, (1/2) (1, 0, 0, sin 2chi).
[[nodiscard]] WavePolarization MakeWaveEllipticalSensorPolarization(math::Vector3 propagationWorld,
                                                                    math::Vector3 analyzerAxisWorld,
                                                                    float32 ellipticity) noexcept;
/// The camera ray's measurement for light travelling along propagationWorld: an ideal analyzer along
/// analyzerAxisWorld when hasAnalyzer, otherwise the unpolarized sensor. An analyzer axis along the propagation
/// measures the average over the analyzer's orientations, (1/2, 0, 0, 0).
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
/// The retardance in radians of a uniform uniaxial birefringent plate for light travelling along propagationWorld
/// through it; see wave_polarization.slang. indices is (ordinary, extraordinary) and wavenumberThickness the vacuum
/// wavenumber times the plate's thickness.
[[nodiscard]] float32 ComputeWavePlateRetardance(math::Vector3 propagationWorld,
                                                 math::Vector3 normalWorld,
                                                 math::Vector3 opticAxisWorld,
                                                 math::Vector2 indices,
                                                 float32 wavenumberThickness) noexcept;
/// Scatter the measurement backward through a uniform uniaxial birefringent plate in front of the sensor, an ideal
/// linear retarder; see ApplyWaveBirefringentPlate in wave_polarization.slang.
void ApplyWaveBirefringentPlate(WavePolarization& inoutState,
                                math::Vector3 normalWorld,
                                math::Vector3 opticAxisWorld,
                                math::Vector2 indices,
                                float32 wavenumberThickness) noexcept;
/// The declared phase model of a volume (medium or subsurface) scattering event; WavePhaseModel in
/// wave_polarization.slang, with the values of wave_polarization_layout.h. GPU records carry the value as a uint32
/// word.
enum class WavePhaseModel : uint8
{
    /// The isotropic phase function and an ideal depolarizer.
    Depolarizing = LUDUS_WAVE_PHASE_MODEL_DEPOLARIZING,
    /// Rayleigh scattering by small, optically isotropic spheres.
    Rayleigh = LUDUS_WAVE_PHASE_MODEL_RAYLEIGH,
};
/// The phase function of `model` per steradian at the cosine of the scattering angle, normalized to one over the
/// sphere: the first element of its phase matrix.
[[nodiscard]] float32 EvaluateWavePhase(WavePhaseModel model, float32 cosine) noexcept;
/// The normalized (1, b, c, d) Mueller matrix of `model` at the cosine of the scattering angle, in the s/p frames of
/// the scattering plane; the identity for Depolarizing, which has no polarizing part.
[[nodiscard]] math::Vector4 MakeWavePhaseMueller(WavePhaseModel model, float32 cosine) noexcept;
/// Scatter the measurement backward through a volume event of `model` at which light arriving along incidentWorld
/// leaves along the state's propagation; see ScatterWavePhasePolarization in wave_polarization.slang.
void ScatterWavePhasePolarization(WavePolarization& inoutState,
                                  math::Vector3 incidentWorld,
                                  WavePhaseModel model) noexcept;
/// The measured fraction of unpolarized unit light arriving along the state's propagation.
[[nodiscard]] float32 MeasureWaveUnpolarized(const WavePolarization& state) noexcept;
/// The measured fraction of unpolarized unit light that passed an ideal linear polarizer along axisWorld; for an axis
/// along the propagation, the average over the polarizer's orientations, (1/2) c0.
[[nodiscard]] float32 MeasureWaveLinearPolarizer(const WavePolarization& state, math::Vector3 axisWorld) noexcept;
/// The measured fraction of unpolarized unit light that passed an ideal elliptical polarizer transmitting
/// MakeWaveEllipticalStokes(ellipticity) in the frame whose x is axisWorld projected across the state's propagation.
/// For an axis along the propagation, the average over the polarizer's orientations, (1/2) (c0 + sin 2chi c3).
[[nodiscard]] float32
MeasureWaveEllipticalPolarizer(const WavePolarization& state, math::Vector3 axisWorld, float32 ellipticity) noexcept;
} // namespace ludus::graphics::renderer::internal
