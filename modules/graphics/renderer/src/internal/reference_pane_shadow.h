#pragma once

#include "reference_data.h"

namespace ludus::graphics::renderer::internal
{
/// What one closest-hit query of a shadow segment that crosses glass decided.
enum class ReferencePaneStep : uint8
{
    /// A pane or a solid interface was crossed; ReferencePaneWalk::Ray holds the next closest-hit query.
    Continue,
    /// The segment reached its light; ReferencePaneWalk::Transmittance is the light's transmitted fraction.
    Reached,
    /// An opaque surface, or a pane seen exactly edge-on, blocks the light.
    Blocked,
    /// Only solid glass, or more interfaces than the walk admits, blocks the light: the capture misses it.
    BlockedByGlass,
    /// The hit or a surface-map texel is invalid.
    Failed,
};
/// Whether `scene` holds a dielectric surface. ReferenceSceneData::HasDielectric keeps the result for the shadow rays.
[[nodiscard]] bool HasReferenceDielectric(const ReferenceSceneData& scene) noexcept;
/// Start the walk of `shadow`, whose light has a finite endpoint at `endWorld` when `hasFiniteEndpoint`.
[[nodiscard]] ReferencePaneWalk
BeginReferencePaneWalk(const rhi::RayInput& shadow, math::Vector3 endWorld, bool hasFiniteEndpoint) noexcept;
/// Apply the closest hit of `inoutWalk.Ray` to the walk. The transmittance is the unscattered fraction of a thin slab
/// (SampleDielectric), which leaves the direction unchanged. Leaves the walk unchanged on Failed.
[[nodiscard]] ReferencePaneStep AdvanceReferencePaneWalk(const ReferenceSceneData& scene,
                                                         const rhi::RayResult& hit,
                                                         ReferencePaneWalk& inoutWalk) noexcept;
/// Record the outcome of the walk of `inoutPath`'s shadow segment `shadow`: its transmittance, or the path's first
/// light lost behind solid glass in `inoutInfo`.
void FinishReferencePaneWalk(ReferencePaneStep step,
                             uint32 shadow,
                             ReferenceCaptureInfo& inoutInfo,
                             ReferencePath& inoutPath) noexcept;
/// Trace `inoutPath`'s shadow segment `shadow` with the CPU oracle, through clear panes when its light is a delta
/// light. ReferencePath::ShadowTransmittances holds the unoccluded fraction afterwards. `outVisibility` misses when
/// light arrives. Otherwise it holds the blocker, never a crossed pane, with its distance from the shadow ray's origin:
/// the opaque surface that ends the segment, or else the first solid glass on it.
[[nodiscard]] rhi::RasterStatus TraceReferenceShadow(const ReferenceSceneData& scene,
                                                     uint32 shadow,
                                                     ReferenceCaptureInfo& inoutInfo,
                                                     ReferencePath& inoutPath,
                                                     rhi::RayResult& outVisibility) noexcept;
} // namespace ludus::graphics::renderer::internal
