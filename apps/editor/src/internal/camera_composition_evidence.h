#pragma once

#include "render_scene.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/gameplay/camera/collision.hpp>
#include <ludus/gameplay/camera/composition.hpp>
#include <ludus/gameplay/camera/framing_candidates.hpp>

#include <QString>
#include <QStringList>

namespace ludus::editor
{
class RenderPreview;

/// Largest dolly the composition preview accepts, in world units.
inline constexpr foundation::float32 MAXIMUM_PREVIEW_DOLLY = 10000;
/// Decimal places of the composition preview's fields, and of every value its text asks for.
inline constexpr foundation::int32 COMPOSITION_DECIMALS = 3;

/// Bounding sphere of the drawn object, including a Sequencer or route transform.
/// @return False without drawable geometry for id; outTarget is then unchanged.
[[nodiscard]] bool TryResolveFramingTarget(const RenderPreview& preview,
                                           const QString& id,
                                           gameplay::camera::CameraFramingTarget& outTarget);

/// Visibility casts against the drawn meshes of one viewport, without the framed subjects themselves.
/// Analytic surfaces, voxels and distance fields do not block a cast, and masked materials block as solid triangles.
class SceneOcclusionQueries final : public gameplay::camera::CameraCollisionQueries
{
public:
    /// Freeze the drawn scene. Each cast tests every triangle, so measure on edits rather than on every frame.
    SceneOcclusionQueries(const RenderPreview& preview, const QStringList& subjectIds);

    [[nodiscard]] foundation::uint64 GetSceneRevision() const noexcept override;
    /// Answers thin visibility casts only; a wider sweep is Unavailable.
    [[nodiscard]] gameplay::camera::CameraQueryStatus
    TrySweepSphere(const gameplay::camera::CameraSphereSweep& sweep,
                   gameplay::camera::CameraSweepResult& outResult) const noexcept override;
    /// Always Unavailable: this adapter does not establish clearance.
    [[nodiscard]] gameplay::camera::CameraQueryStatus
    TryOverlapSphere(const gameplay::camera::CameraSphereOverlap& overlap,
                     gameplay::camera::CameraOverlapResult& outResult) const noexcept override;

private:
    RenderScene mOccluders;
};

/// Inputs of one framed view, for explaining its result.
struct FramingExplanationInput final
{
    /// Nominal view that was framed.
    const gameplay::camera::CameraSample& NominalView;
    /// Applied framing.
    const gameplay::camera::CameraFramingParameters& Framing;
    /// Framed spheres, in the order of Names.
    foundation::BorrowedView<const gameplay::camera::CameraFramingTarget> Targets;
    /// Display names of the subjects.
    const QStringList& Names;
    /// Width divided by height of the drawable.
    foundation::float32 ViewportAspect;
};

/// Name the subject and safe-rectangle edge of the largest violation, for example
/// "“Hero” crosses the left edge by 0.041". Empty when every subject is inside.
[[nodiscard]] QString DescribeCrossedEdge(const gameplay::camera::CameraFramingTrace& trace, const QStringList& names);

/// One change to one field that makes a limited group fit. The change is evaluated before it is offered.
[[nodiscard]] QString DescribeFramingAdjustment(const FramingExplanationInput& input);

/// Fit, limit, crossed edge and adjustment, then the projected position of every subject.
[[nodiscard]] QString DescribeFraming(const FramingExplanationInput& input,
                                      const gameplay::camera::CameraFramingTrace& trace);
} // namespace ludus::editor
