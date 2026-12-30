// Thanks to Marynel Vázquez and Aaron Steinfeld, "An Assisted Photography Framework to Help Visually Impaired Users
// Properly Aim a Camera", ACM TOCHI 21(5), 2014, https://doi.org/10.1145/2651380. Adopted: say which subject leaves
// the frame, at which edge and what one adjustment helps, instead of reporting only a failed composition.

#include "internal/camera_composition_evidence.h"

#include "internal/render_preview.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>

#include <cmath>

namespace ludus::editor
{
namespace
{
namespace camera = gameplay::camera;
namespace math = foundation::math;
using foundation::float32;
using foundation::float64;
using foundation::int32;
using foundation::uint32;
using foundation::uint64;
using foundation::usize;

/// Halvings that place a suggested limit well below one displayed decimal.
constexpr int32 ADJUSTMENT_STEPS = 32;
/// Largest dolly worth suggesting, as a multiple of the farthest subject's distance. Farther, subjects are specks.
constexpr float32 MAXIMUM_SUGGESTED_RETREAT = 10;
/// Widest suggested perspective field of view in radians; wider lenses distort a group beyond use.
constexpr float32 MAXIMUM_SUGGESTED_FOV = 2.5F;
constexpr float64 DISPLAY_SCALE = 1000; // ludus-style: magic-number ten to the power COMPOSITION_DECIMALS
constexpr usize EDGE_COUNT = 4;

QString FormatValue(float32 value)
{
    return QString::number(static_cast<float64>(value), 'f', COMPOSITION_DECIMALS);
}

QString FormatPoint(math::Vector2 point)
{
    return QStringLiteral("(%1, %2)").arg(FormatValue(point.X), FormatValue(point.Y));
}

/// Round up to a value the field can hold.
float32 RoundUp(float64 value)
{
    return static_cast<float32>(std::ceil(value * DISPLAY_SCALE) / DISPLAY_SCALE);
}

bool HasFit(const FramingExplanationInput& input, const camera::CameraFramingParameters& framing)
{
    camera::CameraSample sample;
    camera::CameraFramingTrace trace;
    return camera::TryFitCameraFraming(input.NominalView,
                                       framing,
                                       input.Targets,
                                       input.ViewportAspect,
                                       sample,
                                       trace) == camera::CameraStatus::Success &&
           trace.Status == camera::CameraFramingStatus::Fits;
}

/// Smallest displayed value of one limit in (low, high] that fits.
bool TryFindLimit(const FramingExplanationInput& input,
                  float32 camera::CameraFramingParameters::* limit,
                  float32 low,
                  float32 high,
                  float32& outValue)
{
    camera::CameraFramingParameters framing = input.Framing;
    framing.*limit = high;
    if (high <= low || HasFit(input, framing) == false)
    {
        return false;
    }
    float64 lower = static_cast<float64>(low);
    float64 upper = static_cast<float64>(high);
    for (int32 step = 0; step < ADJUSTMENT_STEPS; ++step)
    {
        const float64 middle = (lower + upper) / 2;
        framing.*limit = static_cast<float32>(middle);
        (HasFit(input, framing) == true ? upper : lower) = middle;
    }
    const float32 rounded = math::Min(RoundUp(upper), high);
    framing.*limit = rounded;
    if (HasFit(input, framing) == false)
    {
        return false;
    }
    outValue = rounded;
    return true;
}

float32 GetLargestSuggestedDolly(const FramingExplanationInput& input)
{
    float64 distance = 0;
    for (const camera::CameraFramingTarget& target : input.Targets)
    {
        distance = math::Max(distance, math::Length(target.CenterWorld - input.NominalView.Pose.Position));
    }
    return math::Min(MAXIMUM_PREVIEW_DOLLY, MAXIMUM_SUGGESTED_RETREAT * static_cast<float32>(distance));
}
} // namespace

bool TryResolveFramingTarget(const RenderPreview& preview, const QString& id, camera::CameraFramingTarget& outTarget)
{
    const RenderScene& scene = preview.Scene();
    const auto visitPoints = [&preview, &scene, &id](const auto& visitPoint) {
        for (const PreviewObject& object : scene.Objects)
        {
            if (id.isEmpty() == true || object.Id != id || object.Mesh < 0 || object.Mesh >= scene.Meshes.size() ||
                preview.IsHiddenBySequence(id) == true)
            {
                continue;
            }
            const math::Affine3 meshToWorld = preview.GetObjectPreviewTransform(object);
            for (const math::Vector3& positionMesh : GetRenderSceneMeshPositions(scene, object.Mesh))
            {
                visitPoint(math::TransformPoint(meshToWorld, positionMesh));
            }
        }
    };
    math::Vector3 low;
    math::Vector3 high;
    bool hasPoint = false;
    visitPoints([&low, &high, &hasPoint](math::Vector3 positionWorld) {
        low = hasPoint == true ? math::Vector3{math::Min(low.X, positionWorld.X),
                                               math::Min(low.Y, positionWorld.Y),
                                               math::Min(low.Z, positionWorld.Z)}
                               : positionWorld;
        high = hasPoint == true ? math::Vector3{math::Max(high.X, positionWorld.X),
                                                math::Max(high.Y, positionWorld.Y),
                                                math::Max(high.Z, positionWorld.Z)}
                                : positionWorld;
        hasPoint = true;
    });
    const math::Vector3 centerWorld = low * 0.5F + high * 0.5F;
    // The farthest vertex, not the box corner: a corner makes a round object read 1.7 times too large.
    float32 radius = 0;
    visitPoints([&radius, centerWorld](math::Vector3 positionWorld) {
        radius = math::Max(radius, math::Length(positionWorld - centerWorld));
    });
    if (hasPoint == false || math::IsFinite(centerWorld) == false || math::IsFinite(radius) == false)
    {
        return false;
    }
    outTarget =
    {
        .CenterWorld = {static_cast<float64>(centerWorld.X),
                        static_cast<float64>(centerWorld.Y),
                        static_cast<float64>(centerWorld.Z)},
        .Radius = radius,
    };
    return true;
}

SceneOcclusionQueries::SceneOcclusionQueries(const RenderPreview& preview, const QStringList& subjectIds)
    : mOccluders(preview.Scene())
{
    mOccluders.Objects.removeIf([&preview, &subjectIds](const PreviewObject& object) {
        return subjectIds.contains(object.Id) == true || preview.IsHiddenBySequence(object.Id) == true;
    });
    for (PreviewObject& object : mOccluders.Objects)
    {
        object.Transform = preview.GetObjectPreviewTransform(object);
    }
}

uint64 SceneOcclusionQueries::GetSceneRevision() const noexcept
{
    return 0;
}

camera::CameraQueryStatus SceneOcclusionQueries::TrySweepSphere(const camera::CameraSphereSweep& sweep,
                                                                camera::CameraSweepResult& outResult) const noexcept
{
    if (sweep.Radius > camera::CAMERA_VISIBILITY_CAST_RADIUS)
    {
        return camera::CameraQueryStatus::Unavailable;
    }
    const math::Ray3 rayWorld{{static_cast<float32>(sweep.StartWorld.X),
                               static_cast<float32>(sweep.StartWorld.Y),
                               static_cast<float32>(sweep.StartWorld.Z)},
                              {static_cast<float32>(sweep.TranslationWorld.X),
                               static_cast<float32>(sweep.TranslationWorld.Y),
                               static_cast<float32>(sweep.TranslationWorld.Z)}};
    // The ray parameter is the fraction of the cast.
    float64 fraction = 0;
    outResult = {};
    if (TryTraceRenderSceneRay(mOccluders, rayWorld, fraction) == true && fraction < 1)
    {
        outResult = { .Outcome = camera::CameraSweepOutcome::Hit, .Fraction = fraction };
    }
    return camera::CameraQueryStatus::Success;
}

camera::CameraQueryStatus SceneOcclusionQueries::TryOverlapSphere(const camera::CameraSphereOverlap&,
                                                                  camera::CameraOverlapResult&) const noexcept
{
    return camera::CameraQueryStatus::Unavailable;
}

QString DescribeCrossedEdge(const camera::CameraFramingTrace& trace, const QStringList& names)
{
    const foundation::StaticArray<QString, EDGE_COUNT> edges{{
        QStringLiteral("left"),
        QStringLiteral("right"),
        QStringLiteral("top"),
        QStringLiteral("bottom"),
    }};
    float32 largest = 0;
    QString result;
    const camera::CameraFramingRectangle& safe = trace.SafeRectangle;
    for (usize target = 0; target < trace.TargetCount; ++target)
    {
        const camera::CameraFramingRectangle& bounds = trace.TargetBounds[target];
        const foundation::StaticArray<float32, EDGE_COUNT> excess{{
            safe.Minimum.X - bounds.Minimum.X,
            bounds.Maximum.X - safe.Maximum.X,
            safe.Minimum.Y - bounds.Minimum.Y,
            bounds.Maximum.Y - safe.Maximum.Y,
        }};
        for (usize edge = 0; edge < EDGE_COUNT; ++edge)
        {
            if (excess[edge] > largest)
            {
                largest = excess[edge];
                result = QStringLiteral("“%1” crosses the %2 edge by %3")
                             .arg(names.value(static_cast<qsizetype>(target)), edges[edge], FormatValue(largest));
            }
        }
    }
    return result;
}

QString DescribeFramingAdjustment(const FramingExplanationInput& input)
{
    const float32 largestDolly = GetLargestSuggestedDolly(input);
    float32 value = 0;
    if (TryFindLimit(input,
                     &camera::CameraFramingParameters::MaximumDolly,
                     input.Framing.MaximumDolly,
                     largestDolly,
                     value) == true)
    {
        return QStringLiteral("Set Maximum dolly to %1.").arg(FormatValue(value));
    }
    const camera::CameraLens& lens = input.NominalView.Lens;
    const bool isOrthographic = lens.Projection == camera::CameraProjection::OrthographicFinite;
    const float32 authored = isOrthographic == true ? lens.VerticalSpan : lens.VerticalFov;
    if (TryFindLimit(input,
                     &camera::CameraFramingParameters::MaximumVerticalExtent,
                     math::Max(authored, input.Framing.MaximumVerticalExtent),
                     isOrthographic == true ? MAXIMUM_PREVIEW_DOLLY : MAXIMUM_SUGGESTED_FOV,
                     value) == true)
    {
        return (isOrthographic == true ? QStringLiteral("Set Maximum vertical span to %1.")
                                       : QStringLiteral("Set Maximum vertical FOV to %1."))
            .arg(FormatValue(value));
    }
    camera::CameraFramingParameters centered = input.Framing;
    centered.Composition = (centered.SafeRectangle.Minimum + centered.SafeRectangle.Maximum) * 0.5F;
    if (HasFit(input, centered) == true)
    {
        return QStringLiteral("Set Composition X and Y to %1 and %2.")
            .arg(FormatValue(centered.Composition.X), FormatValue(centered.Composition.Y));
    }
    // Beside an edge of the safe rectangle, only an extreme dolly fits the group. Recenter it first.
    const FramingExplanationInput centeredInput
    {
        .NominalView = input.NominalView,
        .Framing = centered,
        .Targets = input.Targets,
        .Names = input.Names,
        .ViewportAspect = input.ViewportAspect,
    };
    if (TryFindLimit(centeredInput,
                     &camera::CameraFramingParameters::MaximumDolly,
                     centered.MaximumDolly,
                     largestDolly,
                     value) == true)
    {
        return QStringLiteral("No single change fits this group. Set Composition X and Y to %1 and %2, and Maximum "
                              "dolly to %3.")
            .arg(FormatValue(centered.Composition.X), FormatValue(centered.Composition.Y), FormatValue(value));
    }
    return QStringLiteral("No single limit fits this group. Close this window, move the camera farther from the "
                          "subjects and open it again.");
}

QString DescribeFraming(const FramingExplanationInput& input, const camera::CameraFramingTrace& trace)
{
    QStringList lines;
    if (trace.Status == camera::CameraFramingStatus::Fits)
    {
        lines.append(QStringLiteral("Fits inside the safe rectangle."));
    }
    else
    {
        const QString cause = trace.Limit == camera::CameraFramingLimit::FarPlane
                                  ? QStringLiteral("the lens's far plane")
                                  : QStringLiteral("the maximum dolly and lens");
        const QString crossing = trace.HasProjection == true ? DescribeCrossedEdge(trace, input.Names) : QString();
        const QString violation =
            trace.HasProjection == false
                ? QStringLiteral("a subject is behind the camera")
                : (crossing.isEmpty() == true ? QStringLiteral("a subject is outside the lens's depth range")
                                              : crossing);
        lines.append(QStringLiteral("Framing limited by %1: %2.").arg(cause, violation));
        lines.append(DescribeFramingAdjustment(input));
    }
    lines.append(QStringLiteral("Safe rectangle %1 to %2.")
                     .arg(FormatPoint(trace.SafeRectangle.Minimum), FormatPoint(trace.SafeRectangle.Maximum)));
    for (usize index = 0; trace.HasProjection == true && index < trace.TargetCount; ++index)
    {
        const camera::CameraFramingRectangle& bounds = trace.TargetBounds[index];
        lines.append(QStringLiteral("%1 “%2”: %3 to %4.")
                         .arg(index == 0 ? QStringLiteral("First subject") : QStringLiteral("Second subject"),
                              input.Names.value(static_cast<qsizetype>(index)),
                              FormatPoint(bounds.Minimum),
                              FormatPoint(bounds.Maximum)));
    }
    if (trace.HasProjection == true)
    {
        lines.append(
            QStringLiteral("Distance from the composition point %1.").arg(FormatPoint(trace.CompositionResidual)));
    }
    return lines.join(QLatin1Char('\n'));
}
} // namespace ludus::editor
