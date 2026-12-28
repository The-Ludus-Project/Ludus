#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/virtual_detector.hpp>

/// @file
/// Qualification of a rectangular incoherent source at the centre of a knife-edge detector.
/// See "Qualify an incoherent source at a knife edge" in the render graph authoring guide.
namespace ludus::graphics::renderer
{
/// Outcomes of the folded crossing map. Only Null contributes a measured zero without tracing.
enum class OpticalSliceStatus : foundation::uint8
{
    Sample,            ///< A point with positive area density.
    Null,              ///< The uniform seed has no root. Keep this draw in the denominator.
    SolverFailure,     ///< The root bracket did not converge. Discard the experiment.
    MissingMapping,    ///< No map for this screen geometry.
    UnsupportedDomain, ///< Invalid detector or source, or their centres do not straddle the edge as required.
};
/// Coordinates for one repeatable draw. Dimensions 0, 1 and 2 select the crossing, height and branch.
struct OpticalSliceSeed final
{
    foundation::uint32 Key = LUDUS_SLICE_KEY; ///< FoundationMath addressed random key, high word zero.
    foundation::uint32 Index = 0;             ///< Event in scope zero.
};
/// Two signed roots of one uniform seed, in metres relative to the source centre. Valid only for Sample.
struct OpticalSliceDraw final
{
    OpticalSliceStatus Status = OpticalSliceStatus::SolverFailure; ///< Inspect before reading the roots.
    foundation::float64 CrossingSeed = 0;                          ///< Folded crossing coordinate u.
    foundation::float64 HeightSeed = 0;                            ///< Uniform height coordinate v.
    foundation::float64 RadiusWorld = 0;                           ///< X roots are minus and plus this distance.
    foundation::math::Vector2d OffsetWorld{};                      ///< Chosen XY displacement in metres.
    foundation::float64 BranchProbability = 0;                     ///< Probability of each signed branch.
    foundation::float64 Jacobian = 0;                              ///< Absolute seed derivative per square metre.
    foundation::float64 Density = 0; ///< Unconditional density per square metre, including branch selection.
};
/// Verify the single aligned half-plane, point marker and point receiver. Inputs are borrowed for this call.
/// Sample admits the proposal. Ordinary detector visibility and phase checks still apply per point.
[[nodiscard]] OpticalSliceStatus ValidateOpticalSlice(const SceneShaderInputs& inputs) noexcept;
/// Bisections sufficient for a normalized radius error below one billionth.
inline constexpr foundation::uint32 OPTICAL_SLICE_ITERATIONS = 32;
/// Bisect the two symmetric roots of the admitted bench map. A short budget can return SolverFailure.
[[nodiscard]] OpticalSliceDraw DrawOpticalSlice(OpticalSliceSeed seed,
                                                foundation::uint32 iterationLimit = OPTICAL_SLICE_ITERATIONS) noexcept;
/// Replay the density from any XY source displacement in metres, returning zero outside the rectangle.
[[nodiscard]] foundation::float64 EvaluateOpticalSliceDensity(foundation::math::Vector2d offsetWorld) noexcept;

/// One of the two independent estimators, or deterministic midpoint integration over the source.
enum class OpticalIntegration : foundation::uint8
{
    Slice,    ///< Folded crossing proposal, retaining nulls.
    Uniform,  ///< Full-support uniform area proposal.
    Midpoint, ///< Equal-area rectangular quadrature.
};
/// Raw statistics over all draws, including nulls, for a single detector centre.
struct OpticalPower final
{
    foundation::float64 Mean = 0;                ///< Dimensionless mean relative power.
    foundation::float64 SecondMoment = 0;        ///< Mean square of individual weighted powers.
    foundation::float64 WithoutInterference = 0; ///< Negative control with the direct-edge cross term removed.
    foundation::uint32 Nulls = 0;                ///< Number of draws with no connection.
};
/// Freeze the borrowed scene once and measure its centre with LUDUS_SLICE_DRAWS points. The point light marks the
/// rectangle centre. The wavelength and mesh blocking policy come from the detector. Blocks for the call.
/// @param scene Admitted input with the detector and one point marker. Keep all views alive until return.
/// @param method Proposal or quadrature rule. All three integrate the same source area.
/// @param byteBudget Maximum host bytes for the frozen scene.
/// @param outPower Replaced only on Ready. InvalidDescription rejects unsupported maps, methods or unresolved paths.
/// @return Ready, InvalidDescription or a scene preparation failure.
[[nodiscard]] rhi::RasterStatus MeasureOpticalPower(const RenderGraphSceneDescription& scene,
                                                    foundation::usize byteBudget,
                                                    OpticalIntegration method,
                                                    OpticalPower& outPower) noexcept;

/// One direct connection includes the coherent edge correction. Other bounces stay with the camera.
struct OpticalConnection final
{
    foundation::uint64 Emitter = 0;  ///< Light identity.
    foundation::uint64 Receiver = 0; ///< Detector identity.
    bool IsCenter = false;           ///< At the selected centre point.
    bool IsDirect = false;           ///< Direct lighting event, including its competing continuation hit.
};
/// Routes active for a connection. The camera's existing MIS estimator owns both camera routes as a pair.
struct OpticalRoutes final
{
    bool HasNextEvent = false;    ///< Camera light sampling.
    bool HasContinuation = false; ///< Camera continuation reaching the emitter.
    bool HasWave = false;         ///< Complete coherent connection.
};
/// Reason a proposed camera replacement cannot proceed.
enum class OpticalOwnership : foundation::uint8
{
    Unsupported,       ///< The scene has no admitted slice domain.
    Overlap,           ///< Wave and at least one camera route both count the connection.
    Gap,               ///< The selected connection or its complement lost a required route.
    WrongOwner,        ///< A disjoint assignment gave a connection to the wrong estimator.
    IncompatibleUnits, ///< The selected relative power cannot replace camera radiance.
    Camera,            ///< An unselected connection retains both camera routes.
};
/// Audit one proposed assignment against an admitted bench. No assignment enables composition of unlike units.
[[nodiscard]] OpticalOwnership
CheckOpticalOwnership(const SceneShaderInputs& inputs, OpticalConnection connection, OpticalRoutes routes) noexcept;
} // namespace ludus::graphics::renderer
