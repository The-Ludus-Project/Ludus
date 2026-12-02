#pragma once
#include <ludus/foundation/base/core.h>

#include "wave_edge_diffraction.h"

// Fraunhofer edge-diffraction connection operator of the wave-tracing profile. See
// wave_fraunhofer_diffraction.cpp for the declared field, attribution and limits.
namespace ludus::graphics::renderer::internal
{
/// A connection's paraxial Gaussian beam: a waist at the source with SigmaWorldSquared = DistanceWorld /
/// Wavenumber, observed on the axis DistanceWorld away, as the angular-spectrum operator models it. A distant source's
/// beam has its waist at the receiver instead (WaveMode::IsDistantSource).
struct FraunhoferBeam final
{
    /// 2 pi / wavelength, in radians per metre.
    float64 Wavenumber = 0;
    float64 SigmaWorldSquared = 0;
    float64 DistanceWorld = 0;
    /// Depth of the waist from the source along the axis: zero, or DistanceWorld for a distant source.
    float64 WaistDepthWorld = 0;
    /// The beam belongs to a distant source, whose envelope is a cylinder (MakeWaveEnvelope).
    bool IsDistantSource = false;
    /// An astigmatic leg's beam (WaveLegAstigmatism in the frame of the projected edges, virtual metres): its kernel
    /// becomes the matrix beta(z) = k (W + i (Bs(z) - Wd))^-1 - i k Br(z)^-1, with the waist matrix
    /// W = DistanceWorld I + Source + Receiver, the source's and receiver's apparent-depth matrices
    /// Bs(z) = z I + Source and Br(z) = (DistanceWorld - z) I + Receiver, and Wd zero or W for a distant source.
    /// Zero deviations keep the scalar beam above.
    WaveLegAstigmatism Astigmatism{};
    /// The envelope of an astigmatic beam, used in place of MakeWaveEnvelope's circle: an ellipse of major radius
    /// EnvelopeRadiusWorld + EnvelopeSlope z along the unit frame direction EnvelopeAxisFrustum, with
    /// EnvelopeMinorToMajor.
    float64 EnvelopeRadiusWorld = 0;
    float64 EnvelopeSlope = 0;
    float64 EnvelopeMinorToMajor = 1;
    ProjectedPointFrustum EnvelopeAxisFrustum{ .X = 1, .Y = 0 };
};
/// One straight boundary edge of an obstacle projected along the connection axis, in the connection frame.
struct FraunhoferEdge final
{
    ProjectedPointFrustum BeginFrustum{};
    ProjectedPointFrustum EndFrustum{};
    /// Distances of the edge's ends along the axis from the source, each in (0, DistanceWorld).
    float64 BeginDepthWorld = 0;
    float64 EndDepthWorld = 0;
    /// The obstacle lies to the left of the edge, seen along the axis from begin to end; otherwise to the right.
    bool IsObstacleLeft = false;
};
/// Field that one boundary edge adds at the receiver, relative to the unobstructed beam: the edge's Kirchhoff
/// boundary-diffraction wave, evaluated over graded segments as angle-weighted Fraunhofer edge waves. The edge is
/// clipped to the radius of the beam's envelope cone (MakeWaveEnvelope) at the edge's deeper end. isAxisBlocked decides
/// the edge's half-turn when it passes exactly through the axis. Returns Unsupported when a side needs more than
/// LUDUS_WAVE_FRAUNHOFER_SIDE_SEGMENTS segments and InvalidDescription for a nonpositive beam, a depth outside (0,
/// DistanceWorld) or a non-finite field; failure preserves outField.
[[nodiscard]] rhi::RasterStatus EvaluateFraunhoferEdgeField(const FraunhoferEdge& edge,
                                                            const FraunhoferBeam& beam,
                                                            bool isAxisBlocked,
                                                            WaveField& outField) noexcept;
/// Fraunhofer connection through the current scene: the ballistic field (one when the straight segment is
/// clear, otherwise zero) plus, coherently, the boundary-diffraction waves of every interaction region's projected
/// obstacle whose stationary points the source and receiver both see. Fields are relative to the unobstructed
/// Gaussian beam. Accepts the same inputs as EvaluateWaveConnectionToReceiver and fails the same way: invalid
/// input returns InvalidDescription, a full interaction region CapacityExceeded, and too many regions, escape
/// attempts or edge segments Unsupported. Failure preserves outField. No allocation or shared state.
[[nodiscard]] rhi::RasterStatus EvaluateFraunhoferConnectionToReceiver(const ReferenceSceneData& scene,
                                                                       math::Vector3d sourceWorld,
                                                                       math::Vector3d receiverWorld,
                                                                       math::Vector3d directionWorld,
                                                                       float64 distanceWorld,
                                                                       float64 wavelengthWorld,
                                                                       WaveField& outField) noexcept;
/// Fraunhofer connection relayed through the chain's interface events: EvaluateWaveEdgeChain with the Fraunhofer
/// edge operator.
[[nodiscard]] rhi::RasterStatus EvaluateFraunhoferChainConnection(const ReferenceSceneData& scene,
                                                                  const WaveConnectionChain& chain,
                                                                  float64 wavelengthWorld,
                                                                  WaveField& outField) noexcept;
} // namespace ludus::graphics::renderer::internal
